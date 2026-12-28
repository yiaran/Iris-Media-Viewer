#include "ui/AnimControlBar.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <algorithm>

namespace iris {

AnimControlBar::AnimControlBar(QWidget* parent)
    : QWidget(parent) {
    setProperty("floatingBar", true);
    setVisible(false);

    auto* lay = new QHBoxLayout(this);
    lay->setContentsMargins(10, 5, 10, 5);
    lay->setSpacing(6);

    m_btnPrev = new QPushButton(QStringLiteral("上一帧"), this);
    m_btnPrev->setFocusPolicy(Qt::NoFocus);
    m_btnPlayPause = new QPushButton(QStringLiteral("暂停"), this);
    m_btnPlayPause->setFocusPolicy(Qt::NoFocus);
    m_btnNext = new QPushButton(QStringLiteral("下一帧"), this);
    m_btnNext->setFocusPolicy(Qt::NoFocus);
    m_frameLabel = new QLabel(QStringLiteral("1 / 1"), this);
    m_frameLabel->setMinimumWidth(68);
    m_frameLabel->setAlignment(Qt::AlignCenter);
    m_frameLabel->setStyleSheet(QStringLiteral("font-family: Consolas, monospace;"));

    m_speedCombo = new QComboBox(this);
    m_speedCombo->setFocusPolicy(Qt::NoFocus);
    m_speedCombo->addItem(QStringLiteral("0.25x"), 0.25);
    m_speedCombo->addItem(QStringLiteral("0.5x"), 0.5);
    m_speedCombo->addItem(QStringLiteral("1.0x"), 1.0);
    m_speedCombo->addItem(QStringLiteral("1.5x"), 1.5);
    m_speedCombo->addItem(QStringLiteral("2.0x"), 2.0);
    m_speedCombo->addItem(QStringLiteral("4.0x"), 4.0);
    m_speedCombo->setCurrentIndex(2);

    lay->addWidget(m_btnPrev);
    lay->addWidget(m_btnPlayPause);
    lay->addWidget(m_btnNext);
    lay->addWidget(m_frameLabel);
    lay->addWidget(m_speedCombo);

    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, [this]() {
        if (m_playing && hasAnimation()) {
            m_targetIndex = (m_stream.index() + 1) % m_stream.count();
            m_stream.request(m_targetIndex);
        }
    });
    connect(&m_stream, &AnimationStream::frameChanged, this, [this](const QImage& pixels, int index, int total) {
        m_frameLabel->setText(QStringLiteral("%1 / %2").arg(index + 1).arg(total));
        emit frameChanged(pixels, index, total);
        scheduleNextFrame();
    });
    connect(&m_stream, &AnimationStream::failed, this, [this](const QString& error) {
        m_timer.stop();
        m_playing = false;
        m_btnPlayPause->setText(QStringLiteral("播放"));
        emit failed(error);
    });

    connect(m_btnPlayPause, &QPushButton::clicked, this, &AnimControlBar::togglePlayPause);
    connect(m_btnPrev, &QPushButton::clicked, this, [this]() { stepFrame(-1); });
    connect(m_btnNext, &QPushButton::clicked, this, [this]() { stepFrame(1); });
    connect(m_speedCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        m_speed = m_speedCombo->itemData(idx).toDouble();
        if (m_playing) {
            scheduleNextFrame();
        }
    });
}

void AnimControlBar::setAnimation(const LoadedImage& first, qint64 historyBytes) {
    clearAnimation();
    m_stream.start(first, historyBytes);
    if (!hasAnimation()) return;
    m_frameLabel->setText(QStringLiteral("1 / %1").arg(m_stream.count()));
    m_playing = true;
    m_btnPlayPause->setText(QStringLiteral("暂停"));
    setVisible(true);
    scheduleNextFrame();
}

void AnimControlBar::clearAnimation() {
    m_timer.stop();
    m_stream.stop();
    m_targetIndex = 0;
    m_playing = false;
    setVisible(false);
}

void AnimControlBar::togglePlayPause() {
    if (!hasAnimation()) {
        return;
    }
    m_playing = !m_playing;
    m_btnPlayPause->setText(m_playing ? QStringLiteral("暂停") : QStringLiteral("播放"));
    if (m_playing) {
        scheduleNextFrame();
    } else {
        m_timer.stop();
        m_targetIndex = m_stream.index();
        m_stream.cancelStep();
    }
}

void AnimControlBar::stepFrame(int delta) {
    if (!hasAnimation()) {
        return;
    }
    m_playing = false;
    m_timer.stop();
    m_btnPlayPause->setText(QStringLiteral("播放"));
    const int n = m_stream.count();
    m_targetIndex = ((m_targetIndex + delta) % n + n) % n;
    m_stream.request(m_targetIndex);
}

QImage AnimControlBar::currentFrame() const {
    return m_stream.current();
}

void AnimControlBar::scheduleNextFrame() {
    if (!m_playing || !hasAnimation()) return;
    const int baseDelay = m_stream.delayMs();
    const int adjusted = std::max(16, static_cast<int>(baseDelay / std::max(0.1, m_speed)));
    m_timer.start(adjusted);
}

} // namespace iris
