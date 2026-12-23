#pragma once

#include "image/ImageMetadata.h"
#include "media/IMediaBackend.h"

#include <QWidget>

class QFormLayout;
class QGroupBox;
class QLabel;
class QPushButton;

namespace iris {

class MetadataPanel : public QWidget {
    Q_OBJECT

public:
    explicit MetadataPanel(QWidget* parent = nullptr);

    void showImageMetadata(const ImageMetadata& meta, const QString& decoderUsed = QString(), qint64 decodeMs = -1);
    void showMediaMetadata(const MediaTrackInfo& info, const QString& kindLabel);
    void clear();

private:
    void setFormRows(QFormLayout* form, const QVector<QPair<QString, QString>>& rows);

    QString m_currentPath;
    QGroupBox* m_fileGroup = nullptr;
    QFormLayout* m_fileForm = nullptr;
    QGroupBox* m_techGroup = nullptr;
    QFormLayout* m_techForm = nullptr;
    QGroupBox* m_exifGroup = nullptr;
    QFormLayout* m_exifForm = nullptr;
    QPushButton* m_btnCopyPath = nullptr;
    QPushButton* m_btnReveal = nullptr;
};

} // namespace iris
