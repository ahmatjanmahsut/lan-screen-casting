#include "WindowsVirtualDisplayProvider.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QLoggingCategory>
#include <QMutexLocker>
#include <QThread>

#include <algorithm>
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

MonitorInfo WindowsVirtualDisplayProvider::virtualMonitor() const {
    MonitorInfo out;
    if (findVirtualMonitor(CaptureEngine::enumerateMonitors(), &out)) return out;
    return MonitorInfo{};
}

QString WindowsVirtualDisplayProvider::statusSummary() const {
    if (!isAvailable()) {
        return QStringLiteral("未安装虚拟显示驱动（副屏不可用）");
    }
    MonitorInfo vdd;
    if (!findVirtualMonitor(CaptureEngine::enumerateMonitors(), &vdd)) {
        return QStringLiteral("虚拟显示驱动已安装，副屏未启用");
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
    MonitorInfo vdd;
    if (findVirtualMonitor(CaptureEngine::enumerateMonitors(), &vdd)) return true;
    return monitorCountAvailable();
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
        // E6 驱动韧性（适用范围有限的尽力而为）：
        // Windows 更新可能移除 Root\MttVDD 设备节点，但驱动配置里的
        // VddDeviceCreated marker 仍是 1——安装器认为"已装过"不会重建设备节点。
        // 注意：节点被移除时驱动/管道通常也随之消失，那种场景根本走不到这里
        // （上游 isAvailable() 前置门控直接拦下）；本自愈真正覆盖的是
        // "管道活着、屏数停留在 0 或计数卡住"这一类运行时状态。
        // 清零（赶掉可能卡住的旧计数）→ 等 500ms → 重设 1，共两轮；仍不行才交回失败。
        bool recovered = false;
        for (int attempt = 0; attempt < kHealRounds && !recovered; ++attempt) {
            if (attempt > 0) {
                // 发 0 前重新枚举确认：round 1 的轮询到窗口上限就退出，两次 250ms
                // 采样之间屏可能已经出现（首装/更新后驱动初始化偏慢），直接清零
                // 会把刚就位的屏拆掉——那属于误伤。
                monitors = CaptureEngine::enumerateMonitors();
                if (findVirtualMonitor(monitors, &vdd)) {
                    recovered = true;
                    break;
                }
                qCInfo(lcVdd) << "虚拟屏未出现，自愈重试：SETDISPLAYCOUNT 0 → 500ms → 1";
                sendPipe(QStringLiteral("SETDISPLAYCOUNT 0"), nullptr, 800);
                QThread::msleep(kHealGapMs);
            }
            // 屏数可能是 0：让驱动加一块（需要管理员 + vdd_settings.xml 可写）
            qCInfo(lcVdd) << "没有虚拟屏，尝试 SETDISPLAYCOUNT 1";
            sendPipe(QStringLiteral("SETDISPLAYCOUNT 1"), nullptr, 800);
            QElapsedTimer timer;
            timer.start();
            const int window = (attempt == 0 ? kDisplayPollWindowMs : kHealPollWindowMs);
            while (timer.elapsed() < window) {
                QThread::msleep(250);
                monitors = CaptureEngine::enumerateMonitors();
                if (findVirtualMonitor(monitors, &vdd)) {
                    recovered = true;
                    break;
                }
            }
        }
        if (!recovered && !findVirtualMonitor(monitors, &vdd)) {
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
    // 把屏数降回 0；没有管理员权限时驱动会拒绝写 vdd_settings.xml，这里只记录
    if (!sendPipe(QStringLiteral("SETDISPLAYCOUNT 0"), nullptr, 800)) {
        qCWarning(lcVdd) << "SETDISPLAYCOUNT 0 未送达（虚拟屏保留，可在显示设置中手动停用）";
    }
    m_lastMonitorPath.clear();
}

}  // namespace lsc
