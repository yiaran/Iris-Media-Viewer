#pragma once

#include "core/AppConfig.h"
#include "core/MediaTypes.h"
#include "media/IMediaBackend.h"

#include <QTimer>
#include <QWidget>

class QComboBox;
class QLabel;
class QPushButton;
class QSlider;
class QStackedWidget;

namespace iris {

class MediaPlayerView : public QWidget {
    Q_OBJECT

public:
    explicit MediaPlayerView(QWidget* parent = nullptr, IMediaBackend* backend = nullptr);
    ~MediaPlayerView() override;

    void openMedia(const QString& filePath, MediaKind kind, qint64 startAtMs = -1);
    qint64 positionMs() const { return m_backend->positionMs(); }
    void stopAndSaveProgress();
    void releaseCurrentMedia();
    void togglePlayPause();
    void seekRelativeMs(qint64 deltaMs);
    void adjustVolumePercent(int deltaPercent);
    void toggleMute();
    void setFullscreenMode(bool fullscreen);

    void setLoopMode(LoopMode mode);
    LoopMode loopMode() const { return m_loopMode; }

    MediaTrackInfo currentTrackInfo() const;
    QImage captureCurrentVideoFrame() const;

signals:
    void playbackReady();
    void playbackFailed();
    void prevRequested();
    void nextRequested();
    void mediaFinishedForAutoAdvance();
    void fullscreenToggleRequested();
    void screenshotToEditorRequested(const QImage& frame, const QString& suggestedName);
    void screenshotSaveRequested(const QImage& frame, const QString& suggestedName);
    void statusNotification(const QString& text);
    void hudNotification(const QString& text);
    void metadataUpdated(const iris::MediaTrackInfo& info);
    void loopModeChanged(iris::LoopMode mode);

protected:
    void resizeEvent(QResizeEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    friend class MainWindowTest;
    void setupAudioCard();
    void layoutControls();
    void updateControlsMode();
    void setupControls();
    void updateLoopButtonLabel();
    void updateAudioCardUi(const MediaTrackInfo& info);
    void persistCurrentProgress();
    void revealFullscreenControls();
    void hideFullscreenControlsIfIdle();
    QString makeSnapshotBaseName() const;

    IMediaBackend* m_backend = nullptr;
    QStackedWidget* m_stage = nullptr;
    QWidget* m_audioCard = nullptr;

    QLabel* m_coverLabel = nullptr;
    QLabel* m_audioTitleLabel = nullptr;
    QLabel* m_audioArtistLabel = nullptr;
    QLabel* m_audioTechLabel = nullptr;

    QWidget* m_controlsBar = nullptr;
    QPushButton* m_btnPrev = nullptr;
    QPushButton* m_btnPlayPause = nullptr;
    QPushButton* m_btnNext = nullptr;
    QSlider* m_seekSlider = nullptr;
    QLabel* m_timeLabel = nullptr;
    QComboBox* m_speedCombo = nullptr;
    QPushButton* m_btnLoop = nullptr;
    QPushButton* m_btnMute = nullptr;
    QSlider* m_volumeSlider = nullptr;
    QPushButton* m_btnShot = nullptr;
    QPushButton* m_btnMore = nullptr;
    QPushButton* m_btnFullscreen = nullptr;

    QString m_currentPath;
    MediaKind m_currentKind = MediaKind::Unknown;
    LoopMode m_loopMode = LoopMode::ListLoop;
    bool m_userSeeking = false;
    bool m_ended = false;
    bool m_pendingResume = false;
    quint64 m_openGeneration = 0;
    bool m_isFullscreen = false;
    bool m_controlsHidden = false;
    qint64 m_durationMs = 0;
    QTimer m_fsHideTimer;
    QTimer m_videoClick;
    bool m_overlay = false;
};

} // namespace iris
