#include "WindowsVirtualDisplayProvider.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QLoggingCategory>
#include <QMutexLocker>
#include <QProcess>
#include <QThread>

#include <algorithm>
#include <iterator>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

Q_LOGGING_CATEGORY(lcVdd, "lsc.core.vdd")

namespace lsc {

namespace {

constexpr wchar_t kDefaultPipe[] = L"\\\\.\\pipe\\MTTVirtualDisplayPipe";
constexpr wchar_t kRegKey[] = L"SOFTWARE\\MikeTheTech\\VirtualDisplayDriver";
constexpr wchar_t kHelperPipe[] = L"\\\\.\\pipe\\LanScreenVddHelper";

QString defaultConfigDir() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kRegKey, 0, KEY_READ, &key) == ERROR_SUCCESS) {
        wchar_t buf[MAX_PATH] = {};
        DWORD size = sizeof(buf);
        DWORD type = 0;
        const LONG rc = RegQueryValueExW(key, L"VDDPATH", nullptr, &type,
                                        reinterpret_cast<LPBYTE>(buf), &size);
        RegCloseKey(key);
        if (rc == ERROR_SUCCESS && type == REG_SZ && buf[0] != L'\0') {
            return QString::fromWCharArray(buf);
        }
    }
    return QStringLiteral("C:\\VirtualDisplayDriver");
}

bool isVirtualAdapter(const MonitorInfo& m) {
    const QString a = m.adapterName.toLower();
    if (a.contains(QStringLiteral("virtual display"))) return true;
    const QString f = m.friendlyName.toLower();
    return f.contains(QStringLiteral("vdd")) || f.contains(QStringLiteral("virtual display"));
}

// IddCx 虚拟屏在 DXGI 里挂在**渲染适配器**（本机是 AMD）下，所以不能靠适配器名识别。
// 用 QueryDisplayConfig 查这块 output 对应的监视器：EDID 厂商 "MTT" / 友好名 "VDD"。
bool queryMonitorTarget(const QString& gdiName, QString* friendly, QString* devicePath) {
    UINT32 pathCount = 0;
    UINT32 modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS) {
        return false;
    }
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount,
                           modes.data(), nullptr) != ERROR_SUCCESS) {
        return false;
    }
    paths.resize(pathCount);
    for (const auto& p : paths) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME src{};
        src.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        src.header.size = sizeof(src);
        src.header.adapterId = p.sourceInfo.adapterId;
        src.header.id = p.sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&src.header) != ERROR_SUCCESS) continue;
        if (QString::fromWCharArray(src.viewGdiDeviceName) != gdiName) continue;

        DISPLAYCONFIG_TARGET_DEVICE_NAME tgt{};
        tgt.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        tgt.header.size = sizeof(tgt);
        tgt.header.adapterId = p.targetInfo.adapterId;
        tgt.header.id = p.targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&tgt.header) != ERROR_SUCCESS) continue;

        if (friendly) *friendly = QString::fromWCharArray(tgt.monitorFriendlyDeviceName);
        if (devicePath) *devicePath = QString::fromWCharArray(tgt.monitorDevicePath);
        return true;
    }
    return false;
}

bool isVirtualMonitorDevice(const QString& gdiName) {
    QString friendly;
    QString path;
    if (!queryMonitorTarget(gdiName, &friendly, &path)) return false;
    const QString f = friendly.toLower();
    const QString p = path.toUpper();
    return f.contains(QStringLiteral("vdd")) || f.contains(QStringLiteral("virtual display")) ||
           p.contains(QStringLiteral("MTT")) || p.contains(QStringLiteral("VIRTUAL"));
}

// 驱动已安装但设备被禁用时，虚拟屏和驱动管道都不存在；设备节点仍在
// HKLM\SYSTEM\CurrentControlSet\Enum\ROOT\DISPLAY\* 下（HardwareID = Root\MttVDD）。
// 用它判断“驱动是否安装”，这样禁用状态下仍允许用户重新开启。
bool registryHasVddDevice() {
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Enum\\ROOT\\DISPLAY", 0,
                      KEY_READ, &root) != ERROR_SUCCESS) {
        return false;
    }
    bool found = false;
    for (DWORD i = 0; !found && i < 64; ++i) {
        wchar_t sub[64] = {};
        DWORD subLen = DWORD(std::size(sub));
        if (RegEnumKeyExW(root, i, sub, &subLen, nullptr, nullptr, nullptr, nullptr) !=
            ERROR_SUCCESS) {
            break;
        }
        HKEY key = nullptr;
        if (RegOpenKeyExW(root, sub, 0, KEY_READ, &key) != ERROR_SUCCESS) continue;
        wchar_t data[512] = {};
        DWORD size = sizeof(data);
        DWORD type = 0;
        if (RegQueryValueExW(key, L"HardwareID", nullptr, &type, reinterpret_cast<LPBYTE>(data),
                             &size) == ERROR_SUCCESS &&
            type == REG_MULTI_SZ) {
            const wchar_t* p = data;
            const wchar_t* end = reinterpret_cast<const wchar_t*>(
                reinterpret_cast<const BYTE*>(data) + size);
            while (p < end && *p) {
                if (QString::fromWCharArray(p).compare(QStringLiteral("Root\\MttVDD"),
                                                       Qt::CaseInsensitive) == 0) {
                    found = true;
                    break;
                }
                p += wcslen(p) + 1;
            }
        }
        RegCloseKey(key);
    }
    RegCloseKey(root);
    return found;
}

}  // namespace

WindowsVirtualDisplayProvider::WindowsVirtualDisplayProvider(QString configDir)
    : m_configDir(configDir.isEmpty() ? defaultConfigDir() : std::move(configDir)) {}

bool WindowsVirtualDisplayProvider::sendPipe(const QString& command, QString* response,
                                             int timeoutMs) const {
    const QString pipePath = QStringLiteral("\\\\.\\pipe\\MTTVirtualDisplayPipe");
    Q_UNUSED(kDefaultPipe)
    const std::wstring path = pipePath.toStdWString();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        qCDebug(lcVdd) << "管道不可用" << pipePath << "err" << int(GetLastError());
        return false;
    }

    const QString line = command + QLatin1Char('\n');
    const std::wstring wide = line.toStdWString();
    DWORD written = 0;
    const BOOL ok = WriteFile(h, wide.c_str(), DWORD((wide.size() + 1) * sizeof(wchar_t)),
                              &written, nullptr);
    if (!ok) {
        qCWarning(lcVdd) << "管道写入失败" << command << "err" << int(GetLastError());
        CloseHandle(h);
        return false;
    }

    if (response) {
        // 有些命令（PING/GETSETTINGS）会回一行；超时就当没有
        WaitForSingleObject(h, DWORD(std::max(0, timeoutMs)));
        wchar_t buf[512] = {};
        DWORD read = 0;
        if (ReadFile(h, buf, DWORD(sizeof(buf) - sizeof(wchar_t)), &read, nullptr) && read > 0) {
            *response = QString::fromWCharArray(buf).trimmed();
        }
    }
    CloseHandle(h);
    return true;
}

bool WindowsVirtualDisplayProvider::helperRequest(const QString& command, QString* response,
                                                  int timeoutMs) const {
    const std::wstring path = std::wstring(kHelperPipe);
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        qCDebug(lcVdd) << "辅助服务管道不可用 err" << int(GetLastError());
        return false;
    }
    const QByteArray payload = (command + QLatin1Char('\n')).toUtf8();
    DWORD written = 0;
    const BOOL writeOk =
        WriteFile(h, payload.constData(), DWORD(payload.size()), &written, nullptr);
    if (!writeOk) {
        qCWarning(lcVdd) << "辅助服务管道写入失败" << command << "err" << int(GetLastError());
        CloseHandle(h);
        return false;
    }
    if (response) {
        response->clear();
        WaitForSingleObject(h, DWORD(std::max(0, timeoutMs)));
        char buf[512] = {};
        DWORD read = 0;
        if (ReadFile(h, buf, DWORD(sizeof(buf) - 1), &read, nullptr) && read > 0) {
            *response = QString::fromUtf8(buf, int(read)).trimmed();
        }
    }
    CloseHandle(h);
    return true;
}

bool WindowsVirtualDisplayProvider::waitForVirtualMonitor(bool present, int timeoutMs) const {
    QElapsedTimer timer;
    timer.start();
    for (;;) {
        const bool exists = findVirtualMonitor(CaptureEngine::enumerateMonitors(), nullptr);
        if (exists == present) return true;
        if (timer.elapsed() >= timeoutMs) return false;
        QThread::msleep(150);
    }
}

bool WindowsVirtualDisplayProvider::findVirtualMonitor(const QVector<MonitorInfo>& monitors,
                                                       MonitorInfo* out) {
    for (const MonitorInfo& m : monitors) {
        // 先按适配器名（自编译/改名驱动），再按显示目标名/EDID 路径（官方驱动挂在渲染适配器下）
        if (isVirtualAdapter(m) || isVirtualMonitorDevice(m.deviceName)) {
            if (out) *out = m;
            return true;
        }
    }
    return false;
}

bool WindowsVirtualDisplayProvider::pickClosestMode(const QString& deviceName, const QSize& want,
                                                    QSize* chosen, int* hz) {
    const std::wstring dev = deviceName.toStdWString();
    long bestDiff = -1;
    DEVMODEW best{};
    for (DWORD i = 0;; ++i) {
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (!EnumDisplaySettingsW(dev.c_str(), i, &dm)) break;
        const long diff = std::labs(long(dm.dmPelsWidth) * long(dm.dmPelsHeight) -
                                    long(want.width()) * long(want.height()));
        const bool better = bestDiff < 0 || diff < bestDiff ||
                            (diff == bestDiff && dm.dmPelsWidth == DWORD(want.width()) &&
                             dm.dmDisplayFrequency > best.dmDisplayFrequency);
        if (better) {
            bestDiff = diff;
            best = dm;
        }
        if (i > 4096) break;
    }
    if (bestDiff < 0) return false;
    if (chosen) *chosen = QSize(int(best.dmPelsWidth), int(best.dmPelsHeight));
    if (hz) *hz = int(best.dmDisplayFrequency);
    return true;
}

// ---- 旋转角度与 DEVMODE 方向字段映射 -----------------------------------------
quint16 WindowsVirtualDisplayProvider::normalizeRotationDegrees(quint16 degrees) {
    const quint16 r = quint16(degrees % 360);
    switch (r) {
        case 0:
        case 90:
        case 180:
        case 270:
            return r;
        default:
            return quint16((r / 90) * 90);
    }
}

quint16 WindowsVirtualDisplayProvider::orientationFieldFromDegrees(quint16 degrees) {
    switch (normalizeRotationDegrees(degrees)) {
        case 90:
            return 1;  // DMDO_90
        case 180:
            return 2;  // DMDO_180
        case 270:
            return 3;  // DMDO_270
        default:
            return 0;  // DMDO_DEFAULT
    }
}

quint16 WindowsVirtualDisplayProvider::degreesFromOrientationField(quint16 field) {
    switch (field & 0x3) {
        case 1:
            return 90;
        case 2:
            return 180;
        case 3:
            return 270;
        default:
            return 0;
    }
}

quint16 WindowsVirtualDisplayProvider::rotateOrientationField(quint16 field, qint16 deltaDegrees) {
    const int steps = int(deltaDegrees) / 90;
    const int base = int(field & 0x3);
    const int v = ((base + steps) % 4 + 4) % 4;
    return quint16(v);
}

bool WindowsVirtualDisplayProvider::rotationSwapsAxes(quint16 degrees) {
    const quint16 r = normalizeRotationDegrees(degrees);
    return r == 90 || r == 270;
}

quint16 WindowsVirtualDisplayProvider::currentRotation(const QString& deviceName) {
    if (deviceName.isEmpty()) return 0;
    const std::wstring dev = deviceName.toStdWString();
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (!EnumDisplaySettingsW(dev.c_str(), ENUM_CURRENT_SETTINGS, &dm)) return 0;
    return degreesFromOrientationField(dm.dmDisplayOrientation);
}

QString WindowsVirtualDisplayProvider::stageRotation(const QString& deviceName, quint16 degrees,
                                                     bool* staged) {
    if (staged) *staged = false;
    if (deviceName.isEmpty()) return QStringLiteral("显示器设备名为空");
    const quint16 rot = normalizeRotationDegrees(degrees);
    const quint16 targetField = orientationFieldFromDegrees(rot);
    const std::wstring dev = deviceName.toStdWString();

    // 读取当前设置：已是目标旋转则直接返回，绝不调用 ChangeDisplaySettingsEx
    // （采集占用期间切换显示模式可能阻塞数秒，拖住 STREAM_START / 首帧）。
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (!EnumDisplaySettingsW(dev.c_str(), ENUM_CURRENT_SETTINGS, &dm)) {
        return QStringLiteral("枚举当前显示设置失败（%1）").arg(deviceName);
    }
    if (dm.dmDisplayOrientation == WORD(targetField)) {
        return {};
    }

    // 只标记方向字段：ENUM_CURRENT_SETTINGS 会把分辨率/位置等位也带进 dmFields，
    // 若一并提交会在「分辨率 + 旋转分别暂存」时把 applyMode 暂存的分辨率覆盖回旧值。
    // CDS_UPDATEREGISTRY | CDS_NORESET 写入注册表但不立即全局应用，由
    // applyPendingLayout() 统一生效。
    dm.dmFields = DM_DISPLAYORIENTATION;
    dm.dmDisplayOrientation = WORD(targetField);
    const LONG rc =
        ChangeDisplaySettingsExW(dev.c_str(), &dm, nullptr,
                                 CDS_UPDATEREGISTRY | CDS_NORESET, nullptr);
    if (rc != DISP_CHANGE_SUCCESSFUL) {
        return QStringLiteral("设置旋转 %1° 失败 rc=%2（%3）").arg(rot).arg(rc).arg(deviceName);
    }
    if (staged) *staged = true;
    return {};
}

bool WindowsVirtualDisplayProvider::isEnabled() const {
    return findVirtualMonitor(CaptureEngine::enumerateMonitors(), nullptr);
}

bool WindowsVirtualDisplayProvider::isRemoteSession() {
    return GetSystemMetrics(SM_REMOTESESSION) != 0;
}

bool WindowsVirtualDisplayProvider::isDriverInstalled() const {
    if (findVirtualMonitor(CaptureEngine::enumerateMonitors(), nullptr)) return true;
    if (monitorCountAvailable()) return true;
    return registryHasVddDevice();
}

bool WindowsVirtualDisplayProvider::setEnabled(bool enabled, QString* error) {
    auto fail = [error](const QString& text) {
        if (error) *error = text;
        return false;
    };
    if (error) error->clear();
    if (enabled && isRemoteSession()) {
        // Windows 远程桌面会话只暴露 RDP 显示器：本机控制台的 PnP/IddCx 虚拟显示器不会
        // 出现在 RDP 桌面拓扑里，DXGI 也采集不到。直接失败，不启用设备，避免留下幽灵屏。
        return fail(QStringLiteral(
            "当前为远程桌面（RDP）会话：虚拟屏幕只在电脑本机控制台生效，远程桌面会话无法"
            "显示或采集虚拟显示器。请在电脑本地登录 Windows 后运行 LanScreen 再启用。"));
    }
    if (enabled) {
        if (isEnabled()) return true;
        if (!isAvailable()) return fail(unavailableReason());

        QString reply;
        const bool helperReachable = helperRequest(QStringLiteral("ENABLE"), &reply, 8000);
        if (helperReachable && reply.startsWith(QStringLiteral("OK"))) {
            // 禁用后再启用 PnP 设备时 UMDF/IddCx 启动可能超过 4s，给足 10s 窗口。
            if (waitForVirtualMonitor(true, kEnablePollWindowMs)) {
                qCInfo(lcVdd) << "虚拟屏幕已开启（辅助服务 ENABLE）";
                return true;
            }
            // 设备已启用、驱动也建了显示器，但 Windows 没把它并入桌面拓扑（拓扑库里该输出
            // 被记为“未连接/已关闭”时不会自动扩展）：显式挂一次桌面再判定。
            QString attachError;
            if (attachVirtualDisplayToDesktop(&attachError)) {
                qCInfo(lcVdd) << "虚拟屏幕已开启（辅助服务 ENABLE + 显式挂到桌面）";
                return true;
            }
            // 仍然看不到虚拟屏（驱动异常等）：回滚为禁用，避免残留幽灵屏。
            QString ignored;
            setEnabled(false, &ignored);
            return fail(attachError.isEmpty() ? monitorNotAppearingError() : attachError);
        }
        if (helperReachable && reply.startsWith(QStringLiteral("ERR"))) {
            return fail(QStringLiteral("开启虚拟屏幕失败：%1")
                            .arg(reply.mid(3).trimmed()));
        }
        qCWarning(lcVdd).noquote()
            << QStringLiteral("辅助服务启用虚拟屏幕不可用（%1），回退旧管道自愈")
                   .arg(reply.isEmpty() ? QStringLiteral("未连接") : reply);
        // 兼容旧安装（未注册辅助服务）：沿用 SETDISPLAYCOUNT 0 → 500ms → 1 的两轮自愈。
        bool recovered = false;
        for (int attempt = 0; attempt < kHealRounds && !recovered; ++attempt) {
            if (attempt > 0) {
                if (waitForVirtualMonitor(true, 0)) {
                    recovered = true;
                    break;
                }
                qCInfo(lcVdd) << "虚拟屏未出现，自愈重试：SETDISPLAYCOUNT 0 → 500ms → 1";
                sendPipe(QStringLiteral("SETDISPLAYCOUNT 0"), nullptr, 800);
                QThread::msleep(kHealGapMs);
            }
            qCInfo(lcVdd) << "没有虚拟屏，尝试 SETDISPLAYCOUNT 1";
            sendPipe(QStringLiteral("SETDISPLAYCOUNT 1"), nullptr, 800);
            const int window = (attempt == 0 ? kDisplayPollWindowMs : kHealPollWindowMs);
            if (waitForVirtualMonitor(true, window)) recovered = true;
        }
        if (!recovered) {
            // 设备已启用但 Windows 没把虚拟显示器并入桌面：显式挂一次桌面再判定。
            QString attachError;
            if (attachVirtualDisplayToDesktop(&attachError)) return true;
            return fail(attachError.isEmpty() ? monitorNotAppearingError() : attachError);
        }
        return true;
    }

    // 关闭：即使当前枚举不到虚拟屏，也尽量向辅助服务发 DISABLE，确保设备保持禁用。
    const bool wasPresent = isEnabled();
    QString reply;
    const bool helperReachable = helperRequest(QStringLiteral("DISABLE"), &reply, 8000);
    if (helperReachable && reply.startsWith(QStringLiteral("OK"))) {
        if (waitForVirtualMonitor(false, 3000)) {
            m_lastMonitorPath.clear();
            qCInfo(lcVdd) << "虚拟屏幕已关闭（辅助服务 DISABLE）";
            return true;
        }
        return fail(QStringLiteral("关闭虚拟屏幕后仍检测到虚拟显示器"));
    }
    if (helperReachable && reply.startsWith(QStringLiteral("ERR"))) {
        return fail(QStringLiteral("关闭虚拟屏幕失败：%1").arg(reply.mid(3).trimmed()));
    }
    qCWarning(lcVdd).noquote()
        << QStringLiteral("辅助服务停用虚拟屏幕不可用（%1），回退旧管道 SETDISPLAYCOUNT 0")
               .arg(reply.isEmpty() ? QStringLiteral("未连接") : reply);
    if (wasPresent) sendPipe(QStringLiteral("SETDISPLAYCOUNT 0"), nullptr, 800);
    if (waitForVirtualMonitor(false, wasPresent ? 1500 : 0)) {
        m_lastMonitorPath.clear();
        return true;
    }
    return fail(QStringLiteral("关闭虚拟屏幕失败：辅助服务不可用，虚拟屏未能移除"));
}

bool WindowsVirtualDisplayProvider::attachVirtualDisplayToDesktop(QString* error) {
    auto fail = [error](const QString& text) {
        if (error) *error = text;
        return false;
    };
    if (error) error->clear();
    // 已经在桌面上：无事可做。
    if (findVirtualMonitor(CaptureEngine::enumerateMonitors(), nullptr)) return true;

    // 首选 CCD：等价于 Win+P →「扩展」，不依赖外部进程。SDC_SAVE_TO_DATABASE 让拓扑
    // 落库，下次虚拟屏重新到达时 Windows 会自动并入桌面。
    const LONG rc = SetDisplayConfig(0, nullptr, 0, nullptr,
                                     SDC_APPLY | SDC_TOPOLOGY_EXTEND | SDC_ALLOW_CHANGES |
                                         SDC_SAVE_TO_DATABASE);
    if (rc == ERROR_SUCCESS && waitForVirtualMonitor(true, kAttachPollWindowMs)) {
        qCInfo(lcVdd).noquote() << QStringLiteral("虚拟屏已挂到桌面（CCD 扩展拓扑）");
        return true;
    }
    qCWarning(lcVdd).noquote()
        << QStringLiteral("CCD 扩展拓扑未生效 rc=%1，回退 DisplaySwitch /extend").arg(rc);

    // 回退：系统自带 DisplaySwitch（与用户手动按 Win+P →「扩展」完全同一条路径）。
    QString systemRoot = qEnvironmentVariable("SystemRoot");
    if (systemRoot.isEmpty()) systemRoot = QStringLiteral("C:\\Windows");
    const QString displaySwitch =
        QDir::toNativeSeparators(systemRoot + QStringLiteral("/System32/DisplaySwitch.exe"));
    if (QFile::exists(displaySwitch) &&
        QProcess::startDetached(displaySwitch, {QStringLiteral("/extend")}) &&
        waitForVirtualMonitor(true, kAttachPollWindowMs)) {
        qCInfo(lcVdd).noquote() << QStringLiteral("虚拟屏已挂到桌面（DisplaySwitch 扩展）");
        return true;
    }
    return fail(QStringLiteral("虚拟屏设备已启用，但 Windows 没有把它并入桌面（rc=%1）。"
                              "请在「设置 → 系统 → 显示」里把 Virtual Display Driver "
                              "设为“扩展这些显示器”。")
                    .arg(rc));
}

MonitorInfo WindowsVirtualDisplayProvider::virtualMonitor() const {
    MonitorInfo out;
    if (findVirtualMonitor(CaptureEngine::enumerateMonitors(), &out)) return out;
    return MonitorInfo{};
}

QString WindowsVirtualDisplayProvider::statusSummary() const {
    if (!isAvailable()) {
        return QStringLiteral("未安装虚拟显示驱动（副屏不可用）");
    }
    if (isRemoteSession()) {
        return QStringLiteral("远程桌面（RDP）会话中不可用：请在电脑本地登录后启用虚拟屏幕");
    }
    MonitorInfo vdd;
    if (!findVirtualMonitor(CaptureEngine::enumerateMonitors(), &vdd)) {
        return QStringLiteral("虚拟屏幕已关闭（驱动已安装，可打开开关启用）");
    }
    int rot = vdd.rotation;
    if (rot != 90 && rot != 180 && rot != 270) rot = int(currentRotation(vdd.deviceName));
    return QStringLiteral("副屏已启用：%1 %2x%3 旋转 %4° 位置 (%5,%6)")
        .arg(vdd.deviceName)
        .arg(vdd.geometry.width())
        .arg(vdd.geometry.height())
        .arg(rot)
        .arg(vdd.geometry.x())
        .arg(vdd.geometry.y());
}

void WindowsVirtualDisplayProvider::setDesiredRotation(quint16 degrees) {
    QMutexLocker lock(&m_mutex);
    m_desiredRotation = normalizeRotationDegrees(degrees);
}

quint16 WindowsVirtualDisplayProvider::desiredRotation() const {
    QMutexLocker lock(&m_mutex);
    return m_desiredRotation;
}

bool WindowsVirtualDisplayProvider::setRotation(quint16 degrees, QString* error) {
    const quint16 rot = normalizeRotationDegrees(degrees);
    QMutexLocker lock(&m_mutex);
    m_desiredRotation = rot;
    MonitorInfo vdd;
    if (!findVirtualMonitor(CaptureEngine::enumerateMonitors(), &vdd)) {
        // 虚拟屏未启用：只记录期望旋转，create() 时应用到位
        if (error) error->clear();
        return true;
    }
    bool staged = false;
    const QString rotErr = stageRotation(vdd.deviceName, rot, &staged);
    if (!rotErr.isEmpty()) {
        if (error) *error = rotErr;
        return false;
    }
    if (!staged) {
        // 已是目标旋转：不调用 ChangeDisplaySettingsEx / 全局布局重放
        if (error) error->clear();
        return true;
    }
    const QString applyErr = applyPendingLayout();
    if (!applyErr.isEmpty()) {
        if (error) *error = applyErr;
        return false;
    }
    qCInfo(lcVdd).noquote()
        << QStringLiteral("副屏旋转已应用 %1°（%2）").arg(rot).arg(vdd.deviceName);
    if (error) error->clear();
    return true;
}

QString WindowsVirtualDisplayProvider::applyMode(const QString& deviceName, const QSize& size,
                                                 int hz) {
    const std::wstring dev = deviceName.toStdWString();
    DEVMODEW target{};
    bool found = false;
    for (DWORD i = 0;; ++i) {
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (!EnumDisplaySettingsW(dev.c_str(), i, &dm)) break;
        if (dm.dmPelsWidth == DWORD(size.width()) && dm.dmPelsHeight == DWORD(size.height()) &&
            (hz <= 0 || dm.dmDisplayFrequency == DWORD(hz))) {
            target = dm;
            found = true;
            break;
        }
        if (i > 4096) break;
    }
    if (!found) {
        // 精确档位不存在：退到最接近的一档
        QSize closest;
        int closestHz = 0;
        if (!pickClosestMode(deviceName, size, &closest, &closestHz)) {
            return QStringLiteral("显示器没有任何可用模式（%1）").arg(deviceName);
        }
        for (DWORD i = 0;; ++i) {
            DEVMODEW dm{};
            dm.dmSize = sizeof(dm);
            if (!EnumDisplaySettingsW(dev.c_str(), i, &dm)) break;
            if (dm.dmPelsWidth == DWORD(closest.width()) &&
                dm.dmPelsHeight == DWORD(closest.height()) &&
                dm.dmDisplayFrequency == DWORD(closestHz)) {
                target = dm;
                found = true;
                break;
            }
            if (i > 4096) break;
        }
        if (!found) return QStringLiteral("找不到可用的分辨率档位（%1）").arg(deviceName);
        qCInfo(lcVdd).noquote() << QStringLiteral("请求 %1x%2 不可用，改用最接近的 %3x%4@%5")
                                       .arg(size.width())
                                       .arg(size.height())
                                       .arg(closest.width())
                                       .arg(closest.height())
                                       .arg(closestHz);
    }

    target.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
    // CDS_UPDATEREGISTRY | CDS_NORESET：把模式写进注册表持久化，但**不**立即应用
    // 全局布局。flags=0 的话模式是临时的，重启后扩展屏会退回默认分辨率。
    // 落在注册表里的更改（分辨率 + positionVirtualDisplay 的位置）必须由
    // create() 最后的 applyPendingLayout() 统一应用——那一步若被跳过，分辨率
    // 只停留在注册表里，TV 实际看到的还是旧桌面；后续任何全局应用调用都会把
    // 残留的 pending 模式顺带带上去，行为不可预测。
    const LONG rc =
        ChangeDisplaySettingsExW(dev.c_str(), &target, nullptr,
                                 CDS_UPDATEREGISTRY | CDS_NORESET, nullptr);
    if (rc != DISP_CHANGE_SUCCESSFUL) {
        return QStringLiteral("ChangeDisplaySettingsEx 失败 rc=%1").arg(rc);
    }
    return {};
}

// ---- E4：虚拟屏桌面定位 -----------------------------------------------------
//
// IddCx 虚拟屏默认可能堆叠在主屏上（0,0）——Windows 把它当成"主屏上面又叠了一块"，
// 扩展模式下 TV 显示的是主屏左上角区域而不是"旁边多一块屏"。
// 这里把它挪到桌面最右端：所有物理屏最右侧物理屏的右边，与现有桌面水平排开，
// Win+P"扩展"之后 TV 才是真正挨着物理屏的第二块桌面。

int WindowsVirtualDisplayProvider::computeRightEdge(const QVector<MonitorInfo>& physicalMonitors) {
    int rightEdge = 0;
    for (const MonitorInfo& m : physicalMonitors) {
        rightEdge = std::max(rightEdge, m.geometry.x() + m.geometry.width());
    }
    return rightEdge;
}

QString WindowsVirtualDisplayProvider::applyPendingLayout() {
    // 空 DEVMODE + nullptr：让系统按注册表里暂存的更改（applyMode 的分辨率 +
    // positionVirtualDisplay 的位置）重新应用全局显示布局。没有暂存更改时是
    // 安全的 no-op。这是暂存类调用（CDS_NORESET）后唯一让更改真正生效的地方。
    const LONG rc = ChangeDisplaySettingsExW(nullptr, nullptr, nullptr, 0, nullptr);
    if (rc != DISP_CHANGE_SUCCESSFUL) {
        return QStringLiteral("应用显示布局失败 rc=%1").arg(rc);
    }
    return {};
}

QString WindowsVirtualDisplayProvider::positionVirtualDisplay(const QString& deviceName,
                                                              const QPoint& pos) {
    const std::wstring dev = deviceName.toStdWString();
    // 当前注册表里的模式做底稿（ENUM_CURRENT_SETTINGS 档），只改位置字段，
    // 分辨率/刷新率保持现状。
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (!EnumDisplaySettingsW(dev.c_str(), ENUM_CURRENT_SETTINGS, &dm)) {
        return QStringLiteral("枚举当前位置失败（%1）").arg(deviceName);
    }
    dm.dmFields = DM_POSITION;
    dm.dmPosition.x = pos.x();
    dm.dmPosition.y = pos.y();
    // CDS_UPDATEREGISTRY | CDS_NORESET：写入注册表但不立即应用；布局统一应用
    // 由 applyPendingLayout() 完成（create() 末尾无条件调用）。
    const LONG rc = ChangeDisplaySettingsExW(dev.c_str(), &dm, nullptr,
                                             CDS_UPDATEREGISTRY | CDS_NORESET, nullptr);
    if (rc != DISP_CHANGE_SUCCESSFUL) {
        return QStringLiteral("设置位置失败 rc=%1（%2）").arg(rc).arg(deviceName);
    }
    return {};
}

QString WindowsVirtualDisplayProvider::positionVirtualDisplay(const MonitorInfo& vdd,
                                                              bool* staged) const {
    if (staged) *staged = false;
    // 枚举所有活动显示器（EnumDisplayDevices + EnumDisplaySettings 拿 dmPosition），
    // 只统计物理屏——虚拟屏自己的坐标不能算进"最右边界"，否则会把自己越挪越远。
    QVector<MonitorInfo> physical;
    QVector<MonitorInfo> dxgi = CaptureEngine::enumerateMonitors();
    for (const MonitorInfo& m : dxgi) {
        if (findVirtualMonitor(QVector<MonitorInfo>{m}, nullptr)) continue;
        physical.append(m);
    }
    if (physical.isEmpty()) {
        // 枚举失败/只有虚拟屏：退回 Windows 默认（不动），用户仍可手动拖
        qCWarning(lcVdd) << "找不到物理屏，跳过虚拟屏定位";
        return {};
    }
    const int rightEdge = computeRightEdge(physical);
    const QPoint pos(rightEdge, 0);
    // 幂等：已在目标位置就不写注册表、不暂存（DXGI 采集期间避免无谓的拓扑重放）。
    if (vdd.geometry.x() == pos.x() && vdd.geometry.y() == pos.y()) {
        qCInfo(lcVdd).noquote() << QStringLiteral("虚拟屏已在目标位置 (%1,%2)，跳过定位")
                                       .arg(pos.x())
                                       .arg(pos.y());
        return {};
    }
    const QString err = positionVirtualDisplay(vdd.deviceName, pos);
    if (!err.isEmpty()) {
        // 定位失败不致命：分辨率已设好，TV 扩展仍可用，用户可在显示设置里手动拖
        qCWarning(lcVdd) << "虚拟屏定位失败（可手动拖到主屏旁）" << err;
        return err;
    }
    if (staged) *staged = true;
    qCInfo(lcVdd).noquote() << QStringLiteral("虚拟屏已暂存定位到桌面最右端 (%1,%2)，随统一应用生效")
                                   .arg(pos.x())
                                   .arg(pos.y());
    return {};
}

// ---- E6 自愈参数（与头文件声明对应，被 selftest 核对） ----------------------
// create() 在 GUI 线程被同步调用，失败路径的轮询窗口就是最坏 UI 冻结时长，
// 所以自愈轮窗口（2000ms）比首轮（4000ms）短，整体预算压回基线的 4s 附近。

int WindowsVirtualDisplayProvider::worstCaseCreateBudgetMs() {
    return kDisplayPollWindowMs + (kHealRounds - 1) * (kHealGapMs + kHealPollWindowMs);
}

QString WindowsVirtualDisplayProvider::monitorNotAppearingError() {
    return QStringLiteral(
        "虚拟屏未出现：请确认驱动已安装且显示设置中能看到“Virtual Display Driver”"
        "（Windows 更新后若反复出现，请重新安装虚拟显示驱动）");
}

bool WindowsVirtualDisplayProvider::monitorCountAvailable() const {
    return sendPipe(QStringLiteral("PING"), nullptr, 200);
}

bool WindowsVirtualDisplayProvider::isAvailable() const {
    return isDriverInstalled();
}

QString WindowsVirtualDisplayProvider::unavailableReason() const {
    return QStringLiteral(
        "未检测到虚拟显示驱动。安装 Virtual-Display-Driver（IddCx）后重启 LanScreen 即可："
        "设备管理器中应出现“Virtual Display Driver”，显示设置里会多一块屏。");
}

bool WindowsVirtualDisplayProvider::create(const QString& label, const QSize& size,
                                           quint32* displayId, QString* error) {
    Q_UNUSED(label)
    const QMutexLocker lock(&m_mutex);

    MonitorInfo vdd;
    QVector<MonitorInfo> monitors = CaptureEngine::enumerateMonitors();
    if (!findVirtualMonitor(monitors, &vdd)) {
        m_lastMonitorPath.clear();
        // 虚拟显示设备默认关闭（安装后/非扩展状态）。这里按需开启：
        // 优先让辅助服务启用 Root\MttVDD 设备；旧安装没有服务时走 SETDISPLAYCOUNT 自愈。
        QString enableError;
        if (!setEnabled(true, &enableError)) {
            if (error) *error = enableError.isEmpty() ? monitorNotAppearingError() : enableError;
            return false;
        }
        monitors = CaptureEngine::enumerateMonitors();
        if (!findVirtualMonitor(monitors, &vdd)) {
            // 设备已启用但桌面拓扑里仍没有：显式挂一次桌面（Windows 不会自动扩展被记为
            // “未连接/已关闭”的输出），成功后再重新枚举。
            QString attachError;
            if (attachVirtualDisplayToDesktop(&attachError)) {
                monitors = CaptureEngine::enumerateMonitors();
            }
        }
        if (!findVirtualMonitor(monitors, &vdd)) {
            // 开启成功但当前会话仍不可见：回滚禁用，避免留下无主的虚拟屏设备。
            QString ignored;
            setEnabled(false, &ignored);
            if (error) *error = monitorNotAppearingError();
            return false;
        }
    }

    // 虚拟屏是"桌面的物理尺寸"，推流尺寸只是编码尺寸——不能因为选了 720p 推流
    // 就把桌面缩成 720p（窗口会变大、布局被破坏）。这里只增不减：
    // 桌面已 ≥ 请求尺寸时保持原样，编码侧自行缩放。
    // 旋转 90/270 时桌面几何宽高会交换，因此统一换算到「未旋转模式尺寸」再比较，
    // 避免采集占用期间因误判分辨率不符而多调一次 ChangeDisplaySettingsEx。
    const quint16 desiredRot = m_desiredRotation;
    const quint16 curRot = currentRotation(vdd.deviceName);
    QSize desktopMode = vdd.geometry.size();
    if (rotationSwapsAxes(curRot)) desktopMode.transpose();
    // 只增不减：当前未旋转模式尺寸已满足请求（兼容 size 表示未旋转模式尺寸或旋转后
    // 有效尺寸两种约定）时保持现状；否则切到请求档位（90/270 时按旋转后的有效尺寸
    // 换算回未旋转模式尺寸）。全部已满足时不调用 ChangeDisplaySettingsEx。
    bool satisfied = desktopMode.width() >= size.width() && desktopMode.height() >= size.height();
    if (!satisfied && rotationSwapsAxes(desiredRot)) {
        satisfied = desktopMode.width() >= size.height() && desktopMode.height() >= size.width();
    }
    QSize wantMode = satisfied ? desktopMode
                               : (rotationSwapsAxes(desiredRot) ? size.transposed() : size);
    bool resolutionStaged = false;
    const bool alreadyRight = satisfied;
    if (!alreadyRight) {
        QSize chosen;
        int hz = 0;
        if (!pickClosestMode(vdd.deviceName, wantMode, &chosen, &hz)) {
            if (error) *error = QStringLiteral("虚拟屏没有可用分辨率（%1）").arg(vdd.deviceName);
            return false;
        }
        // 60Hz 是有意为之：IddCx 虚拟屏 60Hz 与 TV 面板的主流刷新率对齐，推流 30/60fps
        // 都能整除分频，且低于 60Hz 的档位会让 DXGI 采集节奏掉帧。驱动分辨率集
        // （option.txt）由安装器按 60Hz 生成，这里固定请求 60 即落在标准档位上。
        const QString setError = applyMode(vdd.deviceName, wantMode, 60);
        if (!setError.isEmpty()) {
            if (error) *error = setError;
            return false;
        }
        resolutionStaged = true;
    }

    // 旋转与分辨率分别暂存（CDS_UPDATEREGISTRY | CDS_NORESET），由末尾一次
    // applyPendingLayout() 统一应用。已是目标旋转时 stageRotation 直接跳过，
    // 不调用 ChangeDisplaySettingsEx。
    bool rotationStaged = false;
    const QString rotationError = stageRotation(vdd.deviceName, desiredRot, &rotationStaged);
    if (!rotationError.isEmpty()) {
        qCWarning(lcVdd) << "虚拟屏旋转暂存失败" << rotationError;
        // 已暂存的分辨率不能留在注册表里不生效，先应用再返回失败
        if (resolutionStaged) applyPendingLayout();
        if (error) *error = rotationError;
        return false;
    }

    // E4：分辨率就绪后把虚拟屏挪到所有物理屏最右端。IddCx 虚拟屏默认可能堆叠在
    // 主屏上（0,0），不定位的话"扩展"出来的 TV 屏与物理屏重叠。已在目标位置则
    // 内部跳过。失败不致命（只告警）——分辨率已设好，TV 扩展仍可用，用户可手动拖。
    bool positionStaged = false;
    positionVirtualDisplay(vdd, &positionStaged);

    // 统一应用：只有确实暂存了更改才调用全局布局应用；分辨率/旋转/位置全部已就绪
    // 时跳过（避免在 DXGI 采集占用虚拟屏期间无谓重放拓扑导致阻塞）。
    const bool needApply = resolutionStaged || rotationStaged || positionStaged;
    if (needApply) {
        const QString applyError = applyPendingLayout();
        if (!applyError.isEmpty()) {
            qCWarning(lcVdd) << "统一应用显示布局失败" << applyError;
            if (error) *error = QStringLiteral("应用虚拟屏显示布局失败：%1").arg(applyError);
            return false;
        }
    } else {
        qCInfo(lcVdd).noquote()
            << QStringLiteral("虚拟屏分辨率/旋转/位置均已就绪，跳过 ChangeDisplaySettingsEx 重放");
    }

    m_lastMonitorPath = vdd.deviceName;
    if (displayId) *displayId = vdd.id;
    // 旋转 90/270 时模式尺寸（未旋转）与旋转后有效桌面宽高互换；日志报有效桌面尺寸，
    // 仅在两者不同时附注未旋转模式尺寸，避免“模式 WxH”与桌面不一致。
    const QSize effectiveSize = rotationSwapsAxes(desiredRot) ? wantMode.transposed() : wantMode;
    const QString modeSuffix =
        (effectiveSize == wantMode)
            ? QString()
            : QStringLiteral("（模式 %1x%2）").arg(wantMode.width()).arg(wantMode.height());
    qCInfo(lcVdd).noquote()
        << QStringLiteral("虚拟屏就绪 %1 (id=%2) → 桌面 %3x%4%5 旋转 %6°%7%8%9")
               .arg(vdd.deviceName)
               .arg(vdd.id)
               .arg(effectiveSize.width())
               .arg(effectiveSize.height())
               .arg(modeSuffix)
               .arg(desiredRot)
               .arg(alreadyRight ? QStringLiteral("（已是该分辨率，跳过切换）") : QString())
               .arg(rotationStaged ? QStringLiteral("（旋转已暂存并应用）") : QString())
               .arg(positionStaged ? QStringLiteral("（位置已暂存并应用）") : QString());
    return true;
}

void WindowsVirtualDisplayProvider::destroy(quint32 displayId) {
    Q_UNUSED(displayId)
    // 真正关闭虚拟屏幕：禁用 Root\MttVDD 设备节点（辅助服务），失败时回退旧管道。
    if (isDriverInstalled()) {
        QString err;
        if (!setEnabled(false, &err)) {
            qCWarning(lcVdd).noquote()
                << QStringLiteral("关闭虚拟屏幕失败：%1").arg(err);
        }
    }
    m_lastMonitorPath.clear();
}

}  // namespace lsc
