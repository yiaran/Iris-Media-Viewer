#pragma once

#include <QImage>
#include <QTimer>
#include <QVector>
#include <QWidget>

class QComboBox;
class QLabel;
class QPushButton;

namespace iris {

class AnimControlBar : public QWidget {
    Q_OBJECT

public:
    explicit AnimControlBar(QWidget* parent = nullptr);

    void setAnimation(const QVector<QImage>& frames, const QVector<int>& delaysMs);
    void clearAnimation();
    bool hasAnimation() const { return m_frames.size() > 1; }

    void togglePlayPause();
    void stepFrame(int delta);
    QImage currentFrame() const;

signals:
    void frameChanged(const QImage& frame, int index, int total);

private:
    void scheduleNextFrame();
    void showCurrentFrame();

    QVector<QImage> m_frames;
    QVector<int> m_delaysMs;
    int m_currentIndex = 0;
    bool m_playing = false;
    double m_speed = 1.0;

    QTimer m_timer;
    QPushButton* m_btnPrev = nullptr;
    QPushButton* m_btnPlayPause = nullptr;
    QPushButton* m_btnNext = nullptr;
    QLabel* m_frameLabel = nullptr;
    QComboBox* m_speedCombo = nullptr;
};

} // namespace iris
