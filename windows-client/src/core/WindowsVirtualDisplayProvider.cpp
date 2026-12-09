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
    const LONG rc = ChangeDisplaySettingsExW(dev.c_str(), &target, nullptr, 0, nullptr);
    if (rc != DISP_CHANGE_SUCCESSFUL) {
        return QStringLiteral("ChangeDisplaySettingsEx 失败 rc=%1").arg(rc);
    }
    return {};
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
        // 屏数可能是 0：让驱动加一块（需要管理员 + vdd_settings.xml 可写）
        qCInfo(lcVdd) << "没有虚拟屏，尝试 SETDISPLAYCOUNT 1";
        sendPipe(QStringLiteral("SETDISPLAYCOUNT 1"), nullptr, 800);
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 4000) {
            QThread::msleep(250);
            monitors = CaptureEngine::enumerateMonitors();
            if (findVirtualMonitor(monitors, &vdd)) break;
        }
        if (!findVirtualMonitor(monitors, &vdd)) {
            if (error) {
                *error = QStringLiteral(
                    "虚拟屏未出现：请确认驱动已安装且显示设置中能看到“Virtual Display Driver”");
            }
            return false;
        }
    }

    // 虚拟屏是"桌面的物理尺寸"，推流尺寸只是编码尺寸——不能因为选了 720p 推流
    // 就把桌面缩成 720p（窗口会变大、布局被破坏）。这里只增不减：
    // 桌面已 ≥ 请求尺寸时保持原样，编码侧自行缩放。
    const QSize desktop = vdd.geometry.size();
    QSize want = size;
    if (desktop.width() >= want.width() && desktop.height() >= want.height()) {
        want = desktop;
    }

    // 已经是目标分辨率就**不要再调 ChangeDisplaySettingsEx**：
    // 这块屏此时可能正被 DXGI 采集占用，切换模式会阻塞数秒，进而拖住 STREAM_START，
    // 表现为 TV 端 rx=0 反复重连。
    const bool alreadyRight = desktop == want;
    if (!alreadyRight) {
        QSize chosen;
        int hz = 0;
        if (!pickClosestMode(vdd.deviceName, want, &chosen, &hz)) {
            if (error) *error = QStringLiteral("虚拟屏没有可用分辨率（%1）").arg(vdd.deviceName);
            return false;
        }
        const QString setError = applyMode(vdd.deviceName, want, 60);
        if (!setError.isEmpty()) {
            if (error) *error = setError;
            return false;
        }
    }

    m_lastMonitorPath = vdd.deviceName;
    if (displayId) *displayId = vdd.id;
    qCInfo(lcVdd).noquote() << QStringLiteral("虚拟屏就绪 %1 (id=%2) → 桌面 %3x%4%5")
                                   .arg(vdd.deviceName)
                                   .arg(vdd.id)
                                   .arg(want.width())
                                   .arg(want.height())
                                   .arg(alreadyRight ? QStringLiteral("（已是该分辨率，跳过切换）")
                                                     : QString());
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
