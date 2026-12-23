#include "ui/UpdateDialog.h"

#include "core/AppConfig.h"
#include "core/AppVersion.h"
#include "core/FileOperations.h"
#include "core/MediaTypes.h"
#include "ui/ThemeManager.h"

#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QStandardPaths>
#include <QUrl>
#include <QVBoxLayout>

namespace iris {

UpdateDialog::UpdateDialog(const ReleaseInfo& info, QWidget* parent)
    : QDialog(parent)
    , m_info(info)
    , m_downloader(this) {
    setWindowTitle(QStringLiteral("发现新版本 — Iris 轻影"));
    setMinimumSize(500, 390);
    ThemeManager::instance().registerWindow(this);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 16, 16, 16);
    root->setSpacing(10);

    auto* heading = new QLabel(
        QStringLiteral("发现新版本：%1（当前 v%2）").arg(m_info.tagName, appinfo::currentVersion()),
        this);
    heading->setProperty("heading", true);
    root->addWidget(heading);

    QString metaText;
    if (!m_info.publishedAt.isEmpty()) {
        metaText += QStringLiteral("发布时间：%1").arg(m_info.publishedAt);
    }
    if (!m_info.assetName.isEmpty()) {
        if (!metaText.isEmpty()) metaText += QStringLiteral("   |   ");
        metaText += QStringLiteral("安装包：%1").arg(m_info.assetName);
        if (m_info.assetSizeBytes > 0) {
            metaText += QStringLiteral(" (%1)").arg(MediaTypes::formatFileSize(m_info.assetSizeBytes));
        }
    }
    if (!metaText.isEmpty()) {
        auto* metaLbl = new QLabel(metaText, this);
        metaLbl->setProperty("muted", true);
        metaLbl->setWordWrap(true);
        root->addWidget(metaLbl);
    }

    auto* notesLbl = new QLabel(QStringLiteral("更新日志："), this);
    root->addWidget(notesLbl);

    auto* notesEdit = new QPlainTextEdit(this);
    notesEdit->setReadOnly(true);
    notesEdit->setPlainText(m_info.releaseNotes.isEmpty()
                                ? QStringLiteral("本次更新未附带详细更新说明，可前往 GitHub Release 页面查看详情。")
                                : m_info.releaseNotes);
    root->addWidget(notesEdit, 1);

    m_statusLabel = new QLabel(this);
    m_statusLabel->setProperty("muted", true);
    m_statusLabel->setVisible(false);
    root->addWidget(m_statusLabel);

    m_progressBar = new QProgressBar(this);
    m_progressBar->setRange(0, 100);
    m_progressBar->setValue(0);
    m_progressBar->setVisible(false);
    root->addWidget(m_progressBar);

    auto* btnRow = new QHBoxLayout();
    btnRow->setSpacing(8);

    m_btnSkip = new QPushButton(QStringLiteral("跳过此版本"), this);
    m_btnOpenPage = new QPushButton(QStringLiteral("打开发布页"), this);
    m_btnDownload = new QPushButton(QStringLiteral("内置下载压缩包..."), this);
    m_btnDownload->setProperty("accent", true);
    m_btnDownload->setEnabled(!m_info.assetDownloadUrl.isEmpty());
    if (m_info.assetDownloadUrl.isEmpty()) {
        m_btnDownload->setToolTip(QStringLiteral("该 Release 未附带可下载的压缩包资产，请前往发布页查看"));
    }
    m_btnClose = new QPushButton(QStringLiteral("稍后再说"), this);

    btnRow->addWidget(m_btnSkip);
    btnRow->addStretch(1);
    btnRow->addWidget(m_btnOpenPage);
    btnRow->addWidget(m_btnDownload);
    btnRow->addWidget(m_btnClose);
    root->addLayout(btnRow);

    connect(m_btnSkip, &QPushButton::clicked, this, [this]() {
        auto& cfg = AppConfig::instance();
        cfg.setSkippedUpdateVersion(m_info.version);
        cfg.save();
        accept();
    });
    connect(m_btnOpenPage, &QPushButton::clicked, this, [this]() {
        if (!m_info.htmlUrl.isEmpty()) {
            QDesktopServices::openUrl(QUrl(m_info.htmlUrl));
        }
    });
    connect(m_btnDownload, &QPushButton::clicked, this, &UpdateDialog::onStartDownload);
    connect(m_btnClose, &QPushButton::clicked, this, [this]() {
        if (m_downloader.isDownloading()) {
            m_downloader.cancelDownload();
            return;
        }
        reject();
    });

    connect(&m_downloader, &UpdateChecker::downloadProgress, this, [this](qint64 rec, qint64 total) {
        if (total > 0) {
            m_progressBar->setRange(0, 100);
            m_progressBar->setValue(static_cast<int>((rec * 100) / total));
            m_statusLabel->setText(QStringLiteral("正在下载：%1 / %2")
                                       .arg(MediaTypes::formatFileSize(rec),
                                            MediaTypes::formatFileSize(total)));
        } else {
            m_progressBar->setRange(0, 0);
            m_statusLabel->setText(QStringLiteral("正在下载：%1").arg(MediaTypes::formatFileSize(rec)));
        }
    });

    connect(&m_downloader, &UpdateChecker::downloadFinished, this,
            [this](bool ok, const QString& savedPath, const QString& errMsg) {
                m_btnDownload->setEnabled(!m_info.assetDownloadUrl.isEmpty());
                m_btnClose->setText(QStringLiteral("关闭"));
                if (!ok) {
                    m_progressBar->setVisible(false);
                    m_statusLabel->setText(errMsg);
                    return;
                }
                m_lastSavedPath = savedPath;
                m_progressBar->setRange(0, 100);
                m_progressBar->setValue(100);
                m_statusLabel->setText(QStringLiteral("下载完成：%1").arg(savedPath));

                const auto ans = QMessageBox::information(
                    this,
                    QStringLiteral("下载完成"),
                    QStringLiteral("新版压缩包已保存至：\n%1\n\n是否在资源管理器中定位该文件？解压后覆盖原目录即可完成升级。")
                        .arg(QDir::toNativeSeparators(savedPath)),
                    QMessageBox::Yes | QMessageBox::No,
                    QMessageBox::Yes);
                if (ans == QMessageBox::Yes) {
                    FileOperations::revealInExplorer(savedPath);
                }
            });
}

UpdateDialog::~UpdateDialog() {
    m_downloader.cancelDownload();
}

void UpdateDialog::onStartDownload() {
    if (m_info.assetDownloadUrl.isEmpty()) {
        return;
    }

    QString downloadsDir = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    if (downloadsDir.isEmpty()) {
        downloadsDir = QDir::homePath();
    }
    const QString suggested = QDir::cleanPath(
        downloadsDir + QLatin1Char('/') +
        (m_info.assetName.isEmpty() ? QStringLiteral("Iris_Portable.zip") : m_info.assetName));

    const QString savePath = QFileDialog::getSaveFileName(
        this,
        QStringLiteral("选择新版压缩包保存位置"),
        suggested,
        QStringLiteral("压缩包/安装包 (*.zip *.7z *.exe);;所有文件 (*.*)"));
    if (savePath.isEmpty()) {
        return;
    }

    m_statusLabel->setVisible(true);
    m_statusLabel->setText(QStringLiteral("正在连接 GitHub 下载..."));
    m_progressBar->setVisible(true);
    m_progressBar->setRange(0, 0);
    m_btnDownload->setEnabled(false);
    m_btnClose->setText(QStringLiteral("取消下载"));

    m_downloader.downloadAsset(m_info.assetDownloadUrl, savePath);
}

} // namespace iris
