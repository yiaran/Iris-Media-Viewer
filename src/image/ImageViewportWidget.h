#pragma once

#include "core/AppConfig.h"
#include "image/CanvasInteraction.h"
#include "image/IImageCanvas.h"

#include <QStackedLayout>
#include <QWidget>

namespace iris {

class CpuImageCanvas;
class GpuImageCanvas;

// Facade hosting interchangeable GPU / CPU image rendering strategies seamlessly at runtime
class ImageViewportWidget : public QWidget {
    Q_OBJECT

public:
    explicit ImageViewportWidget(RenderEngineMode initialMode, QWidget* parent = nullptr);

    void setRenderEngineMode(RenderEngineMode mode);
    void activateGpuOnDemandIfAuto();
    RenderEngineMode renderEngineMode() const { return m_requestedMode; }
    QString activeBackendName() const;
    bool isUsingHardwareAcceleration() const;

    void setImage(const QImage& image, bool resetView = true, bool refitIfSizeChanged = false);
    void resetInteraction() { m_interaction.resetTransientState(); }
    void upgradeImage(const QImage& image);
    void setColorAdjustments(const ColorAdjustments& adj);
    void setPreviewRotation(double degrees);
    double previewRotation() const { return m_interaction.state().previewRotationDeg; }
    void setDarkTheme(bool dark);
    void setWheelActionMode(WheelActionMode mode);

    void setTool(CanvasTool tool);
    CanvasTool tool() const { return m_interaction.state().tool; }
    void setCropAspect(CropAspect aspect);
    void confirmCrop() { m_interaction.confirmCrop(); }
    void cancelCrop() { m_interaction.cancelCrop(); }

    void setAnnotationStyle(const QColor& color, int strokeWidth, int mosaicBlockSize, int fontSize);

    void fitToWindow();
    void setActualPixels();
    void zoomIn();
    void zoomOut();
    double currentZoom() const { return m_interaction.state().zoom; }
    FitMode currentFitMode() const { return m_interaction.state().fitMode; }

signals:
    void imagePainted();
    void zoomChanged(double zoom);
    void navigateRequested(int delta);
    void annotationCompleted(const iris::AnnotationItem& item);
    void cropConfirmed(const QRect& rect);
    void cropCancelled();
    void colorPicked(const QColor& color, const QPoint& pixelPos);
    void hoverPixelChanged(const QPoint& pixelPos, const QColor& color, bool valid);
    void doubleClicked();
    void renderBackendChanged(const QString& backendName, bool hardware);

private:
    void rebuildCanvas(bool useGpu);

    CanvasInteraction m_interaction;
    QStackedLayout* m_layout = nullptr;
    IImageCanvas* m_activeCanvas = nullptr;
    RenderEngineMode m_requestedMode = RenderEngineMode::AutoGpu;
    bool m_gpuFailedFallback = false;
    bool m_autoGpuPromoted = false;
};

} // namespace iris
