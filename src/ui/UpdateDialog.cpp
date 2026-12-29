#include "ui/UpdateDialog.h"

#include "core/AppConfig.h"
#include "core/AppVersion.h"
#include "core/FileOperations.h"
#include "core/MediaTypes.h"
#include "ui/ThemeManager.h"
#include "ui/WarmHostManager.h"
#include "update/UpdatePackage.h"

#include <QApplication>
#include <QFutureWatcher>
#include <QTimer>
#include <QtConcurrentRun>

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
    setMinimumSize(510, 390);
    resize(610, 480);
    ThemeManager::instance().registerWindow(this);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 16, 16, 16);
    root->setSpacing(10);

    auto* heading = new QLabel(
        QStringLiteral("发现新版本：%1（当前 v%2）").arg(m_info.tagName, appinfo::currentVersion()),
        this);
    heading->setTextFormat(Qt::PlainText);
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
        metaLbl->setTextFormat(Qt::PlainText);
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
    m_statusLabel->setTextFormat(Qt::PlainText);
    m_statusLabel->setWordWrap(true);
    m_usePatch = info.patch.valid();
    if (info.full.valid()) {
        const auto bytes = m_usePatch ? info.patch.bytes : info.full.bytes;
        m_statusLabel->setText(QStringLiteral("%1 · %2。校验通过后重启更新，保留设置、播放记录和个人文件。")
            .arg(m_usePatch ? QStringLiteral("增量更新") : QStringLiteral("完整更新"), MediaTypes::formatFileSize(bytes)));
    } else {
        m_statusLabel->setText(QStringLiteral("此来源或版本不支持自动覆盖，可下载完整包。"));
    }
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
    m_btnDownload = new QPushButton(QStringLiteral("仅下载…"), this);
    m_btnInstall = new QPushButton(QStringLiteral("下载并更新"), this);
    m_btnInstall->setProperty("accent", true);
    m_btnInstall->setVisible(info.full.valid());
    m_btnInstall->setEnabled(info.full.valid());
    m_btnInstall->setDefault(info.full.valid());
    m_btnDownload->setProperty("accent", !info.full.valid());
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
    btnRow->addWidget(m_btnInstall);
    root->addLayout(btnRow);

    connect(m_btnSkip, &QPushButton::clicked, this, [this]() {
        auto& cfg = AppConfig::instance();
        cfg.setSkippedUpdateVersion(m_info.version);
        cfg.save();
        accept();
    });
    connect(m_btnOpenPage, &QPushButton::clicked, this, [this]() {
        if (QUrl(m_info.htmlUrl).scheme() == QStringLiteral("https")) {
            QDesktopServices::openUrl(QUrl(m_info.htmlUrl));
        }
    });
    connect(m_btnInstall, &QPushButton::clicked, this, &UpdateDialog::startInstall);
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
            [this](bool ok, const QString& savedPath, const QString& errMsg, bool canceled) {
                if (!ok) {
                    showFailure(errMsg, canceled);
                    return;
                }
                if (m_package) {
                    verifyDownload();
                    return;
                }
                setBusy(false, QStringLiteral("已下载完整包。"));
                m_progressBar->setRange(0, 100);
                m_progressBar->setValue(100);
                m_statusLabel->setText(QStringLiteral("下载完成：%1").arg(savedPath));

                const auto ans = QMessageBox::information(
                    this,
                    QStringLiteral("下载完成"),
                    QStringLiteral("已保存至：\n%1\n\n是否在资源管理器中定位该文件？请先核对发布方和文件校验值。")
                        .arg(QDir::toNativeSeparators(savedPath)),
                    QMessageBox::Yes | QMessageBox::No,
                    QMessageBox::Yes);
                if (ans == QMessageBox::Yes) {
                    FileOperations::revealInExplorer(savedPath);
                }
            });
}

UpdateDialog::~UpdateDialog() {
    disconnect(&m_downloader, nullptr, this, nullptr);
    m_downloader.cancelDownload();
}

void UpdateDialog::setBusy(bool busy, const QString& message) {
    m_btnInstall->setEnabled(!busy && m_info.full.valid());
    m_btnDownload->setEnabled(!busy && !m_info.assetDownloadUrl.isEmpty());
    m_btnSkip->setEnabled(!busy);
    m_btnClose->setText(busy ? QStringLiteral("取消下载") : QStringLiteral("关闭"));
    m_progressBar->setVisible(busy);
    m_progressBar->setRange(0, busy ? 0 : 100);
    m_statusLabel->setText(message);
}

void UpdateDialog::startInstall() {
    QString error;
    m_package = UpdatePackage::create(QCoreApplication::applicationDirPath(), error);
    if (!m_package) { setBusy(false, error); return; }
    const auto asset = m_usePatch ? m_info.patch : m_info.full;
    setBusy(true, QStringLiteral("正在连接 GitHub…"));
    m_downloader.downloadAsset(asset.url, m_package->archivePath(), asset.bytes);
}

void UpdateDialog::showFailure(const QString& error, bool canceled) {
    if (m_package && m_usePatch && !canceled) {
        m_usePatch = false;
        m_btnInstall->setText(QStringLiteral("改用完整包"));
        setBusy(false, QStringLiteral("%1 可改用完整包（%2）。")
            .arg(error, MediaTypes::formatFileSize(m_info.full.bytes)));
    } else {
        setBusy(false, error);
    }
    m_package.reset();
}

void UpdateDialog::verifyDownload() {
    setBusy(true, QStringLiteral("正在核对更新包和当前程序文件…"));
    m_btnClose->setText(QStringLiteral("取消"));
    auto* watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcher<QString>::finished, this, [this, watcher]() {
        const auto error = watcher->result();
        watcher->deleteLater();
        if (!isVisible()) return;
        if (!error.isEmpty()) {
            showFailure(error);
            return;
        }
        const auto answer = QMessageBox::question(this, QStringLiteral("重启并更新"),
            QStringLiteral("已校验 %1。现在关闭当前 Iris 的所有窗口并原地更新吗？\n"
                           "如有未保存的编辑，会逐一询问。取消退出会停止本次更新。").arg(m_info.tagName),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
        if (answer != QMessageBox::Yes) { reject(); return; }
        auto* manager = qApp->findChild<WarmHostManager*>(Qt::FindDirectChildrenOnly);
        if (!manager) {
            setBusy(false, QStringLiteral("当前启动方式无法重启更新，请从 Iris.exe 启动。"));
            return;
        }
        m_installRequested = true;
        QTimer::singleShot(0, manager, [manager, package = m_package]() { manager->restartToUpdate(package); });
        accept();
    });
    const auto asset = m_usePatch ? m_info.patch : m_info.full;
    watcher->setFuture(QtConcurrent::run([package = m_package, asset, version = m_info.version, delta = m_usePatch]() {
        QString error;
        if (!package->stageArchive(asset, version, delta, error) && error.isEmpty())
            error = QStringLiteral("更新包验证失败，未替换文件。");
        return error;
    }));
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

    m_package.reset();
    setBusy(true, QStringLiteral("正在连接 GitHub…"));
    m_downloader.downloadAsset(m_info.assetDownloadUrl, savePath, m_info.assetSizeBytes);
}

} // namespace iris
