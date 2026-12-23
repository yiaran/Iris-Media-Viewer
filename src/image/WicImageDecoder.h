#pragma once

#include <QImage>
#include <QSize>
#include <QString>
#include <QVector>
#include <atomic>

namespace iris {

struct WicDecodeResult {
    bool ok = false;
    QImage image;
    QVector<QImage> frames;
    QVector<int> delaysMs;
    QSize originalSize;
    int totalFrameCount = 1;
    QString errorMessage;
};

class WicImageDecoder {
public:
    // Decode image (and all animation frames if animated GIF/WebP).
    // If maxExtent > 0, scales down efficiently during decode (ideal for thumbnails / progressive previews).
    static WicDecodeResult decode(const QString& filePath,
                                  int maxExtent = 0,
                                  bool decodeAllFrames = true,
                                  const std::atomic<bool>* cancelFlag = nullptr);

    // Encode image using Windows WIC (useful for TIFF / PNG / JPEG / BMP fallback)
    static bool encode(const QImage& image,
                       const QString& filePath,
                       const QString& formatExt,
                       int quality = 92,
                       QString* errorOut = nullptr);
};

} // namespace iris
