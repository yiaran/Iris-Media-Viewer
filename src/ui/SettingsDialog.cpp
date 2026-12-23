#include "ui/SettingsDialog.h"

#include "core/AppConfig.h"
#include "core/AppVersion.h"
#include "core/MediaTypes.h"
#include "core/UpdateChecker.h"
#include "core/WinIntegration.h"
#include "ui/ThemeManager.h"
#include "ui/UpdateDialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QUrl>
#include <QVBoxLayout>

namespace iris {

SettingsDialog::SettingsDialog(const QString& activeRenderBackend,
                               qint64 currentCacheBytes,
                               QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(QStringLiteral("Iris 设置"));
    setMinimumSize(540, 500);
    ThemeManager::instance().registerWindow(this);

    auto& cfg = AppConfig::instance();

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(14, 14, 14, 14);
    root->setSpacing(12);

    auto* tabs = new QTabWidget(this);

    // Tab 1: General & Appearance
    auto* genPage = new QWidget(tabs);
    auto* genLay = new QVBoxLayout(genPage);
    genLay->setContentsMargins(12, 12, 12, 12);
    genLay->setSpacing(10);

    auto* genForm = new QFormLayout();
    genForm->setSpacing(10);

    m_themeCombo = new QComboBox(genPage);
    m_themeCombo->addItem(QStringLiteral("跟随 Windows 系统"), static_cast<int>(ThemeMode::System));
    m_themeCombo->addItem(QStringLiteral("深色模式"), static_cast<int>(ThemeMode::Dark));
    m_themeCombo->addItem(QStringLiteral("浅色模式"), static_cast<int>(ThemeMode::Light));
    m_themeCombo->setCurrentIndex(static_cast<int>(cfg.themeMode()));

    m_wheelCombo = new QComboBox(genPage);
    m_wheelCombo->addItem(QStringLiteral("缩放图片（按住 Ctrl 切换上下张）"), static_cast<int>(WheelActionMode::Zoom));
    m_wheelCombo->addItem(QStringLiteral("切换上下张（按住 Ctrl 缩放图片）"), static_cast<int>(WheelActionMode::Navigate));
    m_wheelCombo->setCurrentIndex(static_cast<int>(cfg.wheelActionMode()));

    genForm->addRow(QStringLiteral("界面主题："), m_themeCombo);
    genForm->addRow(QStringLiteral("鼠标滚轮行为："), m_wheelCombo);
    genLay->addLayout(genForm);

    m_filmstripDefaultCheck = new QCheckBox(QStringLiteral("打开媒体时默认展开底部缩略图胶片条"), genPage);
    m_filmstripDefaultCheck->setChecked(cfg.showFilmstripByDefault());

    m_confirmOverwriteCheck = new QCheckBox(QStringLiteral("首次覆盖保存原图前弹窗确认（保护原图安全）"), genPage);
    m_confirmOverwriteCheck->setChecked(cfg.confirmBeforeOverwrite());

    genLay->addWidget(m_filmstripDefaultCheck);
    genLay->addWidget(m_confirmOverwriteCheck);
    genLay->addStretch(1);
    tabs->addTab(genPage, QStringLiteral("常规与外观"));

    // Tab 2: Performance, Background Warm-Standby & Render Engine
    auto* perfPage = new QWidget(tabs);
    auto* perfLay = new QVBoxLayout(perfPage);
    perfLay->setContentsMargins(12, 12, 12, 12);
    perfLay->setSpacing(10);

    auto* warmGroup = new QGroupBox(QStringLiteral("后台极速秒开（可选）"), perfPage);
    auto* warmLay = new QVBoxLayout(warmGroup);
    warmLay->setSpacing(8);

    m_residentCheck = new QCheckBox(
        QStringLiteral("关闭窗口后保留轻量后台常驻托盘（闲置自动回收内存，下次双击图片 ~30~80ms 秒开）"),
        warmGroup);
    m_residentCheck->setChecked(cfg.keepResidentInBackground());

    m_autoStartCheck = new QCheckBox(
        QStringLiteral("开机登录延迟 12 秒静默预热到托盘（解决开机首次打开图片慢，不拖慢开机速度）"),
        warmGroup);
    m_autoStartCheck->setChecked(cfg.autoStartInBackground() || WinIntegration::isBackgroundAutoStartEnabled());
    m_autoStartCheck->setEnabled(cfg.keepResidentInBackground());

    connect(m_residentCheck, &QCheckBox::toggled, this, [this](bool on) {
        m_autoStartCheck->setEnabled(on);
        if (!on) {
            m_autoStartCheck->setChecked(false);
        }
    });

    auto* winModeRow = new QHBoxLayout();
    winModeRow->addWidget(new QLabel(QStringLiteral("常驻模式下双击新文件："), warmGroup));
    m_windowBehaviorCombo = new QComboBox(warmGroup);
    m_windowBehaviorCombo->addItem(QStringLiteral("新开独立窗口（支持多图并排对比）"), true);
    m_windowBehaviorCombo->addItem(QStringLiteral("复用当前已打开窗口"), false);
    m_windowBehaviorCombo->setCurrentIndex(cfg.multiWindowOnOpen() ? 0 : 1);
    winModeRow->addWidget(m_windowBehaviorCombo, 1);

    warmLay->addWidget(m_residentCheck);
    warmLay->addWidget(m_autoStartCheck);
    warmLay->addLayout(winModeRow);
    perfLay->addWidget(warmGroup);

    auto* renderGroup = new QGroupBox(QStringLiteral("图片渲染加速引擎"), perfPage);
    auto* renderForm = new QFormLayout(renderGroup);
    renderForm->setSpacing(8);

    m_renderCombo = new QComboBox(renderGroup);
    m_renderCombo->addItem(QStringLiteral("智能混合（推荐：CPU 极速秒开，进入编辑时按需激活 GPU 加速）"), static_cast<int>(RenderEngineMode::AutoGpu));
    m_renderCombo->addItem(QStringLiteral("始终 GPU 硬件加速（OpenGL + GLSL 实时调色）"), static_cast<int>(RenderEngineMode::GpuOpenGL));
    m_renderCombo->addItem(QStringLiteral("始终 CPU 兼容优化（QPainter + 视口局部重绘缓存）"), static_cast<int>(RenderEngineMode::CpuSoftware));
    m_renderCombo->setCurrentIndex(static_cast<int>(cfg.renderEngineMode()));

    auto* activeLbl = new QLabel(activeRenderBackend, renderGroup);
    activeLbl->setStyleSheet(QStringLiteral("font-weight: 600; color: #3B82F6;"));

    renderForm->addRow(QStringLiteral("渲染模式："), m_renderCombo);
    renderForm->addRow(QStringLiteral("当前生效后端："), activeLbl);
    perfLay->addWidget(renderGroup);

    auto* cacheGroup = new QGroupBox(QStringLiteral("内存预加载缓存与历史记录"), perfPage);
    auto* cacheLay = new QVBoxLayout(cacheGroup);
    auto* cacheForm = new QFormLayout();

    m_cacheSpin = new QSpinBox(cacheGroup);
    m_cacheSpin->setRange(64, 2048);
    m_cacheSpin->setSingleStep(64);
    m_cacheSpin->setSuffix(QStringLiteral(" MB"));
    m_cacheSpin->setValue(cfg.cacheBudgetMB());

    m_cacheUsageLabel = new QLabel(MediaTypes::formatFileSize(currentCacheBytes), cacheGroup);
    cacheForm->addRow(QStringLiteral("LRU 预加载内存上限："), m_cacheSpin);
    cacheForm->addRow(QStringLiteral("当前已占内存："), m_cacheUsageLabel);
    cacheLay->addLayout(cacheForm);

    auto* cacheBtns = new QHBoxLayout();
    auto* btnClearCache = new QPushButton(QStringLiteral("立即清空图像缓存"), cacheGroup);
    auto* btnClearHistory = new QPushButton(QStringLiteral("清除音视频续播记忆"), cacheGroup);
    cacheBtns->addWidget(btnClearCache);
    cacheBtns->addWidget(btnClearHistory);
    cacheLay->addLayout(cacheBtns);

    connect(btnClearCache, &QPushButton::clicked, this, [this]() {
        emit clearCacheRequested();
        m_cacheUsageLabel->setText(QStringLiteral("0 B"));
    });
    connect(btnClearHistory, &QPushButton::clicked, this, [this]() {
        AppConfig::instance().clearPlaybackHistory();
        QMessageBox::information(this, QStringLiteral("已清除"), QStringLiteral("已清空全部音视频播放进度记忆。"));
    });

    perfLay->addWidget(cacheGroup);
    perfLay->addStretch(1);
    tabs->addTab(perfPage, QStringLiteral("性能与渲染"));

    // Tab 3: Windows System Integration
    auto* winPage = new QWidget(tabs);
    auto* winLay = new QVBoxLayout(winPage);
    winLay->setContentsMargins(12, 12, 12, 12);
    winLay->setSpacing(10);

    auto* assocGroup = new QGroupBox(QStringLiteral("Windows 文件关联（用户级 HKCU，无需管理员权限）"), winPage);
    auto* assocLay = new QVBoxLayout(assocGroup);
    assocLay->setSpacing(8);

    m_assocStatusLabel = new QLabel(assocGroup);
    assocLay->addWidget(m_assocStatusLabel);

    m_assocImgCheck = new QCheckBox(QStringLiteral("关联图片格式（JPG/PNG/WebP/GIF/BMP/SVG/TIFF/HEIC/AVIF 等）"), assocGroup);
    m_assocImgCheck->setChecked(true);
    m_assocVidCheck = new QCheckBox(QStringLiteral("关联视频格式（MP4/MKV/AVI/MOV/WebM 等）"), assocGroup);
    m_assocVidCheck->setChecked(true);
    m_assocAudCheck = new QCheckBox(QStringLiteral("关联音频格式（MP3/FLAC/WAV/OGG/AAC/M4A 等）"), assocGroup);
    m_assocAudCheck->setChecked(true);

    assocLay->addWidget(m_assocImgCheck);
    assocLay->addWidget(m_assocVidCheck);
    assocLay->addWidget(m_assocAudCheck);

    auto* assocBtns = new QHBoxLayout();
    auto* btnReg = new QPushButton(QStringLiteral("一键注册关联"), assocGroup);
    btnReg->setProperty("accent", true);
    auto* btnUnreg = new QPushButton(QStringLiteral("清理关联"), assocGroup);
    auto* btnDefaultApps = new QPushButton(QStringLiteral("打开系统默认应用设置"), assocGroup);
    assocBtns->addWidget(btnReg);
    assocBtns->addWidget(btnUnreg);
    assocBtns->addWidget(btnDefaultApps);
    assocLay->addLayout(assocBtns);

    auto* assocTip = new QLabel(
        QStringLiteral("说明：关联将自动指向轻量化启动壳 Iris.exe，配合后台常驻可实现极速秒开。若要设为双击默认程序，请在点击注册后前往系统「默认应用」中选择 Iris。"),
        assocGroup);
    assocTip->setWordWrap(true);
    assocTip->setProperty("muted", true);
    assocTip->setStyleSheet(QStringLiteral("font-size: 11px;"));
    assocLay->addWidget(assocTip);

    connect(btnReg, &QPushButton::clicked, this, [this]() {
        QString err;
        const bool ok = WinIntegration::registerUserFileAssociations(
            QCoreApplication::applicationFilePath(),
            m_assocImgCheck->isChecked(),
            m_assocVidCheck->isChecked(),
            m_assocAudCheck->isChecked(),
            &err);
        refreshAssocStatus();
        if (ok) {
            QMessageBox::information(this, QStringLiteral("注册成功"),
                                     QStringLiteral("已完成用户级 Windows 文件关联注册！\n你现在可以通过右键「打开方式」或系统「默认应用」使用 Iris 打开媒体文件。"));
        } else {
            QMessageBox::warning(this, QStringLiteral("注册失败"), err);
        }
    });
    connect(btnUnreg, &QPushButton::clicked, this, [this]() {
        QString err;
        WinIntegration::unregisterUserFileAssociations(&err);
        refreshAssocStatus();
        QMessageBox::information(this, QStringLiteral("已清理"), QStringLiteral("已清理 Iris 写入的用户级注册表关联项。"));
    });
    connect(btnDefaultApps, &QPushButton::clicked, this, []() {
        WinIntegration::openWindowsDefaultAppsSettings();
    });

    winLay->addWidget(assocGroup);

    auto* uninstGroup = new QGroupBox(QStringLiteral("一键卸载 Iris"), winPage);
    auto* uninstLay = new QHBoxLayout(uninstGroup);
    uninstLay->setSpacing(10);
    auto* uninstDesc = new QLabel(
        QStringLiteral("启动独立卸载程序，可一键关闭后台常驻并清理文件关联、开机自启、配置/续播记录及程序目录。"),
        uninstGroup);
    uninstDesc->setWordWrap(true);
    uninstDesc->setProperty("muted", true);
    auto* btnLaunchUninst = new QPushButton(QStringLiteral("启动一键卸载..."), uninstGroup);
    btnLaunchUninst->setProperty("danger", true);
    uninstLay->addWidget(uninstDesc, 1);
    uninstLay->addWidget(btnLaunchUninst);

    connect(btnLaunchUninst, &QPushButton::clicked, this, [this]() {
        const QString uninstPath = QDir::cleanPath(
            QCoreApplication::applicationDirPath() + QStringLiteral("/Uninstall.exe"));
        if (!QFileInfo::exists(uninstPath)) {
            QMessageBox::warning(
                this,
                QStringLiteral("未找到卸载程序"),
                QStringLiteral("未在当前程序目录找到 Uninstall.exe：\n%1").arg(uninstPath));
            return;
        }
        if (QProcess::startDetached(uninstPath, {})) {
            reject();
        } else {
            QMessageBox::warning(this, QStringLiteral("启动失败"), QStringLiteral("无法启动 Uninstall.exe。"));
        }
    });

    winLay->addWidget(uninstGroup);
    winLay->addStretch(1);
    tabs->addTab(winPage, QStringLiteral("系统集成"));

    // Tab 4: About & Updates (GitHub Releases API, manual by default)
    auto* aboutPage = new QWidget(tabs);
    auto* aboutLay = new QVBoxLayout(aboutPage);
    aboutLay->setContentsMargins(12, 12, 12, 12);
    aboutLay->setSpacing(10);

    auto* infoGroup = new QGroupBox(QStringLiteral("关于 Iris 轻影"), aboutPage);
    auto* infoLay = new QVBoxLayout(infoGroup);
    infoLay->setSpacing(6);
    auto* verLbl = new QLabel(
        QStringLiteral("Iris 轻影  v%1  （C++20 + Qt 6.12 · 轻便高性能图片/视频/音频播放器）")
            .arg(appinfo::currentVersion()),
        infoGroup);
    verLbl->setStyleSheet(QStringLiteral("font-weight: 600;"));
    auto* descLbl = new QLabel(
        QStringLiteral("支持双渲染引擎自由切换、极轻后台预热秒开、内置裁剪/调色/马赛克与标注编辑，以及视频截图联动编辑。"),
        infoGroup);
    descLbl->setWordWrap(true);
    descLbl->setProperty("muted", true);
    infoLay->addWidget(verLbl);
    infoLay->addWidget(descLbl);
    aboutLay->addWidget(infoGroup);

    auto* updGroup = new QGroupBox(QStringLiteral("检查更新（GitHub Releases）"), aboutPage);
    auto* updLay = new QVBoxLayout(updGroup);
    updLay->setSpacing(8);

    auto* repoForm = new QFormLayout();
    m_repoSlugEdit = new QLineEdit(updGroup);
    m_repoSlugEdit->setPlaceholderText(QStringLiteral("例如：username/Iris-Media-Viewer"));
    m_repoSlugEdit->setText(UpdateChecker::effectiveRepoSlug());
    repoForm->addRow(QStringLiteral("GitHub 仓库："), m_repoSlugEdit);
    updLay->addLayout(repoForm);

    m_autoUpdateCheck = new QCheckBox(
        QStringLiteral("允许启动空闲后每 24 小时后台静默检查更新（默认关闭，仅手动点击检查）"),
        updGroup);
    m_autoUpdateCheck->setChecked(cfg.autoCheckUpdates());
    updLay->addWidget(m_autoUpdateCheck);

    auto* updBtnRow = new QHBoxLayout();
    m_btnCheckUpdate = new QPushButton(QStringLiteral("立即检查更新"), updGroup);
    m_btnCheckUpdate->setProperty("accent", true);
    auto* btnOpenRepo = new QPushButton(QStringLiteral("打开 GitHub 主页"), updGroup);
    updBtnRow->addWidget(m_btnCheckUpdate);
    updBtnRow->addWidget(btnOpenRepo);
    updBtnRow->addStretch(1);
    updLay->addLayout(updBtnRow);

    m_updateStatusLabel = new QLabel(QStringLiteral("点击「立即检查更新」从 GitHub Releases 获取最新版本信息。"), updGroup);
    m_updateStatusLabel->setWordWrap(true);
    m_updateStatusLabel->setProperty("muted", true);
    updLay->addWidget(m_updateStatusLabel);

    m_updateChecker = new UpdateChecker(this);
    connect(m_btnCheckUpdate, &QPushButton::clicked, this, [this]() {
        const QString slug = m_repoSlugEdit->text().trimmed();
        m_btnCheckUpdate->setEnabled(false);
        m_updateStatusLabel->setText(QStringLiteral("正在连接 GitHub 检查最新版本..."));
        m_updateChecker->checkLatestRelease(slug, false);
    });
    connect(btnOpenRepo, &QPushButton::clicked, this, [this]() {
        const QString slug = m_repoSlugEdit->text().trimmed();
        if (!appinfo::isRepoSlugConfigured(slug)) {
            QMessageBox::information(
                this,
                QStringLiteral("尚未配置仓库"),
                QStringLiteral("请先在上方输入框填入你创建的 GitHub「用户名/仓库名」，例如：yourname/Iris-Media-Viewer。"));
            return;
        }
        QDesktopServices::openUrl(QUrl(QStringLiteral("https://github.com/%1").arg(slug)));
    });
    connect(m_updateChecker, &UpdateChecker::updateAvailable, this, [this](const ReleaseInfo& info, bool) {
        m_btnCheckUpdate->setEnabled(true);
        m_updateStatusLabel->setText(QStringLiteral("发现新版本 %1！").arg(info.tagName));
        UpdateDialog dlg(info, this);
        dlg.exec();
    });
    connect(m_updateChecker, &UpdateChecker::upToDate, this, [this](const QString& cur, const QString&, bool) {
        m_btnCheckUpdate->setEnabled(true);
        m_updateStatusLabel->setText(QStringLiteral("当前已是最新版本（v%1）。").arg(cur));
    });
    connect(m_updateChecker, &UpdateChecker::checkFailed, this, [this](const QString& err, bool) {
        m_btnCheckUpdate->setEnabled(true);
        m_updateStatusLabel->setText(err);
    });

    aboutLay->addWidget(updGroup);
    aboutLay->addStretch(1);
    tabs->addTab(aboutPage, QStringLiteral("关于与更新"));

    root->addWidget(tabs, 1);

    auto* bottomRow = new QHBoxLayout();
    bottomRow->addStretch(1);
    auto* btnCancel = new QPushButton(QStringLiteral("取消"), this);
    auto* btnOk = new QPushButton(QStringLiteral("保存并应用"), this);
    btnOk->setProperty("accent", true);
    bottomRow->addWidget(btnCancel);
    bottomRow->addWidget(btnOk);
    root->addLayout(bottomRow);

    connect(btnCancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(btnOk, &QPushButton::clicked, this, &SettingsDialog::applyAndClose);

    refreshAssocStatus();
}

void SettingsDialog::refreshAssocStatus() {
    const bool reg = WinIntegration::isFileAssociationRegistered();
    m_assocStatusLabel->setText(
        reg ? QStringLiteral("当前状态：已注册至当前用户「打开方式 / 默认应用」")
            : QStringLiteral("当前状态：尚未注册 Windows 文件关联"));
}

void SettingsDialog::applyAndClose() {
    auto& cfg = AppConfig::instance();
    cfg.setThemeMode(static_cast<ThemeMode>(m_themeCombo->currentData().toInt()));
    cfg.setWheelActionMode(static_cast<WheelActionMode>(m_wheelCombo->currentData().toInt()));
    cfg.setShowFilmstripByDefault(m_filmstripDefaultCheck->isChecked());
    cfg.setConfirmBeforeOverwrite(m_confirmOverwriteCheck->isChecked());
    cfg.setRenderEngineMode(static_cast<RenderEngineMode>(m_renderCombo->currentData().toInt()));
    cfg.setKeepResidentInBackground(m_residentCheck->isChecked());
    cfg.setAutoStartInBackground(m_residentCheck->isChecked() && m_autoStartCheck->isChecked());
    cfg.setMultiWindowOnOpen(m_windowBehaviorCombo->currentData().toBool());
    cfg.setAutoCheckUpdates(m_autoUpdateCheck->isChecked());
    cfg.setUpdateRepoSlug(m_repoSlugEdit->text().trimmed());
    cfg.setCacheBudgetMB(m_cacheSpin->value());
    cfg.save();

    emit settingsApplied();
    accept();
}

} // namespace iris
