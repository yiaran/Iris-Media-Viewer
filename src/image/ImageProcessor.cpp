#include "image/ImageProcessor.h"

#include "image/WicImageDecoder.h"

#include <QSaveFile>
#include <QTemporaryFile>
#ifdef Q_OS_WIN
#include <windows.h>
#endif
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QImageWriter>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QSet>
#include <QTransform>
#include <QtConcurrent>
#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace iris {

namespace {

inline float clamp01(float v) {
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

void processBand(uchar* pixels, qsizetype stride, int width, const ColorAdjustments& adj, int yStart, int yEnd, const std::atomic_bool* canceled) {
    const float contrastFactor = (adj.contrast >= 0.0f)
        ? (1.0f / std::max(0.05f, 1.0f - adj.contrast * 0.85f))
        : (1.0f + adj.contrast * 0.85f);
    const float satFactor = 1.0f + adj.saturation;
    const float brightOffset = adj.brightness * 0.5f;
    const float tempR = adj.temperature * 0.14f;
    const float tempG = adj.temperature * 0.02f;
    const float tempB = -adj.temperature * 0.14f;

    for (int y = yStart; y < yEnd; ++y) {
        if (canceled && !(y & 15) && canceled->load(std::memory_order_relaxed)) return;
        QRgb* line = reinterpret_cast<QRgb*>(pixels + y * stride);
        for (int x = 0; x < width; ++x) {
            const QRgb px = line[x];
            const int a = qAlpha(px);
            if (a == 0) {
                continue;
            }
            float r = static_cast<float>(qRed(px)) * (1.0f / 255.0f);
            float g = static_cast<float>(qGreen(px)) * (1.0f / 255.0f);
            float b = static_cast<float>(qBlue(px)) * (1.0f / 255.0f);

            // 1. Brightness
            r += brightOffset;
            g += brightOffset;
            b += brightOffset;

            // 2. Contrast
            r = (r - 0.5f) * contrastFactor + 0.5f;
            g = (g - 0.5f) * contrastFactor + 0.5f;
            b = (b - 0.5f) * contrastFactor + 0.5f;

            // 3. Temperature
            r += tempR;
            g += tempG;
            b += tempB;

            // 4. Saturation
            const float luma = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            r = luma + (r - luma) * satFactor;
            g = luma + (g - luma) * satFactor;
            b = luma + (b - luma) * satFactor;

            // 5. Grayscale
            if (adj.grayscale) {
                const float gLuma = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                r = g = b = gLuma;
            }

            // 6. Invert
            if (adj.invert) {
                r = 1.0f - r;
                g = 1.0f - g;
                b = 1.0f - b;
            }

            const int ri = static_cast<int>(clamp01(r) * 255.0f + 0.5f);
            const int gi = static_cast<int>(clamp01(g) * 255.0f + 0.5f);
            const int bi = static_cast<int>(clamp01(b) * 255.0f + 0.5f);
            line[x] = qRgba(ri, gi, bi, a);
        }
    }
}

void drawArrow(QPainter& p, const QPointF& start, const QPointF& end, int strokeWidth, const QColor& color) {
    const QPointF diff = end - start;
    const double len = std::hypot(diff.x(), diff.y());
    if (len < 2.0) {
        return;
    }

    QPen pen(color, strokeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(color);

    const double headLen = std::min(len * 0.6, std::clamp(strokeWidth * 3.8, 12.0, 48.0));
    const double angle = std::atan2(diff.y(), diff.x());
    constexpr double kArrowSpread = 0.46; // ~26 deg

    const QPointF p1 = end - QPointF(std::cos(angle - kArrowSpread) * headLen,
                                     std::sin(angle - kArrowSpread) * headLen);
    const QPointF p2 = end - QPointF(std::cos(angle + kArrowSpread) * headLen,
                                     std::sin(angle + kArrowSpread) * headLen);

    // Shorten shaft slightly so it does not poke past the tip
    const QPointF shaftEnd = end - QPointF(std::cos(angle) * (headLen * 0.65),
                                           std::sin(angle) * (headLen * 0.65));
    p.drawLine(start, shaftEnd);

    QPolygonF head;
    head << end << p1 << p2;
    p.setPen(Qt::NoPen);
    p.drawPolygon(head);
}

} // namespace

QImage ImageProcessor::applyColorAdjustments(const QImage& src, const ColorAdjustments& adj,
                                               const std::atomic_bool* canceled) {
    if (canceled && *canceled) return {};
    if (src.isNull() || adj.isIdentity()) {
        return src;
    }

    // Work in non-premultiplied ARGB32 so alpha does not skew color math, then convert back
    QImage working = (src.format() == QImage::Format_ARGB32)
        ? src.copy()
        : src.convertToFormat(QImage::Format_ARGB32);

    if (working.isNull()) return {};
    // Detach once. Each worker owns a disjoint band, with no mutable QImage calls.
    uchar* const pixels = working.bits();
    const qsizetype stride = working.bytesPerLine();
    const int width = working.width();
    const int h = working.height();
    if (h >= 256) {
        const int bands = std::clamp(QThread::idealThreadCount(), 2, 16);
        const int rowsPerBand = (h + bands - 1) / bands;
        std::vector<int> indices;
        indices.reserve(bands);
        for (int b = 0; b < bands; ++b) {
            if (b * rowsPerBand < h) {
                indices.push_back(b);
            }
        }
        QtConcurrent::blockingMap(indices, [&](int b) {
            const int y0 = b * rowsPerBand;
            const int y1 = std::min(h, y0 + rowsPerBand);
            processBand(pixels, stride, width, adj, y0, y1, canceled);
        });
    } else {
        processBand(pixels, stride, width, adj, 0, h, canceled);
    }

    if (canceled && *canceled) return {};
    return std::move(working).convertToFormat(QImage::Format_ARGB32_Premultiplied);
}

QImage ImageProcessor::crop(const QImage& src, const QRect& rect) {
    if (src.isNull()) {
        return src;
    }
    const QRect bounded = rect.intersected(src.rect());
    if (bounded.isEmpty()) {
        return src;
    }
    return src.copy(bounded);
}

QImage ImageProcessor::rotate90(const QImage& src, bool clockwise) {
    if (src.isNull()) {
        return src;
    }
    QTransform tr;
    tr.rotate(clockwise ? 90.0 : -90.0);
    return src.transformed(tr, Qt::FastTransformation);
}

QImage ImageProcessor::rotateArbitrary(const QImage& src, double angleDegrees) {
    if (src.isNull() || std::fabs(angleDegrees) < 1e-4) {
        return src;
    }
    QTransform tr;
    tr.rotate(angleDegrees);
    QImage out = src.transformed(tr, Qt::SmoothTransformation);
    return std::move(out).convertToFormat(QImage::Format_ARGB32_Premultiplied);
}

QImage ImageProcessor::flip(const QImage& src, bool horizontal, bool vertical) {
    if (src.isNull() || (!horizontal && !vertical)) {
        return src;
    }
    Qt::Orientations flags;
    if (horizontal) flags |= Qt::Horizontal;
    if (vertical) flags |= Qt::Vertical;
    return src.flipped(flags);
}

QImage ImageProcessor::resize(const QImage& src, const QSize& newSize, bool smooth) {
    if (src.isNull() || !newSize.isValid() || newSize.isEmpty()) {
        return src;
    }
    if (src.size() == newSize) {
        return src;
    }
    // Avoid allocating a pathological target requested through the resize editor.
    if (qint64(newSize.width()) * newSize.height() > (1024LL * 1024 * 1024) / 4) return {};
    return src.scaled(newSize,
                      Qt::IgnoreAspectRatio,
                      smooth ? Qt::SmoothTransformation : Qt::FastTransformation);
}

void ImageProcessor::applyMosaicRect(QImage& target, const QRect& region, int blockSize) {
    if (target.isNull()) {
        return;
    }
    const QRect clamped = region.intersected(target.rect());
    if (clamped.isEmpty()) {
        return;
    }
    const int bs = std::clamp(blockSize, 4, 96);
    if (target.format() != QImage::Format_ARGB32 && target.format() != QImage::Format_ARGB32_Premultiplied) {
        target = target.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    }

    if (target.isNull()) return;
    for (int by = clamped.top(); by <= clamped.bottom(); by += bs) {
        const int yEnd = std::min(clamped.bottom() + 1, by + bs);
        for (int bx = clamped.left(); bx <= clamped.right(); bx += bs) {
            const int xEnd = std::min(clamped.right() + 1, bx + bs);
            quint64 sumR = 0, sumG = 0, sumB = 0, sumA = 0;
            quint64 count = 0;
            for (int y = by; y < yEnd; ++y) {
                const QRgb* line = reinterpret_cast<const QRgb*>(target.constScanLine(y));
                for (int x = bx; x < xEnd; ++x) {
                    const QRgb px = line[x];
                    sumR += qRed(px);
                    sumG += qGreen(px);
                    sumB += qBlue(px);
                    sumA += qAlpha(px);
                    ++count;
                }
            }
            if (count == 0) {
                continue;
            }
            const QRgb avg = qRgba(
                static_cast<int>(sumR / count),
                static_cast<int>(sumG / count),
                static_cast<int>(sumB / count),
                static_cast<int>(sumA / count));
            for (int y = by; y < yEnd; ++y) {
                QRgb* line = reinterpret_cast<QRgb*>(target.scanLine(y));
                for (int x = bx; x < xEnd; ++x) {
                    line[x] = avg;
                }
            }
        }
    }
}

void ImageProcessor::applyMosaicStroke(QImage& target,
                                       const QVector<QPointF>& points,
                                       int brushRadius,
                                       int blockSize) {
    if (target.isNull() || points.isEmpty()) {
        return;
    }
    const int bs = std::clamp(blockSize, 4, 96);
    const int r = std::max(4, brushRadius);
    if (target.format() != QImage::Format_ARGB32 && target.format() != QImage::Format_ARGB32_Premultiplied) {
        target = target.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    }

    if (target.isNull()) return;
    const int imgW = target.width();
    const int imgH = target.height();
    QSet<quint64> visitedBlocks;

    // Snap every mosaic block to the global image grid and deduplicate visited blocks
    // so overlapping brush stamps produce crisp tiles instead of smeared averages.
    auto stamp = [&](const QPointF& pt) {
        const int left = std::clamp(static_cast<int>(pt.x()) - r, 0, imgW - 1);
        const int right = std::clamp(static_cast<int>(pt.x()) + r, 0, imgW - 1);
        const int top = std::clamp(static_cast<int>(pt.y()) - r, 0, imgH - 1);
        const int bottom = std::clamp(static_cast<int>(pt.y()) + r, 0, imgH - 1);

        const int gx0 = (left / bs) * bs;
        const int gy0 = (top / bs) * bs;
        for (int by = gy0; by <= bottom; by += bs) {
            const int yEnd = std::min(imgH, by + bs);
            for (int bx = gx0; bx <= right; bx += bs) {
                const quint64 blockKey = (static_cast<quint64>(static_cast<quint32>(by)) << 32) |
                                         static_cast<quint32>(bx);
                if (visitedBlocks.contains(blockKey)) {
                    continue;
                }
                visitedBlocks.insert(blockKey);

                const int xEnd = std::min(imgW, bx + bs);
                quint64 sumR = 0, sumG = 0, sumB = 0, sumA = 0;
                quint64 count = 0;
                for (int y = by; y < yEnd; ++y) {
                    const QRgb* line = reinterpret_cast<const QRgb*>(target.constScanLine(y));
                    for (int x = bx; x < xEnd; ++x) {
                        const QRgb px = line[x];
                        sumR += qRed(px);
                        sumG += qGreen(px);
                        sumB += qBlue(px);
                        sumA += qAlpha(px);
                        ++count;
                    }
                }
                if (count == 0) {
                    continue;
                }
                const QRgb avg = qRgba(
                    static_cast<int>(sumR / count),
                    static_cast<int>(sumG / count),
                    static_cast<int>(sumB / count),
                    static_cast<int>(sumA / count));
                for (int y = by; y < yEnd; ++y) {
                    QRgb* line = reinterpret_cast<QRgb*>(target.scanLine(y));
                    for (int x = bx; x < xEnd; ++x) {
                        line[x] = avg;
                    }
                }
            }
        }
    };

    // Mouse events may be coalesced. Cover the full line even at low zoom.
    auto bounded = [imgW, imgH](QPointF pt) {
        return QPointF(std::clamp(pt.x(), 0.0, double(imgW - 1)),
                       std::clamp(pt.y(), 0.0, double(imgH - 1)));
    };
    QPointF prev = bounded(points.first());
    stamp(prev);
    for (qsizetype i = 1; i < points.size(); ++i) {
        const QPointF next = bounded(points[i]);
        const QPointF d = next - prev;
        const int steps = std::max(1, int(std::ceil(std::hypot(d.x(), d.y()) / r)));
        for (int step = 1; step <= steps; ++step) stamp(prev + d * (double(step) / steps));
        prev = next;
    }
}

QImage ImageProcessor::applyAnnotation(const QImage& src, const AnnotationItem& item) {
    if (src.isNull() || item.type == AnnotationType::None) {
        return src;
    }

    QImage out = (src.format() == QImage::Format_ARGB32_Premultiplied)
        ? src.copy()
        : src.convertToFormat(QImage::Format_ARGB32_Premultiplied);

    if (out.isNull()) return {};
    if (item.type == AnnotationType::Mosaic) {
        if (!item.points.isEmpty()) {
            applyMosaicStroke(out, item.points, std::max(8, item.strokeWidth * 3), item.mosaicBlockSize);
        } else {
            applyMosaicRect(out, item.rect.normalized().toAlignedRect(), item.mosaicBlockSize);
        }
        return out;
    }

    QPainter p(&out);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    switch (item.type) {
    case AnnotationType::Rectangle: {
        QPen pen(item.color, item.strokeWidth, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin);
        p.setPen(pen);
        p.setBrush(Qt::NoBrush);
        p.drawRect(item.rect.normalized());
        break;
    }
    case AnnotationType::Ellipse: {
        QPen pen(item.color, item.strokeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        p.setPen(pen);
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(item.rect.normalized());
        break;
    }
    case AnnotationType::Arrow: {
        drawArrow(p, item.startPt, item.endPt, item.strokeWidth, item.color);
        break;
    }
    case AnnotationType::Brush: {
        if (item.points.size() == 1) {
            p.setPen(Qt::NoPen);
            p.setBrush(item.color);
            const double r = item.strokeWidth * 0.5;
            p.drawEllipse(item.points.first(), r, r);
        } else if (item.points.size() >= 2) {
            QPainterPath path(item.points.first());
            for (int i = 1; i < item.points.size(); ++i) {
                path.lineTo(item.points[i]);
            }
            QPen pen(item.color, item.strokeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            p.setPen(pen);
            p.setBrush(Qt::NoBrush);
            p.drawPath(path);
        }
        break;
    }
    case AnnotationType::Text: {
        if (!item.text.isEmpty()) {
            QFont font(QStringLiteral("Microsoft YaHei UI"), std::max(10, item.fontSize), QFont::Bold);
            p.setFont(font);
            const QPointF pos = item.startPt;
            // Subtle shadow for crisp readability over any photo background
            p.setPen(QColor(0, 0, 0, 170));
            p.drawText(pos + QPointF(2.0, 2.0), item.text);
            p.setPen(item.color);
            p.drawText(pos, item.text);
        }
        break;
    }
    case AnnotationType::Mosaic:
    case AnnotationType::None:
        break;
    }

    p.end();
    return out;
}

QStringList ImageProcessor::supportedExportFormats() {
    QStringList out = {
        QStringLiteral("png"),
        QStringLiteral("jpg"),
        QStringLiteral("bmp"),
        QStringLiteral("tiff"),
        QStringLiteral("ico")
    };
    const auto qtFormats = QImageWriter::supportedImageFormats();
    if (qtFormats.contains("webp")) {
        out.insert(2, QStringLiteral("webp"));
    }
    return out;
}

QString ImageProcessor::saveFileDialogFilter() {
    QStringList filters = {
        QStringLiteral("PNG 图像 (*.png)"),
        QStringLiteral("JPEG 图像 (*.jpg *.jpeg)"),
        QStringLiteral("BMP 位图 (*.bmp)"),
        QStringLiteral("TIFF 图像 (*.tif *.tiff)"),
        QStringLiteral("ICO 图标 (*.ico)")
    };
    if (QImageWriter::supportedImageFormats().contains("webp")) {
        filters.insert(2, QStringLiteral("WebP 图像 (*.webp)"));
    }
    return filters.join(QStringLiteral(";;"));
}

bool ImageProcessor::saveImage(const QImage& image,
                               const QString& targetPath,
                               const QString& formatOverride,
                               int quality,
                               QString* errorOut,
                               const FileStamp* expectedTarget) {
    if (image.isNull()) {
        if (errorOut) *errorOut = QStringLiteral("图像为空，无法保存。");
        return false;
    }

    QFileInfo fi(targetPath);
    QString fmt = formatOverride.isEmpty() ? fi.suffix().toLower() : formatOverride.toLower();
    if (fmt.isEmpty()) {
        fmt = QStringLiteral("png");
    }
    if (fmt == QStringLiteral("jpeg") || fmt == QStringLiteral("jfif")) {
        fmt = QStringLiteral("jpg");
    }

    const QString absTarget = fi.absoluteFilePath();
    const FileStamp original = expectedTarget ? *expectedTarget : FileStamp::read(absTarget);
    const auto unchanged = [&]() {
        if (FileStamp::read(absTarget) == original) return true;
        if (errorOut) *errorOut = QStringLiteral("文件已被修改或移走，请另存副本以避免覆盖其他改动。");
        return false;
    };
    if (!unchanged()) return false;

    QImage toSave = image;
    if (fmt == QStringLiteral("jpg") || fmt == QStringLiteral("bmp")) {
        // Composite transparency onto white background for opaque formats
        if (toSave.hasAlphaChannel()) {
            QImage opaque(toSave.size(), QImage::Format_RGB32);
            if (opaque.isNull()) {
                if (errorOut) *errorOut = QStringLiteral("没有足够内存导出图像。");
                return false;
            }
            opaque.fill(Qt::white);
            QPainter p(&opaque);
            p.drawImage(0, 0, toSave);
            p.end();
            toSave = opaque;
        }
    }

    const QByteArray fmtBytes = fmt.toLatin1();
    if (QImageWriter::supportedImageFormats().contains(fmtBytes)) {
        QSaveFile file(absTarget);
        file.setDirectWriteFallback(false);
        if (!file.open(QIODevice::WriteOnly)) {
            if (errorOut) *errorOut = file.errorString();
            return false;
        }
        {
            QImageWriter writer(&file, fmtBytes);
            if (fmt == QStringLiteral("jpg") || fmt == QStringLiteral("webp")) {
                writer.setQuality(std::clamp(quality, 1, 100));
            }
            if (!writer.write(toSave)) {
                if (errorOut) *errorOut = writer.errorString();
                file.cancelWriting();
                return false;
            }
        }
        if (!unchanged()) return false;
        if (file.commit()) return true;
        if (errorOut) *errorOut = file.errorString();
        return false;
    }

#ifdef Q_OS_WIN
    // WIC takes a filename. Replace from the same volume without moving the original away.
    QTemporaryFile tmp(fi.absolutePath() + QStringLiteral("/.iris-XXXXXX.tmp"));
    if (!tmp.open()) {
        if (errorOut) *errorOut = tmp.errorString();
        return false;
    }
    const QString temp = tmp.fileName();
    tmp.close();
    if (!WicImageDecoder::encode(toSave, temp, fmt, quality, errorOut) || !unchanged()) return false;
    const DWORD flags = MOVEFILE_WRITE_THROUGH | (original.valid() ? MOVEFILE_REPLACE_EXISTING : 0);
    if (MoveFileExW(QDir::toNativeSeparators(temp).toStdWString().c_str(),
                    QDir::toNativeSeparators(absTarget).toStdWString().c_str(), flags)) {
        tmp.setAutoRemove(false);
        return true;
    }
    if (errorOut) *errorOut = QStringLiteral("无法提交图像文件，系统错误 %1。").arg(GetLastError());
#else
    if (errorOut) *errorOut = QStringLiteral("不支持此导出格式。");
#endif
    return false;
}

} // namespace iris
