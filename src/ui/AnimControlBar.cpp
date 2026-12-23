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
        if (!m_playing || m_frames.size() <= 1) {
            return;
        }
        m_currentIndex = (m_currentIndex + 1) % m_frames.size();
        showCurrentFrame();
        scheduleNextFrame();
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

void AnimControlBar::setAnimation(const QVector<QImage>& frames, const QVector<int>& delaysMs) {
    m_timer.stop();
    m_frames = frames;
    m_delaysMs = delaysMs;
    m_currentIndex = 0;

    if (m_frames.size() <= 1) {
        m_playing = false;
        setVisible(false);
        return;
    }

    m_playing = true;
    m_btnPlayPause->setText(QStringLiteral("暂停"));
    setVisible(true);
    showCurrentFrame();
    scheduleNextFrame();
}

void AnimControlBar::clearAnimation() {
    m_timer.stop();
    m_frames.clear();
    m_delaysMs.clear();
    m_currentIndex = 0;
    m_playing = false;
    setVisible(false);
}

void AnimControlBar::togglePlayPause() {
    if (m_frames.size() <= 1) {
        return;
    }
    m_playing = !m_playing;
    m_btnPlayPause->setText(m_playing ? QStringLiteral("暂停") : QStringLiteral("播放"));
    if (m_playing) {
        scheduleNextFrame();
    } else {
        m_timer.stop();
    }
}

void AnimControlBar::stepFrame(int delta) {
    if (m_frames.size() <= 1) {
        return;
    }
    m_playing = false;
    m_timer.stop();
    m_btnPlayPause->setText(QStringLiteral("播放"));
    const int n = m_frames.size();
    m_currentIndex = ((m_currentIndex + delta) % n + n) % n;
    showCurrentFrame();
}

QImage AnimControlBar::currentFrame() const {
    if (m_currentIndex >= 0 && m_currentIndex < m_frames.size()) {
        return m_frames[m_currentIndex];
    }
    return {};
}

void AnimControlBar::showCurrentFrame() {
    if (m_currentIndex < 0 || m_currentIndex >= m_frames.size()) {
        return;
    }
    m_frameLabel->setText(QStringLiteral("%1 / %2").arg(m_currentIndex + 1).arg(m_frames.size()));
    emit frameChanged(m_frames[m_currentIndex], m_currentIndex, m_frames.size());
}

void AnimControlBar::scheduleNextFrame() {
    if (!m_playing || m_frames.size() <= 1) {
        return;
    }
    int baseDelay = (m_currentIndex < m_delaysMs.size()) ? m_delaysMs[m_currentIndex] : 100;
    if (baseDelay < 16) baseDelay = 100;
    const int adjusted = std::max(16, static_cast<int>(baseDelay / std::max(0.1, m_speed)));
    m_timer.start(adjusted);
}

} // namespace iris
