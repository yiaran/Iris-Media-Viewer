#pragma once

#include <QDateTime>
#include <QMetaType>
#include <QSize>
#include <QString>
#include <QtTypes>

namespace iris {

struct ImageMetadata {
    QString filePath;
    QString fileName;
    qint64 fileSize = 0;
    QDateTime lastModified;

    QString formatName;
    QSize dimensions;
    int bitDepth = 0;
    QString colorSpace;
    int frameCount = 1;
    bool isAnimated = false;

    // Camera EXIF
    QString cameraMake;
    QString cameraModel;
    QString lensModel;
    QString dateTaken;
    QString exposureTime;
    QString fNumber;
    QString iso;
    QString focalLength;
    QString software;
    int orientation = 1;

    bool hasCameraExif() const {
        return !cameraMake.isEmpty() || !cameraModel.isEmpty() ||
               !lensModel.isEmpty() || !dateTaken.isEmpty() ||
               !exposureTime.isEmpty() || !fNumber.isEmpty() ||
               !iso.isEmpty() || !focalLength.isEmpty();
    }
};

class ImageMetadataReader {
public:
    static ImageMetadata read(const QString& filePath,
                              const QSize& knownDimensions = QSize(),
                              int knownFrameCount = 1,
                              const QString& knownFormat = QString());
};

} // namespace iris

Q_DECLARE_METATYPE(iris::ImageMetadata)
