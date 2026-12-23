#include "ui/MetadataPanel.h"

#include "core/FileOperations.h"
#include "core/MediaTypes.h"

#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>

namespace iris {

MetadataPanel::MetadataPanel(QWidget* parent)
    : QWidget(parent) {
    setProperty("sidePanel", true);
    setMinimumWidth(270);
    setMaximumWidth(350);

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(10, 10, 10, 10);
    outer->setSpacing(8);

    auto* header = new QLabel(QStringLiteral("文件与 EXIF 属性"), this);
    header->setProperty("heading", true);
    outer->addWidget(header);

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);

    auto* body = new QWidget(scroll);
    auto* bodyLay = new QVBoxLayout(body);
    bodyLay->setContentsMargins(0, 0, 4, 0);
    bodyLay->setSpacing(10);

    m_fileGroup = new QGroupBox(QStringLiteral("文件信息"), body);
    m_fileForm = new QFormLayout(m_fileGroup);
    m_fileForm->setLabelAlignment(Qt::AlignLeft | Qt::AlignTop);
    m_fileForm->setSpacing(6);

    m_techGroup = new QGroupBox(QStringLiteral("媒体参数"), body);
    m_techForm = new QFormLayout(m_techGroup);
    m_techForm->setLabelAlignment(Qt::AlignLeft | Qt::AlignTop);
    m_techForm->setSpacing(6);

    m_exifGroup = new QGroupBox(QStringLiteral("相机 EXIF 元数据"), body);
    m_exifForm = new QFormLayout(m_exifGroup);
    m_exifForm->setLabelAlignment(Qt::AlignLeft | Qt::AlignTop);
    m_exifForm->setSpacing(6);

    bodyLay->addWidget(m_fileGroup);
    bodyLay->addWidget(m_techGroup);
    bodyLay->addWidget(m_exifGroup);
    bodyLay->addStretch(1);

    scroll->setWidget(body);
    outer->addWidget(scroll, 1);

    auto* btnRow = new QHBoxLayout();
    btnRow->setSpacing(6);
    m_btnCopyPath = new QPushButton(QStringLiteral("复制路径"), this);
    m_btnCopyPath->setFocusPolicy(Qt::NoFocus);
    m_btnReveal = new QPushButton(QStringLiteral("定位文件"), this);
    m_btnReveal->setFocusPolicy(Qt::NoFocus);
    btnRow->addWidget(m_btnCopyPath);
    btnRow->addWidget(m_btnReveal);
    outer->addLayout(btnRow);

    connect(m_btnCopyPath, &QPushButton::clicked, this, [this]() {
        if (!m_currentPath.isEmpty()) {
            FileOperations::copyTextToClipboard(m_currentPath);
        }
    });
    connect(m_btnReveal, &QPushButton::clicked, this, [this]() {
        if (!m_currentPath.isEmpty()) {
            FileOperations::revealInExplorer(m_currentPath);
        }
    });

    clear();
}

void MetadataPanel::setFormRows(QFormLayout* form, const QVector<QPair<QString, QString>>& rows) {
    while (form->rowCount() > 0) {
        form->removeRow(0);
    }
    for (const auto& kv : rows) {
        if (kv.second.isEmpty()) {
            continue;
        }
        auto* k = new QLabel(kv.first);
        k->setProperty("muted", true);
        auto* v = new QLabel(kv.second);
        v->setWordWrap(true);
        v->setTextInteractionFlags(Qt::TextSelectableByMouse);
        form->addRow(k, v);
    }
}

void MetadataPanel::showImageMetadata(const ImageMetadata& meta, const QString& decoderUsed, qint64 decodeMs) {
    m_currentPath = meta.filePath;
    m_btnCopyPath->setEnabled(!m_currentPath.isEmpty());
    m_btnReveal->setEnabled(!m_currentPath.isEmpty());

    setFormRows(m_fileForm, {
        {QStringLiteral("文件名"), meta.fileName},
        {QStringLiteral("文件大小"), MediaTypes::formatFileSize(meta.fileSize)},
        {QStringLiteral("修改时间"), meta.lastModified.isValid() ? meta.lastModified.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")) : QString()},
        {QStringLiteral("所在目录"), QFileInfo(meta.filePath).absolutePath()}
    });

    QVector<QPair<QString, QString>> tech;
    tech.append({QStringLiteral("图像格式"), meta.formatName});
    if (meta.dimensions.isValid()) {
        const double mp = (static_cast<double>(meta.dimensions.width()) * meta.dimensions.height()) / 1e6;
        tech.append({QStringLiteral("分辨率"),
                     QStringLiteral("%1 × %2 (%3 MP)")
                         .arg(meta.dimensions.width())
                         .arg(meta.dimensions.height())
                         .arg(mp, 0, 'f', 2)});
    }
    tech.append({QStringLiteral("色彩位深"), QStringLiteral("%1 bit").arg(meta.bitDepth)});
    tech.append({QStringLiteral("色彩空间"), meta.colorSpace});
    if (meta.isAnimated) {
        tech.append({QStringLiteral("动图帧数"), QStringLiteral("%1 帧").arg(meta.frameCount)});
    }
    if (!decoderUsed.isEmpty()) {
        tech.append({QStringLiteral("解码通道"), decoderUsed});
    }
    if (decodeMs >= 0) {
        tech.append({QStringLiteral("解码耗时"), QStringLiteral("%1 ms").arg(decodeMs)});
    }
    setFormRows(m_techForm, tech);

    if (meta.hasCameraExif()) {
        m_exifGroup->setVisible(true);
        QString camera = meta.cameraMake;
        if (!meta.cameraModel.isEmpty()) {
            if (!camera.isEmpty() && !meta.cameraModel.startsWith(camera, Qt::CaseInsensitive)) {
                camera += QLatin1Char(' ') + meta.cameraModel;
            } else {
                camera = meta.cameraModel;
            }
        }
        setFormRows(m_exifForm, {
            {QStringLiteral("拍摄设备"), camera},
            {QStringLiteral("镜头"), meta.lensModel},
            {QStringLiteral("拍摄时间"), meta.dateTaken},
            {QStringLiteral("焦距"), meta.focalLength},
            {QStringLiteral("光圈"), meta.fNumber},
            {QStringLiteral("快门"), meta.exposureTime},
            {QStringLiteral("感光度"), meta.iso},
            {QStringLiteral("处理软件"), meta.software}
        });
    } else {
        m_exifGroup->setVisible(false);
    }
}

void MetadataPanel::showMediaMetadata(const MediaTrackInfo& info, const QString& kindLabel) {
    m_currentPath = info.filePath;
    m_btnCopyPath->setEnabled(!m_currentPath.isEmpty());
    m_btnReveal->setEnabled(!m_currentPath.isEmpty());

    QFileInfo fi(info.filePath);
    setFormRows(m_fileForm, {
        {QStringLiteral("文件名"), fi.fileName()},
        {QStringLiteral("媒体类型"), kindLabel},
        {QStringLiteral("文件大小"), MediaTypes::formatFileSize(fi.size())},
        {QStringLiteral("所在目录"), fi.absolutePath()}
    });

    QVector<QPair<QString, QString>> tech;
    if (!info.title.isEmpty()) tech.append({QStringLiteral("标题"), info.title});
    if (!info.artist.isEmpty()) tech.append({QStringLiteral("艺术家"), info.artist});
    if (!info.album.isEmpty()) tech.append({QStringLiteral("专辑"), info.album});
    if (info.durationMs > 0) tech.append({QStringLiteral("时长"), MediaTypes::formatDurationMs(info.durationMs)});
    if (info.resolution.isValid()) {
        tech.append({QStringLiteral("画面分辨率"),
                     QStringLiteral("%1 × %2").arg(info.resolution.width()).arg(info.resolution.height())});
    }
    if (info.frameRate > 0.1) {
        tech.append({QStringLiteral("帧率"), QStringLiteral("%1 fps").arg(info.frameRate, 0, 'f', 2)});
    }
    if (!info.videoCodec.isEmpty()) tech.append({QStringLiteral("视频编码"), info.videoCodec});
    if (!info.audioCodec.isEmpty()) tech.append({QStringLiteral("音频编码"), info.audioCodec});
    if (info.bitrateKbps > 0) tech.append({QStringLiteral("总码率"), QStringLiteral("%1 kbps").arg(info.bitrateKbps)});
    setFormRows(m_techForm, tech);

    m_exifGroup->setVisible(false);
}

void MetadataPanel::clear() {
    m_currentPath.clear();
    m_btnCopyPath->setEnabled(false);
    m_btnReveal->setEnabled(false);
    setFormRows(m_fileForm, {{QStringLiteral("状态"), QStringLiteral("尚未打开文件")}});
    setFormRows(m_techForm, {});
    m_exifGroup->setVisible(false);
}

} // namespace iris
