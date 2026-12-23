#include "ui/OverlayHudWidget.h"

#include <QEasingCurve>
#include <QEvent>
#include <QFont>
#include <QFontMetrics>
#include <QPainter>
#include <algorithm>

namespace iris {

OverlayHudWidget::OverlayHudWidget(QWidget* host)
    : QWidget(host)
    , m_host(host)
    , m_fadeAnim(this, "hudOpacity", this) {
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setAttribute(Qt::WA_TranslucentBackground, true);
    setFocusPolicy(Qt::NoFocus);
    hide();

    if (m_host) {
        m_host->installEventFilter(this);
    }

    m_holdTimer.setSingleShot(true);
    connect(&m_holdTimer, &QTimer::timeout, this, [this]() {
        m_fadeAnim.stop();
        m_fadeAnim.setDuration(240);
        m_fadeAnim.setEasingCurve(QEasingCurve::OutCubic);
        m_fadeAnim.setStartValue(m_opacity);
        m_fadeAnim.setEndValue(0.0);
        m_fadeAnim.start();
    });

    connect(&m_fadeAnim, &QPropertyAnimation::finished, this, [this]() {
        if (m_opacity <= 0.01) {
            hide();
        }
    });
}

void OverlayHudWidget::setDarkTheme(bool dark) {
    if (m_darkTheme != dark) {
        m_darkTheme = dark;
        if (isVisible()) {
            update();
        }
    }
}

void OverlayHudWidget::setHudOpacity(qreal opacity) {
    const qreal clamped = std::clamp<qreal>(opacity, 0.0, 1.0);
    if (qFuzzyCompare(m_opacity + 1.0, clamped + 1.0)) {
        return;
    }
    m_opacity = clamped;
    update();
}

void OverlayHudWidget::showMessage(const QString& text, int holdMs) {
    if (text.isEmpty() || !m_host) {
        return;
    }
    m_text = text;

    QFont f(QStringLiteral("Microsoft YaHei UI"), 10, QFont::DemiBold);
    const QFontMetrics fm(f);
    const QRect br = fm.boundingRect(m_text);
    const int w = std::clamp(br.width() + 32, 72, std::max(140, m_host->width() - 48));
    const int h = std::max(34, br.height() + 14);
    resize(w, h);
    repositionInHost();

    show();
    raise();

    m_holdTimer.stop();
    m_fadeAnim.stop();
    if (m_opacity < 0.95) {
        m_fadeAnim.setDuration(85);
        m_fadeAnim.setEasingCurve(QEasingCurve::OutCubic);
        m_fadeAnim.setStartValue(m_opacity);
        m_fadeAnim.setEndValue(1.0);
        m_fadeAnim.start();
    } else {
        m_opacity = 1.0;
        update();
    }
    m_holdTimer.start(std::max(300, holdMs));
}

void OverlayHudWidget::repositionInHost() {
    if (!m_host) {
        return;
    }
    const int x = (m_host->width() - width()) / 2;
    const int y = 20;
    move(std::max(8, x), y);
}

bool OverlayHudWidget::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_host && event->type() == QEvent::Resize && isVisible()) {
        repositionInHost();
    }
    return QWidget::eventFilter(watched, event);
}

void OverlayHudWidget::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    if (m_opacity <= 0.01 || m_text.isEmpty()) {
        return;
    }

    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setOpacity(m_opacity);

    const QRectF r = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
    const QColor bg = m_darkTheme ? QColor(15, 20, 30, 224) : QColor(24, 30, 42, 222);
    const QColor border = m_darkTheme ? QColor(255, 255, 255, 38) : QColor(255, 255, 255, 52);

    p.setPen(QPen(border, 1.0));
    p.setBrush(bg);
    p.drawRoundedRect(r, r.height() * 0.5, r.height() * 0.5);

    QFont f(QStringLiteral("Microsoft YaHei UI"), 10, QFont::DemiBold);
    p.setFont(f);
    p.setPen(QColor(248, 250, 252));
    p.drawText(r, Qt::AlignCenter, m_text);
}

} // namespace iris
