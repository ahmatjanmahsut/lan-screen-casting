#include "WindowChrome.h"

#include "Icons.h"
#include "Theme.h"
#include "Widgets.h"

#include <QAbstractButton>
#include <QEnterEvent>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QRegion>
#include <QShowEvent>
#include <QTimer>
#include <QVBoxLayout>
#include <QWindow>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>

#ifdef Q_OS_WIN
#include <dwmapi.h>
#endif

namespace lsc {
namespace {

class ChromeButton : public QAbstractButton {
public:
    ChromeButton(const QString& icon, bool danger, QWidget* parent)
        : QAbstractButton(parent), m_icon(icon), m_danger(danger) {
        setFixedSize(Theme::Metrics::WindowButton, Theme::Metrics::WindowButton);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::StrongFocus);
    }

    void setIconName(const QString& icon) {
        m_icon = icon;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        if (m_hover) {
            p.setPen(Qt::NoPen);
            p.setBrush(m_danger ? Theme::withAlpha(Token::Error, 0.10)
                                : Theme::color(Token::BgElevated2));
            p.drawRoundedRect(QRectF(rect()).adjusted(4, 4, -4, -4), 6, 6);
        }
        Token token = Token::TextSecondary;
        if (m_hover) token = m_danger ? Token::Error : Token::TextPrimary;
        const int size = Theme::Metrics::IconSizeSmall;
        const QRectF box((width() - size) / 2.0, (height() - size) / 2.0, size, size);
        Icon::paint(p, m_icon, box, Theme::color(token));
    }

    void enterEvent(QEnterEvent* event) override {
        m_hover = true;
        update();
        QAbstractButton::enterEvent(event);
    }

    void leaveEvent(QEvent* event) override {
        m_hover = false;
        update();
        QAbstractButton::leaveEvent(event);
    }

private:
    QString m_icon;
    bool m_danger = false;
    bool m_hover = false;
};

}  // namespace

// ---------------------------------------------------------------- 标题栏
class WindowTitleBar : public QWidget {
public:
    explicit WindowTitleBar(WindowChrome* owner) : QWidget(owner), m_owner(owner) {
        setFixedHeight(Theme::Metrics::TitleBarHeight);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

        auto* layout = new QHBoxLayout(this);
        layout->setContentsMargins(16, 0, 8, 0);
        layout->setSpacing(Theme::Metrics::InlineGap);

        layout->addWidget(new IconView(QStringLiteral("app_logo"), 20, Token::Accent, this));
        auto* title = new QLabel(QStringLiteral("LanScreen"), this);
        title->setFont(Theme::font(TypeToken::Body, 600));
        layout->addWidget(title);
        auto* subtitle = new QLabel(QStringLiteral("局域网副屏"), this);
        subtitle->setObjectName(QStringLiteral("Caption"));
        subtitle->setFont(Theme::font(TypeToken::Caption));
        layout->addWidget(subtitle);
        layout->addStretch(1);

        m_minimize = new ChromeButton(QStringLiteral("window_min"), false, this);
        m_maximize = new ChromeButton(QStringLiteral("window_max"), false, this);
        m_close = new ChromeButton(QStringLiteral("window_close"), true, this);
        layout->addWidget(m_minimize);
        layout->addWidget(m_maximize);
        layout->addWidget(m_close);

        QObject::connect(m_minimize, &QAbstractButton::clicked, this, [this]() {
            if (QWidget* top = window()) top->showMinimized();
        });
        QObject::connect(m_maximize, &QAbstractButton::clicked, this,
                         [this]() { if (m_owner) m_owner->toggleMaximize(); });
        QObject::connect(m_close, &QAbstractButton::clicked, this, [this]() {
            if (QWidget* top = window()) top->close();
        });
        QObject::connect(ThemeSignals::instance(), &ThemeSignals::changed, this,
                         [this]() { update(); });
    }

    void syncMaximizeState() {
        if (!m_maximize) return;
        m_maximize->setIconName(m_owner && m_owner->chromeMaximized()
                                    ? QStringLiteral("window_restore")
                                    : QStringLiteral("window_max"));
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        // 标题栏与侧栏 / 工具栏同属「外壳层」（BgRail），与内容区 BgBase 拉开一层。
        p.fillRect(rect(), Theme::color(Token::BgRail));
        p.setPen(QPen(Theme::color(Token::Separator), 1));
        p.drawLine(0, height() - 1, width(), height() - 1);
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton) {
            if (QWindow* handle = window() ? window()->windowHandle() : nullptr) {
                handle->startSystemMove();
                event->accept();
                return;
            }
        }
        QWidget::mousePressEvent(event);
    }

    void mouseDoubleClickEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton) {
            if (m_owner) m_owner->toggleMaximize();
            event->accept();
            return;
        }
        QWidget::mouseDoubleClickEvent(event);
    }

private:
    WindowChrome* m_owner = nullptr;
    ChromeButton* m_minimize = nullptr;
    ChromeButton* m_maximize = nullptr;
    ChromeButton* m_close = nullptr;
};

// ---------------------------------------------------------------- WindowChrome
WindowChrome::WindowChrome(QWidget* parent) : QWidget(parent) {
    setWindowFlags(Qt::Window | Qt::FramelessWindowHint);
    setMinimumSize(960, 640);

    m_rootLayout = new QVBoxLayout(this);
    m_rootLayout->setContentsMargins(Theme::Metrics::WindowBorder,
                                     Theme::Metrics::WindowBorder,
                                     Theme::Metrics::WindowBorder,
                                     Theme::Metrics::WindowBorder);
    m_rootLayout->setSpacing(0);

    m_titleBar = new WindowTitleBar(this);
    m_rootLayout->addWidget(m_titleBar);

    m_contentHost = new QWidget(this);
    m_contentLayout = new QVBoxLayout(m_contentHost);
    m_contentLayout->setContentsMargins(0, 0, 0, 0);
    m_contentLayout->setSpacing(0);
    m_rootLayout->addWidget(m_contentHost, 1);

    QObject::connect(ThemeSignals::instance(), &ThemeSignals::changed, this, [this]() {
        update();
        updateChromeMask();
    });
}

void WindowChrome::setContentWidget(QWidget* content) {
    if (!content || content == m_content) return;
    if (m_content) {
        m_contentLayout->removeWidget(m_content);
        m_content->deleteLater();
    }
    m_content = content;
    m_content->setParent(m_contentHost);
    m_contentLayout->addWidget(m_content, 1);
}

void WindowChrome::toggleMaximize() {
    if (isMaximized()) {
        showNormal();
    } else {
        showMaximized();
    }
    QTimer::singleShot(0, this, [this]() {
        updateChromeMask();
        if (m_titleBar) m_titleBar->syncMaximizeState();
        update();
    });
}

bool WindowChrome::chromeMaximized() const { return isMaximized(); }

void WindowChrome::updateChromeMask() {
    if (isMaximized() || width() <= 0 || height() <= 0) {
        clearMask();
        return;
    }
    QPainterPath path;
    path.addRoundedRect(QRectF(0, 0, width(), height()), Theme::Metrics::WindowRadius,
                        Theme::Metrics::WindowRadius);
    setMask(QRegion(path.toFillPolygon().toPolygon()));
}

void WindowChrome::applySystemShadow() {
#ifdef Q_OS_WIN
    if (m_shadowApplied) return;
    HWND hwnd = reinterpret_cast<HWND>(winId());
    if (!hwnd) return;
    const MARGINS margins{1, 1, 1, 1};
    DwmExtendFrameIntoClientArea(hwnd, &margins);
    m_shadowApplied = true;
#endif
}

bool WindowChrome::nativeEvent(const QByteArray& eventType, void* message, qintptr* result) {
#ifdef Q_OS_WIN
    if (eventType != QByteArrayLiteral("windows_generic_MSG") &&
        eventType != QByteArrayLiteral("windows_dispatcher_MSG")) {
        return false;
    }
    MSG* msg = static_cast<MSG*>(message);
    if (!msg) return false;
    if (msg->message == WM_NCHITTEST && !isMaximized()) {
        const QPoint global(GET_X_LPARAM(msg->lParam), GET_Y_LPARAM(msg->lParam));
        const QPoint pos = mapFromGlobal(global);
        const int border = Theme::Metrics::ResizeHitMargin;
        const bool left = pos.x() < border;
        const bool right = pos.x() >= width() - border;
        const bool top = pos.y() < border;
        const bool bottom = pos.y() >= height() - border;

        if (top && left) { *result = HTTOPLEFT; return true; }
        if (top && right) { *result = HTTOPRIGHT; return true; }
        if (bottom && left) { *result = HTBOTTOMLEFT; return true; }
        if (bottom && right) { *result = HTBOTTOMRIGHT; return true; }
        if (left) { *result = HTLEFT; return true; }
        if (right) { *result = HTRIGHT; return true; }
        if (top) { *result = HTTOP; return true; }
        if (bottom) { *result = HTBOTTOM; return true; }
    }
#else
    Q_UNUSED(eventType)
    Q_UNUSED(message)
    Q_UNUSED(result)
#endif
    return false;
}

void WindowChrome::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const bool maximized = isMaximized();
    const qreal radius = maximized ? 0.0 : Theme::Metrics::WindowRadius;
    const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    QPainterPath path;
    path.addRoundedRect(box, radius, radius);
    p.fillPath(path, Theme::color(Token::BgBase));
    if (!maximized) {
        p.setPen(QPen(Theme::color(Token::Outline), 1));
        p.setBrush(Qt::NoBrush);
        p.drawPath(path);
    }
}

void WindowChrome::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    updateChromeMask();
}

void WindowChrome::changeEvent(QEvent* event) {
    if (event->type() == QEvent::WindowStateChange) {
        updateChromeMask();
        if (m_titleBar) m_titleBar->syncMaximizeState();
        update();
    }
    QWidget::changeEvent(event);
}

void WindowChrome::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    applySystemShadow();
    updateChromeMask();
}

}  // namespace lsc
