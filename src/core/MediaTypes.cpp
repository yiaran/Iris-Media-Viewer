#include "core/MediaTypes.h"

#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QSet>

namespace iris {

namespace {

const QSet<QString>& imageExtSet() {
    static const QSet<QString> kSet = {
        QStringLiteral("jpg"),  QStringLiteral("jpeg"), QStringLiteral("jpe"),
        QStringLiteral("jfif"), QStringLiteral("png"),  QStringLiteral("bmp"),
        QStringLiteral("dib"),  QStringLiteral("webp"), QStringLiteral("gif"),
        QStringLiteral("tif"),  QStringLiteral("tiff"), QStringLiteral("ico"),
        QStringLiteral("svg"),  QStringLiteral("svgz"), QStringLiteral("heic"),
        QStringLiteral("heif"), QStringLiteral("hif"),  QStringLiteral("avif"),
        QStringLiteral("ppm"),  QStringLiteral("pgm"),  QStringLiteral("pbm")
    };
    return kSet;
}

const QSet<QString>& videoExtSet() {
    static const QSet<QString> kSet = {
        QStringLiteral("mp4"),  QStringLiteral("mkv"),  QStringLiteral("avi"),
        QStringLiteral("mov"),  QStringLiteral("webm"), QStringLiteral("wmv"),
        QStringLiteral("flv"),  QStringLiteral("m4v"),  QStringLiteral("ts"),
        QStringLiteral("m2ts"), QStringLiteral("mpg"),  QStringLiteral("mpeg"),
        QStringLiteral("3gp"),  QStringLiteral("ogv")
    };
    return kSet;
}

const QSet<QString>& audioExtSet() {
    static const QSet<QString> kSet = {
        QStringLiteral("mp3"),  QStringLiteral("flac"), QStringLiteral("wav"),
        QStringLiteral("ogg"),  QStringLiteral("opus"), QStringLiteral("aac"),
        QStringLiteral("m4a"),  QStringLiteral("wma"),  QStringLiteral("ape"),
        QStringLiteral("aiff"), QStringLiteral("aif")
    };
    return kSet;
}

} // namespace

const QStringList& MediaTypes::imageExtensions() {
    static const QStringList kList = {
        QStringLiteral("jpg"),  QStringLiteral("jpeg"), QStringLiteral("jfif"),
        QStringLiteral("png"),  QStringLiteral("bmp"),  QStringLiteral("webp"),
        QStringLiteral("gif"),  QStringLiteral("tif"),  QStringLiteral("tiff"),
        QStringLiteral("ico"),  QStringLiteral("svg"),  QStringLiteral("heic"),
        QStringLiteral("heif"), QStringLiteral("avif")
    };
    return kList;
}

const QStringList& MediaTypes::videoExtensions() {
    static const QStringList kList = {
        QStringLiteral("mp4"),  QStringLiteral("mkv"),  QStringLiteral("avi"),
        QStringLiteral("mov"),  QStringLiteral("webm"), QStringLiteral("wmv"),
        QStringLiteral("flv"),  QStringLiteral("m4v"),  QStringLiteral("ts"),
        QStringLiteral("mpg"),  QStringLiteral("mpeg")
    };
    return kList;
}

const QStringList& MediaTypes::audioExtensions() {
    static const QStringList kList = {
        QStringLiteral("mp3"),  QStringLiteral("flac"), QStringLiteral("wav"),
        QStringLiteral("ogg"),  QStringLiteral("opus"), QStringLiteral("aac"),
        QStringLiteral("m4a"),  QStringLiteral("wma"),  QStringLiteral("ape")
    };
    return kList;
}

QStringList MediaTypes::allSupportedExtensions() {
    QStringList all;
    all.append(imageExtensions());
    all.append(videoExtensions());
    all.append(audioExtensions());
    return all;
}

bool MediaTypes::isAnimatedWebP(const QString& filePath) {
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QByteArray hdr = f.read(64);
    if (hdr.size() < 21) {
        return false;
    }
    if (hdr.mid(0, 4) != "RIFF" || hdr.mid(8, 4) != "WEBP") {
        return false;
    }
    // VP8X extended header bit 1 (0x02) indicates Animation chunk present
    if (hdr.mid(12, 4) == "VP8X") {
        const unsigned char flags = static_cast<unsigned char>(hdr[20]);
        return (flags & 0x02) != 0;
    }
    return hdr.contains("ANIM");
}

bool MediaTypes::isAnimatedGif(const QString& filePath) {
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }
    // Fast-path scan of the first 128 KB for >= 2 Graphic Control Extensions (0x21 0xF9 0x04)
    const QByteArray data = f.read(131072);
    if (data.size() < 14 || (!data.startsWith("GIF87a") && !data.startsWith("GIF89a"))) {
        return false;
    }
    int gceCount = 0;
    for (qsizetype i = 13; i + 2 < data.size(); ++i) {
        if (static_cast<unsigned char>(data[i]) == 0x21 &&
            static_cast<unsigned char>(data[i + 1]) == 0xF9 &&
            static_cast<unsigned char>(data[i + 2]) == 0x04) {
            ++gceCount;
            if (gceCount >= 2) {
                return true;
            }
        }
    }
    // High-resolution GIFs can have frame 1 > 128 KB; fall back to QImageReader frame count
    if (f.size() > 131072) {
        f.close();
        QImageReader reader(filePath);
        return reader.supportsAnimation() && reader.imageCount() > 1;
    }
    return false;
}

MediaKind MediaTypes::detectKind(const QString& filePath, bool inspectHeader) {
    const QString ext = QFileInfo(filePath).suffix().toLower();
    if (ext.isEmpty()) {
        return MediaKind::Unknown;
    }
    if (ext == QStringLiteral("svg") || ext == QStringLiteral("svgz")) {
        return MediaKind::VectorImage;
    }
    if (ext == QStringLiteral("gif")) {
        if (!inspectHeader || isAnimatedGif(filePath)) {
            return MediaKind::AnimatedImage;
        }
        return MediaKind::Image;
    }
    if (ext == QStringLiteral("webp")) {
        if (inspectHeader && isAnimatedWebP(filePath)) {
            return MediaKind::AnimatedImage;
        }
        return MediaKind::Image;
    }
    if (imageExtSet().contains(ext)) {
        return MediaKind::Image;
    }
    if (videoExtSet().contains(ext)) {
        return MediaKind::Video;
    }
    if (audioExtSet().contains(ext)) {
        return MediaKind::Audio;
    }
    return MediaKind::Unknown;
}

bool MediaTypes::isImageKind(MediaKind kind) {
    return kind == MediaKind::Image ||
           kind == MediaKind::AnimatedImage ||
           kind == MediaKind::VectorImage;
}

bool MediaTypes::isMediaPlaybackKind(MediaKind kind) {
    return kind == MediaKind::Video || kind == MediaKind::Audio;
}

bool MediaTypes::matchesFilter(MediaKind kind, MediaFilter filter) {
    switch (filter) {
    case MediaFilter::All:
        return kind != MediaKind::Unknown;
    case MediaFilter::ImagesOnly:
        return isImageKind(kind);
    case MediaFilter::VideosOnly:
        return kind == MediaKind::Video;
    case MediaFilter::AudioOnly:
        return kind == MediaKind::Audio;
    }
    return false;
}

QString MediaTypes::openFileDialogFilter() {
    auto joinGlobs = [](const QStringList& exts) {
        QStringList globs;
        globs.reserve(exts.size());
        for (const QString& e : exts) {
            globs.append(QStringLiteral("*.") + e);
        }
        return globs.join(QLatin1Char(' '));
    };

    const QString allGlobs = joinGlobs(allSupportedExtensions());
    const QString imgGlobs = joinGlobs(imageExtensions());
    const QString vidGlobs = joinGlobs(videoExtensions());
    const QString audGlobs = joinGlobs(audioExtensions());

    return QStringLiteral("所有支持的媒体 (%1);;图片文件 (%2);;视频文件 (%3);;音频文件 (%4);;所有文件 (*.*)")
        .arg(allGlobs, imgGlobs, vidGlobs, audGlobs);
}

QString MediaTypes::mediaKindLabel(MediaKind kind) {
    switch (kind) {
    case MediaKind::Image:
        return QStringLiteral("图片");
    case MediaKind::AnimatedImage:
        return QStringLiteral("动图");
    case MediaKind::VectorImage:
        return QStringLiteral("矢量图");
    case MediaKind::Video:
        return QStringLiteral("视频");
    case MediaKind::Audio:
        return QStringLiteral("音频");
    case MediaKind::Unknown:
    default:
        return QStringLiteral("未知");
    }
}

QString MediaTypes::formatFileSize(qint64 bytes) {
    if (bytes < 0) {
        return QStringLiteral("-");
    }
    if (bytes < 1024) {
        return QStringLiteral("%1 B").arg(bytes);
    }
    const double kb = static_cast<double>(bytes) / 1024.0;
    if (kb < 1024.0) {
        return QStringLiteral("%1 KB").arg(kb, 0, 'f', 1);
    }
    const double mb = kb / 1024.0;
    if (mb < 1024.0) {
        return QStringLiteral("%1 MB").arg(mb, 0, 'f', 2);
    }
    const double gb = mb / 1024.0;
    return QStringLiteral("%1 GB").arg(gb, 0, 'f', 2);
}

QString MediaTypes::formatDurationMs(qint64 ms) {
    if (ms < 0) {
        ms = 0;
    }
    const qint64 totalSec = ms / 1000;
    const qint64 hrs = totalSec / 3600;
    const qint64 mins = (totalSec % 3600) / 60;
    const qint64 secs = totalSec % 60;
    if (hrs > 0) {
        return QStringLiteral("%1:%2:%3")
            .arg(hrs)
            .arg(mins, 2, 10, QLatin1Char('0'))
            .arg(secs, 2, 10, QLatin1Char('0'));
    }
    return QStringLiteral("%1:%2")
        .arg(mins, 2, 10, QLatin1Char('0'))
        .arg(secs, 2, 10, QLatin1Char('0'));
}

} // namespace iris
