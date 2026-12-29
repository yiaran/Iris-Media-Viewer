#pragma once

#include "image/IImageCanvas.h"

#include <QElapsedTimer>
#include <QObject>
#include <QPixmap>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QTimer>

class QKeyEvent;
class QMouseEvent;
class QPainter;
class QWheelEvent;
class QWidget;

namespace iris {

class CanvasInteraction : public QObject {
    Q_OBJECT

public:
    explicit CanvasInteraction(QObject* parent = nullptr);

    CanvasState& state() { return m_state; }
    const CanvasState& state() const { return m_state; }
    bool isInteracting() const { return m_panning || m_zoomAnimating; }

    // Coordinate helpers
    QRectF imageRectOnWidget(const QSize& viewportSize) const;
    QPointF widgetToImage(const QPointF& widgetPos, const QSize& viewportSize) const;
    QPointF imageToWidget(const QPointF& imgPos, const QSize& viewportSize) const;

    // View controls
    void fitToWindow(const QSize& viewportSize);
    void setActualPixels(double deviceRatio, double previewScale);
    void zoomByFactor(double factor, const QPointF& anchorWidgetPos, const QSize& viewportSize);
    void zoomByFactorSmooth(double factor, const QPointF& anchorWidgetPos, const QSize& viewportSize);
    void setZoom(double newZoom, const QPointF& anchorWidgetPos, const QSize& viewportSize);
    void stopZoomAnimation();
    void resetTransientState();

    // Crop controls
    void initDefaultCropRect();
    void setCropAspect(CropAspect aspect);
    QRect currentCropRectPixels() const;
    void confirmCrop();
    void cancelCrop();

    // Event dispatch invoked by active canvas widget
    void handleMousePress(QMouseEvent* e, QWidget* host);
    void handleMouseMove(QMouseEvent* e, QWidget* host);
    void handleMouseRelease(QMouseEvent* e, QWidget* host);
    void handleMouseDoubleClick(QMouseEvent* e, QWidget* host);
    void handleWheel(QWheelEvent* e, QWidget* host);
    void handleLeave(QWidget* host);
    bool handleKeyPress(QKeyEvent* e);

    // Shared overlay painter (crop frame, live annotation preview, pixel magnifier + eyedropper, rotation grid)
    void paintCheckerboard(QPainter& p, const QRectF& targetRect) const;
    void paintOverlays(QPainter& p, const QSize& viewportSize) const;

signals:
    void repaintNeeded();
    void interactionFinished();
    void zoomChanged(double zoom);
    void navigateRequested(int delta);
    void annotationCompleted(const iris::AnnotationItem& item);
    void cropConfirmed(const QRect& rect);
    void cropCancelled();
    void colorPicked(const QColor& color, const QPoint& pixelPos);
    void hoverPixelChanged(const QPoint& pixelPos, const QColor& color, bool valid);
    void doubleClicked();

private:
    enum class CropHandle {
        None, Move, TopLeft, Top, TopRight, Right, BottomRight, Bottom, BottomLeft, Left
    };

    void onZoomAnimTick();
    CropHandle hitTestCropHandle(const QPointF& widgetPos, const QSize& viewportSize) const;
    void updateCropDrag(const QPointF& imgPos);
    double targetAspectRatio() const;
    QColor samplePixelColor(const QPoint& px) const;
    void paintCropOverlay(QPainter& p, const QSize& viewportSize) const;
    void paintLiveAnnotation(QPainter& p, const QSize& viewportSize) const;
    void paintMagnifier(QPainter& p, const QSize& viewportSize) const;
    void paintRotationGuide(QPainter& p, const QSize& viewportSize) const;

    CanvasState m_state;
    double m_pixelRatio = 1.0;

    // Smooth damped zoom animation state
    QTimer m_zoomAnimTimer;
    QElapsedTimer m_zoomAnimClock;
    bool m_zoomAnimating = false;
    double m_targetZoom = 1.0;
    QPointF m_zoomAnchorWidgetPos;
    QPointF m_zoomAnchorImgPos;
    QSize m_zoomViewportSize;

    // Interaction transient states
    bool m_panning = false;
    QPointF m_lastMousePos;

    CropHandle m_activeCropHandle = CropHandle::None;
    QRectF m_cropDragStartRect;
    QPointF m_cropDragStartImgPos;

    bool m_drawingAnnot = false;
    AnnotationItem m_draftAnnot;

    bool m_hoverInside = false;
    QPointF m_hoverWidgetPos;
    QPoint m_hoverImgPixel{-1, -1};
    QColor m_hoverColor;

    mutable QPixmap m_checkerTile;
    mutable bool m_checkerTileDark = true;
};

} // namespace iris
