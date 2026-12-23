#pragma once

#include "core/AppConfig.h"
#include "image/ImageProcessor.h"

#include <QColor>
#include <QImage>
#include <QPointF>
#include <QRectF>
#include <QString>

class QWidget;

namespace iris {

enum class CanvasTool {
    Pan = 0,
    Crop,
    AnnotateRect,
    AnnotateEllipse,
    AnnotateArrow,
    AnnotateBrush,
    AnnotateMosaic,
    AnnotateText,
    MagnifierPicker
};

enum class CropAspect {
    Free = 0,
    Square1x1,
    Ratio4x3,
    Ratio16x9,
    Ratio3x2,
    Original
};

enum class FitMode {
    FitToWindow = 0,
    ActualPixels,
    Custom
};

struct CanvasState {
    QImage image;
    ColorAdjustments colorAdj;
    double zoom = 1.0;
    QPointF panOffset; // Offset from viewport center in logical widget pixels
    FitMode fitMode = FitMode::FitToWindow;
    double previewRotationDeg = 0.0; // Non-destructive live arbitrary rotation preview

    CanvasTool tool = CanvasTool::Pan;
    CropAspect cropAspect = CropAspect::Free;
    QRectF cropRectImg; // In image pixel coordinates

    QColor annotColor = QColor(239, 68, 68);
    int strokeWidth = 5;
    int mosaicBlockSize = 16;
    int fontSize = 28;

    bool darkTheme = true;
    WheelActionMode wheelMode = WheelActionMode::Zoom;
};

// Strategy pattern interface for interchangeable GPU / CPU image renderers
class IImageCanvas {
public:
    virtual ~IImageCanvas() = default;

    virtual QWidget* widget() = 0;
    virtual QString backendName() const = 0;
    virtual bool isHardwareAccelerated() const = 0;
    virtual void onImageUpdated() = 0;
    virtual void onColorAdjustmentsUpdated() = 0;
    virtual void requestRepaint() = 0;
};

} // namespace iris
