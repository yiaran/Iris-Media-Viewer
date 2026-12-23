#pragma once

#include <QPropertyAnimation>
#include <QString>
#include <QTimer>
#include <QWidget>

namespace iris {

// Lightweight non-blocking translucent HUD pill overlay with smooth fade-in / fade-out
class OverlayHudWidget : public QWidget {
    Q_OBJECT
    Q_PROPERTY(qreal hudOpacity READ hudOpacity WRITE setHudOpacity)

public:
    explicit OverlayHudWidget(QWidget* host);

    void showMessage(const QString& text, int holdMs = 900);
    void setDarkTheme(bool dark);

    qreal hudOpacity() const { return m_opacity; }
    void setHudOpacity(qreal opacity);

protected:
    void paintEvent(QPaintEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void repositionInHost();

    QWidget* m_host = nullptr;
    QString m_text;
    qreal m_opacity = 0.0;
    bool m_darkTheme = true;
    QTimer m_holdTimer;
    QPropertyAnimation m_fadeAnim;
};

} // namespace iris
