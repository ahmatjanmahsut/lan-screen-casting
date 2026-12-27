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
//   create()  = 开启虚拟显示设备 + 切到请求的分辨率 + 返回 DXGI displayId
//   destroy() = 关闭虚拟显示设备（从 Windows 显示设置中移除）
//
// 开关方式：VDD 26.12.3 不支持 <count>0</count>（会被强制改回 1），所以“关闭”=
// 禁用 Root\MttVDD PnP 设备节点。普通用户无权禁用设备，安装包会注册
// lsc_vdd_helper 服务（LocalSystem），本类通过 \\.\pipe\LanScreenVddHelper
// 请求启用/停用；服务不可用时退回旧管道命令 SETDISPLAYCOUNT 1/0（尽力而为）。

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

    // ---- 副屏状态与旋转（0/90/180/270°）----
    /** 虚拟屏当前是否存在（枚举到 VDD 显示器） */
    bool isEnabled() const;
    /** 虚拟显示驱动是否已安装（设备节点存在即可，不要求当前已启用） */
    bool isDriverInstalled() const;
    /** 当前进程是否运行在远程桌面（RDP）会话中：虚拟屏只在本机控制台生效 */
    static bool isRemoteSession();
    /**
     * 开启/关闭虚拟显示设备（真正的系统级开关：禁用/启用 Root\MttVDD 设备节点）。
     * 开启会等待虚拟屏出现（复用 kDisplayPollWindowMs 预算）；关闭会等待虚拟屏消失。
     * 成功返回 true；失败返回 false 并写 error。
     */
    bool setEnabled(bool enabled, QString* error = nullptr);
    /**
     * 把「设备已启用、驱动也创建了显示器，但 Windows 没把它并入桌面拓扑」的情况显式挂上桌面。
     * 拓扑数据库里该输出被记为“未连接/已关闭”时 Windows 不会自动扩展，枚举不到虚拟屏，
     * 于是 setEnabled(true) 会误判成“虚拟屏未出现”。这里先试 CCD
     * SetDisplayConfig(SDC_TOPOLOGY_EXTEND)，失败再回退系统自带 DisplaySwitch /extend。
     * 虚拟屏已在桌面上时直接返回 true。
     */
    bool attachVirtualDisplayToDesktop(QString* error = nullptr);
    /** 当前虚拟屏 MonitorInfo；不存在返回空结构 */
    MonitorInfo virtualMonitor() const;
    /** 人类可读状态：未安装驱动 / 未启用 / 已启用+分辨率+旋转+位置 */
    QString statusSummary() const;
    /** 期望旋转（setRotation() 记录，create() 时应用到虚拟屏） */
    void setDesiredRotation(quint16 degrees);
    quint16 desiredRotation() const;
    /**
     * 记录期望旋转；虚拟屏存在时立即暂存（CDS_UPDATEREGISTRY | CDS_NORESET）并
     * applyPendingLayout() 持久化应用。已是目标旋转时不调用 ChangeDisplaySettingsEx。
     */
    bool setRotation(quint16 degrees, QString* error = nullptr);

    // ---- 静态工具（可单测） ----
    /** 在所有显示器里找出虚拟显示驱动提供的那一块 */
    static bool findVirtualMonitor(const QVector<MonitorInfo>& monitors, MonitorInfo* out);
    /** 从模式列表里挑最接近请求尺寸的一档（返回 false 表示该显示器没有可用模式） */
    static bool pickClosestMode(const QString& deviceName, const QSize& want, QSize* chosen,
                                int* hz);
    /** 把某显示器切到指定分辨率（不需要管理员）。返回空串=成功，否则为错误说明 */
    static QString applyMode(const QString& deviceName, const QSize& size, int hz);

    // ---- 旋转角度与 DEVMODE 方向字段映射（纯函数可单测） ----
    /** 规范化为 0/90/180/270（非 90 倍数向下取整到最近的 90° 档） */
    static quint16 normalizeRotationDegrees(quint16 degrees);
    /** 0/90/180/270 → DEVMODE dmDisplayOrientation（DMDO_DEFAULT/90/180/270 = 0/1/2/3） */
    static quint16 orientationFieldFromDegrees(quint16 degrees);
    /** dmDisplayOrientation → 0/90/180/270 */
    static quint16 degreesFromOrientationField(quint16 field);
    /** 方向翻转辅助：在现有 DMDO 字段上顺时针叠加 deltaDegrees（负值为逆时针） */
    static quint16 rotateOrientationField(quint16 field, qint16 deltaDegrees);
    /** 90/270 旋转会交换桌面宽高 */
    static bool rotationSwapsAxes(quint16 degrees);
    /** 读取显示器当前旋转（EnumDisplaySettingsW ENUM_CURRENT_SETTINGS）；失败返回 0 */
    static quint16 currentRotation(const QString& deviceName);
    /**
     * 把旋转暂存到注册表（CDS_UPDATEREGISTRY | CDS_NORESET）。已是目标旋转时直接返回
     * 空串且 *staged=false（不调用 ChangeDisplaySettingsEx，避免采集占用期间阻塞）。
     */
    static QString stageRotation(const QString& deviceName, quint16 degrees, bool* staged = nullptr);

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
    static constexpr int kEnablePollWindowMs = 10000;  // 辅助服务启用设备后等待虚拟屏出现的窗口（PnP 启动可能较慢）
    static constexpr int kAttachPollWindowMs = 6000;   // 显式把虚拟屏挂到桌面后等待其出现的窗口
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
    /** 向辅助服务发一行 UTF-8 请求（STATUS/ENABLE/DISABLE/PING），等待一行应答 */
    bool helperRequest(const QString& command, QString* response, int timeoutMs) const;
    bool monitorCountAvailable() const;
    /** 轮询等待虚拟屏出现/消失（present=true 等出现，false 等消失） */
    bool waitForVirtualMonitor(bool present, int timeoutMs) const;

    /**
     * E4：把虚拟屏挪到所有物理屏最右侧物理屏的右边。已在目标位置则跳过（不写
     * 注册表、不应用，避免 DXGI 采集期间无谓的拓扑重放）。返回空串=成功；
     * *staged 表示是否写入了待应用的位置更改。失败只告警不致命（分辨率已就绪，
     * 用户可手动拖）。
     */
    QString positionVirtualDisplay(const MonitorInfo& vdd, bool* staged = nullptr) const;

    QString m_configDir;
    QString m_lastMonitorPath;
    quint16 m_desiredRotation = 0;  // 期望旋转（0/90/180/270），受 m_mutex 保护
    mutable QMutex m_mutex;         // create() 可能被多个会话并发调用
};

}  // namespace lsc
