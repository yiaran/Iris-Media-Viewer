#pragma once

#include "core/FileStamp.h"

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
    FileStamp stamp;
    bool cacheHit = false;
    bool animated = false;
    bool wic = false;
    int firstDelayMs = 100;
    QSize originalSize;
    int totalFrameCount = 1;
    QString formatName;
    QString decoderUsed;
    qint64 decodeTimeMs = 0;
    QString errorMessage;

    // Progressive / streaming indicators (Stage 1 -> Stage 2 upgrade)
    bool isProgressivePreview = false;
    bool isAnimated() const { return animated; }
    bool needsStage2Upgrade() const { return isProgressivePreview; }
    qint64 estimatedBytes() const { return image.sizeInBytes(); }
};

class ImageLoader {
public:
    // Animations only ever decode frame zero here. Playback owns its bounded frame buffer.
    static LoadedImage load(const QString& filePath, const std::atomic<bool>* cancelFlag = nullptr);
    static LoadedImage loadFastFirstStage(const QString& filePath, int previewMaxDim = 2560,
                                         const std::atomic<bool>* cancelFlag = nullptr);

    static QImage loadThumbnail(const QString& filePath, const QSize& targetSize);
};

} // namespace iris

Q_DECLARE_METATYPE(iris::LoadedImage)
