#include "MfEncoder.h"
#include "encode/AnnexB.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d3d11.h>
#include <d3d11_4.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mftransform.h>
#include <strmif.h>
#include <codecapi.h>

#include <QDebug>
#include <QLoggingCategory>
#include <QMutex>
#include <QMutexLocker>
#include <QQueue>
#include <QStringList>
#include <algorithm>
#include <cstring>
#include <mutex>
#include <vector>

Q_LOGGING_CATEGORY(lcMf, "lsc.encode.mf")

namespace lsc {
namespace {

template <typename T>
void safeRelease(T*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

bool ensureMfStarted() {
    static std::once_flag once;
    static bool ok = false;
    std::call_once(once, []() {
        const HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_FULL);
        ok = SUCCEEDED(hr);
        if (!ok) qCWarning(lcMf) << "MFStartup 失败" << Qt::hex << quint32(hr);
    });
    return ok;
}

// GPU 厂商运行库（如 AMD AMF 的 amfrt64）在特定会话状态下可能在 MFT 激活路径上
// 直接抛出访问冲突（0xC0000005），而非返回失败的 HRESULT——这会绕过 open() 的
// 逐候选回退机制并终止整个进程。ActivateObject 起的整段初始化由 tryInitCandidate
// 的 SEH 兜底（见该函数），使既有的“激活失败自动跳过下一个候选”逻辑得以接管。
HRESULT safeSetUINT32(IMFActivate* activate, REFIID guidKey, UINT32 value) {
    __try {
        return activate->SetUINT32(guidKey, value);
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION
                    ? EXCEPTION_EXECUTE_HANDLER
                    : EXCEPTION_CONTINUE_SEARCH) {
        return E_FAIL;
    }
}

// MFT ProcessMessage（含 MFT_MESSAGE_SET_D3D_MANAGER）的 SEH 包装。
HRESULT safeProcessMessage(IMFTransform* mft, MFT_MESSAGE_TYPE msg, ULONG_PTR param) {
    __try {
        mft->ProcessMessage(msg, param);
        return S_OK;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION
                    ? EXCEPTION_EXECUTE_HANDLER
                    : EXCEPTION_CONTINUE_SEARCH) {
        return E_FAIL;
    }
}

// MF sample time 单位是 100ns；采集侧 frame.ptsUs 是微秒（GDI 直出 nowUs）。
LONGLONG mfTimeFromPtsUs(qint64 ptsUs) { return ptsUs * 10LL; }

// MFT 拆除的 SEH 包装：候选初始化中途崩溃后对象状态未知，Shutdown/Release 仍可能
// 再次访问冲突；此时宁可泄漏也不再让进程终止。仅裸指针，满足 __try 的 C2712 约束。
void releaseMftSafely(IMFTransform* mft, bool started) {
    if (!mft) return;
    __try {
        if (started) {
            mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
            mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
            mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        }
        IMFShutdown* shutdown = nullptr;
        if (SUCCEEDED(mft->QueryInterface(__uuidof(IMFShutdown),
                                          reinterpret_cast<void**>(&shutdown))) &&
            shutdown) {
            shutdown->Shutdown();
            shutdown->Release();
        }
        mft->Release();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // 驱动库在拆除阶段再次崩溃：放弃该对象（泄漏优于进程终止）
    }
}

// tryInitCandidate 的失败阶段，用于外层还原原有的分类日志。
enum CandidateInitStage {
    kInitStageActivate = 0,
    kInitStageEvents,
    kInitStageAttributes,
    kInitStageD3DManager,
    kInitStageConfigure,
    kInitStageCodecApi,
    kInitStageDone
};

const char* initStageName(int stage) {
    switch (stage) {
        case kInitStageActivate: return "ActivateObject";
        case kInitStageEvents: return "QueryInterface(IMFMediaEventGenerator)";
        case kInitStageAttributes: return "GetAttributes";
        case kInitStageD3DManager: return "SET_D3D_MANAGER";
        case kInitStageConfigure: return "configureTransform";
        case kInitStageCodecApi: return "applyCodecApi";
        default: return "done";
    }
}

QString friendlyName(IMFActivate* activate) {
    WCHAR buf[256] = {0};
    UINT32 len = 0;
    if (SUCCEEDED(activate->GetString(MFT_FRIENDLY_NAME_Attribute, buf, 256, &len))) {
        return QString::fromWCharArray(buf);
    }
    return QStringLiteral("(未命名编码器)");
}

QString classifyBackend(const QString& name, bool hardware) {
    if (hardware) {
        if (name.contains(QStringLiteral("NVIDIA"), Qt::CaseInsensitive)) return QStringLiteral("NVENC");
        if (name.contains(QStringLiteral("AMD"), Qt::CaseInsensitive) ||
            name.contains(QStringLiteral("AMF"), Qt::CaseInsensitive))
            return QStringLiteral("AMF");
        if (name.contains(QStringLiteral("Intel"), Qt::CaseInsensitive) ||
            name.contains(QStringLiteral("oneVPL"), Qt::CaseInsensitive) ||
            name.contains(QStringLiteral("QSV"), Qt::CaseInsensitive))
            return QStringLiteral("QSV");
        return QStringLiteral("HW");
    }
    if (name.contains(QStringLiteral("openh264"), Qt::CaseInsensitive)) return QStringLiteral("OpenH264");
    return QStringLiteral("SW");
}

bool matchesVendor(const QString& name, const QString& vendorHint) {
    if (vendorHint.isEmpty()) return true;
    const QString v = vendorHint.toUpper();
    if (v == QLatin1String("NVIDIA")) return name.contains(QStringLiteral("NVIDIA"), Qt::CaseInsensitive);
    if (v == QLatin1String("AMD"))
        return name.contains(QStringLiteral("AMD"), Qt::CaseInsensitive) ||
               name.contains(QStringLiteral("AMF"), Qt::CaseInsensitive);
    if (v == QLatin1String("INTEL"))
        return name.contains(QStringLiteral("Intel"), Qt::CaseInsensitive) ||
               name.contains(QStringLiteral("oneVPL"), Qt::CaseInsensitive) ||
               name.contains(QStringLiteral("QSV"), Qt::CaseInsensitive);
    return true;
}

// 从候选名提取厂商键，用于崩溃-poison 匹配：同一厂商运行库的候选共享一个键，
// 非标准命名的候选退化为精确名（只跳过它自己）。
QString vendorKeyOf(const QString& name) {
    if (name.contains(QStringLiteral("AMD"), Qt::CaseInsensitive) ||
        name.contains(QStringLiteral("AMF"), Qt::CaseInsensitive))
        return QStringLiteral("AMD");
    if (name.contains(QStringLiteral("NVIDIA"), Qt::CaseInsensitive))
        return QStringLiteral("NVIDIA");
    if (name.contains(QStringLiteral("Intel"), Qt::CaseInsensitive) ||
        name.contains(QStringLiteral("oneVPL"), Qt::CaseInsensitive) ||
        name.contains(QStringLiteral("QSV"), Qt::CaseInsensitive))
        return QStringLiteral("INTEL");
    return name;
}

void collectCandidates(Codec codec, bool hardwareOnly, QVector<MfEncoderCandidate>* out) {
    MFT_REGISTER_TYPE_INFO outInfo{};
    outInfo.guidMajorType = MFMediaType_Video;
    outInfo.guidSubtype = codec == Codec::H265 ? MFVideoFormat_HEVC : MFVideoFormat_H264;

    QVector<UINT32> flagSets;
    if (hardwareOnly) {
        flagSets.append(MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER);
        flagSets.append(MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER);
    } else {
        flagSets.append(MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER);
    }

    QStringList seen;
    for (UINT32 flags : flagSets) {
        IMFActivate** activates = nullptr;
        UINT32 count = 0;
        const HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, flags, nullptr, &outInfo,
                                     &activates, &count);
        if (FAILED(hr) || !activates) continue;
        for (UINT32 i = 0; i < count; ++i) {
            IMFActivate* act = activates[i];
            if (!act) continue;
            const QString name = friendlyName(act);
            if (seen.contains(name)) {
                act->Release();
                continue;
            }
            seen.append(name);
            MfEncoderCandidate c;
            c.name = name;
            UINT32 v = 0;
            c.async = SUCCEEDED(act->GetUINT32(MF_TRANSFORM_ASYNC, &v)) && v != 0;
            c.d3d11Aware = SUCCEEDED(act->GetUINT32(MF_SA_D3D11_AWARE, &v)) && v != 0;
            c.hardware = hardwareOnly;
            c.backend = classifyBackend(name, hardwareOnly);
            out->append(c);
            act->Release();
        }
        CoTaskMemFree(activates);
    }
}

// 带 IMFActivate 的候选（open() 按顺序真正尝试激活/配置，失败则回退下一个）
struct ActivateCandidate {
    IMFActivate* activate = nullptr;
    QString name;
    QString backend;
    bool hardware = false;
    bool async = false;
    bool d3d11Aware = false;

    ActivateCandidate() = default;
    ActivateCandidate(const ActivateCandidate&) = delete;
    ActivateCandidate& operator=(const ActivateCandidate&) = delete;
    ActivateCandidate(ActivateCandidate&& other) noexcept
        : activate(other.activate),
          name(std::move(other.name)),
          backend(std::move(other.backend)),
          hardware(other.hardware),
          async(other.async),
          d3d11Aware(other.d3d11Aware) {
        other.activate = nullptr;
    }
    ActivateCandidate& operator=(ActivateCandidate&& other) noexcept {
        if (this != &other) {
            if (activate) activate->Release();
            activate = other.activate;
            name = std::move(other.name);
            backend = std::move(other.backend);
            hardware = other.hardware;
            async = other.async;
            d3d11Aware = other.d3d11Aware;
            other.activate = nullptr;
        }
        return *this;
    }
    ~ActivateCandidate() {
        if (activate) activate->Release();
    }
};

void collectActivateCandidates(Codec codec, bool hardwareOnly, std::vector<ActivateCandidate>* out) {
    MFT_REGISTER_TYPE_INFO outInfo{};
    outInfo.guidMajorType = MFMediaType_Video;
    outInfo.guidSubtype = codec == Codec::H265 ? MFVideoFormat_HEVC : MFVideoFormat_H264;

    QVector<UINT32> flagSets;
    if (hardwareOnly) {
        flagSets.append(MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER);
        flagSets.append(MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER);
    } else {
        flagSets.append(MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER);
    }
    for (UINT32 flags : flagSets) {
        IMFActivate** activates = nullptr;
        UINT32 count = 0;
        if (FAILED(MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, flags, nullptr, &outInfo, &activates,
                             &count)) ||
            !activates) {
            continue;
        }
        for (UINT32 i = 0; i < count; ++i) {
            if (!activates[i]) continue;
            ActivateCandidate c;
            c.activate = activates[i];
            c.name = friendlyName(activates[i]);
            UINT32 v = 0;
            c.async = SUCCEEDED(activates[i]->GetUINT32(MF_TRANSFORM_ASYNC, &v)) && v != 0;
            c.d3d11Aware = SUCCEEDED(activates[i]->GetUINT32(MF_SA_D3D11_AWARE, &v)) && v != 0;
            c.hardware = hardwareOnly;
            c.backend = classifyBackend(c.name, hardwareOnly);
            out->push_back(std::move(c));
        }
        CoTaskMemFree(activates);
    }
}

}  // namespace

QVector<MfEncoderCandidate> MfEncoder::enumerate(Codec codec, bool hardwareOnly) {
    QVector<MfEncoderCandidate> out;
    if (!ensureMfStarted()) return out;
    collectCandidates(codec, hardwareOnly, &out);
    return out;
}

QVector<MfEncoderCandidate> MfEncoder::enumerateForVendor(Codec codec, const QString& vendorHint,
                                                          bool hardwareOnly) {
    QVector<MfEncoderCandidate> all = enumerate(codec, hardwareOnly);
    if (vendorHint.isEmpty()) return all;
    QVector<MfEncoderCandidate> filtered;
    for (const auto& c : all) {
        if (matchesVendor(c.name, vendorHint)) filtered.append(c);
    }
    return filtered;
}

MfEncoder::MfEncoder() = default;

MfEncoder::~MfEncoder() { close(); }

// 单个候选的完整初始化：ActivateObject → 事件生成器/属性 → D3D 设备管理器 →
// 媒体类型（configureTransform）→ CodecAPI（applyCodecApi）。
// 实测 AMD AMF 运行库在无桌面会话等状态下会在其中任一步直接抛访问冲突
// （0xC0000005）而非返回错误码；SEH 把整段降级为失败返回值，交给 open() 既有的
// “跳过同厂商候选”逻辑接管，进程不再终止。
// MSVC 不允许在含 C++ 析构对象的函数里使用 __try（C2712），故本函数只用裸指针与
// POD；所有需要析构的局部量都留在 configureTransform()/applyCodecApi() 自己的栈帧。
// 入参 cpuFallback=true 时（同候选 SET_D3D_MANAGER 访问冲突后的重试）：
//   - 不再给 MFT 设置 D3D 设备管理器，输入媒体类型按系统内存 NV12 协商，
//     "H264 Encoder MFT"（微软硬件 MFT）接受 CPU 内存输入并走 GPU 编码。
__declspec(noinline) HRESULT MfEncoder::tryInitCandidate(
    IMFActivate* activate, ID3D11Device* device, bool async, bool d3d11Aware, bool cpuFallback,
    DWORD* exceptionCode, int* failStage, bool* d3dManagerRejected, DWORD* resetDeviceHr) {
    if (exceptionCode) *exceptionCode = 0;
    if (failStage) *failStage = kInitStageActivate;
    if (d3dManagerRejected) *d3dManagerRejected = false;
    if (resetDeviceHr) *resetDeviceHr = 0;

    __try {
        IMFTransform* transform = nullptr;
        HRESULT hr = activate->ActivateObject(__uuidof(IMFTransform),
                                              reinterpret_cast<void**>(&transform));
        if (FAILED(hr) || !transform) {
            if (transform) transform->Release();
            return FAILED(hr) ? hr : E_FAIL;
        }
        m_mft = transform;
        m_async = async;
        m_useD3DSurface = d3d11Aware && !cpuFallback;
        m_cpuFallback = cpuFallback;
        // 始终保留设备/上下文：非 D3D-aware 或 D3D surface 被拒时回退 CPU NV12 上传
        m_device = device;
        device->AddRef();
        device->GetImmediateContext(&m_context);

        if (async) {
            if (failStage) *failStage = kInitStageEvents;
            m_mft->QueryInterface(__uuidof(IMFMediaEventGenerator),
                                  reinterpret_cast<void**>(&m_events));
        }

        if (failStage) *failStage = kInitStageAttributes;
        IMFAttributes* attrs = nullptr;
        if (SUCCEEDED(m_mft->GetAttributes(&attrs)) && attrs) {
            if (async) attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
            attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
            attrs->Release();
        }

        if (d3d11Aware && !cpuFallback) {
            if (failStage) *failStage = kInitStageD3DManager;
            IMFDXGIDeviceManager* manager = nullptr;
            UINT32 token = 0;
            if (SUCCEEDED(MFCreateDXGIDeviceManager(&token, &manager)) && manager) {
                const HRESULT resetHr = manager->ResetDevice(device, token);
                if (SUCCEEDED(resetHr)) {
                    m_mftToken = token;
                    // 部分厂商运行库（AMD AMF）在特定进程状态下对 SET_D3D_MANAGER
                    // 直接抛访问冲突而非返回错误码；SEH 兜底转为失败。同候选改用
                    // CPU NV12 内存输入重试（open() 负责），而不是拉黑整个厂商。
                    if (FAILED(safeProcessMessage(m_mft, MFT_MESSAGE_SET_D3D_MANAGER, token))) {
                        m_mftToken = 0;
                        manager->Release();
                        if (d3dManagerRejected) *d3dManagerRejected = true;
                        return E_FAIL;
                    }
                } else if (resetDeviceHr) {
                    *resetDeviceHr = DWORD(resetHr);
                }
                manager->Release();
            }
        }

        if (failStage) *failStage = kInitStageConfigure;
        if (!configureTransform()) return E_FAIL;
        if (failStage) *failStage = kInitStageCodecApi;
        if (!applyCodecApi()) return E_FAIL;
        if (failStage) *failStage = kInitStageDone;
        return S_OK;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (exceptionCode) *exceptionCode = DWORD(GetExceptionCode());
        return E_FAIL;
    }
}

bool MfEncoder::open(const EncoderConfig& config, ID3D11Device* device) {
    close();
    m_config = config;
    m_error.clear();
    m_configSent = false;
    m_configData.clear();
    m_frameIndex = 0;
    m_needKeyframe = true;

    if (!ensureMfStarted()) {
        m_error = QStringLiteral("Media Foundation 初始化失败");
        return false;
    }
    if (!device) {
        m_error = QStringLiteral("缺少 D3D11 设备");
        return false;
    }

    const Codec wanted = config.codec == Codec::Auto ? Codec::H264 : config.codec;
    std::vector<ActivateCandidate> hardware;
    std::vector<ActivateCandidate> software;
    collectActivateCandidates(wanted, true, &hardware);
    if (!m_requireHardware) collectActivateCandidates(wanted, false, &software);

    // 顺序：匹配厂商的硬件 → 其他硬件 → 软件；逐个尝试激活并配置，
    // 失败的候选（例如本机 AMD AMF MFT 在无桌面会话下返回 E_INVALIDARG）自动跳过。
    std::vector<ActivateCandidate> ordered;
    if (!m_vendorHint.isEmpty()) {
        for (auto& c : hardware) {
            if (matchesVendor(c.name, m_vendorHint)) ordered.push_back(std::move(c));
        }
    }
    for (auto& c : hardware) {
        if (c.activate) ordered.push_back(std::move(c));
    }
    // H.265 硬约束：不把软件 MFT（"HEVC Video Encoder MFT"）放进候选，
    // 否则没有硬件 HEVC 的机器会静默软编 HEVC（CPU 占用/延迟都不可接受）。
    if (!m_requireHardware) {
        for (auto& c : software) {
            if (c.activate) ordered.push_back(std::move(c));
        }
    }
    if (ordered.empty()) {
        m_error = m_requireHardware
                      ? QStringLiteral("本机没有可用的硬件 %1 编码器（硬约束不降级软件编码）")
                            .arg(toString(wanted))
                      : QStringLiteral("本机没有可用的 %1 编码器").arg(toString(wanted));
        return false;
    }
    qCInfo(lcMf) << "编码器候选" << ordered.size() << "个:"
                 << [&]() {
                        QStringList names;
                        for (const auto& c : ordered) names << c.name;
                        return names.join(QStringLiteral(", "));
                    }();

    QString lastActivateError;
    bool vendorCrashed = false;
    QString crashedVendorKey;
    // SET_D3D_MANAGER 访问冲突的候选：同候选改用 CPU NV12 内存输入重试一次。
    // （ActivateObject 起的对象已由 close() 拆干净，重试从 ActivateObject 重新来过。
    //  专用于这种情况才补偿：真崩溃仍整组跳过，避免反复触发驱动库崩溃。）
    std::vector<int> pendingCpuFallback;
    for (size_t index = 0; index < ordered.size(); ++index) {
        if (m_candidateIndex >= 0 && int(index) != m_candidateIndex) continue;
        ActivateCandidate& cand = ordered[index];
        if (!cand.activate) continue;
        // 发生过 AV 的厂商候选整体跳过（无法通过错误码区分的驱动库崩溃）
        if (vendorCrashed && vendorKeyOf(cand.name) == crashedVendorKey) {
            qCWarning(lcMf) << "跳过已崩溃厂商候选" << cand.name;
            continue;
        }

        // 异步 MFT 必须在 ActivateObject 之前解锁；同步 MFT 会忽略该属性。
        if (cand.async) safeSetUINT32(cand.activate, MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
        safeSetUINT32(cand.activate, MF_LOW_LATENCY, TRUE);

        // 整段候选初始化（ActivateObject → configureTransform → applyCodecApi）由 SEH 兜底：
        // 厂商运行库（实测 AMD AMF）在这些步骤里可能直接抛访问冲突而非返回错误码。
        DWORD sehCode = 0;
        int failStage = kInitStageActivate;
        bool d3dRejected = false;
        DWORD resetDeviceHr = 0;
        HRESULT initHr = tryInitCandidate(cand.activate, device, cand.async, cand.d3d11Aware,
                                          /*cpuFallback*/ false, &sehCode, &failStage, &d3dRejected,
                                          &resetDeviceHr);
        if (initHr == S_OK && d3dRejected && m_cpuFallback) {
            // 不应发生（cpuFallback 输入 false 时 d3dRejected 恒 false），防御性还原
            m_cpuFallback = false;
        }
        if (resetDeviceHr != 0) {
            qCWarning(lcMf) << "ResetDevice 失败" << Qt::hex << quint32(resetDeviceHr);
        }

        if (initHr != S_OK) {
            if (sehCode != 0) {
                // 访问冲突：同一厂商运行库的其它候选无法通过错误码区分，整组跳过。
                const QString vendorKey = vendorKeyOf(cand.name);
                qCWarning(lcMf).noquote()
                    << QStringLiteral("候选初始化访问冲突 vendor=%1 code=0x%2 候选=%3 阶段=%4")
                           .arg(vendorKey)
                           .arg(quint32(sehCode), 8, 16)
                           .arg(cand.name, QLatin1String(initStageName(failStage)));
                lastActivateError = QStringLiteral("%1: 候选初始化访问冲突 0x%2")
                                        .arg(cand.name)
                                        .arg(quint32(sehCode), 8, 16);
                vendorCrashed = true;
                crashedVendorKey = vendorKey;
            } else if (d3dRejected) {
                // SET_D3D_MANAGER 访问冲突：该 MFT 的厂商运行库拒绝 D3D 管理器路径，
                // 但对象本身可能仍能收 CPU 内存输入（"H264 Encoder MFT" 实测如此）。
                // 同一候选改用 cpuFallback 重试一次，不再拉黑整个厂商。
                qCWarning(lcMf) << "SET_D3D_MANAGER 访问冲突，改用 CPU NV12 内存输入重试"
                                << cand.name;
                lastActivateError =
                    QStringLiteral("%1: SET_D3D_MANAGER 访问冲突").arg(cand.name);
                close();
                pendingCpuFallback.push_back(int(index));
                continue;
            } else if (failStage == kInitStageActivate) {
                lastActivateError =
                    QStringLiteral("%1: 0x%2").arg(cand.name).arg(quint32(initHr), 8, 16);
                qCWarning(lcMf) << "ActivateObject 失败" << cand.name << Qt::hex << quint32(initHr);
            } else {
                lastActivateError =
                    QStringLiteral("%1: 0x%2").arg(cand.name).arg(quint32(initHr), 8, 16);
                qCWarning(lcMf) << "编码器配置失败，尝试下一个:" << cand.name << m_error;
            }
            close();
            continue;
        }

        m_info.backend = QStringLiteral("MF/") + cand.backend;
        m_info.name = cand.name;
        m_info.hardware = cand.hardware;
        m_info.codec = wanted;
        m_info.zeroCopy = !m_cpuFallback && m_useD3DSurface;

        // 会话启动消息也可能落在厂商运行库里，同样用 SEH 兜底（成功路径的调用与参数不变）。
        if (FAILED(safeProcessMessage(m_mft, MFT_MESSAGE_COMMAND_FLUSH, 0)) ||
            FAILED(safeProcessMessage(m_mft, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0)) ||
            FAILED(safeProcessMessage(m_mft, MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0))) {
            qCWarning(lcMf) << "启动编码会话访问冲突，跳过候选" << cand.name;
            vendorCrashed = true;
            crashedVendorKey = vendorKeyOf(cand.name);
            lastActivateError = QStringLiteral("%1: 启动编码会话访问冲突").arg(cand.name);
            close();
            continue;
        }
        m_started = true;

        m_capacity.backend = m_info.backend;
        m_capacity.hardware = m_info.hardware;
        m_capacity.maxWidth = config.width;
        m_capacity.maxHeight = config.height;
        m_capacity.maxFps = config.fps;
        m_capacity.maxSessions = m_info.hardware ? 2 : 1;
        m_capacity.hevc = wanted == Codec::H265;

        qCInfo(lcMf) << "打开编码器" << m_info.name << m_info.backend << config.width << "x"
                     << config.height << "@" << config.fps << "bitrate" << config.bitrateKbps
                     << "kbps" << (m_cpuFallback ? QStringLiteral("输入=CPU NV12 内存（MF/D3D 被拒）")
                                                 : QStringLiteral("输入=DXGI surface（零拷贝）"));
        return true;
    }

    // CPU NV12 内存输入重试：SET_D3D_MANAGER 访问冲突的候选，跳过 D3D 管理器协商，
    // 输入媒体类型按系统内存 NV12 重新设置。
    for (int idx : pendingCpuFallback) {
        if (m_candidateIndex >= 0 && m_candidateIndex != idx) continue;
        ActivateCandidate& cand = ordered[size_t(idx)];
        if (!cand.activate) continue;
        if (cand.async) safeSetUINT32(cand.activate, MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
        safeSetUINT32(cand.activate, MF_LOW_LATENCY, TRUE);
        qCInfo(lcMf) << "重试候选（CPU NV12 内存输入）" << cand.name;

        DWORD sehCode = 0;
        int failStage = kInitStageActivate;
        bool d3dRejected = false;
        DWORD resetDeviceHr = 0;
        const HRESULT initHr = tryInitCandidate(cand.activate, device, cand.async, cand.d3d11Aware,
                                                /*cpuFallback*/ true, &sehCode, &failStage,
                                                &d3dRejected, &resetDeviceHr);
        if (initHr != S_OK) {
            qCWarning(lcMf) << "CPU NV12 内存输入重试失败" << cand.name << m_error;
            lastActivateError = QStringLiteral("%1: CPU 内存输入重试失败").arg(cand.name);
            close();
            continue;
        }

        m_info.backend = QStringLiteral("MF/") + cand.backend;
        m_info.name = cand.name;
        m_info.hardware = cand.hardware;
        m_info.codec = wanted;
        m_info.zeroCopy = false;  // 内存输入必经一次拷贝

        if (FAILED(safeProcessMessage(m_mft, MFT_MESSAGE_COMMAND_FLUSH, 0)) ||
            FAILED(safeProcessMessage(m_mft, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0)) ||
            FAILED(safeProcessMessage(m_mft, MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0))) {
            qCWarning(lcMf) << "启动编码会话访问冲突，跳过候选" << cand.name;
            vendorCrashed = true;
            crashedVendorKey = vendorKeyOf(cand.name);
            lastActivateError = QStringLiteral("%1: 启动编码会话访问冲突").arg(cand.name);
            close();
            continue;
        }
        m_started = true;

        m_capacity.backend = m_info.backend;
        m_capacity.hardware = m_info.hardware;
        m_capacity.maxWidth = config.width;
        m_capacity.maxHeight = config.height;
        m_capacity.maxFps = config.fps;
        m_capacity.maxSessions = m_info.hardware ? 2 : 1;
        m_capacity.hevc = wanted == Codec::H265;

        qCInfo(lcMf) << "打开编码器" << m_info.name << m_info.backend << config.width << "x"
                     << config.height << "@" << config.fps << "bitrate" << config.bitrateKbps
                     << "kbps" << QStringLiteral("输入=CPU NV12 内存（SET_D3D_MANAGER 访问冲突后回退）");
        return true;
    }

    m_error = QStringLiteral("没有可用的 %1 编码器（最后激活错误：%2）")
                  .arg(toString(wanted), lastActivateError);
    close();
    return false;
}

bool MfEncoder::configureTransform() {
    const Codec codec = m_config.codec == Codec::Auto ? Codec::H264 : m_config.codec;
    m_actualCodec = codec;

    auto makeInputType = [this]() -> IMFMediaType* {
        IMFMediaType* t = nullptr;
        if (FAILED(MFCreateMediaType(&t)) || !t) return nullptr;
        t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        MFSetAttributeSize(t, MF_MT_FRAME_SIZE, UINT32(m_config.width), UINT32(m_config.height));
        MFSetAttributeRatio(t, MF_MT_FRAME_RATE, UINT32(m_config.fps), 1);
        MFSetAttributeRatio(t, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        if (m_cpuFallback) {
            // 内存输入路径（SET_D3D_MANAGER 被拒后的回退 / DXGISurfaceBuffer 被拒后的
            // CPU 上传重试）：GPU 采集 NV12 行 stride == width，显式声明默认 stride，
            // 避免 MFT 对系统内存 buffer 按对齐猜测 stride 导致画面错位。
            t->SetUINT32(MF_MT_DEFAULT_STRIDE, UINT32(m_config.width));
        }
        return t;
    };
    auto makeOutputType = [this, codec]() -> IMFMediaType* {
        // 注意：不能拿 GetOutputAvailableType 返回的类型再改尺寸/码率，
        // 某些 MFT 会判为 MF_E_INVALIDMEDIATYPE（实测 Microsoft H.264 MFT）。
        IMFMediaType* t = nullptr;
        if (FAILED(MFCreateMediaType(&t)) || !t) return nullptr;
        t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        t->SetGUID(MF_MT_SUBTYPE, codec == Codec::H265 ? MFVideoFormat_HEVC : MFVideoFormat_H264);
        t->SetUINT32(MF_MT_AVG_BITRATE, m_config.bitrateKbps * 1000u);
        MFSetAttributeSize(t, MF_MT_FRAME_SIZE, UINT32(m_config.width), UINT32(m_config.height));
        MFSetAttributeRatio(t, MF_MT_FRAME_RATE, UINT32(m_config.fps), 1);
        MFSetAttributeRatio(t, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        return t;
    };

    HRESULT last = E_FAIL;
    // 顺序 A：先输出后输入（Microsoft H.264 MFT 与部分硬件 MFT 要求）
    {
        IMFMediaType* out = makeOutputType();
        HRESULT hr = out ? m_mft->SetOutputType(0, out, 0) : E_OUTOFMEMORY;
        if (out) out->Release();
        if (SUCCEEDED(hr)) {
            IMFMediaType* in = makeInputType();
            hr = in ? m_mft->SetInputType(0, in, 0) : E_OUTOFMEMORY;
            if (in) in->Release();
            if (SUCCEEDED(hr)) {
                // 参数集可能只在输出媒体类型的属性里（微软 HEVC/H.264 MFT），这里取一次
                m_outputSequenceHeader = readOutputSequenceHeader();
                return true;
            }
            last = hr;
        } else {
            last = hr;
        }
    }
    // 顺序 B：先输入后输出（多数硬件编码 MFT）
    {
        IMFMediaType* in = makeInputType();
        HRESULT hr = in ? m_mft->SetInputType(0, in, 0) : E_OUTOFMEMORY;
        if (in) in->Release();
        if (SUCCEEDED(hr)) {
            IMFMediaType* out = makeOutputType();
            hr = out ? m_mft->SetOutputType(0, out, 0) : E_OUTOFMEMORY;
            if (out) out->Release();
            if (SUCCEEDED(hr)) {
                m_outputSequenceHeader = readOutputSequenceHeader();
                return true;
            }
            last = hr;
        } else {
            last = hr;
        }
    }

    m_error = QStringLiteral("设置编码器媒体类型失败 0x%1").arg(quint32(last), 8, 16);
    return false;
}

bool MfEncoder::applyCodecApi() {
    ICodecAPI* api = nullptr;
    if (FAILED(m_mft->QueryInterface(__uuidof(ICodecAPI), reinterpret_cast<void**>(&api))) || !api) {
        // 软件 MFT 可能不实现 ICodecAPI，退化为仅设置输出类型里的码率
        return true;
    }
    auto setU32 = [api](const GUID& guid, UINT32 value) {
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_UI4;
        v.ulVal = value;
        api->SetValue(&guid, &v);
        VariantClear(&v);
    };
    auto setBool = [api](const GUID& guid, bool value) {
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_BOOL;
        v.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
        api->SetValue(&guid, &v);
        VariantClear(&v);
    };

    setU32(CODECAPI_AVEncCommonRateControlMode,
           m_config.rc == RateControl::CBR ? eAVEncCommonRateControlMode_CBR
                                           : eAVEncCommonRateControlMode_UnconstrainedVBR);
    setU32(CODECAPI_AVEncCommonMeanBitRate, m_config.bitrateKbps * 1000u);
    setU32(CODECAPI_AVEncCommonMaxBitRate, m_config.bitrateKbps * 1000u);
    setU32(CODECAPI_AVEncMPVGOPSize, UINT32(m_config.gopFrames()));
    setU32(CODECAPI_AVEncMPVDefaultBPictureCount, 0);
    setBool(CODECAPI_AVLowLatencyMode, m_config.lowLatency);
    setBool(CODECAPI_AVEncCommonRealTime, true);
    api->Release();
    return true;
}

bool MfEncoder::ensureCpuNv12Sample(const QByteArray& nv12, qint64 ptsUs, quint64 frameId) {
    Q_UNUSED(frameId)
    const int w = m_config.width;
    const int h = m_config.height;
    if (w <= 0 || h <= 0 || nv12.size() < qsizetype(w) * h * 3 / 2) {
        m_error = QStringLiteral("CPU NV12 帧数据不完整");
        return false;
    }
    const DWORD nv12Size = DWORD(size_t(w) * size_t(h) * 3 / 2);
    IMFMediaBuffer* buffer = nullptr;
    HRESULT hr = MFCreateMemoryBuffer(nv12Size, &buffer);
    if (FAILED(hr) || !buffer) {
        m_error = QStringLiteral("创建 CPU NV12 内存 buffer 失败 0x%1").arg(quint32(hr), 8, 16);
        return false;
    }
    BYTE* dst = nullptr;
    DWORD maxLen = 0, curLen = 0;
    hr = buffer->Lock(&dst, &maxLen, &curLen);
    if (FAILED(hr) || !dst) {
        buffer->Release();
        m_error = QStringLiteral("锁定 CPU NV12 内存 buffer 失败 0x%1").arg(quint32(hr), 8, 16);
        return false;
    }
    std::memcpy(dst, nv12.constData(), size_t(nv12Size));
    buffer->Unlock();
    buffer->SetCurrentLength(nv12Size);

    if (m_inputSample) {
        m_inputSample->Release();
        m_inputSample = nullptr;
    }
    hr = MFCreateSample(&m_inputSample);
    if (FAILED(hr) || !m_inputSample) {
        buffer->Release();
        m_error = QStringLiteral("创建输入 sample 失败 0x%1").arg(quint32(hr), 8, 16);
        return false;
    }
    m_inputSample->AddBuffer(buffer);
    buffer->Release();

    UINT64 duration = 0;
    if (FAILED(MFFrameRateToAverageTimePerFrame(UINT32(m_config.fps), 1, &duration))) {
        duration = 10000000ULL / UINT64(std::max(1, m_config.fps));
    }
    // frame.ptsUs 是微秒（GDI 采集 nowUs），MF sample time 是 100ns 单位
    m_inputSample->SetSampleTime(mfTimeFromPtsUs(ptsUs));
    m_inputSample->SetSampleDuration(LONGLONG(duration));
    return true;
}

bool MfEncoder::submit(const CapturedFrame& frame, bool forceKeyframe) {
    if (!m_mft) return false;
    if (!frame.cpuNv12 && !frame.texture) return false;
    if (!m_started) return false;

    if (forceKeyframe) m_needKeyframe = true;

    // 采集直出 CPU NV12（stride == width）→ 内存 buffer；纹理路径走 DXGI surface /
    // staging 上传。内存输入不经过 D3D，适配 MF 硬件 MFT 的 CPU 输入协商。
    if (frame.cpuNv12) {
        if (!ensureCpuNv12Sample(frame.nv12, frame.ptsUs, frame.frameId)) return false;
    } else if (!ensureInputSample(frame.texture.get(), frame.ptsUs, frame.frameId)) {
        return false;
    }

    m_pendingFrames.enqueue(frame.frameId);
    m_pendingPts.enqueue(frame.ptsUs);

    // 强制关键帧（ICodecAPI）
    if (m_needKeyframe) {
        ICodecAPI* api = nullptr;
        if (SUCCEEDED(m_mft->QueryInterface(__uuidof(ICodecAPI), reinterpret_cast<void**>(&api))) && api) {
            VARIANT v;
            VariantInit(&v);
            v.vt = VT_UI4;
            v.ulVal = 1;
            api->SetValue(&CODECAPI_AVEncVideoForceKeyFrame, &v);
            VariantClear(&v);
            api->Release();
        }
        m_needKeyframe = false;
    }

    // 清空事件队列，避免异步 MFT 因事件积压停摆
    int haveOutput = 0;
    if (m_async && m_events) {
        for (int i = 0; i < 32; ++i) {
            IMFMediaEvent* ev = nullptr;
            const HRESULT ehr = m_events->GetEvent(MF_EVENT_FLAG_NO_WAIT, &ev);
            if (FAILED(ehr) || !ev) break;
            MediaEventType type = MEUnknown;
            ev->GetType(&type);
            if (type == METransformHaveOutput) ++haveOutput;
            ev->Release();
        }
    }

    HRESULT hr = m_mft->ProcessInput(0, m_inputSample, 0);
    if (hr == MF_E_NOTACCEPTING) {
        pumpOnce(8);
        hr = m_mft->ProcessInput(0, m_inputSample, 0);
    }
    if (FAILED(hr)) {
        m_pendingFrames.dequeue();
        m_pendingPts.dequeue();
        m_error = QStringLiteral("ProcessInput 失败 0x%1").arg(quint32(hr), 8, 16);
        qCWarning(lcMf) << m_error;
        return false;
    }

    // 收集输出（有事件时多取几次）
    for (int i = 0; i < std::max(1, haveOutput + 1); ++i) {
        if (!pumpOnce(4)) break;
    }
    return true;
}

void MfEncoder::pump() { pumpOnce(2); }

bool MfEncoder::pumpOnce(int waitMs) {
    Q_UNUSED(waitMs)
    if (!m_mft) return false;

    MFT_OUTPUT_STREAM_INFO streamInfo{};
    if (FAILED(m_mft->GetOutputStreamInfo(0, &streamInfo))) {
        streamInfo = {};
        streamInfo.cbSize = 4u << 20;
    }
    const bool mftProvidesSamples =
        (streamInfo.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;

    MFT_OUTPUT_DATA_BUFFER out{};
    out.dwStreamID = 0;
    IMFSample* ownSample = nullptr;
    if (!mftProvidesSamples) {
        // 编码 MFT 通常需要调用方提供输出 sample；传 nullptr 会得到 E_INVALIDARG
        if (FAILED(MFCreateSample(&ownSample))) return false;
        IMFMediaBuffer* buffer = nullptr;
        const DWORD size = std::max<DWORD>(streamInfo.cbSize, 4u << 20);
        if (FAILED(MFCreateMemoryBuffer(size, &buffer)) || !buffer) {
            ownSample->Release();
            return false;
        }
        ownSample->AddBuffer(buffer);
        buffer->Release();
        out.pSample = ownSample;
    }

    DWORD status = 0;
    const HRESULT hr = m_mft->ProcessOutput(0, 1, &out, &status);
    if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
        if (ownSample) ownSample->Release();
        if (out.pEvents) out.pEvents->Release();
        return false;
    }
    if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
        handleStreamChange();
        if (ownSample) ownSample->Release();
        if (out.pEvents) out.pEvents->Release();
        return true;
    }
    if (FAILED(hr)) {
        m_error = QStringLiteral("ProcessOutput 失败 0x%1").arg(quint32(hr), 8, 16);
        qCWarning(lcMf) << m_error;
        if (ownSample) ownSample->Release();
        if (out.pSample && out.pSample != ownSample) out.pSample->Release();
        if (out.pEvents) out.pEvents->Release();
        return false;
    }
    if (out.pSample) {
        deliverSample(out.pSample);
        if (out.pSample != ownSample) out.pSample->Release();
    }
    if (ownSample) ownSample->Release();
    if (out.pEvents) out.pEvents->Release();
    return true;
}

QByteArray MfEncoder::readOutputSequenceHeader() {
    // 微软文档：MF_MT_MPEG_SEQUENCE_HEADER 对 h264 是 SPS/PPS、h265 是 VPS/SPS/PPS，
    // 且为带起始码的 Annex-B。微软 HEVCVideoExtensionEncoder 的输出样本里没有参数集，
    // 只在该属性上提供——不读它 CONFIG 就永远为空（真机黑屏根因）。
    auto readFrom = [](IMFMediaType* type) -> QByteArray {
        if (!type) return {};
        QByteArray blob;
        UINT32 size = 0;
        if (SUCCEEDED(type->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &size)) && size > 0) {
            blob.resize(int(size));
            UINT32 actual = 0;
            if (SUCCEEDED(type->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER,
                                        reinterpret_cast<UINT8*>(blob.data()), size, &actual))) {
                blob.resize(int(actual));
            } else {
                blob.clear();
            }
        }
        return blob;
    };
    // 优先当前输出类型；个别编码器只在 available type 上带该属性，兜底再取一次。
    QByteArray blob;
    IMFMediaType* type = nullptr;
    if (SUCCEEDED(m_mft->GetOutputCurrentType(0, &type)) && type) {
        blob = readFrom(type);
        type->Release();
    }
    if (blob.isEmpty() && SUCCEEDED(m_mft->GetOutputAvailableType(0, 0, &type)) && type) {
        blob = readFrom(type);
        type->Release();
    }
    if (blob.isEmpty()) return {};

    const QByteArray annexB = codec::sequenceHeaderToAnnexB(m_actualCodec, blob);
    if (annexB.isEmpty()) {
        qCWarning(lcMf) << "输出类型参数集格式无法识别，按无 CONFIG 处理 size=" << blob.size();
        return {};
    }
    if (!codec::isAnnexB(blob)) {
        qCInfo(lcMf) << "输出类型参数集为 avcC/hvcC 记录 → Annex-B size=" << annexB.size();
    }
    return annexB;
}

void MfEncoder::handleStreamChange() {
    IMFMediaType* type = nullptr;
    if (SUCCEEDED(m_mft->GetOutputAvailableType(0, 0, &type)) && type) {
        m_mft->SetOutputType(0, type, 0);
        type->Release();
    }
    // 流格式变化后输出类型可能换了参数集（分辨率/档次变化），重新读一次
    m_outputSequenceHeader = readOutputSequenceHeader();
}

bool MfEncoder::ensureInputSample(ID3D11Texture2D* texture, qint64 ptsUs, quint64 frameId) {
    Q_UNUSED(frameId)
    IMFMediaBuffer* buffer = nullptr;
    HRESULT hr = S_OK;
    if (m_useD3DSurface && !m_cpuFallback) {
        hr = MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), texture, 0, FALSE, &buffer);
        if (FAILED(hr) || !buffer) {
            m_error = QStringLiteral("MFCreateDXGISurfaceBuffer 失败 0x%1").arg(quint32(hr), 8, 16);
            return false;
        }
    } else {
        // CPU 上传路径：NV12 staging 纹理 → 内存 buffer
        if (!m_device || !m_context) {
            m_error = QStringLiteral("缺少 D3D11 上下文");
            return false;
        }
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        if (!m_staging || m_stagingW != desc.Width || m_stagingH != desc.Height) {
            if (m_staging) {
                m_staging->Release();
                m_staging = nullptr;
            }
            D3D11_TEXTURE2D_DESC stagingDesc = desc;
            stagingDesc.Usage = D3D11_USAGE_STAGING;
            stagingDesc.BindFlags = 0;
            stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            stagingDesc.MiscFlags = 0;
            if (FAILED(m_device->CreateTexture2D(&stagingDesc, nullptr, &m_staging))) {
                m_error = QStringLiteral("创建 staging 纹理失败");
                return false;
            }
            m_stagingW = desc.Width;
            m_stagingH = desc.Height;
        }
        m_context->CopyResource(m_staging, texture);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(m_context->Map(m_staging, 0, D3D11_MAP_READ, 0, &mapped))) {
            m_error = QStringLiteral("映射 staging 纹理失败");
            return false;
        }
        const int w = int(desc.Width);
        const int h = int(desc.Height);
        const DWORD nv12Size = DWORD(w * h * 3 / 2);
        hr = MFCreateMemoryBuffer(nv12Size, &buffer);
        if (SUCCEEDED(hr) && buffer) {
            BYTE* dst = nullptr;
            DWORD maxLen = 0, curLen = 0;
            buffer->Lock(&dst, &maxLen, &curLen);
            const BYTE* src = static_cast<const BYTE*>(mapped.pData);
            for (int y = 0; y < h; ++y) {
                std::memcpy(dst + size_t(y) * w, src + size_t(y) * mapped.RowPitch, size_t(w));
            }
            const BYTE* uvSrc = src + size_t(mapped.RowPitch) * h;
            BYTE* uvDst = dst + size_t(w) * h;
            for (int y = 0; y < h / 2; ++y) {
                std::memcpy(uvDst + size_t(y) * w, uvSrc + size_t(y) * mapped.RowPitch, size_t(w));
            }
            buffer->SetCurrentLength(nv12Size);
            buffer->Unlock();
        }
        m_context->Unmap(m_staging, 0);
        if (FAILED(hr) || !buffer) {
            m_error = QStringLiteral("创建内存输入 buffer 失败");
            return false;
        }
    }
    if (m_inputSample) {
        m_inputSample->Release();
        m_inputSample = nullptr;
    }
    hr = MFCreateSample(&m_inputSample);
    if (FAILED(hr)) {
        buffer->Release();
        return false;
    }
    m_inputSample->AddBuffer(buffer);
    buffer->Release();

    UINT64 duration = 0;
    if (FAILED(MFFrameRateToAverageTimePerFrame(UINT32(m_config.fps), 1, &duration))) {
        duration = 10000000ULL / UINT64(std::max(1, m_config.fps));
    }
    // frame.ptsUs 是微秒（GDI 采集 nowUs），MF sample time 是 100ns 单位
    const LONGLONG time = mfTimeFromPtsUs(ptsUs);
    m_inputSample->SetSampleTime(time);
    m_inputSample->SetSampleDuration(LONGLONG(duration));
    return true;
}

bool MfEncoder::deliverSample(void* samplePtr) {
    IMFSample* sample = static_cast<IMFSample*>(samplePtr);
    IMFMediaBuffer* buffer = nullptr;
    if (FAILED(sample->ConvertToContiguousBuffer(&buffer)) || !buffer) return false;

    BYTE* data = nullptr;
    DWORD maxLen = 0;
    DWORD curLen = 0;
    if (FAILED(buffer->Lock(&data, &maxLen, &curLen))) {
        buffer->Release();
        return false;
    }
    QByteArray bitstream(reinterpret_cast<const char*>(data), int(curLen));
    buffer->Unlock();
    buffer->Release();

    const QVector<QByteArray> nals = codec::splitNalUnits(bitstream);
    if (nals.isEmpty()) return false;

    QByteArray cfg = codec::extractConfig(m_actualCodec, nals);
    if (cfg.isEmpty() && m_outputSequenceHeader.isEmpty() && m_headerRefreshAttempts < 3) {
        // 部分 MFT 要等首次 ProcessOutput 之后才把参数集补到输出类型上：少量重读。
        ++m_headerRefreshAttempts;
        m_outputSequenceHeader = readOutputSequenceHeader();
    }
    if (cfg.isEmpty() && !m_outputSequenceHeader.isEmpty()) {
        // 样本里不带 VPS/SPS/PPS（微软 HEVCVideoExtensionEncoder 等）：
        // 用输出媒体类型上缓存的参数集，否则 CONFIG 永远为空、TV 解码器无 csd → 黑屏。
        cfg = m_outputSequenceHeader;
        if (cfg != m_configData) {
            qCInfo(lcMf) << "编码器参数集取自输出类型 MF_MT_MPEG_SEQUENCE_HEADER size="
                         << cfg.size();
        }
    }
    const bool isKey = codec::accessUnitIsKeyframe(m_actualCodec, nals);

    if (!cfg.isEmpty() && (cfg != m_configData || !m_configSent)) {
        m_configData = cfg;
        m_configSent = true;
        if (m_output) {
            EncodedPacket p;
            p.config = cfg;
            p.configPacket = true;
            p.keyframe = true;
            p.codec = m_actualCodec;
            p.width = m_config.width;
            p.height = m_config.height;
            p.frameId = 0;
            p.ptsUs = 0;
            m_output(p);
        }
    }

    EncodedPacket p;
    p.data = codec::joinAnnexB(nals);
    p.keyframe = isKey;
    p.codec = m_actualCodec;
    p.width = m_config.width;
    p.height = m_config.height;
    p.frameId = m_pendingFrames.isEmpty() ? 0 : m_pendingFrames.dequeue();
    p.ptsUs = m_pendingPts.isEmpty() ? 0 : m_pendingPts.dequeue();
    ++m_frameIndex;
    if (m_output) m_output(p);
    return true;
}

bool MfEncoder::setBitrate(quint32 kbps) {
    if (!m_mft) return false;
    m_config.bitrateKbps = kbps;
    ICodecAPI* api = nullptr;
    if (FAILED(m_mft->QueryInterface(__uuidof(ICodecAPI), reinterpret_cast<void**>(&api))) || !api) {
        return false;
    }
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_UI4;
    v.ulVal = kbps * 1000u;
    const HRESULT hrMean = api->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &v);
    const HRESULT hrMax = api->SetValue(&CODECAPI_AVEncCommonMaxBitRate, &v);
    VariantClear(&v);
    api->Release();
    // 部分硬件 MFT（含微软 HEVCVideoExtensionEncoder）在 BeginStreaming 后会拒绝/忽略
    // 动态码率。这里至少把显式失败暴露出来，避免"ABR 降了码率但编码器仍按 16Mbps 出帧"。
    if (FAILED(hrMean) || FAILED(hrMax)) {
        qCWarning(lcMf) << "动态码率设置未生效" << kbps << "kbps"
                        << Qt::hex << quint32(hrMean) << quint32(hrMax);
        return false;
    }
    return true;
}

void MfEncoder::requestKeyframe() { m_needKeyframe = true; }

void MfEncoder::close() {
    if (m_mft) {
        // 初始化中途崩溃后对象状态未知，Shutdown/Release 仍可能再抛访问冲突；
        // 拆除阶段同样用 SEH 兜底，避免"捕获后清理时二次崩溃"。
        releaseMftSafely(m_mft, m_started);
        m_mft = nullptr;
    }
    m_events = nullptr;
    if (m_inputSample) {
        m_inputSample->Release();
        m_inputSample = nullptr;
    }
    if (m_staging) {
        m_staging->Release();
        m_staging = nullptr;
    }
    m_stagingW = m_stagingH = 0;
    m_useD3DSurface = true;
    // 重试前的 MFT 可能已收下我们 ResetDevice 的 D3D 管理器；
    // SET_D3D_MANAGER(NULL) 显式解绑，避免重建后仍引用旧 token。
    if (m_mft) {
        safeProcessMessage(m_mft, MFT_MESSAGE_SET_D3D_MANAGER, 0);
    }
    m_cpuFallback = false;
    m_mftToken = 0;
    if (m_context) {
        m_context->Release();
        m_context = nullptr;
    }
    if (m_device) {
        m_device->Release();
        m_device = nullptr;
    }
    m_started = false;
    m_pendingFrames.clear();
    m_pendingPts.clear();
}

}  // namespace lsc
