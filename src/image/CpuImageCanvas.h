#pragma once

#include "image/CanvasInteraction.h"
#include "image/IImageCanvas.h"

#include <QImage>
#include <QPointer>
#include <QElapsedTimer>
#include <QSize>
#include <QTimer>
#include <QWidget>
#include <atomic>
#include <memory>

namespace iris {
class ImageCache;

// CPU-optimized renderer:
// - Lazy color preview base (never stalls plain image viewing!)
// - Two-stage first paint: immediate fast Frame 1 + async background High-DPI crisp settled cache
// - Viewport-clipped blitting & 2x2 mipmap pyramid for silky 4K/8K panning
class CpuImageCanvas : public QWidget, public IImageCanvas {
    Q_OBJECT

public:
    explicit CpuImageCanvas(CanvasInteraction* interaction, QWidget* parent = nullptr);
    ~CpuImageCanvas() override;

    QWidget* widget() override { return this; }
    QString backendName() const override { return QStringLiteral("CPU 兼容优化 (QPainter)"); }
    bool isHardwareAccelerated() const override { return false; }
    void setSharedCache(ImageCache* cache);
    QImage adjustedImage() const { return m_adjustedFull; }
    void onImageUpdated() override;
    void onColorAdjustmentsUpdated() override;
    void requestRepaint() override { update(); }

signals:
    void imagePainted();

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    bool m_pendingPaint = false;
    void rebuildPreviewBase();
    void updateAdjustedImages();
    void requestFullColor();
    void cancelFullColor();
    void accountCaches();
    QPointer<ImageCache> m_cache;
    std::shared_ptr<std::atomic_bool> m_colorCancel;
    void invalidateRenderCaches();
    const QImage* selectMipSource(const QImage* base, int physDstW, int physDstH);
    void scheduleAsyncSettledCache(const QImage& src, const QSize& targetPhys);

    CanvasInteraction* m_interaction = nullptr;
    QImage m_previewBase;
    QImage m_adjustedPreview;
    QImage m_adjustedFull;
    bool m_usingDownsampledPreview = false;
    QTimer m_fullResDebounce;
    QTimer m_settleDelay;
    QElapsedTimer m_frameClock;

    // Fast mipmap pyramid + async physical-pixel settled High-DPI display cache
    qint64 m_mipSourceKey = 0;
    QImage m_mipHalf;
    QImage m_mipQuarter;

    qint64 m_settledSourceKey = 0;
    QSize m_settledPhysSize;
    QImage m_settledCache;

    qint64 m_pendingSettledKey = 0;
    QSize m_pendingSettledSize;
    std::shared_ptr<std::atomic<bool>> m_alive = std::make_shared<std::atomic<bool>>(true);
    std::shared_ptr<std::atomic<quint64>> m_settledGen = std::make_shared<std::atomic<quint64>>(0);
};

} // namespace iris
