#pragma once

#include "core/FileStamp.h"

#include <QColor>
#include <QImage>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QVector>
#include <atomic>
#include <cmath>

namespace iris {

struct ColorAdjustments {
    float brightness = 0.0f;   // [-1.0, 1.0]
    float contrast = 0.0f;     // [-1.0, 1.0]
    float saturation = 0.0f;   // [-1.0, 1.0]
    float temperature = 0.0f;  // [-1.0, 1.0]
    bool grayscale = false;
    bool invert = false;

    bool isIdentity() const {
        return std::fabs(brightness) < 1e-4f &&
               std::fabs(contrast) < 1e-4f &&
               std::fabs(saturation) < 1e-4f &&
               std::fabs(temperature) < 1e-4f &&
               !grayscale &&
               !invert;
    }

    bool operator==(const ColorAdjustments& o) const {
        return std::fabs(brightness - o.brightness) < 1e-4f &&
               std::fabs(contrast - o.contrast) < 1e-4f &&
               std::fabs(saturation - o.saturation) < 1e-4f &&
               std::fabs(temperature - o.temperature) < 1e-4f &&
               grayscale == o.grayscale &&
               invert == o.invert;
    }

    bool operator!=(const ColorAdjustments& o) const { return !(*this == o); }
};

enum class AnnotationType {
    None = 0,
    Rectangle,
    Ellipse,
    Arrow,
    Brush,
    Mosaic,
    Text
};

struct AnnotationItem {
    AnnotationType type = AnnotationType::None;
    QRectF rect;
    QPointF startPt;
    QPointF endPt;
    QVector<QPointF> points;
    QColor color = QColor(239, 68, 68);
    int strokeWidth = 5;
    int mosaicBlockSize = 16;
    QString text;
    int fontSize = 28;
};

class ImageProcessor {
public:
    // Multi-core CPU color adjustment (matches GPU GLSL shader math identically)
    static QImage applyColorAdjustments(const QImage& src, const ColorAdjustments& adj,
                                        const std::atomic_bool* canceled = nullptr);

    // Geometry transforms
    static QImage crop(const QImage& src, const QRect& rect);
    static QImage rotate90(const QImage& src, bool clockwise);
    static QImage rotateArbitrary(const QImage& src, double angleDegrees);
    static QImage flip(const QImage& src, bool horizontal, bool vertical);
    static QImage resize(const QImage& src, const QSize& newSize, bool smooth = true);

    // Annotations & pixelation
    static QImage applyAnnotation(const QImage& src, const AnnotationItem& item);
    static void applyMosaicRect(QImage& target, const QRect& region, int blockSize);
    static void applyMosaicStroke(QImage& target, const QVector<QPointF>& points, int brushRadius, int blockSize);

    // Export & format info
    static QStringList supportedExportFormats();
    static QString saveFileDialogFilter();
    static bool saveImage(const QImage& image,
                          const QString& targetPath,
                          const QString& formatOverride = QString(),
                          int quality = 92,
                          QString* errorOut = nullptr,
                          const FileStamp* expectedTarget = nullptr);
};

} // namespace iris
