#pragma once

#include <QDateTime>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QtTypes>

namespace iris {

enum class MediaKind {
    Unknown = 0,
    Image,
    AnimatedImage,
    VectorImage,
    Video,
    Audio
};

enum class MediaFilter {
    All = 0,
    ImagesOnly,
    VideosOnly,
    AudioOnly
};

struct MediaEntry {
    QString filePath;
    QString fileName;
    MediaKind kind = MediaKind::Unknown;
    qint64 fileSize = 0;
    QDateTime lastModified;
};

class MediaTypes {
public:
    static MediaKind detectKind(const QString& filePath, bool inspectHeader = false);
    static bool isImageKind(MediaKind kind);
    static bool isMediaPlaybackKind(MediaKind kind);
    static bool matchesFilter(MediaKind kind, MediaFilter filter);

    static bool isAnimatedWebP(const QString& filePath);
    static bool isAnimatedGif(const QString& filePath);

    static const QStringList& imageExtensions();
    static const QStringList& videoExtensions();
    static const QStringList& audioExtensions();
    static QStringList allSupportedExtensions();

    static QString openFileDialogFilter();
    static QString mediaKindLabel(MediaKind kind);
    static QString formatFileSize(qint64 bytes);
    static QString formatDurationMs(qint64 ms);
};

} // namespace iris

Q_DECLARE_METATYPE(iris::MediaKind)
Q_DECLARE_METATYPE(iris::MediaFilter)
Q_DECLARE_METATYPE(iris::MediaEntry)
