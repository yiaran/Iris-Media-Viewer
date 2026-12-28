#pragma once

#include "media/IMediaBackend.h"

class QAudioOutput;
class QMediaPlayer;
class QVideoWidget;

namespace iris {

class QtMediaBackend : public IMediaBackend {
    Q_OBJECT

public:
    explicit QtMediaBackend(QObject* parent = nullptr);
    ~QtMediaBackend() override;

    QWidget* videoWidget() override;
    QString backendName() const override { return QStringLiteral("Qt 6 Multimedia (FFmpeg)"); }

    void open(const QString& filePath, qint64 resumePositionMs = 0) override;
    void play() override;
    void pause() override;
    void stop() override;
    void releaseSource() override;
    void seek(qint64 positionMs) override;

    void setPlaybackRate(double rate) override;
    double playbackRate() const override;

    void setVolume(float volume01) override;
    float volume() const override;
    void setMuted(bool muted) override;
    bool isMuted() const override;

    PlaybackState playbackState() const override;
    qint64 positionMs() const override;
    qint64 durationMs() const override;
    MediaTrackInfo trackInfo() const override { return m_info; }

    QImage captureVideoFrame() const override;

private:
    void refreshMetadata();

    QMediaPlayer* m_player = nullptr;
    QAudioOutput* m_audioOutput = nullptr;
    QVideoWidget* m_videoWidget = nullptr;

    QString m_currentPath;
    bool m_awaitingFrame = false;
    qint64 m_pendingSeekMs = 0;
    double m_desiredPlaybackRate = 1.0;
    MediaTrackInfo m_info;
};

} // namespace iris
