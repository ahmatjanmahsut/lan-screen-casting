#pragma once
// 虚拟显示驱动接入（IddCx / Indirect Display Driver）
//
// 目标：让 Android TV 像外接显示器一样工作——系统里真的多出一块屏，
// Win+P 的"扩展/复制"对它全部生效，LanScreen 只需采集这块屏并发流。
//
// 驱动：VirtualDrivers/Virtual-Display-Driver（MIT，IddCx 1.11，UMDF 用户态）。
// 它通过命名管道 \\.\pipe\MTTVirtualDisplayPipe 接受控制命令
// （SETDISPLAYCOUNT / RELOAD_DRIVER / PING ...），分辨率集来自
// <配置目录>\option.txt，运行时用 ChangeDisplaySettingsEx 切档。
//
// 本类实现 ScreenTargetManager 预留的 IVirtualDisplayProvider：
//   create()  = 确保虚拟屏存在 + 切到请求的分辨率 + 返回 DXGI displayId
//   destroy() = 把虚拟屏数量降回 0（尽力而为，需要管理员权限时只记录）
//
// 注意：写 option.txt / SETDISPLAYCOUNT 需要管理员；只切分辨率
// （ChangeDisplaySettingsEx）不需要。因此运行期优先复用安装时写好的分辨率集。

#include "capture/CaptureTypes.h"
#include "core/ScreenTargetManager.h"

#include <QSize>
#include <QString>
#include <QMutex>

namespace lsc {

class WindowsVirtualDisplayProvider : public IVirtualDisplayProvider {
public:
    explicit WindowsVirtualDisplayProvider(QString configDir = QString());

    bool isAvailable() const override;
    QString unavailableReason() const override;
    bool create(const QString& label, const QSize& size, quint32* displayId,
                QString* error) override;
    void destroy(quint32 displayId) override;
    QString lastMonitorPath() const override { return m_lastMonitorPath; }

    /** 配置目录（option.txt / vdd_settings.xml 所在处）。缺省读驱动注册表，再退回 C:\VirtualDisplayDriver */
    QString configDir() const { return m_configDir; }

    // ---- 静态工具（可单测） ----
    /** 在所有显示器里找出虚拟显示驱动提供的那一块 */
    static bool findVirtualMonitor(const QVector<MonitorInfo>& monitors, MonitorInfo* out);
    /** 从模式列表里挑最接近请求尺寸的一档（返回 false 表示该显示器没有可用模式） */
    static bool pickClosestMode(const QString& deviceName, const QSize& want, QSize* chosen,
                                int* hz);

    /** 把某显示器切到指定分辨率（不需要管理员）。返回空串=成功，否则为错误说明 */
    static QString applyMode(const QString& deviceName, const QSize& size, int hz);

private:
    /** 写命名管道命令（UTF-16 + NUL）。响应可选，最多等 timeoutMs */
    bool sendPipe(const QString& command, QString* response = nullptr, int timeoutMs = 800) const;
    bool monitorCountAvailable() const;

    QString m_configDir;
    QString m_lastMonitorPath;
    mutable QMutex m_mutex;   // create() 可能被多个会话并发调用
};

}  // namespace lsc
