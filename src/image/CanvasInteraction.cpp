#include "image/CanvasInteraction.h"

#include <QCursor>
#include <QFontMetrics>
#include <QInputDialog>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QWheelEvent>
#include <QWidget>
#include <algorithm>
#include <cmath>

namespace iris {

namespace {
constexpr double kMinZoom = 0.05;
constexpr double kMaxZoom = 32.0;
constexpr double kHandleRadius = 7.0;
} // namespace

CanvasInteraction::CanvasInteraction(QObject* parent)
    : QObject(parent) {
    m_zoomAnimTimer.setTimerType(Qt::PreciseTimer);
    m_zoomAnimTimer.setInterval(8);
    connect(&m_zoomAnimTimer, &QTimer::timeout, this, &CanvasInteraction::onZoomAnimTick);
}

QRectF CanvasInteraction::imageRectOnWidget(const QSize& viewportSize) const {
    if (m_state.image.isNull() || viewportSize.isEmpty()) {
        return {};
    }
    const double w = m_state.image.width() * m_state.zoom;
    const double h = m_state.image.height() * m_state.zoom;
    const double cx = viewportSize.width() * 0.5 + m_state.panOffset.x();
    const double cy = viewportSize.height() * 0.5 + m_state.panOffset.y();
    if (m_state.fitMode == FitMode::ActualPixels) {
        // Align pixel edges even when the viewport and image have different parity.
        return QRectF(std::round((cx - w * 0.5) * m_pixelRatio) / m_pixelRatio,
                      std::round((cy - h * 0.5) * m_pixelRatio) / m_pixelRatio, w, h);
    }
    return QRectF(cx - w * 0.5, cy - h * 0.5, w, h);
}

QPointF CanvasInteraction::widgetToImage(const QPointF& widgetPos, const QSize& viewportSize) const {
    const QRectF r = imageRectOnWidget(viewportSize);
    if (r.isEmpty() || m_state.zoom <= 0.0) {
        return {};
    }
    return QPointF((widgetPos.x() - r.left()) / m_state.zoom,
                   (widgetPos.y() - r.top()) / m_state.zoom);
}

QPointF CanvasInteraction::imageToWidget(const QPointF& imgPos, const QSize& viewportSize) const {
    const QRectF r = imageRectOnWidget(viewportSize);
    return QPointF(r.left() + imgPos.x() * m_state.zoom,
                   r.top() + imgPos.y() * m_state.zoom);
}

void CanvasInteraction::fitToWindow(const QSize& viewportSize) {
    stopZoomAnimation();
    m_state.fitMode = FitMode::FitToWindow;
    m_state.panOffset = QPointF(0.0, 0.0);
    if (m_state.image.isNull() || viewportSize.isEmpty()) {
        m_state.zoom = 1.0;
        emit zoomChanged(m_state.zoom);
        emit repaintNeeded();
        return;
    }

    const double pad = 16.0;
    const double availW = std::max(32.0, viewportSize.width() - pad);
    const double availH = std::max(32.0, viewportSize.height() - pad);
    const double sx = availW / static_cast<double>(m_state.image.width());
    const double sy = availH / static_cast<double>(m_state.image.height());
    m_state.zoom = std::clamp(std::min(sx, sy), kMinZoom, kMaxZoom);
    emit zoomChanged(m_state.zoom);
    emit repaintNeeded();
}

void CanvasInteraction::setActualPixels(double deviceRatio, double previewScale) {
    stopZoomAnimation();
    m_state.fitMode = FitMode::ActualPixels;
    m_pixelRatio = std::max(1.0, deviceRatio);
    m_state.zoom = previewScale / m_pixelRatio;
    m_state.panOffset = QPointF(0.0, 0.0);
    emit zoomChanged(m_state.zoom);
    emit repaintNeeded();
}

void CanvasInteraction::zoomByFactor(double factor, const QPointF& anchorWidgetPos, const QSize& viewportSize) {
    setZoom(m_state.zoom * factor, anchorWidgetPos, viewportSize);
}

void CanvasInteraction::resetTransientState() {
    stopZoomAnimation();
    m_panning = false;
    m_activeCropHandle = CropHandle::None;
    m_drawingAnnot = false;
    m_draftAnnot = {};
    m_hoverInside = false;
    m_hoverImgPixel = {-1, -1};
}

void CanvasInteraction::stopZoomAnimation() {
    if (m_zoomAnimating) {
        m_zoomAnimTimer.stop();
        m_zoomAnimating = false;
        emit interactionFinished();
    }
}

void CanvasInteraction::zoomByFactorSmooth(double factor, const QPointF& anchorWidgetPos, const QSize& viewportSize) {
    if (m_state.image.isNull() || viewportSize.isEmpty()) {
        return;
    }
    const double baseZoom = m_zoomAnimating ? m_targetZoom : m_state.zoom;
    const double nextTarget = std::clamp(baseZoom * factor, kMinZoom, kMaxZoom);
    if (std::fabs(nextTarget - m_state.zoom) < 1e-5 && !m_zoomAnimating) {
        return;
    }

    // Re-anchor strictly to the image pixel currently beneath the mouse cursor (zero drift!)
    m_zoomAnchorWidgetPos = anchorWidgetPos;
    m_zoomAnchorImgPos = widgetToImage(anchorWidgetPos, viewportSize);
    m_zoomViewportSize = viewportSize;
    m_targetZoom = nextTarget;

    if (!m_zoomAnimating) {
        m_zoomAnimating = true;
        m_zoomAnimClock.start();
        m_zoomAnimTimer.start();
    }
    onZoomAnimTick();
}

void CanvasInteraction::onZoomAnimTick() {
    if (!m_zoomAnimating || m_state.image.isNull() || m_zoomViewportSize.isEmpty()) {
        stopZoomAnimation();
        return;
    }

    const qint64 elapsedNs = m_zoomAnimClock.nsecsElapsed();
    m_zoomAnimClock.restart();
    const double dt = std::clamp(static_cast<double>(elapsedNs) * 1e-9, 0.004, 0.05);
    const double alpha = 1.0 - std::exp(-dt * 22.0);

    const double logCur = std::log(std::max(kMinZoom, m_state.zoom));
    const double logTarget = std::log(std::max(kMinZoom, m_targetZoom));
    double nextZoom = std::exp(logCur + (logTarget - logCur) * alpha);

    bool settled = false;
    if (std::fabs(nextZoom - m_targetZoom) / std::max(0.01, m_targetZoom) < 0.0025) {
        nextZoom = m_targetZoom;
        settled = true;
    }

    m_state.zoom = std::clamp(nextZoom, kMinZoom, kMaxZoom);
    m_state.fitMode = FitMode::Custom;

    const double newW = m_state.image.width() * m_state.zoom;
    const double newH = m_state.image.height() * m_state.zoom;
    const double targetLeft = m_zoomAnchorWidgetPos.x() - m_zoomAnchorImgPos.x() * m_state.zoom;
    const double targetTop = m_zoomAnchorWidgetPos.y() - m_zoomAnchorImgPos.y() * m_state.zoom;
    const double cx = targetLeft + newW * 0.5;
    const double cy = targetTop + newH * 0.5;

    m_state.panOffset = QPointF(cx - m_zoomViewportSize.width() * 0.5,
                                cy - m_zoomViewportSize.height() * 0.5);

    emit zoomChanged(m_state.zoom);
    emit repaintNeeded();

    if (settled) {
        m_zoomAnimTimer.stop();
        m_zoomAnimating = false;
        emit interactionFinished();
    }
}

void CanvasInteraction::setZoom(double newZoom, const QPointF& anchorWidgetPos, const QSize& viewportSize) {
    stopZoomAnimation();
    if (m_state.image.isNull()) {
        return;
    }
    const double clamped = std::clamp(newZoom, kMinZoom, kMaxZoom);
    if (std::fabs(clamped - m_state.zoom) < 1e-6) {
        return;
    }

    // Keep the image point under anchorWidgetPos stationary during zoom
    const QPointF imgPt = widgetToImage(anchorWidgetPos, viewportSize);
    m_state.zoom = clamped;
    m_state.fitMode = FitMode::Custom;

    const double newW = m_state.image.width() * m_state.zoom;
    const double newH = m_state.image.height() * m_state.zoom;
    const double targetLeft = anchorWidgetPos.x() - imgPt.x() * m_state.zoom;
    const double targetTop = anchorWidgetPos.y() - imgPt.y() * m_state.zoom;
    const double cx = targetLeft + newW * 0.5;
    const double cy = targetTop + newH * 0.5;

    m_state.panOffset = QPointF(cx - viewportSize.width() * 0.5,
                                cy - viewportSize.height() * 0.5);

    emit zoomChanged(m_state.zoom);
    emit repaintNeeded();
}

double CanvasInteraction::targetAspectRatio() const {
    switch (m_state.cropAspect) {
    case CropAspect::Free:
        return 0.0;
    case CropAspect::Square1x1:
        return 1.0;
    case CropAspect::Ratio4x3:
        return 4.0 / 3.0;
    case CropAspect::Ratio16x9:
        return 16.0 / 9.0;
    case CropAspect::Ratio3x2:
        return 3.0 / 2.0;
    case CropAspect::Original:
        if (!m_state.image.isNull() && m_state.image.height() > 0) {
            return static_cast<double>(m_state.image.width()) / static_cast<double>(m_state.image.height());
        }
        return 0.0;
    }
    return 0.0;
}

void CanvasInteraction::initDefaultCropRect() {
    if (m_state.image.isNull()) {
        m_state.cropRectImg = QRectF();
        return;
    }
    const double w = m_state.image.width();
    const double h = m_state.image.height();
    double cw = w * 0.8;
    double ch = h * 0.8;

    const double ratio = targetAspectRatio();
    if (ratio > 0.0) {
        if (cw / ch > ratio) {
            cw = ch * ratio;
        } else {
            ch = cw / ratio;
        }
    }
    m_state.cropRectImg = QRectF((w - cw) * 0.5, (h - ch) * 0.5, cw, ch);
    emit repaintNeeded();
}

void CanvasInteraction::setCropAspect(CropAspect aspect) {
    m_state.cropAspect = aspect;
    if (m_state.tool == CanvasTool::Crop && !m_state.image.isNull()) {
        const double ratio = targetAspectRatio();
        if (ratio > 0.0) {
            QRectF r = m_state.cropRectImg.isValid() ? m_state.cropRectImg
                                                     : QRectF(0, 0, m_state.image.width(), m_state.image.height());
            const QPointF c = r.center();
            double w = r.width();
            double h = w / ratio;
            if (h > m_state.image.height()) {
                h = m_state.image.height();
                w = h * ratio;
            }
            if (w > m_state.image.width()) {
                w = m_state.image.width();
                h = w / ratio;
            }
            double x = std::clamp(c.x() - w * 0.5, 0.0, std::max(0.0, m_state.image.width() - w));
            double y = std::clamp(c.y() - h * 0.5, 0.0, std::max(0.0, m_state.image.height() - h));
            m_state.cropRectImg = QRectF(x, y, w, h);
        }
        emit repaintNeeded();
    }
}

QRect CanvasInteraction::currentCropRectPixels() const {
    if (m_state.image.isNull() || m_state.cropRectImg.isEmpty()) {
        return {};
    }
    return m_state.cropRectImg.normalized().toAlignedRect().intersected(m_state.image.rect());
}

void CanvasInteraction::confirmCrop() {
    const QRect r = currentCropRectPixels();
    if (!r.isEmpty()) {
        emit cropConfirmed(r);
    }
}

void CanvasInteraction::cancelCrop() {
    m_state.cropRectImg = QRectF();
    emit cropCancelled();
    emit repaintNeeded();
}

CanvasInteraction::CropHandle CanvasInteraction::hitTestCropHandle(const QPointF& widgetPos,
                                                                   const QSize& viewportSize) const {
    if (m_state.cropRectImg.isEmpty()) {
        return CropHandle::None;
    }
    const QPointF tl = imageToWidget(m_state.cropRectImg.topLeft(), viewportSize);
    const QPointF br = imageToWidget(m_state.cropRectImg.bottomRight(), viewportSize);
    const QRectF r(tl, br);
    const double hit = 12.0;

    auto nearPt = [&](const QPointF& p) {
        return std::hypot(widgetPos.x() - p.x(), widgetPos.y() - p.y()) <= hit;
    };

    if (nearPt(r.topLeft())) return CropHandle::TopLeft;
    if (nearPt(r.topRight())) return CropHandle::TopRight;
    if (nearPt(r.bottomLeft())) return CropHandle::BottomLeft;
    if (nearPt(r.bottomRight())) return CropHandle::BottomRight;
    if (nearPt(QPointF(r.center().x(), r.top()))) return CropHandle::Top;
    if (nearPt(QPointF(r.center().x(), r.bottom()))) return CropHandle::Bottom;
    if (nearPt(QPointF(r.left(), r.center().y()))) return CropHandle::Left;
    if (nearPt(QPointF(r.right(), r.center().y()))) return CropHandle::Right;
    if (r.contains(widgetPos)) return CropHandle::Move;
    return CropHandle::None;
}

void CanvasInteraction::updateCropDrag(const QPointF& imgPos) {
    const double imgW = m_state.image.width();
    const double imgH = m_state.image.height();
    const QPointF clamped(std::clamp(imgPos.x(), 0.0, imgW), std::clamp(imgPos.y(), 0.0, imgH));
    QRectF r = m_cropDragStartRect;
    constexpr double kMinSize = 16.0;

    if (m_activeCropHandle == CropHandle::Move) {
        const QPointF delta = clamped - m_cropDragStartImgPos;
        double nx = std::clamp(r.left() + delta.x(), 0.0, std::max(0.0, imgW - r.width()));
        double ny = std::clamp(r.top() + delta.y(), 0.0, std::max(0.0, imgH - r.height()));
        m_state.cropRectImg = QRectF(nx, ny, r.width(), r.height());
        return;
    }

    double left = r.left();
    double right = r.right();
    double top = r.top();
    double bottom = r.bottom();

    switch (m_activeCropHandle) {
    case CropHandle::TopLeft:
        left = std::min(clamped.x(), right - kMinSize);
        top = std::min(clamped.y(), bottom - kMinSize);
        break;
    case CropHandle::Top:
        top = std::min(clamped.y(), bottom - kMinSize);
        break;
    case CropHandle::TopRight:
        right = std::max(clamped.x(), left + kMinSize);
        top = std::min(clamped.y(), bottom - kMinSize);
        break;
    case CropHandle::Right:
        right = std::max(clamped.x(), left + kMinSize);
        break;
    case CropHandle::BottomRight:
        right = std::max(clamped.x(), left + kMinSize);
        bottom = std::max(clamped.y(), top + kMinSize);
        break;
    case CropHandle::Bottom:
        bottom = std::max(clamped.y(), top + kMinSize);
        break;
    case CropHandle::BottomLeft:
        left = std::min(clamped.x(), right - kMinSize);
        bottom = std::max(clamped.y(), top + kMinSize);
        break;
    case CropHandle::Left:
        left = std::min(clamped.x(), right - kMinSize);
        break;
    default:
        break;
    }

    const double ratio = targetAspectRatio();
    if (ratio > 0.0) {
        double w = right - left;
        double h = bottom - top;
        if (m_activeCropHandle == CropHandle::Top || m_activeCropHandle == CropHandle::Bottom) {
            w = h * ratio;
            if (w > imgW) {
                w = imgW;
                h = w / ratio;
                if (m_activeCropHandle == CropHandle::Top) {
                    top = bottom - h;
                } else {
                    bottom = top + h;
                }
            }
            const double cx = r.center().x();
            left = std::clamp(cx - w * 0.5, 0.0, std::max(0.0, imgW - w));
            right = left + w;
        } else {
            h = w / ratio;
            if (m_activeCropHandle == CropHandle::TopLeft || m_activeCropHandle == CropHandle::TopRight) {
                top = bottom - h;
                if (top < 0.0) {
                    top = 0.0;
                    h = bottom;
                    w = h * ratio;
                    if (m_activeCropHandle == CropHandle::TopLeft) left = right - w;
                    else right = left + w;
                }
            } else {
                bottom = top + h;
                if (bottom > imgH) {
                    bottom = imgH;
                    h = bottom - top;
                    w = h * ratio;
                    if (m_activeCropHandle == CropHandle::BottomLeft || m_activeCropHandle == CropHandle::Left) {
                        left = right - w;
                    } else {
                        right = left + w;
                    }
                }
            }
        }
    }

    m_state.cropRectImg = QRectF(QPointF(std::clamp(left, 0.0, imgW), std::clamp(top, 0.0, imgH)),
                                 QPointF(std::clamp(right, 0.0, imgW), std::clamp(bottom, 0.0, imgH))).normalized();
}

QColor CanvasInteraction::samplePixelColor(const QPoint& px) const {
    if (m_state.image.isNull() || !m_state.image.rect().contains(px)) {
        return {};
    }
    const QColor c = m_state.image.pixelColor(px);
    if (m_state.colorAdj.isIdentity()) {
        return c;
    }
    // Apply identical color adjustment math to the sampled pixel so eyedropper matches screen
    QImage single(1, 1, QImage::Format_ARGB32);
    single.setPixelColor(0, 0, c);
    return ImageProcessor::applyColorAdjustments(single, m_state.colorAdj).pixelColor(0, 0);
}

void CanvasInteraction::handleMousePress(QMouseEvent* e, QWidget* host) {
    if (m_state.image.isNull() || !host) {
        return;
    }
    const QSize vp = host->size();
    const QPointF pos = e->position();

    // Middle button always pans regardless of active tool
    if (e->button() == Qt::MiddleButton ||
        (e->button() == Qt::LeftButton && m_state.tool == CanvasTool::Pan)) {
        stopZoomAnimation();
        m_panning = true;
        m_lastMousePos = pos;
        host->setCursor(Qt::ClosedHandCursor);
        return;
    }

    if (e->button() != Qt::LeftButton) {
        return;
    }

    const QPointF imgPos = widgetToImage(pos, vp);

    if (m_state.tool == CanvasTool::MagnifierPicker) {
        const QPoint px(static_cast<int>(std::floor(imgPos.x())), static_cast<int>(std::floor(imgPos.y())));
        if (m_state.image.rect().contains(px)) {
            emit colorPicked(samplePixelColor(px), px);
        }
        return;
    }

    if (m_state.tool == CanvasTool::Crop) {
        m_activeCropHandle = hitTestCropHandle(pos, vp);
        if (m_activeCropHandle == CropHandle::None) {
            // Start a fresh drag selection
            const QPointF clamped(std::clamp(imgPos.x(), 0.0, static_cast<double>(m_state.image.width())),
                                  std::clamp(imgPos.y(), 0.0, static_cast<double>(m_state.image.height())));
            m_state.cropRectImg = QRectF(clamped, QSizeF(1, 1));
            m_activeCropHandle = CropHandle::BottomRight;
        }
        m_cropDragStartRect = m_state.cropRectImg;
        m_cropDragStartImgPos = imgPos;
        emit repaintNeeded();
        return;
    }

    if (m_state.tool == CanvasTool::AnnotateText) {
        if (!QRectF(m_state.image.rect()).contains(imgPos)) {
            return;
        }
        bool ok = false;
        const QString text = QInputDialog::getText(
            host,
            QStringLiteral("添加文字标注"),
            QStringLiteral("请输入标注文字："),
            QLineEdit::Normal,
            QString(),
            &ok);
        if (ok && !text.trimmed().isEmpty()) {
            AnnotationItem item;
            item.type = AnnotationType::Text;
            item.startPt = imgPos;
            item.color = m_state.annotColor;
            item.fontSize = m_state.fontSize;
            item.text = text.trimmed();
            emit annotationCompleted(item);
        }
        return;
    }

    // Interactive shape / brush / mosaic annotations
    m_drawingAnnot = true;
    m_draftAnnot = AnnotationItem{};
    m_draftAnnot.color = m_state.annotColor;
    m_draftAnnot.strokeWidth = m_state.strokeWidth;
    m_draftAnnot.mosaicBlockSize = m_state.mosaicBlockSize;
    m_draftAnnot.startPt = imgPos;
    m_draftAnnot.endPt = imgPos;
    m_draftAnnot.rect = QRectF(imgPos, imgPos);

    switch (m_state.tool) {
    case CanvasTool::AnnotateRect:
        m_draftAnnot.type = AnnotationType::Rectangle;
        break;
    case CanvasTool::AnnotateEllipse:
        m_draftAnnot.type = AnnotationType::Ellipse;
        break;
    case CanvasTool::AnnotateArrow:
        m_draftAnnot.type = AnnotationType::Arrow;
        break;
    case CanvasTool::AnnotateBrush:
        m_draftAnnot.type = AnnotationType::Brush;
        m_draftAnnot.points.append(imgPos);
        break;
    case CanvasTool::AnnotateMosaic:
        m_draftAnnot.type = AnnotationType::Mosaic;
        // Match the minimum eight-pixel stroke shown by the preview when zoomed out.
        m_draftAnnot.strokeWidth = std::max(m_draftAnnot.strokeWidth,
            int(std::ceil(4.0 / (3.0 * std::max(m_state.zoom, 0.001)))));
        m_draftAnnot.points.append(imgPos);
        break;
    default:
        m_drawingAnnot = false;
        break;
    }
    emit repaintNeeded();
}

void CanvasInteraction::handleMouseMove(QMouseEvent* e, QWidget* host) {
    if (m_state.image.isNull() || !host) {
        return;
    }
    const QSize vp = host->size();
    const QPointF pos = e->position();

    m_hoverInside = true;
    m_hoverWidgetPos = pos;

    const QPointF imgPos = widgetToImage(pos, vp);
    const QPoint px(static_cast<int>(std::floor(imgPos.x())), static_cast<int>(std::floor(imgPos.y())));
    if (m_state.image.rect().contains(px)) {
        if (px != m_hoverImgPixel) {
            m_hoverImgPixel = px;
            m_hoverColor = samplePixelColor(px);
            emit hoverPixelChanged(px, m_hoverColor, true);
        }
    } else if (m_hoverImgPixel.x() >= 0) {
        m_hoverImgPixel = QPoint(-1, -1);
        emit hoverPixelChanged(m_hoverImgPixel, QColor(), false);
    }

    if (m_panning) {
        const QPointF delta = pos - m_lastMousePos;
        m_lastMousePos = pos;
        m_state.panOffset += delta;
        m_state.fitMode = FitMode::Custom;
        emit repaintNeeded();
        return;
    }

    if (m_state.tool == CanvasTool::Crop && m_activeCropHandle != CropHandle::None) {
        updateCropDrag(imgPos);
        emit repaintNeeded();
        return;
    }

    if (m_drawingAnnot) {
        m_draftAnnot.endPt = imgPos;
        m_draftAnnot.rect = QRectF(m_draftAnnot.startPt, imgPos).normalized();
        if (m_draftAnnot.type == AnnotationType::Brush || m_draftAnnot.type == AnnotationType::Mosaic) {
            if (m_draftAnnot.points.isEmpty() ||
                std::hypot(imgPos.x() - m_draftAnnot.points.last().x(),
                           imgPos.y() - m_draftAnnot.points.last().y()) >= 1.5) {
                m_draftAnnot.points.append(imgPos);
            }
        }
        emit repaintNeeded();
        return;
    }

    // Update hover cursor for UX polish
    if (m_state.tool == CanvasTool::Crop) {
        switch (hitTestCropHandle(pos, vp)) {
        case CropHandle::TopLeft:
        case CropHandle::BottomRight:
            host->setCursor(Qt::SizeFDiagCursor);
            break;
        case CropHandle::TopRight:
        case CropHandle::BottomLeft:
            host->setCursor(Qt::SizeBDiagCursor);
            break;
        case CropHandle::Top:
        case CropHandle::Bottom:
            host->setCursor(Qt::SizeVerCursor);
            break;
        case CropHandle::Left:
        case CropHandle::Right:
            host->setCursor(Qt::SizeHorCursor);
            break;
        case CropHandle::Move:
            host->setCursor(Qt::SizeAllCursor);
            break;
        default:
            host->setCursor(Qt::CrossCursor);
            break;
        }
    } else if (m_state.tool == CanvasTool::MagnifierPicker) {
        host->setCursor(Qt::CrossCursor);
        emit repaintNeeded();
    } else if (m_state.tool == CanvasTool::Pan) {
        host->setCursor(Qt::OpenHandCursor);
    } else {
        host->setCursor(Qt::CrossCursor);
    }
}

void CanvasInteraction::handleMouseRelease(QMouseEvent* e, QWidget* host) {
    if (m_panning && (e->button() == Qt::LeftButton || e->button() == Qt::MiddleButton)) {
        m_panning = false;
        if (host) {
            host->setCursor(m_state.tool == CanvasTool::Pan ? Qt::OpenHandCursor : Qt::CrossCursor);
        }
        emit interactionFinished();
        return;
    }

    if (m_state.tool == CanvasTool::Crop && m_activeCropHandle != CropHandle::None) {
        m_activeCropHandle = CropHandle::None;
        emit repaintNeeded();
        return;
    }

    if (m_drawingAnnot && e->button() == Qt::LeftButton) {
        m_drawingAnnot = false;
        if (host && (m_draftAnnot.type == AnnotationType::Brush || m_draftAnnot.type == AnnotationType::Mosaic)) {
            const QPointF end = widgetToImage(e->position(), host->size());
            if (m_draftAnnot.points.isEmpty() || end != m_draftAnnot.points.last()) m_draftAnnot.points.append(end);
        }
        const bool meaningful =
            (m_draftAnnot.type == AnnotationType::Brush || m_draftAnnot.type == AnnotationType::Mosaic)
                ? !m_draftAnnot.points.isEmpty()
                : (std::hypot(m_draftAnnot.endPt.x() - m_draftAnnot.startPt.x(),
                              m_draftAnnot.endPt.y() - m_draftAnnot.startPt.y()) >= 3.0);
        if (meaningful) {
            emit annotationCompleted(m_draftAnnot);
        }
        m_draftAnnot = AnnotationItem{};
        emit repaintNeeded();
    }
}

void CanvasInteraction::handleMouseDoubleClick(QMouseEvent* e, QWidget* host) {
    if (e->button() != Qt::LeftButton) {
        return;
    }
    if (m_state.tool == CanvasTool::Crop) {
        confirmCrop();
        return;
    }
    if (m_state.tool == CanvasTool::Pan) {
        emit doubleClicked();
    }
    Q_UNUSED(host);
}

void CanvasInteraction::handleWheel(QWheelEvent* e, QWidget* host) {
    if (!host) {
        return;
    }
    const int deltaY = e->angleDelta().y();
    if (deltaY == 0) {
        return;
    }

    const bool ctrlHeld = (e->modifiers() & Qt::ControlModifier) != 0;
    const bool shouldZoom = (m_state.wheelMode == WheelActionMode::Zoom) ? !ctrlHeld : ctrlHeld;

    if (shouldZoom) {
        const double steps = static_cast<double>(deltaY) / 120.0;
        const double factor = std::pow(1.18, steps);
        zoomByFactorSmooth(factor, e->position(), host->size());
    } else {
        emit navigateRequested(deltaY > 0 ? -1 : 1);
    }
    e->accept();
}

void CanvasInteraction::handleLeave(QWidget* host) {
    Q_UNUSED(host);
    m_hoverInside = false;
    if (m_hoverImgPixel.x() >= 0) {
        m_hoverImgPixel = QPoint(-1, -1);
        emit hoverPixelChanged(m_hoverImgPixel, QColor(), false);
    }
    if (m_state.tool == CanvasTool::MagnifierPicker) {
        emit repaintNeeded();
    }
}

bool CanvasInteraction::handleKeyPress(QKeyEvent* e) {
    if (m_state.tool == CanvasTool::Crop) {
        if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
            confirmCrop();
            return true;
        }
        if (e->key() == Qt::Key_Escape) {
            cancelCrop();
            return true;
        }
    }
    return false;
}

void CanvasInteraction::paintCheckerboard(QPainter& p, const QRectF& targetRect) const {
    if (!m_state.image.hasAlphaChannel() || targetRect.isEmpty()) {
        return;
    }
    constexpr int kTile = 12;
    if (m_checkerTile.isNull() || m_checkerTileDark != m_state.darkTheme) {
        m_checkerTileDark = m_state.darkTheme;
        m_checkerTile = QPixmap(kTile * 2, kTile * 2);
        const QColor c1 = m_state.darkTheme ? QColor(42, 46, 54) : QColor(226, 232, 240);
        const QColor c2 = m_state.darkTheme ? QColor(56, 61, 72) : QColor(248, 250, 252);
        QPainter tp(&m_checkerTile);
        tp.fillRect(0, 0, kTile * 2, kTile * 2, c1);
        tp.fillRect(0, 0, kTile, kTile, c2);
        tp.fillRect(kTile, kTile, kTile, kTile, c2);
    }
    p.save();
    p.setClipRect(targetRect);
    p.drawTiledPixmap(targetRect, m_checkerTile);
    p.restore();
}

void CanvasInteraction::paintOverlays(QPainter& p, const QSize& viewportSize) const {
    if (m_state.image.isNull()) {
        return;
    }
    if (std::fabs(m_state.previewRotationDeg) >= 0.05) {
        paintRotationGuide(p, viewportSize);
    }
    if (m_state.tool == CanvasTool::Crop && !m_state.cropRectImg.isEmpty()) {
        paintCropOverlay(p, viewportSize);
    }
    if (m_drawingAnnot && m_draftAnnot.type != AnnotationType::None) {
        paintLiveAnnotation(p, viewportSize);
    }
    if (m_state.tool == CanvasTool::MagnifierPicker && m_hoverInside && m_hoverImgPixel.x() >= 0) {
        paintMagnifier(p, viewportSize);
    }
}

void CanvasInteraction::paintRotationGuide(QPainter& p, const QSize& viewportSize) const {
    p.save();
    const QRectF imgW = imageRectOnWidget(viewportSize);
    const QRectF area = imgW.intersected(QRectF(0, 0, viewportSize.width(), viewportSize.height()));
    if (!area.isEmpty()) {
        p.setPen(QPen(QColor(255, 255, 255, 88), 1.0, Qt::DashLine));
        constexpr int kDivs = 6;
        for (int i = 1; i < kDivs; ++i) {
            const double x = area.left() + area.width() * i / kDivs;
            const double y = area.top() + area.height() * i / kDivs;
            p.drawLine(QPointF(x, area.top()), QPointF(x, area.bottom()));
            p.drawLine(QPointF(area.left(), y), QPointF(area.right(), y));
        }
        // Center horizon crosshair
        p.setPen(QPen(QColor(59, 130, 246, 175), 1.2));
        p.drawLine(QPointF(area.left(), area.center().y()), QPointF(area.right(), area.center().y()));
        p.drawLine(QPointF(area.center().x(), area.top()), QPointF(area.center().x(), area.bottom()));
    }

    // Floating angle badge at top center
    const QString label = QStringLiteral("旋转预览 %1%2°")
                              .arg(m_state.previewRotationDeg > 0.0 ? QStringLiteral("+") : QString())
                              .arg(m_state.previewRotationDeg, 0, 'f', 1);
    QFont font(QStringLiteral("Microsoft YaHei UI"), 10, QFont::DemiBold);
    p.setFont(font);
    const QFontMetrics fm(font);
    const QRect tr = fm.boundingRect(label).adjusted(-12, -5, 12, 5);
    const QRectF pill((viewportSize.width() - tr.width()) * 0.5, 16.0, tr.width(), tr.height());
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(QColor(59, 130, 246, 200), 1.2));
    p.setBrush(QColor(15, 23, 42, 224));
    p.drawRoundedRect(pill, 8, 8);
    p.setPen(Qt::white);
    p.drawText(pill, Qt::AlignCenter, label);
    p.restore();
}

void CanvasInteraction::paintCropOverlay(QPainter& p, const QSize& viewportSize) const {
    const QRectF imgW = imageRectOnWidget(viewportSize);
    const QRectF cropW(imageToWidget(m_state.cropRectImg.topLeft(), viewportSize),
                       imageToWidget(m_state.cropRectImg.bottomRight(), viewportSize));

    p.save();
    // Dim outside area
    QPainterPath dimPath;
    dimPath.addRect(imgW);
    QPainterPath hole;
    hole.addRect(cropW);
    p.fillPath(dimPath.subtracted(hole), QColor(0, 0, 0, 145));

    // Rule of thirds guide lines
    p.setPen(QPen(QColor(255, 255, 255, 110), 1.0, Qt::DashLine));
    const double dx = cropW.width() / 3.0;
    const double dy = cropW.height() / 3.0;
    p.drawLine(QPointF(cropW.left() + dx, cropW.top()), QPointF(cropW.left() + dx, cropW.bottom()));
    p.drawLine(QPointF(cropW.left() + dx * 2.0, cropW.top()), QPointF(cropW.left() + dx * 2.0, cropW.bottom()));
    p.drawLine(QPointF(cropW.left(), cropW.top() + dy), QPointF(cropW.right(), cropW.top() + dy));
    p.drawLine(QPointF(cropW.left(), cropW.top() + dy * 2.0), QPointF(cropW.right(), cropW.top() + dy * 2.0));

    // Crisp crop border
    p.setPen(QPen(QColor(59, 130, 246), 2.0));
    p.setBrush(Qt::NoBrush);
    p.drawRect(cropW);

    // 8 interactive drag handles
    const QPointF handles[8] = {
        cropW.topLeft(),
        QPointF(cropW.center().x(), cropW.top()),
        cropW.topRight(),
        QPointF(cropW.right(), cropW.center().y()),
        cropW.bottomRight(),
        QPointF(cropW.center().x(), cropW.bottom()),
        cropW.bottomLeft(),
        QPointF(cropW.left(), cropW.center().y())
    };
    p.setPen(QPen(QColor(37, 99, 235), 2.0));
    p.setBrush(Qt::white);
    for (const QPointF& h : handles) {
        p.drawEllipse(h, kHandleRadius * 0.75, kHandleRadius * 0.75);
    }

    // Size pill badge
    const QRect pxRect = currentCropRectPixels();
    const QString label = QStringLiteral("%1 × %2  (回车确认 / Esc 取消)")
                              .arg(pxRect.width())
                              .arg(pxRect.height());
    QFont font(QStringLiteral("Microsoft YaHei UI"), 10);
    p.setFont(font);
    const QFontMetrics fm(font);
    const QRect textR = fm.boundingRect(label).adjusted(-8, -4, 8, 4);
    QPointF badgeTopLeft(cropW.left(), cropW.top() - textR.height() - 8);
    if (badgeTopLeft.y() < 8) {
        badgeTopLeft.setY(cropW.top() + 8);
    }
    const QRectF pill(badgeTopLeft, QSizeF(textR.width(), textR.height()));
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(15, 23, 42, 220));
    p.drawRoundedRect(pill, 5, 5);
    p.setPen(Qt::white);
    p.drawText(pill, Qt::AlignCenter, label);

    p.restore();
}

void CanvasInteraction::paintLiveAnnotation(QPainter& p, const QSize& viewportSize) const {
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    const double scaledWidth = std::max(1.5, m_draftAnnot.strokeWidth * m_state.zoom);

    switch (m_draftAnnot.type) {
    case AnnotationType::Rectangle: {
        const QRectF r(imageToWidget(m_draftAnnot.rect.topLeft(), viewportSize),
                       imageToWidget(m_draftAnnot.rect.bottomRight(), viewportSize));
        p.setPen(QPen(m_draftAnnot.color, scaledWidth));
        p.setBrush(Qt::NoBrush);
        p.drawRect(r);
        break;
    }
    case AnnotationType::Ellipse: {
        const QRectF r(imageToWidget(m_draftAnnot.rect.topLeft(), viewportSize),
                       imageToWidget(m_draftAnnot.rect.bottomRight(), viewportSize));
        p.setPen(QPen(m_draftAnnot.color, scaledWidth));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(r);
        break;
    }
    case AnnotationType::Arrow: {
        const QPointF s = imageToWidget(m_draftAnnot.startPt, viewportSize);
        const QPointF e = imageToWidget(m_draftAnnot.endPt, viewportSize);
        p.setPen(QPen(m_draftAnnot.color, scaledWidth, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(s, e);
        const double ang = std::atan2(e.y() - s.y(), e.x() - s.x());
        const double headLen = std::clamp(scaledWidth * 3.8, 12.0, 44.0);
        QPolygonF poly;
        poly << e
             << (e - QPointF(std::cos(ang - 0.46) * headLen, std::sin(ang - 0.46) * headLen))
             << (e - QPointF(std::cos(ang + 0.46) * headLen, std::sin(ang + 0.46) * headLen));
        p.setPen(Qt::NoPen);
        p.setBrush(m_draftAnnot.color);
        p.drawPolygon(poly);
        break;
    }
    case AnnotationType::Brush:
    case AnnotationType::Mosaic: {
        if (m_draftAnnot.points.size() >= 2) {
            QPainterPath path(imageToWidget(m_draftAnnot.points.first(), viewportSize));
            for (int i = 1; i < m_draftAnnot.points.size(); ++i) {
                path.lineTo(imageToWidget(m_draftAnnot.points[i], viewportSize));
            }
            const QColor col = (m_draftAnnot.type == AnnotationType::Mosaic)
                ? QColor(96, 165, 250, 150)
                : m_draftAnnot.color;
            const double w = (m_draftAnnot.type == AnnotationType::Mosaic)
                ? std::max(8.0, m_draftAnnot.strokeWidth * 6.0 * m_state.zoom)
                : scaledWidth;
            p.setPen(QPen(col, w, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(Qt::NoBrush);
            p.drawPath(path);
        }
        break;
    }
    default:
        break;
    }
    p.restore();
}

void CanvasInteraction::paintMagnifier(QPainter& p, const QSize& viewportSize) const {
    constexpr int kRadiusCells = 5;           // 11x11 grid
    constexpr int kGridCount = kRadiusCells * 2 + 1;
    constexpr int kCellPx = 14;               // 154x154 loupe
    constexpr int kLoupeSize = kGridCount * kCellPx;
    constexpr int kInfoHeight = 44;

    double lx = m_hoverWidgetPos.x() + 24.0;
    double ly = m_hoverWidgetPos.y() + 24.0;
    if (lx + kLoupeSize + 12 > viewportSize.width()) {
        lx = m_hoverWidgetPos.x() - kLoupeSize - 24.0;
    }
    if (ly + kLoupeSize + kInfoHeight + 12 > viewportSize.height()) {
        ly = m_hoverWidgetPos.y() - kLoupeSize - kInfoHeight - 24.0;
    }
    lx = std::max(8.0, lx);
    ly = std::max(8.0, ly);

    const QRectF cardRect(lx, ly, kLoupeSize, kLoupeSize + kInfoHeight);
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);

    // Card background
    p.setPen(QPen(QColor(59, 130, 246), 2.0));
    p.setBrush(QColor(18, 21, 28, 242));
    p.drawRoundedRect(cardRect.adjusted(-2, -2, 2, 2), 8, 8);

    // Pixel cells
    p.setRenderHint(QPainter::Antialiasing, false);
    for (int dy = -kRadiusCells; dy <= kRadiusCells; ++dy) {
        for (int dx = -kRadiusCells; dx <= kRadiusCells; ++dx) {
            const QPoint samplePt = m_hoverImgPixel + QPoint(dx, dy);
            const QRectF cell(lx + (dx + kRadiusCells) * kCellPx,
                              ly + (dy + kRadiusCells) * kCellPx,
                              kCellPx, kCellPx);
            if (m_state.image.rect().contains(samplePt)) {
                p.fillRect(cell, samplePixelColor(samplePt));
            } else {
                p.fillRect(cell, QColor(30, 34, 42));
            }
            p.setPen(QColor(255, 255, 255, 36));
            p.drawRect(cell);
        }
    }

    // Center pixel highlight
    const QRectF centerCell(lx + kRadiusCells * kCellPx,
                            ly + kRadiusCells * kCellPx,
                            kCellPx, kCellPx);
    p.setPen(QPen(Qt::white, 2.0));
    p.drawRect(centerCell);
    p.setPen(QPen(Qt::black, 1.0));
    p.drawRect(centerCell.adjusted(1, 1, -1, -1));

    // Info footer: swatch + HEX + RGB + coords
    p.setRenderHint(QPainter::Antialiasing, true);
    const QRectF swatchRect(lx + 8, ly + kLoupeSize + 10, 22, 22);
    p.setPen(QPen(Qt::white, 1.0));
    p.setBrush(m_hoverColor);
    p.drawRoundedRect(swatchRect, 4, 4);

    QFont font(QStringLiteral("Consolas"), 9);
    p.setFont(font);
    p.setPen(Qt::white);
    const QString hex = m_hoverColor.name(QColor::HexRgb).toUpper();
    const QString line1 = QStringLiteral("%1  (%2,%3)").arg(hex).arg(m_hoverImgPixel.x()).arg(m_hoverImgPixel.y());
    const QString line2 = QStringLiteral("RGB %1,%2,%3 (点击复制)")
                              .arg(m_hoverColor.red())
                              .arg(m_hoverColor.green())
                              .arg(m_hoverColor.blue());
    p.drawText(QRectF(lx + 36, ly + kLoupeSize + 4, kLoupeSize - 40, 18), Qt::AlignVCenter | Qt::AlignLeft, line1);
    p.setPen(QColor(156, 163, 175));
    p.drawText(QRectF(lx + 36, ly + kLoupeSize + 21, kLoupeSize - 40, 18), Qt::AlignVCenter | Qt::AlignLeft, line2);

    p.restore();
}

} // namespace iris
