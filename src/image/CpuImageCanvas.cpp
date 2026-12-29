#include "image/CpuImageCanvas.h"

#include "image/ImageCache.h"

#include <QCoreApplication>
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <QKeyEvent>
#include <QMetaObject>
#include <QPainter>
#include <QPointer>
#include <QThreadPool>
#include <algorithm>
#include <cmath>

namespace iris {

namespace {
constexpr int kLivePreviewMaxDim = 1440;
constexpr int kMaxSettledCacheDim = 3840;
constexpr qint64 kAsyncSettlePixelThreshold = 1920LL * 1080LL;

// Fast 2x2 box-filter half-resolution downsampler (~2-3 ms on 4K images in Release)
QImage downsampleHalfBox(const QImage& src, const std::atomic<quint64>* generation = nullptr,
                         quint64 expected = 0) {
    if (src.isNull() || src.width() < 2 || src.height() < 2) {
        return src;
    }
    const QImage in = (src.format() == QImage::Format_ARGB32_Premultiplied ||
                       src.format() == QImage::Format_ARGB32 ||
                       src.format() == QImage::Format_RGB32)
        ? src
        : src.convertToFormat(QImage::Format_ARGB32_Premultiplied);

    if (in.isNull()) return {};
    const int dstW = std::max(1, in.width() / 2);
    const int dstH = std::max(1, in.height() / 2);
    QImage out(dstW, dstH, in.format());
    if (out.isNull()) {
        return src;
    }

    for (int y = 0; y < dstH; ++y) {
        if (generation && (y % 32 == 0) && generation->load(std::memory_order_relaxed) != expected)
            return {};
        const QRgb* row0 = reinterpret_cast<const QRgb*>(in.constScanLine(y * 2));
        const QRgb* row1 = reinterpret_cast<const QRgb*>(in.constScanLine(y * 2 + 1));
        QRgb* dst = reinterpret_cast<QRgb*>(out.scanLine(y));
        for (int x = 0; x < dstW; ++x) {
            const int sx = x * 2;
            const QRgb p00 = row0[sx];
            const QRgb p10 = row0[sx + 1];
            const QRgb p01 = row1[sx];
            const QRgb p11 = row1[sx + 1];

            const unsigned int a = (qAlpha(p00) + qAlpha(p10) + qAlpha(p01) + qAlpha(p11) + 2u) >> 2;
            const unsigned int r = (qRed(p00) + qRed(p10) + qRed(p01) + qRed(p11) + 2u) >> 2;
            const unsigned int g = (qGreen(p00) + qGreen(p10) + qGreen(p01) + qGreen(p11) + 2u) >> 2;
            const unsigned int b = (qBlue(p00) + qBlue(p10) + qBlue(p01) + qBlue(p11) + 2u) >> 2;
            dst[x] = qRgba(static_cast<int>(r), static_cast<int>(g), static_cast<int>(b), static_cast<int>(a));
        }
    }
    return out;
}

} // namespace

CpuImageCanvas::CpuImageCanvas(CanvasInteraction* interaction, QWidget* parent)
    : QWidget(parent)
    , m_interaction(interaction) {
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_OpaquePaintEvent, true);

    m_settleDelay.setSingleShot(true);
    m_settleDelay.setInterval(32);
    connect(&m_settleDelay, &QTimer::timeout, this, [this] { update(); });

    m_fullResDebounce.setSingleShot(true);
    m_fullResDebounce.setInterval(120);
    connect(&m_fullResDebounce, &QTimer::timeout, this, &CpuImageCanvas::requestFullColor);
}

CpuImageCanvas::~CpuImageCanvas() {
    cancelFullColor();
    m_alive->store(false, std::memory_order_release);
    m_settledGen->fetch_add(1, std::memory_order_relaxed);
}

void CpuImageCanvas::setSharedCache(ImageCache* cache) {
    if (m_cache == cache) return;
    if (m_cache) {
        m_cache->account(this, 0);
        disconnect(m_cache, nullptr, this, nullptr);
    }
    m_cache = cache;
    if (cache) {
        connect(cache, &ImageCache::budgetChanged, this, &CpuImageCanvas::accountCaches);
        connect(cache, &ImageCache::renderCachesCleared, this, [this] {
            m_previewBase = {};
            invalidateRenderCaches();
        });
    }
    accountCaches();
}

void CpuImageCanvas::accountCaches() {
    if (!m_cache) return;
    // Only charge retained copies. The image currently being displayed is not evictable.
    const qint64 limit = m_cache->availableFor(this);
    qint64 bytes = 0;
    for (QImage* image : {&m_settledCache, &m_previewBase, &m_mipHalf, &m_mipQuarter}) {
        if (image->isNull() || image->cacheKey() == m_interaction->state().image.cacheKey()) continue;
        if (bytes + image->sizeInBytes() > limit) {
            *image = {};
            if (image == &m_settledCache) m_pendingSettledKey = 0;
        } else bytes += image->sizeInBytes();
    }
    m_cache->account(this, bytes);
}

void CpuImageCanvas::cancelFullColor() {
    m_fullResDebounce.stop();
    if (m_colorCancel) *m_colorCancel = true;
    m_colorCancel.reset();
}

void CpuImageCanvas::requestFullColor() {
    const auto& st = m_interaction->state();
    if (st.image.isNull() || st.colorAdj.isIdentity() || !m_usingDownsampledPreview) return;

    // The color processor parallelises bands on the global pool. Use a separate,
    // serial dispatcher so two windows cannot occupy that pool waiting for bands.
    static QThreadPool pool;
    static const bool initialized = [] {
        pool.setMaxThreadCount(1);
        pool.setThreadPriority(QThread::LowPriority);
        pool.setExpiryTimeout(2500);
        return true;
    }();
    Q_UNUSED(initialized);

    const auto cancel = m_colorCancel = std::make_shared<std::atomic_bool>(false);
    const auto adj = st.colorAdj;
    const qint64 key = st.image.cacheKey();
    auto* job = new QFutureWatcher<QImage>(this);
    connect(job, &QFutureWatcher<QImage>::finished, this, [this, job, cancel, key, adj] {
        job->deleteLater();
        const auto& current = m_interaction->state();
        if (*cancel || cancel != m_colorCancel || current.image.cacheKey() != key ||
            current.colorAdj != adj) return;
        m_colorCancel.reset();
        const auto result = job->result();
        if (result.isNull()) return;
        m_adjustedFull = result;
        m_adjustedPreview = {};
        m_usingDownsampledPreview = false;
        invalidateRenderCaches();
        update();
    });
    job->setFuture(QtConcurrent::run(&pool, [image = st.image, adj, cancel] {
        return ImageProcessor::applyColorAdjustments(image, adj, cancel.get());
    }));
}

void CpuImageCanvas::invalidateRenderCaches() {
    m_settledGen->fetch_add(1, std::memory_order_relaxed);
    m_mipSourceKey = 0;
    m_mipHalf = QImage();
    m_mipQuarter = QImage();
    m_settledSourceKey = 0;
    m_settledPhysSize = QSize();
    m_settledCache = QImage();
    m_pendingSettledKey = 0;
    m_pendingSettledSize = QSize();
    accountCaches();
}

const QImage* CpuImageCanvas::selectMipSource(const QImage* base, int physDstW, int physDstH) {
    if (!base || base->isNull()) {
        return base;
    }
    const qint64 key = base->cacheKey();
    if (m_mipSourceKey != key) {
        m_mipSourceKey = key;
        m_mipHalf = QImage();
        m_mipQuarter = QImage();
    }

    const int srcW = base->width();
    const int srcH = base->height();
    if (std::max(srcW, srcH) <= 1280) {
        return base;
    }

    if (physDstW <= srcW / 2 && physDstH <= srcH / 2) {
        if (m_mipHalf.isNull()) {
            m_mipHalf = downsampleHalfBox(*base);
            accountCaches();
        }
        if (std::max(srcW, srcH) > 2400 && physDstW <= srcW / 4 && physDstH <= srcH / 4) {
            if (m_mipQuarter.isNull()) {
                m_mipQuarter = downsampleHalfBox(m_mipHalf);
                accountCaches();
            }
            if (!m_mipQuarter.isNull()) {
                return &m_mipQuarter;
            }
        }
        if (!m_mipHalf.isNull()) {
            return &m_mipHalf;
        }
    }
    return base;
}

void CpuImageCanvas::scheduleAsyncSettledCache(const QImage& src, const QSize& targetPhys) {
    const qint64 srcKey = src.cacheKey();
    if (m_pendingSettledKey == srcKey && m_pendingSettledSize == targetPhys) {
        return;
    }
    m_pendingSettledKey = srcKey;
    m_pendingSettledSize = targetPhys;

    const quint64 gen = m_settledGen->fetch_add(1, std::memory_order_relaxed) + 1;
    QPointer<CpuImageCanvas> self(this);
    auto alive = m_alive;
    auto genPtr = m_settledGen;

    // QImage is implicitly shared (COW) — zero copy to hand to worker thread!
    QThreadPool::globalInstance()->start([self, alive, genPtr, gen, src, srcKey, targetPhys]() {
        if (!alive->load(std::memory_order_acquire) || genPtr->load(std::memory_order_relaxed) != gen) {
            return;
        }

        QImage working = src;
        while (working.width() >= targetPhys.width() * 2 && working.height() >= targetPhys.height() * 2) {
            if (!alive->load(std::memory_order_acquire) || genPtr->load(std::memory_order_relaxed) != gen) {
                return;
            }
            const auto half = downsampleHalfBox(working, genPtr.get(), gen);
            if (half.isNull() || half.size() == working.size()) return;
            working = half;
        }
        QImage crisp = working.scaled(targetPhys, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        if (!alive->load(std::memory_order_acquire) || genPtr->load(std::memory_order_relaxed) != gen || crisp.isNull()) {
            return;
        }

        if (auto* app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(
                app,
                [self, alive, genPtr, gen, srcKey, targetPhys, crisp = std::move(crisp)]() {
                    if (self && alive->load(std::memory_order_acquire) &&
                        genPtr->load(std::memory_order_relaxed) == gen) {
                        self->m_settledSourceKey = srcKey;
                        self->m_settledPhysSize = targetPhys;
                        self->m_settledCache = crisp;
                        self->accountCaches();
                        if (!self->m_settledCache.isNull()) self->update();
                    }
                },
                Qt::QueuedConnection);
        }
    });
}

void CpuImageCanvas::rebuildPreviewBase() {
    const QImage& img = m_interaction->state().image;
    if (img.isNull()) {
        m_previewBase = QImage();
        return;
    }
    if (std::max(img.width(), img.height()) > kLivePreviewMaxDim) {
        m_previewBase = img.scaled(kLivePreviewMaxDim, kLivePreviewMaxDim,
                                   Qt::KeepAspectRatio, Qt::FastTransformation);
    } else {
        m_previewBase = img;
    }
}

void CpuImageCanvas::updateAdjustedImages() {
    const auto& st = m_interaction->state();
    if (st.image.isNull() || st.colorAdj.isIdentity()) {
        m_adjustedPreview = QImage();
        m_adjustedFull = QImage();
        m_usingDownsampledPreview = false;
        invalidateRenderCaches();
        return;
    }

    if (std::max(st.image.width(), st.image.height()) <= kLivePreviewMaxDim) {
        m_adjustedFull = ImageProcessor::applyColorAdjustments(st.image, st.colorAdj);
        m_adjustedPreview = QImage();
        m_usingDownsampledPreview = false;
    } else {
        if (m_previewBase.isNull()) {
            rebuildPreviewBase();
        }
        m_adjustedFull = {};
        m_adjustedPreview = ImageProcessor::applyColorAdjustments(m_previewBase, st.colorAdj);
        m_usingDownsampledPreview = true;
    }
    invalidateRenderCaches();
}

void CpuImageCanvas::onImageUpdated() {
    const auto& image = m_interaction->state().image;
    m_pendingPaint = !image.isNull();
    // A burst of page turns should not create a full-resolution scaling task per keystroke.
    m_settleDelay.stop();
    if (m_pendingPaint && qint64(image.width()) * image.height() > kAsyncSettlePixelThreshold) {
        if (m_frameClock.isValid() && m_frameClock.elapsed() < 40) m_settleDelay.start();
        m_frameClock.start();
    } else m_frameClock.invalidate();
    m_previewBase = {};
    onColorAdjustmentsUpdated();
}

void CpuImageCanvas::onColorAdjustmentsUpdated() {
    cancelFullColor();
    if (m_interaction->state().colorAdj.isIdentity()) m_previewBase = {};
    updateAdjustedImages();
    if (m_usingDownsampledPreview) {
        m_fullResDebounce.start();
    }
    update();
}

void CpuImageCanvas::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    QPainter p(this);

    const auto& st = m_interaction->state();
    const QColor bg = st.darkTheme ? QColor(17, 19, 23) : QColor(238, 241, 246);
    p.fillRect(rect(), bg);

    if (st.image.isNull()) {
        return;
    }

    const QRectF dstRect = m_interaction->imageRectOnWidget(size());
    const qreal dpr = std::max<qreal>(1.0, devicePixelRatioF());
    const int physDstW = std::max(1, static_cast<int>(std::lround(dstRect.width() * dpr)));
    const int physDstH = std::max(1, static_cast<int>(std::lround(dstRect.height() * dpr)));

    const QImage* baseImg = &st.image;
    if (!st.colorAdj.isIdentity()) {
        if (m_usingDownsampledPreview && !m_adjustedPreview.isNull()) {
            baseImg = &m_adjustedPreview;
        } else if (!m_adjustedFull.isNull()) {
            baseImg = &m_adjustedFull;
        }
    }

    const bool hasPreviewRot = std::fabs(st.previewRotationDeg) >= 0.05;
    if (hasPreviewRot) {
        const QImage* mipImg = selectMipSource(baseImg, physDstW, physDstH);
        p.save();
        p.translate(dstRect.center());
        p.rotate(st.previewRotationDeg);
        const QRectF localRect(-dstRect.width() * 0.5, -dstRect.height() * 0.5,
                               dstRect.width(), dstRect.height());
        m_interaction->paintCheckerboard(p, localRect);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        p.drawImage(localRect, *mipImg);
        p.restore();
        m_interaction->paintOverlays(p, size());
        if (m_pendingPaint) {
            p.end();
            m_pendingPaint = false;
            emit imagePainted();
        }
        return;
    }

    m_interaction->paintCheckerboard(p, dstRect);

    const bool interacting = m_interaction->isInteracting();
    const QImage* drawImg = baseImg;
    bool useSmooth = (st.zoom < 4.0);

    // Two-stage High-DPI downscaling:
    // - If settled crisp cache is ready, blit 1:1 with zero filter overhead
    // - For large images (>1080p), paint Frame 1 immediately and compute crisp High-DPI cache asynchronously!
    if (physDstW < baseImg->width() && physDstH < baseImg->height()) {
        const QSize targetPhys(physDstW, physDstH);
        const bool settledHit = (m_settledSourceKey == baseImg->cacheKey() &&
                                 m_settledPhysSize == targetPhys &&
                                 !m_settledCache.isNull());
        if (!interacting && settledHit) {
            drawImg = &m_settledCache;
            useSmooth = false;
        } else if (!interacting && m_cache && qint64(physDstW) * physDstH * 4 > m_cache->availableFor(this)) {
            // No room for a retained copy. Keep interpolation on the visible region.
            useSmooth = true;
        } else if (!interacting && physDstW <= kMaxSettledCacheDim && physDstH <= kMaxSettledCacheDim &&
                   physDstW >= 16 && physDstH >= 16) {
            const qint64 pixels = static_cast<qint64>(baseImg->width()) * static_cast<qint64>(baseImg->height());
            if (pixels > kAsyncSettlePixelThreshold) {
                // Non-blocking Frame 1: draw fast immediately, sharpen asynchronously on worker thread!
                drawImg = baseImg;
                useSmooth = false;
                if (!m_settleDelay.isActive()) scheduleAsyncSettledCache(*baseImg, targetPhys);
            } else {
                const QImage* mipSrc = selectMipSource(baseImg, physDstW, physDstH);
                m_settledCache = mipSrc->scaled(targetPhys, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
                m_settledSourceKey = baseImg->cacheKey();
                m_settledPhysSize = targetPhys;
                accountCaches();
                if (!m_settledCache.isNull()) {
                    drawImg = &m_settledCache;
                    useSmooth = false;
                }
            }
        } else {
            drawImg = selectMipSource(baseImg, physDstW, physDstH);
        }
    }

    p.setRenderHint(QPainter::SmoothPixmapTransform, useSmooth);

    const QRectF visibleDst = dstRect.intersected(QRectF(rect()));
    if (!visibleDst.isEmpty() && dstRect.width() > 0.0 && dstRect.height() > 0.0) {
        const double sx = static_cast<double>(drawImg->width()) / dstRect.width();
        const double sy = static_cast<double>(drawImg->height()) / dstRect.height();
        const QRectF srcRect(
            (visibleDst.left() - dstRect.left()) * sx,
            (visibleDst.top() - dstRect.top()) * sy,
            visibleDst.width() * sx,
            visibleDst.height() * sy);
        p.drawImage(visibleDst, *drawImg, srcRect);
    }

    m_interaction->paintOverlays(p, size());
    if (m_pendingPaint && !visibleDst.isEmpty()) {
        p.end();
        m_pendingPaint = false;
        emit imagePainted();
    }
}

void CpuImageCanvas::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if (m_interaction && m_interaction->state().fitMode == FitMode::FitToWindow) {
        m_interaction->fitToWindow(size());
    }
}

void CpuImageCanvas::mousePressEvent(QMouseEvent* event) {
    if (m_interaction) m_interaction->handleMousePress(event, this);
}

void CpuImageCanvas::mouseMoveEvent(QMouseEvent* event) {
    if (m_interaction) m_interaction->handleMouseMove(event, this);
}

void CpuImageCanvas::mouseReleaseEvent(QMouseEvent* event) {
    if (m_interaction) m_interaction->handleMouseRelease(event, this);
}

void CpuImageCanvas::mouseDoubleClickEvent(QMouseEvent* event) {
    if (m_interaction) m_interaction->handleMouseDoubleClick(event, this);
}

void CpuImageCanvas::wheelEvent(QWheelEvent* event) {
    if (m_interaction) m_interaction->handleWheel(event, this);
}

void CpuImageCanvas::leaveEvent(QEvent* event) {
    QWidget::leaveEvent(event);
    if (m_interaction) m_interaction->handleLeave(this);
}

void CpuImageCanvas::keyPressEvent(QKeyEvent* event) {
    if (m_interaction && m_interaction->handleKeyPress(event)) {
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

} // namespace iris
