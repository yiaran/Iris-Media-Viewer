#pragma once

#include <QImage>
#include <QMetaType>
#include <QSize>
#include <QString>
#include <QVector>
#include <QtTypes>
#include <atomic>

namespace iris {

struct LoadedImage {
    bool ok = false;
    QString filePath;
    QImage image;
    QVector<QImage> frames;
    QVector<int> frameDelaysMs;
    QSize originalSize;
    int totalFrameCount = 1;
    QString formatName;
    QString decoderUsed;
    qint64 decodeTimeMs = 0;
    QString errorMessage;

    // Progressive / streaming indicators (Stage 1 -> Stage 2 upgrade)
    bool isProgressivePreview = false;
    bool hasPendingAnimationFrames = false;

    bool isAnimated() const { return frames.size() > 1 || totalFrameCount > 1; }
    bool needsStage2Upgrade() const { return isProgressivePreview || hasPendingAnimationFrames; }

    qint64 estimatedBytes() const {
        qint64 total = image.sizeInBytes();
        for (const QImage& f : frames) {
            total += f.sizeInBytes();
        }
        return total;
    }
};

class ImageLoader {
public:
    // Full-resolution & full-frames decode (supports cooperative cancellation on multi-frame images)
    static LoadedImage load(const QString& filePath, const std::atomic<bool>* cancelFlag = nullptr);

    // Ultra-fast Stage 1 decode:
    // - Multi-frame GIF/WebP: decodes Frame 0 immediately (~2-8ms) and flags hasPendingAnimationFrames
    // - Huge static photos (> 4K / 8.3MP): uses JPEG DCT / WIC fast downscaled preview (~10-25ms)
    // - Normal static photos (<= 4K): decodes full resolution directly with zero extra pass
    static LoadedImage loadFastFirstStage(const QString& filePath, int previewMaxDim = 2560);

    static QImage loadThumbnail(const QString& filePath, const QSize& targetSize);
};

} // namespace iris

Q_DECLARE_METATYPE(iris::LoadedImage)
