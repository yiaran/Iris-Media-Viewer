#pragma once

#include <QImage>
#include <QMetaType>
#include <QObject>
#include <QSize>
#include <QString>
#include <QtTypes>

class QWidget;

namespace iris {

enum class PlaybackState {
    Stopped = 0,
    Playing,
    Paused
};

struct MediaTrackInfo {
    QString filePath;
    QString title;
    QString artist;
    QString album;
    QSize resolution;
    QString videoCodec;
    QString audioCodec;
    int bitrateKbps = 0;
    double frameRate = 0.0;
    qint64 durationMs = 0;
    QImage coverArt;
};

// Abstract media playback backend (decouples UI from Qt Multimedia / potential future libmpv)
class IMediaBackend : public QObject {
    Q_OBJECT

public:
    explicit IMediaBackend(QObject* parent = nullptr) : QObject(parent) {}
    ~IMediaBackend() override = default;

    virtual QWidget* videoWidget() = 0;
    virtual QString backendName() const = 0;

    virtual void open(const QString& filePath, qint64 resumePositionMs = 0) = 0;
    virtual void play() = 0;
    virtual void pause() = 0;
    virtual void stop() = 0;
    virtual void releaseSource() = 0;
    virtual void seek(qint64 positionMs) = 0;

    virtual void setPlaybackRate(double rate) = 0;
    virtual double playbackRate() const = 0;

    virtual void setVolume(float volume01) = 0;
    virtual float volume() const = 0;
    virtual void setMuted(bool muted) = 0;
    virtual bool isMuted() const = 0;

    virtual PlaybackState playbackState() const = 0;
    virtual qint64 positionMs() const = 0;
    virtual qint64 durationMs() const = 0;
    virtual MediaTrackInfo trackInfo() const = 0;

    virtual QImage captureVideoFrame() const = 0;

signals:
    void positionChanged(qint64 positionMs);
    void durationChanged(qint64 durationMs);
    void playbackStateChanged(iris::PlaybackState state);
    void videoFrameReady();
    void mediaEnded();
    void metadataUpdated(const iris::MediaTrackInfo& info);
    void errorOccurred(const QString& message);
};

} // namespace iris

Q_DECLARE_METATYPE(iris::PlaybackState)
Q_DECLARE_METATYPE(iris::MediaTrackInfo)
