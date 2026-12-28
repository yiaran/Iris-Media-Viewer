#include "image/ImageViewportWidget.h"

#include "image/CpuImageCanvas.h"
#include "image/GpuImageCanvas.h"

#include <cmath>

namespace iris {

ImageViewportWidget::ImageViewportWidget(RenderEngineMode initialMode, QWidget* parent)
    : QWidget(parent)
    , m_interaction(this) {
    m_layout = new QStackedLayout(this);
    m_layout->setContentsMargins(0, 0, 0, 0);

    connect(&m_interaction, &CanvasInteraction::repaintNeeded, this, [this]() {
        if (m_activeCanvas) m_activeCanvas->requestRepaint();
    });
    connect(&m_interaction, &CanvasInteraction::interactionFinished, this, [this]() {
        if (m_activeCanvas) m_activeCanvas->requestRepaint();
    });
    connect(&m_interaction, &CanvasInteraction::zoomChanged, this, &ImageViewportWidget::zoomChanged);
    connect(&m_interaction, &CanvasInteraction::navigateRequested, this, &ImageViewportWidget::navigateRequested);
    connect(&m_interaction, &CanvasInteraction::annotationCompleted, this, &ImageViewportWidget::annotationCompleted);
    connect(&m_interaction, &CanvasInteraction::cropConfirmed, this, &ImageViewportWidget::cropConfirmed);
    connect(&m_interaction, &CanvasInteraction::cropCancelled, this, &ImageViewportWidget::cropCancelled);
    connect(&m_interaction, &CanvasInteraction::colorPicked, this, &ImageViewportWidget::colorPicked);
    connect(&m_interaction, &CanvasInteraction::hoverPixelChanged, this, &ImageViewportWidget::hoverPixelChanged);
    connect(&m_interaction, &CanvasInteraction::doubleClicked, this, &ImageViewportWidget::doubleClicked);

    setRenderEngineMode(initialMode);
}

void ImageViewportWidget::setRenderEngineMode(RenderEngineMode mode) {
    m_requestedMode = mode;
    if (mode != RenderEngineMode::AutoGpu) {
        m_gpuFailedFallback = false;
    }
    if (mode == RenderEngineMode::AutoGpu) {
        // Smart Hybrid: start with ultra-fast CPU canvas for instant cold-start,
        // and promote to GPU OpenGL+GLSL automatically when entering color/image editing!
        const bool wantGpu = m_autoGpuPromoted && !m_gpuFailedFallback;
        rebuildCanvas(wantGpu);
        return;
    }
    const bool wantGpu = (mode == RenderEngineMode::GpuOpenGL);
    rebuildCanvas(wantGpu);
}

void ImageViewportWidget::activateGpuOnDemandIfAuto() {
    if (m_requestedMode != RenderEngineMode::AutoGpu || m_gpuFailedFallback || m_autoGpuPromoted) {
        return;
    }
    m_autoGpuPromoted = true;
    rebuildCanvas(true);
}

void ImageViewportWidget::rebuildCanvas(bool useGpu) {
    bool hadFocus = false;
    if (m_activeCanvas) {
        QWidget* oldW = m_activeCanvas->widget();
        hadFocus = oldW->hasFocus();
        disconnect(oldW, nullptr, this, nullptr);
        m_layout->removeWidget(oldW);
        oldW->deleteLater();
        m_activeCanvas = nullptr;
    }

    if (useGpu) {
        auto* gpu = new GpuImageCanvas(&m_interaction, this);
        connect(gpu, &GpuImageCanvas::hardwareInitFailed, this, [this](const QString&) {
            m_gpuFailedFallback = true;
            rebuildCanvas(false);
        });
        connect(gpu, &GpuImageCanvas::rendererInfoReady, this, [this](const QString& name) {
            emit renderBackendChanged(name, true);
        });
        connect(gpu, &GpuImageCanvas::imagePainted, this, &ImageViewportWidget::imagePainted);
        m_activeCanvas = gpu;
        m_layout->addWidget(gpu);
        m_layout->setCurrentWidget(gpu);
    } else {
        auto* cpu = new CpuImageCanvas(&m_interaction, this);
        connect(cpu, &CpuImageCanvas::imagePainted, this, &ImageViewportWidget::imagePainted);
        m_activeCanvas = cpu;
        m_layout->addWidget(cpu);
        m_layout->setCurrentWidget(cpu);
    }

    if (hadFocus && m_activeCanvas) {
        m_activeCanvas->widget()->setFocus();
    }

    m_activeCanvas->onImageUpdated();
    m_activeCanvas->onColorAdjustmentsUpdated();
    emit renderBackendChanged(m_activeCanvas->backendName(), m_activeCanvas->isHardwareAccelerated());
}

QString ImageViewportWidget::activeBackendName() const {
    return m_activeCanvas ? m_activeCanvas->backendName() : QStringLiteral("未初始化");
}

bool ImageViewportWidget::isUsingHardwareAcceleration() const {
    return m_activeCanvas && m_activeCanvas->isHardwareAccelerated();
}

void ImageViewportWidget::setImage(const QImage& image, bool resetView, bool refitIfSizeChanged) {
    const QSize prevSize = m_interaction.state().image.size();
    m_interaction.state().image = image;
    if (resetView) {
        m_interaction.state().previewRotationDeg = 0.0;
        m_interaction.fitToWindow(size());
    } else if (refitIfSizeChanged && !prevSize.isEmpty() && !image.isNull() && prevSize != image.size()) {
        m_interaction.fitToWindow(size());
    }
    if (m_interaction.state().tool == CanvasTool::Crop) {
        m_interaction.initDefaultCropRect();
    }
    if (m_activeCanvas) {
        m_activeCanvas->onImageUpdated();
    }
}

void ImageViewportWidget::upgradeImage(const QImage& image) {
    auto& state = m_interaction.state();
    m_interaction.stopZoomAnimation();
    if (state.fitMode == FitMode::Custom && !state.image.isNull() && !image.isNull()) {
        // Pan is measured in viewport pixels. Preserve the displayed width and anchor.
        state.zoom *= double(state.image.width()) / image.width();
        emit zoomChanged(state.zoom);
    }
    setImage(image, state.fitMode == FitMode::FitToWindow);
}

void ImageViewportWidget::setPreviewRotation(double degrees) {
    if (std::fabs(m_interaction.state().previewRotationDeg - degrees) < 1e-4) {
        return;
    }
    m_interaction.state().previewRotationDeg = degrees;
    if (m_activeCanvas) {
        m_activeCanvas->requestRepaint();
    }
}

void ImageViewportWidget::setColorAdjustments(const ColorAdjustments& adj) {
    if (m_interaction.state().colorAdj.isIdentity() && adj.isIdentity()) return;
    m_interaction.state().colorAdj = adj;
    if (m_activeCanvas) {
        m_activeCanvas->onColorAdjustmentsUpdated();
    }
}

void ImageViewportWidget::setDarkTheme(bool dark) {
    m_interaction.state().darkTheme = dark;
    if (m_activeCanvas) {
        m_activeCanvas->requestRepaint();
    }
}

void ImageViewportWidget::setWheelActionMode(WheelActionMode mode) {
    m_interaction.state().wheelMode = mode;
}

void ImageViewportWidget::setTool(CanvasTool tool) {
    if (m_interaction.state().tool == tool && tool != CanvasTool::Crop) return;
    m_interaction.state().tool = tool;
    if (tool == CanvasTool::Crop) {
        m_interaction.initDefaultCropRect();
    }
    if (m_activeCanvas) {
        m_activeCanvas->requestRepaint();
    }
}

void ImageViewportWidget::setCropAspect(CropAspect aspect) {
    m_interaction.setCropAspect(aspect);
}

void ImageViewportWidget::setAnnotationStyle(const QColor& color,
                                             int strokeWidth,
                                             int mosaicBlockSize,
                                             int fontSize) {
    auto& st = m_interaction.state();
    st.annotColor = color;
    st.strokeWidth = strokeWidth;
    st.mosaicBlockSize = mosaicBlockSize;
    st.fontSize = fontSize;
}

void ImageViewportWidget::fitToWindow() {
    m_interaction.fitToWindow(size());
}

void ImageViewportWidget::setActualPixels() {
    m_interaction.setActualPixels();
}

void ImageViewportWidget::zoomIn() {
    m_interaction.zoomByFactorSmooth(1.25, QPointF(width() * 0.5, height() * 0.5), size());
}

void ImageViewportWidget::zoomOut() {
    m_interaction.zoomByFactorSmooth(0.8, QPointF(width() * 0.5, height() * 0.5), size());
}

} // namespace iris
