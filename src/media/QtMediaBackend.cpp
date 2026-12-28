#include "media/QtMediaBackend.h"

#include <QAudioOutput>
#include <QFileInfo>
#include <QMediaMetaData>
#include <QMediaPlayer>
#include <QUrl>
#include <QVideoFrame>
#include <QVideoSink>
#include <QVideoWidget>
#include <algorithm>
#include <cmath>

namespace iris {

QtMediaBackend::QtMediaBackend(QObject* parent)
    : IMediaBackend(parent) {
    qRegisterMetaType<iris::PlaybackState>("iris::PlaybackState");
    qRegisterMetaType<iris::MediaTrackInfo>("iris::MediaTrackInfo");

    m_player = new QMediaPlayer(this);
    m_audioOutput = new QAudioOutput(this);
    m_videoWidget = new QVideoWidget();
    m_videoWidget->setStyleSheet(QStringLiteral("background-color: #0B0D11;"));

    m_player->setAudioOutput(m_audioOutput);
    m_player->setVideoOutput(m_videoWidget);

    connect(m_videoWidget->videoSink(), &QVideoSink::videoFrameChanged, this, [this](const QVideoFrame& frame) {
        if (m_awaitingFrame && !m_currentPath.isEmpty() && frame.isValid()) {
            m_awaitingFrame = false;
            emit videoFrameReady();
        }
    });
    connect(m_player, &QMediaPlayer::positionChanged, this, &IMediaBackend::positionChanged);
    connect(m_player, &QMediaPlayer::durationChanged, this, [this](qint64 dur) {
        m_info.durationMs = dur;
        emit durationChanged(dur);
    });
    connect(m_player, &QMediaPlayer::playbackStateChanged, this, [this](QMediaPlayer::PlaybackState s) {
        PlaybackState mapped = PlaybackState::Stopped;
        if (s == QMediaPlayer::PlayingState) mapped = PlaybackState::Playing;
        else if (s == QMediaPlayer::PausedState) mapped = PlaybackState::Paused;
        emit playbackStateChanged(mapped);
    });
    connect(m_player, &QMediaPlayer::mediaStatusChanged, this, [this](QMediaPlayer::MediaStatus status) {
        if (status == QMediaPlayer::LoadedMedia || status == QMediaPlayer::BufferedMedia) {
            if (std::abs(m_player->playbackRate() - m_desiredPlaybackRate) > 1e-3) {
                m_player->setPlaybackRate(m_desiredPlaybackRate);
            }
            if (m_pendingSeekMs > 0) {
                const qint64 target = m_pendingSeekMs;
                m_pendingSeekMs = 0;
                m_player->setPosition(target);
            }
        }
        if (status == QMediaPlayer::EndOfMedia) {
            emit mediaEnded();
        }
    });
    connect(m_player, &QMediaPlayer::metaDataChanged, this, &QtMediaBackend::refreshMetadata);
    connect(m_player, &QMediaPlayer::errorOccurred, this, [this](QMediaPlayer::Error, const QString& err) {
        m_pendingSeekMs = 0;
        emit errorOccurred(err.isEmpty() ? QStringLiteral("媒体解码或播放失败。") : err);
    });
}

QtMediaBackend::~QtMediaBackend() {
    if (m_player) {
        m_player->stop();
        m_player->setVideoOutput(nullptr);
    }
    if (m_videoWidget && !m_videoWidget->parent()) {
        delete m_videoWidget;
    }
}

QWidget* QtMediaBackend::videoWidget() {
    return m_videoWidget;
}

void QtMediaBackend::open(const QString& filePath, qint64 resumePositionMs) {
    m_currentPath = filePath;
    m_awaitingFrame = true;
    m_pendingSeekMs = std::max<qint64>(0, resumePositionMs);

    m_info = MediaTrackInfo{};
    m_info.filePath = filePath;
    m_info.title = QFileInfo(filePath).completeBaseName();

    m_player->setSource(QUrl::fromLocalFile(filePath));
    m_player->play();
    refreshMetadata();
}

void QtMediaBackend::play() {
    m_player->play();
}

void QtMediaBackend::pause() {
    m_player->pause();
}

void QtMediaBackend::stop() {
    m_pendingSeekMs = 0;
    m_player->stop();
}

void QtMediaBackend::releaseSource() {
    m_pendingSeekMs = 0;
    m_currentPath.clear();
    m_awaitingFrame = false;
    m_info = {};
    m_player->stop();
    m_player->setSource(QUrl());
}

void QtMediaBackend::seek(qint64 positionMs) {
    m_player->setPosition(std::max<qint64>(0, positionMs));
}

void QtMediaBackend::setPlaybackRate(double rate) {
    m_desiredPlaybackRate = std::clamp(rate, 0.25, 4.0);
    m_player->setPlaybackRate(m_desiredPlaybackRate);
}

double QtMediaBackend::playbackRate() const {
    return m_player->playbackRate();
}

void QtMediaBackend::setVolume(float volume01) {
    m_audioOutput->setVolume(std::clamp(volume01, 0.0f, 1.0f));
}

float QtMediaBackend::volume() const {
    return m_audioOutput->volume();
}

void QtMediaBackend::setMuted(bool muted) {
    m_audioOutput->setMuted(muted);
}

bool QtMediaBackend::isMuted() const {
    return m_audioOutput->isMuted();
}

PlaybackState QtMediaBackend::playbackState() const {
    switch (m_player->playbackState()) {
    case QMediaPlayer::PlayingState: return PlaybackState::Playing;
    case QMediaPlayer::PausedState:  return PlaybackState::Paused;
    default:                         return PlaybackState::Stopped;
    }
}

qint64 QtMediaBackend::positionMs() const {
    return m_player->position();
}

qint64 QtMediaBackend::durationMs() const {
    return m_player->duration();
}

QImage QtMediaBackend::captureVideoFrame() const {
    if (!m_videoWidget) {
        return {};
    }
    if (QVideoSink* sink = m_videoWidget->videoSink()) {
        QVideoFrame frame = sink->videoFrame();
        if (frame.isValid()) {
            QImage img = frame.toImage();
            if (!img.isNull()) {
                return img.convertToFormat(QImage::Format_ARGB32_Premultiplied);
            }
        }
    }
    return {};
}

void QtMediaBackend::refreshMetadata() {
    const QMediaMetaData md = m_player->metaData();

    const QString title = md.stringValue(QMediaMetaData::Title).trimmed();
    m_info.title = !title.isEmpty() ? title : QFileInfo(m_currentPath).completeBaseName();

    QString artist = md.stringValue(QMediaMetaData::ContributingArtist).trimmed();
    if (artist.isEmpty()) {
        artist = md.stringValue(QMediaMetaData::AlbumArtist).trimmed();
    }
    if (artist.isEmpty()) {
        artist = md.stringValue(QMediaMetaData::Author).trimmed();
    }
    m_info.artist = artist;
    m_info.album = md.stringValue(QMediaMetaData::AlbumTitle).trimmed();

    const QVariant resVar = md.value(QMediaMetaData::Resolution);
    if (resVar.canConvert<QSize>()) {
        m_info.resolution = resVar.toSize();
    }

    m_info.videoCodec = md.stringValue(QMediaMetaData::VideoCodec).trimmed();
    m_info.audioCodec = md.stringValue(QMediaMetaData::AudioCodec).trimmed();

    const int vBitrate = md.value(QMediaMetaData::VideoBitRate).toInt();
    const int aBitrate = md.value(QMediaMetaData::AudioBitRate).toInt();
    const int totalBps = vBitrate + aBitrate;
    m_info.bitrateKbps = totalBps > 0 ? (totalBps / 1000) : 0;

    m_info.frameRate = md.value(QMediaMetaData::VideoFrameRate).toDouble();
    m_info.durationMs = m_player->duration();

    QImage cover;
    const QVariant covVar = md.value(QMediaMetaData::CoverArtImage);
    if (covVar.canConvert<QImage>()) {
        cover = covVar.value<QImage>();
    }
    m_info.coverArt = cover;

    emit metadataUpdated(m_info);
}

} // namespace iris
