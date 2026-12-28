#pragma once

#include <QImage>
#include <QSize>
#include <QString>
#include <QPoint>

namespace iris {

struct WicDecodeResult {
    bool ok = false;
    QImage image;
    QPoint offset;
    int delayMs = 100;
    QSize originalSize;
    int totalFrameCount = 1;
    QString errorMessage;
};

class WicImageDecoder {
public:
    // Decode one frame. Callers compose and discard animation frames as needed.
    static WicDecodeResult decode(const QString& filePath, int maxExtent = 0, int frameIndex = 0);

    // Encode image using Windows WIC (useful for TIFF / PNG / JPEG / BMP fallback)
    static bool encode(const QImage& image,
                       const QString& filePath,
                       const QString& formatExt,
                       int quality = 92,
                       QString* errorOut = nullptr);
};

} // namespace iris
