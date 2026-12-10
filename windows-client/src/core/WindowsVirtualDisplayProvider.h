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

#include <QPoint>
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

    // ---- 桌面定位（E4，纯逻辑可单测） ----
    /**
     * 计算所有显示器的最右边界（max(x + width)，负坐标屏被 max 吸收）。
     * 调用方保证只传物理屏。初值/结果隐含 Windows 默认「主屏锚定 (0,0)」的桌面
     * 坐标系（坐标非负）。返回 0 表示列表为空——此时调用方应跳过定位，
     * 保留 Windows 默认位置（单屏非空时返回的是该屏右边界，不是 0）。
     */
    static int computeRightEdge(const QVector<MonitorInfo>& physicalMonitors);
    /**
     * 把某显示器**暂存**到桌面坐标 pos：只写 DM_POSITION（CDS_UPDATEREGISTRY |
     * CDS_NORESET，持久化但不立即应用布局）。返回空串=成功。
     * 真正生效靠 applyPendingLayout() 的全局应用。
     */
    static QString positionVirtualDisplay(const QString& deviceName, const QPoint& pos);
    /**
     * 应用暂存在注册表里的显示更改（applyMode 的分辨率 + positionVirtualDisplay 的
     * 位置一起生效）：ChangeDisplaySettingsExW(nullptr, nullptr, nullptr, 0, nullptr)
     * 按注册表内容重放全局拓扑。没有暂存更改时是安全 no-op。
     */
    static QString applyPendingLayout();

    // ---- E6 自愈参数（公开供自测核对时间预算） ----
    // create() 在 GUI 线程被同步调用（MainWindow → SessionOrchestrator →
    // ScreenTargetManager 链路），失败路径的轮询窗口就是最坏 UI 冻结时长，
    // 改动下面任一常量都会被 selftest 的预算护栏拦下。
    static constexpr int kDisplayPollWindowMs = 4000;  // 首轮等待虚拟屏出现的轮询窗口
    static constexpr int kHealPollWindowMs = 2000;     // 自愈轮轮询窗口（比首轮短，控制冻结时长）
    static constexpr int kHealGapMs = 500;             // 自愈轮里清零与重设之间的等待
    static constexpr int kHealRounds = 2;              // 总轮数 = 首轮 + 1 次自愈
    /** 失败路径最坏耗时 = 首轮窗口 + (自愈轮数-1) × (间隔 + 自愈窗口)；不含管道写开销 */
    static int worstCaseCreateBudgetMs();
    /** 虚拟屏始终未出现时 create() 的错误文案（现象描述 + 重装驱动指引） */
    static QString monitorNotAppearingError();

private:
    /** 写命名管道命令（UTF-16 + NUL）。响应可选，最多等 timeoutMs */
    bool sendPipe(const QString& command, QString* response = nullptr, int timeoutMs = 800) const;
    bool monitorCountAvailable() const;

    /**
     * E4：把虚拟屏挪到所有物理屏最右侧物理屏的右边。已在目标位置则跳过（不写
     * 注册表、不应用，避免 DXGI 采集期间无谓的拓扑重放）。返回空串=成功；
     * *staged 表示是否写入了待应用的位置更改。失败只告警不致命（分辨率已就绪，
     * 用户可手动拖）。
     */
    QString positionVirtualDisplay(const MonitorInfo& vdd, bool* staged = nullptr) const;

    QString m_configDir;
    QString m_lastMonitorPath;
    mutable QMutex m_mutex;   // create() 可能被多个会话并发调用
};

}  // namespace lsc
