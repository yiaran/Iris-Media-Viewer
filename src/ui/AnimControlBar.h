#pragma once

#include "image/AnimationStream.h"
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

    void setSharedCache(ImageCache* cache) { m_stream.setSharedCache(cache); }
    void setAnimation(const LoadedImage& first, qint64 historyBytes);
    void clearAnimation();
    bool hasAnimation() const { return m_stream.count() > 1; }

    void togglePlayPause();
    void stepFrame(int delta);
    QImage currentFrame() const;

signals:
    void failed(const QString& error);
    void frameChanged(const QImage& frame, int index, int total);

private:
    void scheduleNextFrame();

    AnimationStream m_stream;
    int m_targetIndex = 0;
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
