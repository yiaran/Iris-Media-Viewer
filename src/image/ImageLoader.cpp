#include "image/ImageLoader.h"

#include "core/MediaTypes.h"
#include "image/WicImageDecoder.h"

#include <QElapsedTimer>
#include <QFileInfo>
#include <QImageReader>
#include <QPainter>
#include <QSvgRenderer>
#include <QtEndian>
#include <algorithm>
#include <utility>

namespace iris {

namespace {

constexpr int kSvgRenderMaxDim = 2048;
constexpr qint64 kProgressivePixelThreshold = 3840LL * 2160LL; // > 4K / 8.3 MP triggers 2-stage preview
constexpr int kProgressiveMaxSideThreshold = 4096;

// Zero-copy fast display normalization:
// Keep opaque Format_RGB32 directly (avoids full-frame allocation/copy on every JPEG and accelerates QPainter!),
// keep Format_ARGB32_Premultiplied directly, and only convert uncommon formats.
QImage normalizeForFastDisplay(QImage img) {
    if (img.isNull()) {
        return img;
    }
    const QImage::Format fmt = img.format();
    if (fmt == QImage::Format_RGB32 || fmt == QImage::Format_ARGB32_Premultiplied) {
        return img;
    }
    const auto display = img.hasAlphaChannel() ? QImage::Format_ARGB32_Premultiplied : QImage::Format_RGB32;
    // Give Qt ownership so it can premultiply a decoded ARGB buffer in place.
    return std::move(img).convertToFormat(display);
}

bool isHugeDimensions(const QSize& sz) {
    if (!sz.isValid() || sz.isEmpty()) {
        return false;
    }
    const qint64 pixels = static_cast<qint64>(sz.width()) * static_cast<qint64>(sz.height());
    return pixels > kProgressivePixelThreshold ||
           std::max(sz.width(), sz.height()) > kProgressiveMaxSideThreshold;
}

LoadedImage loadSvg(const QString& filePath, QElapsedTimer& timer) {
    LoadedImage out;
    out.filePath = filePath;
    out.formatName = QStringLiteral("SVG");
    out.decoderUsed = QStringLiteral("QtSvg");

    QSvgRenderer renderer(filePath);
    if (!renderer.isValid()) {
        out.errorMessage = QStringLiteral("无法解析 SVG 矢量图文件。");
        return out;
    }

    QSize sz = renderer.defaultSize();
    if (!sz.isValid() || sz.isEmpty()) {
        sz = QSize(1024, 1024);
    }
    out.originalSize = sz;

    QSize renderSize = sz;
    if (std::max(sz.width(), sz.height()) < 1024) {
        renderSize.scale(1024, 1024, Qt::KeepAspectRatio);
    } else if (std::max(sz.width(), sz.height()) > kSvgRenderMaxDim) {
        renderSize.scale(kSvgRenderMaxDim, kSvgRenderMaxDim, Qt::KeepAspectRatio);
    }

    QImage img(renderSize, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    renderer.render(&p);
    p.end();

    out.image = std::move(img);
    out.ok = !out.image.isNull();
    out.decodeTimeMs = timer.elapsed();
    return out;
}

} // namespace

namespace {

// A static PNG plugin can decode the default frame of an animated PNG. Inspect
// chunk headers on the already open device so editing it cannot flatten the source.
// acTL precedes the first IDAT. Skip ancillary data without copying it.
int pngFrameCount(QIODevice* input, const std::atomic<bool>* cancel) {
    if (!input || input->isSequential() || !input->isOpen()) return 1;
    const qint64 originalPos = input->pos();
    const qint64 length = input->size();
    int count = 1;
    char header[8];
    for (qint64 offset = 8; offset <= length - 12 && input->seek(offset) && input->read(header, 8) == 8; ) {
        const auto size = qFromBigEndian<quint32>(header);
        const QByteArrayView type(header + 4, 4);
        if (type == "IDAT" || type == "IEND") break;
        if (type == "acTL" && size == 8) {
            if (input->read(header, 4) == 4) {
                count = int(std::clamp<quint32>(qFromBigEndian<quint32>(header), 1, INT_MAX));
            }
            break;
        }
        if ((cancel && cancel->load()) || size > INT_MAX || offset > length - size - 12) break;
        offset += qint64(size) + 12;
    }
    input->seek(originalPos);
    return count;
}

LoadedImage decodeImage(const QString& path, int previewLimit, const std::atomic<bool>* cancel) {
    QElapsedTimer timer;
    timer.start();
    LoadedImage out;
    out.filePath = path;
    if (cancel && cancel->load()) return out;
    const QFileInfo fi(path);
    if (!fi.isFile()) {
        out.errorMessage = QStringLiteral("文件不存在或无法访问：%1").arg(path);
        return out;
    }
    const QString ext = fi.suffix().toLower();
    out.formatName = ext.toUpper();
    if (ext == QStringLiteral("svg") || ext == QStringLiteral("svgz")) return loadSvg(path, timer);

    const bool useWic = ext == QStringLiteral("heic") || ext == QStringLiteral("heif") ||
                        ext == QStringLiteral("hif") || ext == QStringLiteral("avif");
    if (!useWic) {
        QImageReader reader(path);
        reader.setAutoTransform(true);
        if (reader.canRead()) {
            const QByteArray fmt = reader.format().toLower();
            if (!fmt.isEmpty()) out.formatName = QString::fromLatin1(fmt).toUpper();
            const bool animationCodec = reader.supportsAnimation();
            if (animationCodec || fmt == "tiff" || fmt == "tif" || fmt == "ico") {
                out.totalFrameCount = std::max(1, reader.imageCount());
            }
            out.animated = animationCodec && out.totalFrameCount > 1;
            if (fmt == "png" && !out.animated) out.totalFrameCount = pngFrameCount(reader.device(), cancel);
            const QSize size = reader.size();
            // Qt PNG requires a full inflate before scaling. Avoid decoding it twice.
            // JPEG is worth scaling once a native half-size decode fits the preview.
            const int longest = std::max(size.width(), size.height());
            const bool jpeg = fmt == "jpeg" || fmt == "jpg";
            if (previewLimit && !out.animated && isHugeDimensions(size) &&
                ((jpeg && longest >= 2 * previewLimit) || fmt == "webp")) {
                const QSize target = size.scaled(previewLimit, previewLimit, Qt::KeepAspectRatio);
                if (!target.isEmpty() && longest > previewLimit) reader.setScaledSize(target);
            }
            if (cancel && cancel->load()) return out;
            QImage image = reader.read();
            if (!image.isNull()) {
                out.isProgressivePreview = !reader.scaledSize().isEmpty() &&
                                           std::max(image.width(), image.height()) < longest;
                out.originalSize = out.isProgressivePreview ? size : image.size();
                if (out.isProgressivePreview && (image.width() > image.height()) != (size.width() > size.height())) {
                    out.originalSize.transpose();
                }
                if (out.animated) out.firstDelayMs = std::max(20, reader.nextImageDelay());
                out.image = normalizeForFastDisplay(std::move(image));
                out.decoderUsed = out.animated ? QStringLiteral("Qt (首帧快显)") :
                                  out.isProgressivePreview ? QStringLiteral("Qt (快速预览)") : QStringLiteral("Qt");
                out.ok = !out.image.isNull();
                out.decodeTimeMs = timer.elapsed();
                return out;
            }
        }
    }
    if (cancel && cancel->load()) return out;
    const bool maybeAnimated = ext == QStringLiteral("gif") || ext == QStringLiteral("webp");
    WicDecodeResult wic = WicImageDecoder::decode(path, maybeAnimated ? 0 : previewLimit);
    if (wic.ok && !wic.image.isNull()) {
        out.image = normalizeForFastDisplay(std::move(wic.image));
        out.originalSize = wic.originalSize.isValid() ? wic.originalSize : out.image.size();
        out.totalFrameCount = std::max(1, wic.totalFrameCount);
        out.animated = maybeAnimated && out.totalFrameCount > 1;
        out.wic = true;
        out.firstDelayMs = wic.delayMs;
        out.isProgressivePreview = previewLimit && out.originalSize != out.image.size();
        out.decoderUsed = out.isProgressivePreview ? QStringLiteral("Windows WIC (快速预览)") : QStringLiteral("Windows WIC");
        out.ok = !out.image.isNull();
    } else {
        out.errorMessage = wic.errorMessage.isEmpty()
            ? QStringLiteral("无法解码此图片格式（%1）。").arg(out.formatName) : wic.errorMessage;
    }
    out.decodeTimeMs = timer.elapsed();
    return out;
}

} // namespace

LoadedImage ImageLoader::load(const QString& filePath, const std::atomic<bool>* cancelFlag) {
    return decodeImage(filePath, 0, cancelFlag);
}

LoadedImage ImageLoader::loadFastFirstStage(const QString& filePath, int previewMaxDim, const std::atomic<bool>* cancelFlag) {
    return decodeImage(filePath, std::clamp(previewMaxDim, 1024, 3840), cancelFlag);
}

QImage ImageLoader::loadThumbnail(const QString& filePath, const QSize& targetSize) {
    const QFileInfo fi(filePath);
    if (!fi.exists()) {
        return {};
    }
    const QString ext = fi.suffix().toLower();
    const int maxDim = std::max(targetSize.width(), targetSize.height());

    if (ext == QStringLiteral("svg") || ext == QStringLiteral("svgz")) {
        QSvgRenderer renderer(filePath);
        if (!renderer.isValid()) {
            return {};
        }
        QSize sz = renderer.defaultSize();
        if (!sz.isValid() || sz.isEmpty()) sz = targetSize;
        sz.scale(targetSize, Qt::KeepAspectRatio);
        QImage img(sz, QImage::Format_ARGB32_Premultiplied);
        img.fill(Qt::transparent);
        QPainter p(&img);
        renderer.render(&p);
        return img;
    }

    QImageReader reader(filePath);
    reader.setAutoTransform(true);
    if (reader.canRead()) {
        const QSize orig = reader.size();
        if (orig.isValid() && (orig.width() > targetSize.width() || orig.height() > targetSize.height())) {
            reader.setScaledSize(orig.scaled(targetSize, Qt::KeepAspectRatio));
        }
        QImage img = reader.read();
        if (!img.isNull()) {
            if (img.width() > targetSize.width() || img.height() > targetSize.height()) {
                img = img.scaled(targetSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            }
            return normalizeForFastDisplay(std::move(img));
        }
    }

    WicDecodeResult wic = WicImageDecoder::decode(filePath, maxDim);
    if (wic.ok && !wic.image.isNull()) {
        return wic.image;
    }
    return {};
}

} // namespace iris
