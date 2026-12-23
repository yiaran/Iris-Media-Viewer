#include "image/ImageLoader.h"

#include "core/MediaTypes.h"
#include "image/WicImageDecoder.h"

#include <QElapsedTimer>
#include <QFileInfo>
#include <QImageReader>
#include <QPainter>
#include <QSvgRenderer>
#include <algorithm>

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
    if (!img.hasAlphaChannel()) {
        return img.convertToFormat(QImage::Format_RGB32);
    }
    return img.convertToFormat(QImage::Format_ARGB32_Premultiplied);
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
    out.ok = true;
    out.decodeTimeMs = timer.elapsed();
    return out;
}

} // namespace

LoadedImage ImageLoader::load(const QString& filePath, const std::atomic<bool>* cancelFlag) {
    QElapsedTimer timer;
    timer.start();

    LoadedImage out;
    out.filePath = filePath;

    const QFileInfo fi(filePath);
    if (!fi.exists() || !fi.isFile()) {
        out.errorMessage = QStringLiteral("文件不存在或无法访问：%1").arg(filePath);
        return out;
    }

    const QString ext = fi.suffix().toLower();
    out.formatName = ext.toUpper();

    if (ext == QStringLiteral("svg") || ext == QStringLiteral("svgz")) {
        return loadSvg(filePath, timer);
    }

    const bool preferWic =
        ext == QStringLiteral("heic") || ext == QStringLiteral("heif") ||
        ext == QStringLiteral("hif")  || ext == QStringLiteral("avif");

    if (!preferWic) {
        QImageReader reader(filePath);
        reader.setAutoTransform(true);
        reader.setAllocationLimit(1024);

        if (reader.canRead()) {
            const QByteArray fmt = reader.format();
            if (!fmt.isEmpty()) {
                out.formatName = QString::fromLatin1(fmt).toUpper();
            }

            if (reader.supportsAnimation() && reader.imageCount() > 1) {
                const int total = std::min(reader.imageCount(), 600);
                out.totalFrameCount = total;
                out.frames.reserve(total);
                out.frameDelaysMs.reserve(total);
                for (int i = 0; i < total; ++i) {
                    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
                        out.ok = false;
                        return out;
                    }
                    QImage frame = reader.read();
                    if (frame.isNull()) {
                        break;
                    }
                    out.frames.append(normalizeForFastDisplay(std::move(frame)));
                    out.frameDelaysMs.append(qMax(20, reader.nextImageDelay()));
                }
                if (!out.frames.isEmpty()) {
                    out.image = out.frames.first();
                    out.originalSize = out.image.size();
                    out.totalFrameCount = static_cast<int>(out.frames.size());
                    out.decoderUsed = QStringLiteral("Qt");
                    out.ok = true;
                    out.decodeTimeMs = timer.elapsed();
                    return out;
                }
            } else {
                QImage img = reader.read();
                if (!img.isNull()) {
                    out.originalSize = img.size();
                    out.image = normalizeForFastDisplay(std::move(img));
                    out.decoderUsed = QStringLiteral("Qt");
                    out.ok = true;
                    out.decodeTimeMs = timer.elapsed();
                    return out;
                }
            }
        }
    }

    WicDecodeResult wic = WicImageDecoder::decode(filePath, 0, true, cancelFlag);
    if (wic.ok && !wic.image.isNull()) {
        out.ok = true;
        out.image = normalizeForFastDisplay(std::move(wic.image));
        out.frames = std::move(wic.frames);
        out.frameDelaysMs = std::move(wic.delaysMs);
        out.originalSize = wic.originalSize.isValid() ? wic.originalSize : out.image.size();
        out.totalFrameCount = std::max(wic.totalFrameCount, static_cast<int>(out.frames.size()));
        out.decoderUsed = QStringLiteral("Windows WIC");
        out.decodeTimeMs = timer.elapsed();
        return out;
    }

    out.errorMessage = !wic.errorMessage.isEmpty()
        ? wic.errorMessage
        : QStringLiteral("无法解码此图片格式（%1）。").arg(out.formatName);
    out.decodeTimeMs = timer.elapsed();
    return out;
}

LoadedImage ImageLoader::loadFastFirstStage(const QString& filePath, int previewMaxDim) {
    QElapsedTimer timer;
    timer.start();

    LoadedImage out;
    out.filePath = filePath;

    const QFileInfo fi(filePath);
    if (!fi.exists() || !fi.isFile()) {
        out.errorMessage = QStringLiteral("文件不存在或无法访问：%1").arg(filePath);
        return out;
    }

    const QString ext = fi.suffix().toLower();
    out.formatName = ext.toUpper();

    if (ext == QStringLiteral("svg") || ext == QStringLiteral("svgz")) {
        return loadSvg(filePath, timer);
    }

    const int cappedPreview = std::clamp(previewMaxDim, 1024, 3840);
    const bool preferWic =
        ext == QStringLiteral("heic") || ext == QStringLiteral("heif") ||
        ext == QStringLiteral("hif")  || ext == QStringLiteral("avif");

    if (!preferWic) {
        QImageReader reader(filePath);
        reader.setAutoTransform(true);
        reader.setAllocationLimit(1024);

        if (reader.canRead()) {
            const QByteArray fmt = reader.format();
            if (!fmt.isEmpty()) {
                out.formatName = QString::fromLatin1(fmt).toUpper();
            }

            // 1. Animated GIF / WebP: decode Frame 0 immediately so user never waits for 100+ frames!
            if (reader.supportsAnimation() && reader.imageCount() > 1) {
                const int total = std::min(reader.imageCount(), 600);
                QImage firstFrame = reader.read();
                if (!firstFrame.isNull()) {
                    out.image = normalizeForFastDisplay(std::move(firstFrame));
                    out.originalSize = out.image.size();
                    out.totalFrameCount = total;
                    out.hasPendingAnimationFrames = true;
                    out.decoderUsed = QStringLiteral("Qt (首帧快显)");
                    out.ok = true;
                    out.decodeTimeMs = timer.elapsed();
                    return out;
                }
            }

            // 2. Huge static image (> 4K / 8.3 MP): fast scaled preview (triggers libjpeg DCT scaling!)
            const QSize headerSize = reader.size();
            const bool huge = isHugeDimensions(headerSize);
            if (huge && (fmt == "jpeg" || fmt == "jpg" || fmt == "webp" || fmt == "png")) {
                QSize scaledTarget = headerSize.scaled(cappedPreview, cappedPreview, Qt::KeepAspectRatio);
                if (scaledTarget.isValid() && scaledTarget.width() < headerSize.width()) {
                    reader.setScaledSize(scaledTarget);
                    QImage preview = reader.read();
                    if (!preview.isNull()) {
                        out.originalSize = headerSize;
                        // Respect autoTransform transposition for originalSize metadata
                        if ((preview.width() > preview.height()) != (headerSize.width() > headerSize.height())) {
                            out.originalSize.transpose();
                        }
                        out.image = normalizeForFastDisplay(std::move(preview));
                        out.isProgressivePreview = true;
                        out.decoderUsed = QStringLiteral("Qt (快速预览)");
                        out.ok = true;
                        out.decodeTimeMs = timer.elapsed();
                        return out;
                    }
                }
            }

            // 3. Normal static image: single-pass full-res zero-copy decode
            QImage img = reader.read();
            if (!img.isNull()) {
                out.originalSize = img.size();
                out.image = normalizeForFastDisplay(std::move(img));
                out.decoderUsed = QStringLiteral("Qt");
                out.ok = true;
                out.decodeTimeMs = timer.elapsed();
                return out;
            }
        }
    }

    // 4. Windows WIC Stage 1 (HEIC, AVIF, TIFF, WebP): decode Frame 0 with fast preview scaling if huge
    WicDecodeResult wic = WicImageDecoder::decode(filePath, cappedPreview, false);
    if (wic.ok && !wic.image.isNull()) {
        out.ok = true;
        out.image = normalizeForFastDisplay(std::move(wic.image));
        out.originalSize = wic.originalSize.isValid() ? wic.originalSize : out.image.size();
        out.totalFrameCount = std::max(1, wic.totalFrameCount);
        out.hasPendingAnimationFrames = (wic.totalFrameCount > 1);
        out.isProgressivePreview =
            (out.originalSize.width() > out.image.width() || out.originalSize.height() > out.image.height());
        out.decoderUsed = out.needsStage2Upgrade()
            ? QStringLiteral("Windows WIC (快速预览)")
            : QStringLiteral("Windows WIC");
        out.decodeTimeMs = timer.elapsed();
        return out;
    }

    out.errorMessage = !wic.errorMessage.isEmpty()
        ? wic.errorMessage
        : QStringLiteral("无法解码此图片格式（%1）。").arg(out.formatName);
    out.decodeTimeMs = timer.elapsed();
    return out;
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

    WicDecodeResult wic = WicImageDecoder::decode(filePath, maxDim, false);
    if (wic.ok && !wic.image.isNull()) {
        return wic.image;
    }
    return {};
}

} // namespace iris
