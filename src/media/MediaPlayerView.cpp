#include "media/MediaPlayerView.h"

#include "core/FileOperations.h"
#include "media/QtMediaBackend.h"

#include <QApplication>
#include <QComboBox>
#include <QMenu>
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
        setFocusPolicy(Qt::TabFocus);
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
    root->setSizeConstraint(QLayout::SetNoConstraint);

    m_stage = new QStackedWidget(this);
    m_stage->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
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

    m_videoClick.setSingleShot(true);
    m_videoClick.setTimerType(Qt::PreciseTimer);
    connect(&m_videoClick, &QTimer::timeout, this, &MediaPlayerView::togglePlayPause);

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
        if (st != PlaybackState::Playing) {
            if (st == PlaybackState::Paused) persistCurrentProgress();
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
    m_controlsBar->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    m_controlsBar->setProperty("bottomPanel", true);
    m_controlsBar->setProperty("mediaControls", true);
    m_controlsBar->setAttribute(Qt::WA_StyledBackground);

    auto* vlay = new QVBoxLayout(m_controlsBar);
    vlay->setContentsMargins(10, 5, 10, 7);
    vlay->setSpacing(6);

    // Row 1: Seek bar + time display
    auto* seekRow = new QHBoxLayout();
    seekRow->setSpacing(10);

    m_seekSlider = new SeekPreviewSlider(Qt::Horizontal, true, m_controlsBar);
    m_seekSlider->setRange(0, 0);
    m_seekSlider->setSingleStep(5000);
    m_seekSlider->setPageStep(10000);
    connect(m_seekSlider, &QSlider::actionTriggered, this, [this](int) {
        if (!m_userSeeking) m_backend->seek(m_seekSlider->sliderPosition());
    });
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

    // Mouse clicks leave Space and arrow keys with the viewer. Tab can still reach the controls.
    auto* ctrlRow = new QHBoxLayout();
    ctrlRow->setSpacing(6);

    m_btnPrev = new QPushButton(QStringLiteral("上一个"), m_controlsBar);
    m_btnPrev->setFocusPolicy(Qt::TabFocus);
    m_btnPlayPause = new QPushButton(QStringLiteral("播放"), m_controlsBar);
    m_btnPlayPause->setFocusPolicy(Qt::TabFocus);
    m_btnPlayPause->setProperty("accent", true);
    m_btnPlayPause->setMinimumWidth(68);
    m_btnNext = new QPushButton(QStringLiteral("下一个"), m_controlsBar);
    m_btnNext->setFocusPolicy(Qt::TabFocus);

    connect(m_btnPrev, &QPushButton::clicked, this, &MediaPlayerView::prevRequested);
    connect(m_btnPlayPause, &QPushButton::clicked, this, &MediaPlayerView::togglePlayPause);
    connect(m_btnNext, &QPushButton::clicked, this, &MediaPlayerView::nextRequested);

    m_speedCombo = new QComboBox(m_controlsBar);
    m_speedCombo->setFocusPolicy(Qt::TabFocus);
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
    m_btnLoop->setFocusPolicy(Qt::TabFocus);
    m_btnLoop->setToolTip(QStringLiteral("切换循环播放模式"));
    connect(m_btnLoop, &QPushButton::clicked, this, [this]() {
        const int next = (static_cast<int>(m_loopMode) + 1) % 4;
        setLoopMode(static_cast<LoopMode>(next));
        emit hudNotification(m_btnLoop->text());
    });

    m_btnMute = new QPushButton(QStringLiteral("音量"), m_controlsBar);
    m_btnMute->setFocusPolicy(Qt::TabFocus);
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

    m_btnShot = new QPushButton(QStringLiteral("截图"), m_controlsBar);
    m_btnShot->setFocusPolicy(Qt::TabFocus);
    auto* shots = new QMenu(QStringLiteral("截图"), m_btnShot);
    m_btnShot->setMenu(shots);
    auto* copy = shots->addAction(QStringLiteral("复制当前帧\tCtrl+C"));
    auto* save = shots->addAction(QStringLiteral("另存当前帧…\tCtrl+Shift+S"));
    auto* edit = shots->addAction(QStringLiteral("送入图片编辑器"));
    connect(shots, &QMenu::triggered, this, [this, copy, save, edit](QAction* choice) {
        const QImage frame = captureCurrentVideoFrame();
        if (frame.isNull()) {
            emit statusNotification(QStringLiteral("当前无法截取视频帧，请等待视频加载画面。"));
            return;
        }
        if (choice == edit) {
            m_backend->pause();
            emit screenshotToEditorRequested(frame, makeSnapshotBaseName());
        } else if (choice == copy) {
            FileOperations::copyImageToClipboard(frame);
            emit hudNotification(QStringLiteral("已复制当前帧"));
        } else if (choice == save) {
            emit screenshotSaveRequested(frame, makeSnapshotBaseName());
        }
    });

    m_btnMore = new QPushButton(QStringLiteral("更多"), m_controlsBar);
    m_btnMore->setFocusPolicy(Qt::TabFocus);
    auto* options = new QMenu(m_btnMore);
    m_btnMore->setMenu(options);
    connect(options, &QMenu::aboutToShow, this, [this, options, shots] {
        options->clear();
        if (m_btnPrev->isHidden()) {
            options->addAction(m_btnPrev->text(), this, &MediaPlayerView::prevRequested);
            options->addAction(m_btnNext->text(), this, &MediaPlayerView::nextRequested);
        }
        if (m_btnShot->isHidden() && m_currentKind == MediaKind::Video) options->addMenu(shots);
        if (m_btnFullscreen->isHidden())
            options->addAction(m_btnFullscreen->text(), this, &MediaPlayerView::fullscreenToggleRequested);
        if (!options->isEmpty()) options->addSeparator();
        auto* rates = options->addMenu(QStringLiteral("倍速  %1").arg(m_speedCombo->currentText()));
        for (int i = 0; i < m_speedCombo->count(); ++i) {
            auto* action = rates->addAction(m_speedCombo->itemText(i), this, [this, i] {
                m_speedCombo->setCurrentIndex(i);
            });
            action->setCheckable(true);
            action->setChecked(i == m_speedCombo->currentIndex());
        }
        options->addAction(QStringLiteral("切换模式 · %1").arg(m_btnLoop->text()),
                           m_btnLoop, &QPushButton::click);
        options->addSeparator();
        options->addAction(m_backend->isMuted() ? QStringLiteral("取消静音") : QStringLiteral("静音"),
                           this, &MediaPlayerView::toggleMute);
        options->addAction(QStringLiteral("增大音量\t↑"), this, [this] { adjustVolumePercent(5); });
        options->addAction(QStringLiteral("减小音量\t↓"), this, [this] { adjustVolumePercent(-5); });
    });

    m_btnFullscreen = new QPushButton(QStringLiteral("全屏"), m_controlsBar);
    m_btnFullscreen->setFocusPolicy(Qt::TabFocus);
    connect(m_btnFullscreen, &QPushButton::clicked, this, &MediaPlayerView::fullscreenToggleRequested);

    ctrlRow->addWidget(m_btnPrev);
    ctrlRow->addWidget(m_btnPlayPause);
    ctrlRow->addWidget(m_btnNext);
    ctrlRow->addWidget(m_speedCombo);
    ctrlRow->addWidget(m_btnLoop);
    ctrlRow->addStretch(1);
    ctrlRow->addWidget(m_btnShot);
    ctrlRow->addWidget(m_btnMore);
    ctrlRow->addWidget(m_btnMute);
    ctrlRow->addWidget(m_volumeSlider);
    ctrlRow->addWidget(m_btnFullscreen);

    vlay->addLayout(ctrlRow);
}

void MediaPlayerView::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    layoutControls();
}

void MediaPlayerView::layoutControls() {
    if (!m_controlsBar) return;
    const int w = width();
    const bool compact = w < 820;
    m_timeLabel->setVisible(w >= 245);
    m_btnPrev->setVisible(w >= 510);
    m_btnNext->setVisible(w >= 510);
    m_btnMute->setVisible(w >= 595);
    m_volumeSlider->setVisible(!compact);
    m_speedCombo->setVisible(!compact);
    m_btnLoop->setVisible(!compact);
    m_btnShot->setVisible(m_currentKind == MediaKind::Video && w >= 395);
    m_btnFullscreen->setVisible(w >= 300);
    m_btnMore->setVisible(compact);
    m_coverLabel->setVisible(height() >= 430 && w >= 275);
    if (m_overlay) {
        const int h = m_controlsBar->sizeHint().height();
        m_controlsBar->setGeometry(0, std::max(0, height()-h), w, h);
    }
}

void MediaPlayerView::updateControlsMode() {
    const bool overlay = m_isFullscreen && m_currentKind == MediaKind::Video;
    if (overlay != m_overlay) {
        m_overlay = overlay;
        if (overlay) {
            layout()->removeWidget(m_controlsBar);
#ifdef Q_OS_WIN
            // The native video surface otherwise covers ordinary sibling widgets.
            if (QGuiApplication::platformName() == QStringLiteral("windows"))
                m_controlsBar->setAttribute(Qt::WA_NativeWindow);
#endif
            m_controlsBar->raise();
        } else {
            layout()->addWidget(m_controlsBar);
        }
    }
    layoutControls();
    revealFullscreenControls();
}

void MediaPlayerView::setFullscreenMode(bool fullscreen) {
    m_videoClick.stop();
    m_isFullscreen = fullscreen;
    m_btnFullscreen->setText(fullscreen ? QStringLiteral("退出全屏") : QStringLiteral("全屏"));
    updateControlsMode();
}

void MediaPlayerView::revealFullscreenControls() {
    if (m_controlsHidden) {
        m_controlsHidden = false;
        m_controlsBar->setVisible(true);
        if (m_overlay) m_controlsBar->raise();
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
    if (m_userSeeking || m_controlsBar->underMouse() || QApplication::activePopupWidget() ||
        (QApplication::focusWidget() && m_controlsBar->isAncestorOf(QApplication::focusWidget()))) {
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
        } else if (event->type() == QEvent::MouseButtonDblClick &&
                   static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton) {
            m_videoClick.stop();
            emit fullscreenToggleRequested();
            return true;
        } else if (event->type() == QEvent::MouseButtonPress) {
            revealFullscreenControls();
            auto* me = static_cast<QMouseEvent*>(event);
            if (me->button() == Qt::LeftButton) {
                m_videoClick.start(QApplication::doubleClickInterval());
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

void MediaPlayerView::openMedia(const QString& filePath, MediaKind kind, qint64 startAtMs) {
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
    updateControlsMode();

    const auto generation = ++m_openGeneration;
    const auto openAt = [this, generation, filePath, isVideo](qint64 savedPos) {
        if (generation != m_openGeneration || filePath != m_currentPath) return;
        m_pendingResume = savedPos > 0;
        m_backend->setPlaybackRate(m_speedCombo->currentData().toDouble());
        m_backend->open(filePath, savedPos);
        if (savedPos >= 2000)
            emit statusNotification(QStringLiteral("已自动续播至 %1").arg(MediaTypes::formatDurationMs(savedPos)));
        if (!isVideo) updateAudioCardUi(m_backend->trackInfo());
    };
    if (startAtMs >= 0) openAt(startAtMs);
    else AppConfig::instance().withPlaybackPosition(filePath, this, openAt);
}

void MediaPlayerView::stopAndSaveProgress() {
    releaseCurrentMedia();
}

void MediaPlayerView::releaseCurrentMedia() {
    if (m_currentPath.isEmpty()) return;
    ++m_openGeneration;
    m_videoClick.stop();
    revealFullscreenControls();
    m_fsHideTimer.stop();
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
    m_videoClick.stop();
    if (m_currentPath.isEmpty()) return;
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
