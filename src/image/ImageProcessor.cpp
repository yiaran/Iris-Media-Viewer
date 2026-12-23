#include "image/ImageProcessor.h"

#include "image/WicImageDecoder.h"

#include <QCoreApplication>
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
#include <vector>

namespace iris {

namespace {

inline float clamp01(float v) {
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

void processBand(QImage* dst, const ColorAdjustments& adj, int yStart, int yEnd) {
    const int width = dst->width();
    const float contrastFactor = (adj.contrast >= 0.0f)
        ? (1.0f / std::max(0.05f, 1.0f - adj.contrast * 0.85f))
        : (1.0f + adj.contrast * 0.85f);
    const float satFactor = 1.0f + adj.saturation;
    const float brightOffset = adj.brightness * 0.5f;
    const float tempR = adj.temperature * 0.14f;
    const float tempG = adj.temperature * 0.02f;
    const float tempB = -adj.temperature * 0.14f;

    for (int y = yStart; y < yEnd; ++y) {
        QRgb* line = reinterpret_cast<QRgb*>(dst->scanLine(y));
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

    const double headLen = std::clamp(strokeWidth * 3.8, 12.0, std::min(48.0, len * 0.6));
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

QImage ImageProcessor::applyColorAdjustments(const QImage& src, const ColorAdjustments& adj) {
    if (src.isNull() || adj.isIdentity()) {
        return src;
    }

    // Work in non-premultiplied ARGB32 so alpha does not skew color math, then convert back
    QImage working = (src.format() == QImage::Format_ARGB32)
        ? src.copy()
        : src.convertToFormat(QImage::Format_ARGB32);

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
            processBand(&working, adj, y0, y1);
        });
    } else {
        processBand(&working, adj, 0, h);
    }

    return working.convertToFormat(QImage::Format_ARGB32_Premultiplied);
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
    return out.convertToFormat(QImage::Format_ARGB32_Premultiplied);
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

    const int imgW = target.width();
    const int imgH = target.height();
    QSet<quint64> visitedBlocks;

    // Snap every mosaic block to the global image grid and deduplicate visited blocks
    // so overlapping brush stamps produce crisp tiles instead of smeared averages.
    for (const QPointF& pt : points) {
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
    }
}

QImage ImageProcessor::applyAnnotation(const QImage& src, const AnnotationItem& item) {
    if (src.isNull() || item.type == AnnotationType::None) {
        return src;
    }

    QImage out = (src.format() == QImage::Format_ARGB32_Premultiplied)
        ? src.copy()
        : src.convertToFormat(QImage::Format_ARGB32_Premultiplied);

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
                               QString* errorOut) {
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

    // Write to a sibling temp file first for crash-safe atomic replacement
    const QString tempPath = fi.absolutePath() + QLatin1Char('/') +
                             QStringLiteral(".iris_tmp_%1.%2")
                                 .arg(QCoreApplication::applicationPid())
                                 .arg(fmt);

    QImage toSave = image;
    if (fmt == QStringLiteral("jpg") || fmt == QStringLiteral("bmp")) {
        // Composite transparency onto white background for opaque formats
        if (toSave.hasAlphaChannel()) {
            QImage opaque(toSave.size(), QImage::Format_RGB32);
            opaque.fill(Qt::white);
            QPainter p(&opaque);
            p.drawImage(0, 0, toSave);
            p.end();
            toSave = opaque;
        }
    }

    bool wrote = false;
    QString errMsg;
    const QByteArray fmtBytes = fmt.toLatin1();

    if (QImageWriter::supportedImageFormats().contains(fmtBytes)) {
        QImageWriter writer(tempPath, fmtBytes);
        if (fmt == QStringLiteral("jpg") || fmt == QStringLiteral("webp")) {
            writer.setQuality(std::clamp(quality, 1, 100));
        }
        wrote = writer.write(toSave);
        if (!wrote) {
            errMsg = writer.errorString();
        }
    }

    if (!wrote) {
        // Fallback to Windows WIC (handles TIFF cleanly even without qtimageformats)
        wrote = WicImageDecoder::encode(toSave, tempPath, fmt, quality, &errMsg);
    }

    if (!wrote) {
        QFile::remove(tempPath);
        if (errorOut) {
            *errorOut = errMsg.isEmpty() ? QStringLiteral("写入图像文件失败。") : errMsg;
        }
        return false;
    }

    const QString absTarget = fi.absoluteFilePath();
    if (QFile::exists(absTarget)) {
        const QString backupPath = absTarget + QStringLiteral(".iris_bak");
        QFile::remove(backupPath);
        if (!QFile::rename(absTarget, backupPath)) {
            QFile::remove(tempPath);
            if (errorOut) {
                *errorOut = QStringLiteral("无法替换目标文件，文件可能正被其他程序占用。");
            }
            return false;
        }
        if (!QFile::rename(tempPath, absTarget)) {
            QFile::rename(backupPath, absTarget);
            QFile::remove(tempPath);
            if (errorOut) {
                *errorOut = QStringLiteral("替换目标文件失败，已恢复原文件。");
            }
            return false;
        }
        QFile::remove(backupPath);
    } else {
        if (!QFile::rename(tempPath, absTarget)) {
            QFile::remove(tempPath);
            if (errorOut) {
                *errorOut = QStringLiteral("无法创建目标文件：%1").arg(absTarget);
            }
            return false;
        }
    }

    return true;
}

} // namespace iris
