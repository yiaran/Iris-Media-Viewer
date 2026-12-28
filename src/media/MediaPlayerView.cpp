#include "media/MediaPlayerView.h"

#include "core/FileOperations.h"
#include "media/QtMediaBackend.h"

#include <QComboBox>
#include <QEvent>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPushButton>
#include <QSlider>
#include <QStackedWidget>
#include <QStyle>
#include <QSvgRenderer>
#include <QToolTip>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>

namespace iris {

namespace {

class SeekPreviewSlider : public QSlider {
public:
    explicit SeekPreviewSlider(Qt::Orientation orientation, bool showTimeTooltip, QWidget* parent = nullptr)
        : QSlider(orientation, parent)
        , m_showTimeTooltip(showTimeTooltip) {
        setMouseTracking(showTimeTooltip);
        setFocusPolicy(Qt::NoFocus);
    }

protected:
    int valueForX(double x) const {
        if (maximum() <= minimum()) {
            return minimum();
        }
        const double ratio = std::clamp(x / std::max(1.0, static_cast<double>(width())), 0.0, 1.0);
        return minimum() + static_cast<int>(std::lround(ratio * (maximum() - minimum())));
    }

    void mousePressEvent(QMouseEvent* e) override {
        if (e->button() == Qt::LeftButton && maximum() > minimum()) {
            const int val = valueForX(e->position().x());
            setValue(val);
            emit sliderMoved(val);
        }
        QSlider::mousePressEvent(e);
    }

    void mouseMoveEvent(QMouseEvent* e) override {
        if (m_showTimeTooltip && maximum() > minimum()) {
            const int hoverMs = valueForX(e->position().x());
            const QPoint globalPos = mapToGlobal(QPoint(static_cast<int>(e->position().x()), -28));
            QToolTip::showText(globalPos, MediaTypes::formatDurationMs(hoverMs), this);
        }
        QSlider::mouseMoveEvent(e);
    }

    void leaveEvent(QEvent* e) override {
        if (m_showTimeTooltip) {
            QToolTip::hideText();
        }
        QSlider::leaveEvent(e);
    }

private:
    bool m_showTimeTooltip = false;
};

QPixmap renderRoundedCover(const QImage& cover, int logicalSizePx, qreal dpr) {
    const qreal scale = std::max<qreal>(1.0, dpr);
    const int phys = std::max(1, static_cast<int>(std::lround(logicalSizePx * scale)));

    QPixmap out(phys, phys);
    out.setDevicePixelRatio(scale);
    out.fill(Qt::transparent);

    QPainter p(&out);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);

    QPainterPath clip;
    clip.addRoundedRect(QRectF(0, 0, logicalSizePx, logicalSizePx), 18, 18);
    p.setClipPath(clip);

    if (!cover.isNull()) {
        const QImage scaled = cover.scaled(phys, phys, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
        const int x = (scaled.width() - phys) / 2;
        const int y = (scaled.height() - phys) / 2;
        p.drawImage(QRectF(0, 0, logicalSizePx, logicalSizePx), scaled, QRectF(x, y, phys, phys));
    } else {
        QLinearGradient grad(0, 0, logicalSizePx, logicalSizePx);
        grad.setColorAt(0.0, QColor(30, 41, 59));
        grad.setColorAt(1.0, QColor(15, 23, 42));
        p.fillRect(0, 0, logicalSizePx, logicalSizePx, grad);

        QSvgRenderer svg(QStringLiteral(":/icons/iris.svg"));
        if (svg.isValid()) {
            const double iconSz = logicalSizePx * 0.56;
            const double off = (logicalSizePx - iconSz) * 0.5;
            svg.render(&p, QRectF(off, off, iconSz, iconSz));
        }
    }
    return out;
}

} // namespace

MediaPlayerView::MediaPlayerView(QWidget* parent, IMediaBackend* backend)
    : QWidget(parent) {
    setMouseTracking(true);
    m_backend = backend ? backend : new QtMediaBackend(this);
    if (backend) backend->setParent(this);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    m_stage = new QStackedWidget(this);
    QWidget* videoW = m_backend->videoWidget();
    videoW->setParent(m_stage);
    videoW->setMouseTracking(true);
    videoW->installEventFilter(this);
    m_stage->addWidget(videoW);

    setupAudioCard();
    m_audioCard->installEventFilter(this);
    m_stage->addWidget(m_audioCard);
    root->addWidget(m_stage, 1);

    setupControls();
    m_controlsBar->setMouseTracking(true);
    m_controlsBar->installEventFilter(this);
    root->addWidget(m_controlsBar, 0);

    // Fullscreen immersive controls & cursor auto-hide timer
    m_fsHideTimer.setSingleShot(true);
    m_fsHideTimer.setInterval(2500);
    connect(&m_fsHideTimer, &QTimer::timeout, this, &MediaPlayerView::hideFullscreenControlsIfIdle);

    // Apply persisted audio/loop settings
    auto& cfg = AppConfig::instance();
    m_loopMode = cfg.loopMode();
    updateLoopButtonLabel();
    m_backend->setVolume(cfg.defaultVolume());
    m_backend->setMuted(cfg.defaultMuted());
    m_volumeSlider->blockSignals(true);
    m_volumeSlider->setValue(static_cast<int>(std::lround(cfg.defaultVolume() * 100.0f)));
    m_volumeSlider->blockSignals(false);
    m_btnMute->setText(cfg.defaultMuted() ? QStringLiteral("静音") : QStringLiteral("音量"));

    connect(m_backend, &IMediaBackend::videoFrameReady, this, [this] {
        if (m_currentKind == MediaKind::Video) emit playbackReady();
    });
    connect(m_backend, &IMediaBackend::positionChanged, this, [this](qint64 pos) {
        if (m_currentPath.isEmpty()) return;
        if (pos >= 2000) m_pendingResume = false;
        if (!m_userSeeking) {
            m_seekSlider->blockSignals(true);
            m_seekSlider->setValue(static_cast<int>(std::min<qint64>(pos, INT_MAX)));
            m_seekSlider->blockSignals(false);
        }
        m_timeLabel->setText(QStringLiteral("%1 / %2")
                                 .arg(MediaTypes::formatDurationMs(pos),
                                      MediaTypes::formatDurationMs(m_durationMs)));
    });
    connect(m_backend, &IMediaBackend::durationChanged, this, [this](qint64 dur) {
        if (m_currentPath.isEmpty()) return;
        m_durationMs = dur;
        m_seekSlider->setRange(0, static_cast<int>(std::min<qint64>(dur, INT_MAX)));
        m_timeLabel->setText(QStringLiteral("%1 / %2")
                                 .arg(MediaTypes::formatDurationMs(m_backend->positionMs()),
                                      MediaTypes::formatDurationMs(dur)));
    });
    connect(m_backend, &IMediaBackend::playbackStateChanged, this, [this](PlaybackState st) {
        if (st == PlaybackState::Playing) {
            m_ended = false;
            if (m_currentKind == MediaKind::Audio) emit playbackReady();
        }
        m_btnPlayPause->setText(st == PlaybackState::Playing ? QStringLiteral("暂停") : QStringLiteral("播放"));
        if (st == PlaybackState::Paused) {
            persistCurrentProgress();
            revealFullscreenControls();
        } else if (st == PlaybackState::Playing && m_isFullscreen && m_currentKind == MediaKind::Video) {
            m_fsHideTimer.start();
        }
    });
    connect(m_backend, &IMediaBackend::mediaEnded, this, [this]() {
        if (m_currentPath.isEmpty() || m_ended) return;
        m_ended = true;
        m_pendingResume = false;
        AppConfig::instance().savePlaybackPosition(m_currentPath, 0, m_durationMs);
        if (m_loopMode == LoopMode::SingleLoop) {
            m_ended = false;
            m_backend->seek(0);
            m_backend->play();
        } else if (m_loopMode == LoopMode::PlayOnce) {
            m_backend->stop();
        } else {
            emit mediaFinishedForAutoAdvance();
        }
    });
    connect(m_backend, &IMediaBackend::metadataUpdated, this, [this](const MediaTrackInfo& info) {
        if (m_currentPath.isEmpty() || (!info.filePath.isEmpty() && info.filePath != m_currentPath)) return;
        if (m_currentKind == MediaKind::Audio) {
            updateAudioCardUi(info);
        }
        emit metadataUpdated(info);
    });
    connect(m_backend, &IMediaBackend::errorOccurred, this, [this](const QString& msg) {
        if (m_currentPath.isEmpty()) return;
        emit playbackFailed();
        emit statusNotification(QStringLiteral("播放提示：%1").arg(msg));
    });
}

MediaPlayerView::~MediaPlayerView() {
    m_fsHideTimer.stop();
    stopAndSaveProgress();
}

void MediaPlayerView::setupAudioCard() {
    m_audioCard = new QWidget(m_stage);
    auto* outer = new QVBoxLayout(m_audioCard);
    outer->setAlignment(Qt::AlignCenter);
    outer->setSpacing(16);
    outer->setContentsMargins(32, 32, 32, 32);

    m_coverLabel = new QLabel(m_audioCard);
    m_coverLabel->setFixedSize(220, 220);
    m_coverLabel->setAlignment(Qt::AlignCenter);
    m_coverLabel->setPixmap(renderRoundedCover(QImage(), 220, devicePixelRatioF()));

    m_audioTitleLabel = new QLabel(QStringLiteral("正在准备音频..."), m_audioCard);
    m_audioTitleLabel->setAlignment(Qt::AlignCenter);
    m_audioTitleLabel->setStyleSheet(QStringLiteral("font-size: 20px; font-weight: 700;"));
    m_audioTitleLabel->setWordWrap(true);

    m_audioArtistLabel = new QLabel(m_audioCard);
    m_audioArtistLabel->setAlignment(Qt::AlignCenter);
    m_audioArtistLabel->setProperty("muted", true);
    m_audioArtistLabel->setStyleSheet(QStringLiteral("font-size: 14px;"));

    m_audioTechLabel = new QLabel(m_audioCard);
    m_audioTechLabel->setAlignment(Qt::AlignCenter);
    m_audioTechLabel->setProperty("muted", true);
    m_audioTechLabel->setStyleSheet(QStringLiteral("font-size: 12px;"));

    outer->addStretch(1);
    outer->addWidget(m_coverLabel, 0, Qt::AlignHCenter);
    outer->addWidget(m_audioTitleLabel);
    outer->addWidget(m_audioArtistLabel);
    outer->addWidget(m_audioTechLabel);
    outer->addStretch(1);
}

void MediaPlayerView::setupControls() {
    m_controlsBar = new QWidget(this);
    m_controlsBar->setProperty("bottomPanel", true);

    auto* vlay = new QVBoxLayout(m_controlsBar);
    vlay->setContentsMargins(14, 8, 14, 10);
    vlay->setSpacing(6);

    // Row 1: Seek bar + time display
    auto* seekRow = new QHBoxLayout();
    seekRow->setSpacing(10);

    m_seekSlider = new SeekPreviewSlider(Qt::Horizontal, true, m_controlsBar);
    m_seekSlider->setRange(0, 0);
    connect(m_seekSlider, &QSlider::sliderPressed, this, [this]() { m_userSeeking = true; });
    connect(m_seekSlider, &QSlider::sliderReleased, this, [this]() {
        m_userSeeking = false;
        m_backend->seek(m_seekSlider->value());
    });
    connect(m_seekSlider, &QSlider::sliderMoved, this, [this](int val) {
        m_timeLabel->setText(QStringLiteral("%1 / %2")
                                 .arg(MediaTypes::formatDurationMs(val),
                                      MediaTypes::formatDurationMs(m_durationMs)));
        if (!m_userSeeking) {
            m_backend->seek(val);
        }
    });

    m_timeLabel = new QLabel(QStringLiteral("00:00 / 00:00"), m_controlsBar);
    m_timeLabel->setMinimumWidth(112);
    m_timeLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_timeLabel->setStyleSheet(QStringLiteral("font-family: Consolas, monospace;"));

    seekRow->addWidget(m_seekSlider, 1);
    seekRow->addWidget(m_timeLabel);
    vlay->addLayout(seekRow);

    // Row 2: Transport controls (Qt::NoFocus so clicking buttons never swallows Space/Arrow shortcuts!)
    auto* ctrlRow = new QHBoxLayout();
    ctrlRow->setSpacing(6);

    m_btnPrev = new QPushButton(QStringLiteral("上一个"), m_controlsBar);
    m_btnPrev->setFocusPolicy(Qt::NoFocus);
    m_btnPlayPause = new QPushButton(QStringLiteral("播放"), m_controlsBar);
    m_btnPlayPause->setFocusPolicy(Qt::NoFocus);
    m_btnPlayPause->setProperty("accent", true);
    m_btnPlayPause->setMinimumWidth(68);
    m_btnNext = new QPushButton(QStringLiteral("下一个"), m_controlsBar);
    m_btnNext->setFocusPolicy(Qt::NoFocus);

    connect(m_btnPrev, &QPushButton::clicked, this, &MediaPlayerView::prevRequested);
    connect(m_btnPlayPause, &QPushButton::clicked, this, &MediaPlayerView::togglePlayPause);
    connect(m_btnNext, &QPushButton::clicked, this, &MediaPlayerView::nextRequested);

    m_speedCombo = new QComboBox(m_controlsBar);
    m_speedCombo->setFocusPolicy(Qt::NoFocus);
    m_speedCombo->addItem(QStringLiteral("0.5x"), 0.5);
    m_speedCombo->addItem(QStringLiteral("0.75x"), 0.75);
    m_speedCombo->addItem(QStringLiteral("1.0x"), 1.0);
    m_speedCombo->addItem(QStringLiteral("1.25x"), 1.25);
    m_speedCombo->addItem(QStringLiteral("1.5x"), 1.5);
    m_speedCombo->addItem(QStringLiteral("2.0x"), 2.0);
    m_speedCombo->addItem(QStringLiteral("3.0x"), 3.0);
    m_speedCombo->setCurrentIndex(2);
    m_speedCombo->setToolTip(QStringLiteral("播放倍速"));
    connect(m_speedCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        const double rate = m_speedCombo->itemData(idx).toDouble();
        m_backend->setPlaybackRate(rate);
        emit hudNotification(QStringLiteral("倍速 %1").arg(m_speedCombo->itemText(idx)));
    });

    m_btnLoop = new QPushButton(m_controlsBar);
    m_btnLoop->setFocusPolicy(Qt::NoFocus);
    m_btnLoop->setToolTip(QStringLiteral("切换循环播放模式"));
    connect(m_btnLoop, &QPushButton::clicked, this, [this]() {
        const int next = (static_cast<int>(m_loopMode) + 1) % 4;
        setLoopMode(static_cast<LoopMode>(next));
        emit hudNotification(m_btnLoop->text());
    });

    m_btnMute = new QPushButton(QStringLiteral("音量"), m_controlsBar);
    m_btnMute->setFocusPolicy(Qt::NoFocus);
    connect(m_btnMute, &QPushButton::clicked, this, &MediaPlayerView::toggleMute);

    m_volumeSlider = new SeekPreviewSlider(Qt::Horizontal, false, m_controlsBar);
    m_volumeSlider->setRange(0, 100);
    m_volumeSlider->setFixedWidth(96);
    connect(m_volumeSlider, &QSlider::valueChanged, this, [this](int val) {
        const float vol = static_cast<float>(val) / 100.0f;
        m_backend->setVolume(vol);
        if (val > 0 && m_backend->isMuted()) {
            m_backend->setMuted(false);
            m_btnMute->setText(QStringLiteral("音量"));
        }
        auto& cfg = AppConfig::instance();
        cfg.setDefaultVolume(vol);
        cfg.setDefaultMuted(m_backend->isMuted());
        emit hudNotification(QStringLiteral("音量 %1%").arg(val));
    });

    m_btnShotEdit = new QPushButton(QStringLiteral("截图编辑"), m_controlsBar);
    m_btnShotEdit->setFocusPolicy(Qt::NoFocus);
    m_btnShotEdit->setToolTip(QStringLiteral("截取当前视频画面并直接送入内置图片编辑器"));
    connect(m_btnShotEdit, &QPushButton::clicked, this, [this]() {
        const QImage frame = captureCurrentVideoFrame();
        if (frame.isNull()) {
            emit statusNotification(QStringLiteral("当前无法截取视频帧，请等待视频加载画面。"));
            return;
        }
        m_backend->pause();
        emit screenshotToEditorRequested(frame, makeSnapshotBaseName());
    });

    m_btnShotSave = new QPushButton(QStringLiteral("截图另存"), m_controlsBar);
    m_btnShotSave->setFocusPolicy(Qt::NoFocus);
    m_btnShotSave->setToolTip(QStringLiteral("保存当前视频画面为图片并复制到剪贴板"));
    connect(m_btnShotSave, &QPushButton::clicked, this, [this]() {
        const QImage frame = captureCurrentVideoFrame();
        if (frame.isNull()) {
            emit statusNotification(QStringLiteral("当前无法截取视频帧。"));
            return;
        }
        FileOperations::copyImageToClipboard(frame);
        emit screenshotSaveRequested(frame, makeSnapshotBaseName());
    });

    m_btnFullscreen = new QPushButton(QStringLiteral("全屏"), m_controlsBar);
    m_btnFullscreen->setFocusPolicy(Qt::NoFocus);
    connect(m_btnFullscreen, &QPushButton::clicked, this, &MediaPlayerView::fullscreenToggleRequested);

    ctrlRow->addWidget(m_btnPrev);
    ctrlRow->addWidget(m_btnPlayPause);
    ctrlRow->addWidget(m_btnNext);
    ctrlRow->addSpacing(8);
    ctrlRow->addWidget(m_speedCombo);
    ctrlRow->addWidget(m_btnLoop);
    ctrlRow->addStretch(1);
    ctrlRow->addWidget(m_btnShotEdit);
    ctrlRow->addWidget(m_btnShotSave);
    ctrlRow->addSpacing(6);
    ctrlRow->addWidget(m_btnMute);
    ctrlRow->addWidget(m_volumeSlider);
    ctrlRow->addWidget(m_btnFullscreen);

    vlay->addLayout(ctrlRow);
}

void MediaPlayerView::setFullscreenMode(bool fullscreen) {
    m_isFullscreen = fullscreen;
    m_btnFullscreen->setText(fullscreen ? QStringLiteral("退出全屏") : QStringLiteral("全屏"));
    if (fullscreen && m_currentKind == MediaKind::Video &&
        m_backend->playbackState() == PlaybackState::Playing) {
        m_fsHideTimer.start();
    } else {
        m_fsHideTimer.stop();
        revealFullscreenControls();
    }
}

void MediaPlayerView::revealFullscreenControls() {
    if (m_controlsHidden) {
        m_controlsHidden = false;
        m_controlsBar->setVisible(true);
        if (QWidget* vw = m_backend ? m_backend->videoWidget() : nullptr) {
            vw->unsetCursor();
        }
        unsetCursor();
    }
    if (m_isFullscreen && m_currentKind == MediaKind::Video &&
        m_backend && m_backend->playbackState() == PlaybackState::Playing) {
        m_fsHideTimer.start();
    } else {
        m_fsHideTimer.stop();
    }
}

void MediaPlayerView::hideFullscreenControlsIfIdle() {
    if (!m_isFullscreen || m_currentKind != MediaKind::Video || !m_backend ||
        m_backend->playbackState() != PlaybackState::Playing) {
        return;
    }
    if (m_userSeeking || m_controlsBar->underMouse()) {
        m_fsHideTimer.start();
        return;
    }
    m_controlsHidden = true;
    m_controlsBar->setVisible(false);
    if (QWidget* vw = m_backend->videoWidget()) {
        vw->setCursor(Qt::BlankCursor);
    }
}

bool MediaPlayerView::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_controlsBar) {
        if (event->type() == QEvent::Enter || event->type() == QEvent::MouseMove) {
            revealFullscreenControls();
        }
        return QWidget::eventFilter(watched, event);
    }

    if (watched == m_backend->videoWidget()) {
        if (event->type() == QEvent::MouseMove) {
            revealFullscreenControls();
        } else if (event->type() == QEvent::MouseButtonDblClick) {
            emit fullscreenToggleRequested();
            return true;
        } else if (event->type() == QEvent::MouseButtonPress) {
            revealFullscreenControls();
            auto* me = static_cast<QMouseEvent*>(event);
            if (me->button() == Qt::LeftButton) {
                togglePlayPause();
                return true;
            }
        } else if (event->type() == QEvent::Wheel) {
            revealFullscreenControls();
            auto* we = static_cast<QWheelEvent*>(event);
            const int dy = we->angleDelta().y();
            if (dy != 0) {
                adjustVolumePercent(dy > 0 ? 5 : -5);
                we->accept();
                return true;
            }
        }
    } else if (watched == m_audioCard) {
        if (event->type() == QEvent::Wheel) {
            auto* we = static_cast<QWheelEvent*>(event);
            const int dy = we->angleDelta().y();
            if (dy != 0) {
                adjustVolumePercent(dy > 0 ? 5 : -5);
                we->accept();
                return true;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

void MediaPlayerView::openMedia(const QString& filePath, MediaKind kind) {
    releaseCurrentMedia();

    m_ended = false;
    m_currentPath = filePath;
    m_currentKind = kind;
    m_durationMs = 0;
    m_userSeeking = false;
    m_seekSlider->blockSignals(true);
    m_seekSlider->setRange(0, 0);
    m_seekSlider->setValue(0);
    m_seekSlider->blockSignals(false);
    m_timeLabel->setText(QStringLiteral("00:00 / 00:00"));

    const bool isVideo = (kind == MediaKind::Video);
    m_stage->setCurrentIndex(isVideo ? 0 : 1);
    m_btnShotEdit->setVisible(isVideo);
    m_btnShotSave->setVisible(isVideo);
    revealFullscreenControls();

    const qint64 savedPos = AppConfig::instance().playbackPosition(filePath);
    m_pendingResume = savedPos > 0;
    m_backend->setPlaybackRate(m_speedCombo->currentData().toDouble());
    m_backend->open(filePath, savedPos);

    if (savedPos > 2000) {
        emit statusNotification(
            QStringLiteral("已自动续播至 %1").arg(MediaTypes::formatDurationMs(savedPos)));
    }

    if (!isVideo) {
        updateAudioCardUi(m_backend->trackInfo());
    }
}

void MediaPlayerView::stopAndSaveProgress() {
    releaseCurrentMedia();
}

void MediaPlayerView::releaseCurrentMedia() {
    if (m_currentPath.isEmpty()) return;
    m_fsHideTimer.stop();
    revealFullscreenControls();
    // Snapshot before releaseSource(), which resets position and may emit signals synchronously.
    persistCurrentProgress();
    m_currentPath.clear();
    m_currentKind = MediaKind::Unknown;
    m_durationMs = 0;
    m_backend->releaseSource();
}

void MediaPlayerView::persistCurrentProgress() {
    if (m_currentPath.isEmpty() || m_ended || m_durationMs <= 5000) return;
    const qint64 pos = m_backend->positionMs();
    if (m_pendingResume && pos < 2000) return;
    AppConfig::instance().savePlaybackPosition(m_currentPath, pos, m_durationMs);
}

void MediaPlayerView::togglePlayPause() {
    if (m_backend->playbackState() == PlaybackState::Playing) {
        m_backend->pause();
        emit hudNotification(QStringLiteral("已暂停"));
    } else {
        m_backend->play();
        emit hudNotification(QStringLiteral("播放"));
    }
}

void MediaPlayerView::seekRelativeMs(qint64 deltaMs) {
    const qint64 next = std::clamp<qint64>(m_backend->positionMs() + deltaMs, 0, std::max<qint64>(0, m_durationMs));
    m_backend->seek(next);
    const int sec = static_cast<int>(deltaMs / 1000);
    emit hudNotification(QStringLiteral("%1 %2s (%3)")
                             .arg(sec >= 0 ? QStringLiteral("快进 +") : QStringLiteral("快退 "))
                             .arg(sec)
                             .arg(MediaTypes::formatDurationMs(next)));
}

void MediaPlayerView::adjustVolumePercent(int deltaPercent) {
    m_volumeSlider->setValue(std::clamp(m_volumeSlider->value() + deltaPercent, 0, 100));
}

void MediaPlayerView::toggleMute() {
    const bool muted = !m_backend->isMuted();
    m_backend->setMuted(muted);
    m_btnMute->setText(muted ? QStringLiteral("静音") : QStringLiteral("音量"));
    AppConfig::instance().setDefaultMuted(muted);
    emit hudNotification(muted ? QStringLiteral("已静音")
                               : QStringLiteral("音量 %1%").arg(m_volumeSlider->value()));
}

void MediaPlayerView::setLoopMode(LoopMode mode) {
    m_loopMode = mode;
    updateLoopButtonLabel();
    auto& cfg = AppConfig::instance();
    cfg.setLoopMode(mode);
    cfg.save();
    emit loopModeChanged(mode);
}

void MediaPlayerView::updateLoopButtonLabel() {
    switch (m_loopMode) {
    case LoopMode::ListLoop:
        m_btnLoop->setText(QStringLiteral("列表循环"));
        break;
    case LoopMode::SingleLoop:
        m_btnLoop->setText(QStringLiteral("单曲循环"));
        break;
    case LoopMode::Shuffle:
        m_btnLoop->setText(QStringLiteral("随机播放"));
        break;
    case LoopMode::PlayOnce:
        m_btnLoop->setText(QStringLiteral("单次播放"));
        break;
    }
}

void MediaPlayerView::updateAudioCardUi(const MediaTrackInfo& info) {
    m_coverLabel->setPixmap(renderRoundedCover(info.coverArt, 220, devicePixelRatioF()));
    m_audioTitleLabel->setText(info.title.isEmpty() ? QFileInfo(m_currentPath).completeBaseName() : info.title);

    QStringList sub;
    if (!info.artist.isEmpty()) sub << info.artist;
    if (!info.album.isEmpty()) sub << info.album;
    m_audioArtistLabel->setText(sub.isEmpty() ? QFileInfo(m_currentPath).fileName() : sub.join(QStringLiteral(" · ")));

    QStringList tech;
    tech << QFileInfo(m_currentPath).suffix().toUpper();
    if (!info.audioCodec.isEmpty()) tech << info.audioCodec;
    if (info.bitrateKbps > 0) tech << QStringLiteral("%1 kbps").arg(info.bitrateKbps);
    m_audioTechLabel->setText(tech.join(QStringLiteral("  |  ")));
}

MediaTrackInfo MediaPlayerView::currentTrackInfo() const {
    return m_backend ? m_backend->trackInfo() : MediaTrackInfo{};
}

QImage MediaPlayerView::captureCurrentVideoFrame() const {
    return m_backend ? m_backend->captureVideoFrame() : QImage();
}

QString MediaPlayerView::makeSnapshotBaseName() const {
    const QString stem = QFileInfo(m_currentPath).completeBaseName();
    const qint64 sec = m_backend ? (m_backend->positionMs() / 1000) : 0;
    return QStringLiteral("%1_snap_%2s").arg(stem.isEmpty() ? QStringLiteral("video") : stem).arg(sec);
}

} // namespace iris
