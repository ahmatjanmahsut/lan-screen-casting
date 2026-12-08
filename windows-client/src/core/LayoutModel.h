#pragma once
// 多附属屏幕布局模型（应用级 ScreenTarget）
//
// 架构 §9/§11：
//   - ScreenTarget 字段：id/deviceId/alias/source/layout/config/sourceState；
//   - 默认布局：放在现有包围盒右侧，间隔 32 DIP；超过 7680 宽换行；
//   - 相同 source+config 的 Target 归入一个 StreamGroup（由编排层计算 key）；
//   - rotation 0/90/180/270 的鼠标逆变换公式在此实现，供输入注入使用；
//   - layout.json 持久化。
//
// 说明（与 workflow.ts:194 的表述冲突）：v1 以架构为准 —— 多附属屏幕是应用级
// ScreenTarget（镜像/窗口/区域 + 布局 + 独立画质），不是 OS 级扩展显示器；
// IddCx 虚拟显示驱动是 Phase 2 可选组件，见 ScreenTargetManager.h。

#include "capture/CaptureTypes.h"
#include "core/Types.h"

#include <QObject>
#include <QPointF>
#include <QRect>
#include <QSize>
#include <QString>
#include <QVector>

namespace lsc {

class LayoutModel : public QObject {
    Q_OBJECT
public:
    explicit LayoutModel(QObject* parent = nullptr);

    bool load(const QString& path, QString* error = nullptr);
    bool save(QString* error = nullptr) const;
    QString path() const { return m_path; }
    void clear();

    // 新增目标：自动放在现有包围盒右侧（间隔 32 DIP），超 7680 宽换行。
    QString addTarget(const DeviceInfo& device, const MonitorInfo& monitor,
                      const StreamConfig& config);
    bool removeTarget(const QString& targetId);
    bool setRect(const QString& targetId, const LayoutRect& rect);
    bool setConfig(const QString& targetId, const StreamConfig& config);
    bool setInputGrant(const QString& targetId, InputGrant grant);
    bool setSourceMirror(const QString& targetId, quint32 displayId, const QString& monitorPath);
    bool setSourceRegion(const QString& targetId, const QRect& desktopRect);
    bool setSourceState(const QString& targetId, SourceState state);
    bool setAlias(const QString& targetId, const QString& alias);
    bool setActive(const QString& targetId, bool active);

    QVector<ScreenTarget> targets() const { return m_targets; }
    const ScreenTarget* find(const QString& targetId) const;
    ScreenTarget* findMutable(const QString& targetId);
    QRect boundingBox() const;
    ScreenTarget* findByDevice(const QString& deviceId);

    // 旋转逆变换：TV 归一化坐标 (u,v) → 源画面像素坐标（不含 sourceRect 偏移）
    static QPointF mapNormalized(const LayoutRect& layout, const QSize& sourceSize, const QPointF& uv);
    // 完整映射：先按 Fit/Fill 反算到显示区域，再旋转，再加 sourceRect 偏移
    static QPoint mapToSourcePoint(const LayoutRect& layout, const QRect& sourceRect,
                                   const QSize& sourceSize, const QPointF& tvNormalized);

    // StreamGroup 合并键：源 + 编码参数
    static QString groupKey(const ScreenTarget& target);

    static bool isValidRotation(quint16 rotation);

signals:
    void changed();
    void targetAdded(const QString& targetId);
    void targetRemoved(const QString& targetId);

private:
    void placeNewTarget(ScreenTarget* target);
    QString m_path;
    QVector<ScreenTarget> m_targets;
};

}  // namespace lsc
