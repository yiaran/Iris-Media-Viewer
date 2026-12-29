#include "ui/MainWindow.h"

#include "core/AppConfig.h"
#include "core/FileOperations.h"
#include "image/ImageLoader.h"
#include "image/ImageProcessor.h"
#include "image/ImageViewportWidget.h"
#include "media/MediaPlayerView.h"
#include "ui/AnimControlBar.h"
#include "ui/EditToolbar.h"
#include "ui/FilmstripWidget.h"
#include "ui/MetadataPanel.h"
#include "ui/OverlayHudWidget.h"
#include "ui/PlaylistPanel.h"
#include "ui/SettingsDialog.h"
#include "ui/ThemeManager.h"

#include <QAbstractSpinBox>
#include <QAction>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPointer>
#include <QPainter>
#include <QSplitter>
#include <QPushButton>
#include <QRandomGenerator>
#include <QSignalBlocker>
#include <QApplication>
#include <QStackedWidget>
#include <QStatusBar>
#include <QSvgWidget>
#include <QThreadPool>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <utility>

namespace iris {

namespace {
// The full name remains available to the tooltip and accessibility API.
class FileLabel final : public QLabel {
public:
    using QLabel::QLabel;
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        const QRect area = contentsRect();
        painter.setPen(palette().windowText().color());
        painter.drawText(area, Qt::AlignVCenter | Qt::AlignLeft | Qt::TextSingleLine,
                         fontMetrics().elidedText(text(), Qt::ElideMiddle, area.width()));
    }
};
} // namespace

MainWindow::MainWindow(std::optional<RenderEngineMode> sessionRenderOverride,
                       const QString& pendingPath,
                       ImageCache* sharedCache,
                       QWidget* parent)
    : QMainWindow(parent)
    , m_scanner(this)
    , m_editDoc(this)
    , m_sessionRenderOverride(sessionRenderOverride) {
    if (sharedCache) {
        m_imageCache = sharedCache;
    } else {
        m_ownedCache = std::make_unique<ImageCache>(this);
        m_imageCache = m_ownedCache.get();
    }

    // Start the actual request while the toolbar, canvas and fonts are being prepared.
    // openInitialTarget() joins it once the window can accept results.
    if (!pendingPath.isEmpty()) m_imageCache->prepareFirstImage(pendingPath, m_imageTokenTracker);

    setWindowTitle(QStringLiteral("Iris 轻影"));
    setAcceptDrops(true);
    resize(1220, 780);

    const auto& cfg = AppConfig::instance();
    m_imageCache->setMemoryBudgetMB(cfg.cacheBudgetMB());

    m_editDoc.setSharedCache(m_imageCache);
    setupToolBar();
    setupCentralArea();
    setupStatusBar();
    setupConnections();

    m_imageViewport->setDarkTheme(ThemeManager::instance().isDarkActive());
    m_imageViewport->setWheelActionMode(cfg.wheelActionMode());
    m_statusBackend = m_imageViewport->activeBackendName();
    updateToolbarState();
}

MainWindow::~MainWindow() {
    m_alive->store(false, std::memory_order_release);
    cancelPendingRequests();
    m_scanner.cancel();
    if (m_mediaView) {
        m_mediaView->stopAndSaveProgress();
    }
    AppConfig::instance().save();
}

void MainWindow::setupToolBar() {
    m_topBar = addToolBar(QStringLiteral("主工具栏"));
    m_topBar->setMovable(false);
    m_topBar->setFloatable(false);

    // Optional toolbar buttons and the compact menu share each command and shortcut.
    auto addBarAction = [this](const QString& title, int minWidth = 0) {
        auto* command = new QAction(title, m_topBar);
        auto* button = new QToolButton(m_topBar);
        button->setFocusPolicy(Qt::TabFocus);
        button->setDefaultAction(command);
        button->setToolButtonStyle(Qt::ToolButtonTextOnly);
        auto* slot = m_topBar->addWidget(button);
        m_quickCommands.append({command, slot, minWidth});
        return command;
    };

    auto* actOpen = addBarAction(QStringLiteral("打开"));
    actOpen->setShortcut(QKeySequence::Open);
    addAction(actOpen);
    connect(actOpen, &QAction::triggered, this, &MainWindow::actionOpenFileDialog);

    m_actReturnVideo = addBarAction(QStringLiteral("返回视频"));
    m_actReturnVideo->setToolTip(QStringLiteral("回到截图时的播放位置"));
    connect(m_actReturnVideo, &QAction::triggered, this, [this] {
        if (!m_returnVideoPath.isEmpty()) openFile(m_returnVideoPath, true, -1, m_returnVideoPosition);
    });
    m_navigationDivider = m_topBar->addSeparator();

    m_actPrev = addBarAction(QStringLiteral("上一张"), 360);
    m_actNext = addBarAction(QStringLiteral("下一张"), 360);
    connect(m_actPrev, &QAction::triggered, this, [this]() { navigateBy(-1); });
    connect(m_actNext, &QAction::triggered, this, [this]() { navigateBy(1); });

    m_zoomDivider = m_topBar->addSeparator();

    m_actZoomOut = addBarAction(QStringLiteral("缩小"), 650);
    m_actZoomFit = addBarAction(QStringLiteral("适配"), 470);
    m_actZoom100 = addBarAction(QStringLiteral("1:1"), 560);
    m_actZoomIn = addBarAction(QStringLiteral("放大"), 650);

    m_actZoomOut->setToolTip(QStringLiteral("缩小 (−)"));
    m_actZoomIn->setToolTip(QStringLiteral("放大 (+)"));
    m_actZoomFit->setToolTip(QStringLiteral("适应窗口 (0)"));
    m_actZoom100->setToolTip(QStringLiteral("原始像素 (1)"));
    connect(m_actZoomOut, &QAction::triggered, this, [this]() { m_imageViewport->zoomOut(); });
    connect(m_actZoomFit, &QAction::triggered, this, [this]() {
        m_suppressZoomHud = true;
        m_imageViewport->fitToWindow();
        m_suppressZoomHud = false;
        showHud(QStringLiteral("适应窗口 (%1%)")
                    .arg(static_cast<int>(std::lround(m_imageViewport->displayZoom() * 100.0))));
    });
    connect(m_actZoom100, &QAction::triggered, this, [this]() {
        m_suppressZoomHud = true;
        m_imageViewport->setActualPixels();
        m_suppressZoomHud = false;
        showHud(QStringLiteral("1:1 原始像素 (100%)"));
    });
    connect(m_actZoomIn, &QAction::triggered, this, [this]() { m_imageViewport->zoomIn(); });

    m_actMagnifier = addBarAction(QStringLiteral("放大镜取色"), 1100);
    m_actMagnifier->setCheckable(true);
    m_actMagnifier->setToolTip(QStringLiteral("开启像素级放大镜与 RGB/HEX 取色器 (P)"));
    connect(m_actMagnifier, &QAction::toggled, this, [this](bool on) {
        if (on) {
            if (m_editToolbar) m_editToolbar->resetToolToPan();
            m_imageViewport->setTool(CanvasTool::MagnifierPicker);
            showHud(QStringLiteral("像素放大镜取色：单击复制 HEX"), 1100);
        } else if (m_imageViewport->tool() == CanvasTool::MagnifierPicker) {
            m_imageViewport->setTool(CanvasTool::Pan);
        }
    });

    m_actEdit = addBarAction(QStringLiteral("编辑"));
    m_actEdit->setCheckable(true);
    m_actEdit->setToolTip(QStringLiteral("打开/关闭图片编辑工作台 (E)"));
    connect(m_actEdit, &QAction::triggered, this, [this](bool checked) {
        setSideDrawer(checked ? SideDrawerMode::Editor : SideDrawerMode::Hidden);
    });

    auto* more = m_moreButton = new QToolButton(m_topBar);
    more->setText(QStringLiteral("更多"));
    more->setToolTip(QStringLiteral("文件操作、显示与设置"));
    more->setFocusPolicy(Qt::TabFocus);
    more->setPopupMode(QToolButton::InstantPopup);
    auto* actions = new QMenu(more);
    more->setMenu(actions);
    m_actFileCopy = new QAction(QStringLiteral("复制图像\tCtrl+C"), this);
    m_actFileSaveAs = new QAction(QStringLiteral("另存副本…\tCtrl+Shift+S"), this);
    m_actFileRename = new QAction(QStringLiteral("重命名…\tF2"), this);
    m_actFileReveal = new QAction(QStringLiteral("在资源管理器中定位"), this);
    m_actFileTrash = new QAction(QStringLiteral("移至回收站\tDelete"), this);

    connect(m_actFileCopy, &QAction::triggered, this, &MainWindow::actionCopyCurrentImage);
    connect(m_actFileSaveAs, &QAction::triggered, this, [this]() { actionSaveCopyAs(); });
    connect(m_actFileRename, &QAction::triggered, this, &MainWindow::actionRenameCurrentFile);
    connect(m_actFileReveal, &QAction::triggered, this, [this]() {
        if (!m_currentFilePath.isEmpty() && !m_isVideoSnapshotDraft) {
            FileOperations::revealInExplorer(m_currentFilePath);
        }
    });
    connect(m_actFileTrash, &QAction::triggered, this, &MainWindow::actionDeleteCurrentFile);

    auto* spacer = new QWidget(m_topBar);
    spacer->setStyleSheet(QStringLiteral("background: transparent;"));
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    m_topBar->addWidget(spacer);

    m_actFilmstrip = addBarAction(QStringLiteral("胶片条"), 850);
    m_actFilmstrip->setCheckable(true);
    m_actFilmstrip->setToolTip(QStringLiteral("展开/折叠底部缩略图胶片条 (B)"));
    connect(m_actFilmstrip, &QAction::toggled, this, [this](bool on) {
        if (on) {
            auto* fs = ensureFilmstripCreated();
            fs->setVisible(true);
            fs->setActiveIndex(m_currentIndex);
        } else if (m_filmstrip) {
            m_filmstrip->setVisible(false);
        }
    });

    m_actPlaylist = addBarAction(QStringLiteral("列表"), 500);
    m_actPlaylist->setCheckable(true);
    m_actPlaylist->setToolTip(QStringLiteral("同目录播放列表 (L)"));
    connect(m_actPlaylist, &QAction::triggered, this, [this](bool checked) {
        setSideDrawer(checked ? SideDrawerMode::Playlist : SideDrawerMode::Hidden);
    });

    m_actMetadata = addBarAction(QStringLiteral("属性"), 940);
    m_actMetadata->setCheckable(true);
    m_actMetadata->setToolTip(QStringLiteral("查看 EXIF 与媒体元数据 (I)"));
    connect(m_actMetadata, &QAction::triggered, this, [this](bool checked) {
        setSideDrawer(checked ? SideDrawerMode::Metadata : SideDrawerMode::Hidden);
    });

    m_actSettings = new QAction(QStringLiteral("设置…\tCtrl+,"), this);
    connect(m_actSettings, &QAction::triggered, this, &MainWindow::actionOpenSettings);
    m_actFullscreen = addBarAction(QStringLiteral("全屏"), 730);
    m_actFullscreen->setToolTip(QStringLiteral("切换全屏 (F11)"));
    connect(m_actFullscreen, &QAction::triggered, this, &MainWindow::toggleFullscreenMode);
    m_topBar->addWidget(more);

    connect(actions, &QMenu::aboutToShow, this, [this, actions] {
        actions->clear();
        for (const auto& slot : std::as_const(m_quickCommands)) {
            if (slot.command->isVisible() && !slot.button->isVisible()) actions->addAction(slot.command);
        }
        if (!actions->isEmpty()) actions->addSeparator();
        if (MediaTypes::isImageKind(m_currentKind)) {
            auto* lock = actions->addAction(QStringLiteral("切图时保持缩放与位置\tV"), this,
                                            &MainWindow::toggleViewLock);
            lock->setCheckable(true);
            lock->setChecked(m_keepImageView);
            actions->addSeparator();
            actions->addAction(m_actFileCopy);
            actions->addAction(m_actFileSaveAs);
            actions->addSeparator();
        }
        if (!m_currentFilePath.isEmpty()) {
            actions->addAction(m_actFileReveal);
            actions->addAction(m_actFileRename);
            actions->addAction(m_actFileTrash);
            actions->addSeparator();
        }
        actions->addAction(QStringLiteral("检查更新…"), this, [this] {
            statusBar()->showMessage(QStringLiteral("正在检查更新…"), 3000);
            emit updateCheckRequested();
        });
        actions->addAction(m_actSettings);
    });
}

void MainWindow::layoutCommands(bool force) {
    const bool image = MediaTypes::isImageKind(m_currentKind);
    const bool playback = MediaTypes::isMediaPlaybackKind(m_currentKind);
    const bool hasContent = image || playback || m_files.rowCount() > 0;
    const bool nav = !playback && hasContent && !m_isVideoSnapshotDraft;
    // A normal page turn only changes the file and selection, not button geometry.
    const int mode = int(image) | (int(playback) << 1) | (int(hasContent) << 2) |
                     (int(nav) << 3) | (int(!m_returnVideoPath.isEmpty()) << 4);
    if (!force && mode == m_layoutMode) return;
    m_layoutMode = mode;
    m_actReturnVideo->setVisible(!m_returnVideoPath.isEmpty());
    int available = width() - (m_returnVideoPath.isEmpty() ? 0 : 90);
    m_actPrev->setVisible(nav);
    m_actNext->setVisible(nav);
    for (auto* act : {m_actZoomIn, m_actZoomOut, m_actZoom100, m_actZoomFit, m_actEdit, m_actMagnifier})
        act->setVisible(image);
    m_actFilmstrip->setVisible(hasContent);
    m_actPlaylist->setVisible(hasContent);
    m_actMetadata->setVisible(image || playback);
    m_actFullscreen->setVisible(!playback && hasContent);
    // Account for the actual font and style. Drop a whole priority group at
    // once, so paired commands never end up split across two menus.
    const auto threshold = [playback](const QuickCommand& slot) {
        return playback ? std::min(slot.minWidth, 480) : slot.minWidth;
    };
    while (available > 0) {
        int needed = m_moreButton->sizeHint().width() + 36 + (nav ? 28 : 0);
        int lowestPriority = 0;
        for (const auto& slot : std::as_const(m_quickCommands)) {
            if (!slot.command->isVisible() || available < threshold(slot)) continue;
            if (auto* w = m_topBar->widgetForAction(slot.button)) needed += w->sizeHint().width() + 4;
            lowestPriority = std::max(lowestPriority, threshold(slot));
        }
        if (needed <= width() || !lowestPriority) break;
        available = lowestPriority - 1;
    }
    m_navigationDivider->setVisible(nav && available >= 360);
    m_zoomDivider->setVisible(image && nav && available >= 470);
    for (const auto& slot : std::as_const(m_quickCommands))
        slot.button->setVisible(slot.command->isVisible() && available >= threshold(slot));
    m_statusPixel->setVisible(image && width() >= 890);
    m_statusZoom->setVisible(image);
}

void MainWindow::resizeEvent(QResizeEvent* event) {
    QMainWindow::resizeEvent(event);
    if (m_statusZoom) layoutCommands(true);
    if (m_filmstrip) m_filmstrip->setCompact(height() < 560);
}

void MainWindow::setupCentralArea() {
    auto* central = new QWidget(this);
    m_outerVLayout = new QVBoxLayout(central);
    m_outerVLayout->setContentsMargins(0, 0, 0, 0);
    m_outerVLayout->setSpacing(0);

    m_splitter = new QSplitter(Qt::Horizontal, central);
    m_splitter->setHandleWidth(5);
    m_splitter->setChildrenCollapsible(false);
    m_mainStack = new QStackedWidget(m_splitter);
    m_mainStack->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    m_mainStack->setMinimumSize(180, 96);

    // Image viewer stage (always ready for instant photo display; AnimControlBar created lazily)
    m_imageStage = new QWidget(m_mainStack);
    m_imageStageLayout = new QVBoxLayout(m_imageStage);
    m_imageStageLayout->setContentsMargins(0, 0, 0, 0);
    m_imageStageLayout->setSpacing(0);

    m_imageViewport = new ImageViewportWidget(
        m_sessionRenderOverride.value_or(AppConfig::instance().renderEngineMode()),
        m_imageStage);
    m_imageViewport->setSharedCache(m_imageCache);
    m_imageStageLayout->addWidget(m_imageViewport, 1);

    m_mainStack->addWidget(m_imageStage);

    m_mainStack->setCurrentWidget(m_imageStage);

    m_splitter->addWidget(m_mainStack);
    m_sideDrawer = new QStackedWidget(m_splitter);
    m_sideDrawer->setMinimumWidth(300);
    m_sideDrawer->setMaximumWidth(480);
    m_splitter->addWidget(m_sideDrawer);
    m_splitter->setStretchFactor(0, 1);
    m_splitter->setStretchFactor(1, 0);
    m_sideDrawer->hide();
    connect(m_splitter, &QSplitter::splitterMoved, this, [this] {
        if (!m_sideDrawer->isHidden()) m_drawerWidth = m_sideDrawer->width();
    });
    m_outerVLayout->addWidget(m_splitter, 1);
    setCentralWidget(central);
}

AnimControlBar* MainWindow::ensureAnimBarCreated() {
    if (m_animBar) {
        return m_animBar;
    }
    m_animBar = new AnimControlBar(m_imageStage);
    m_animBar->setSharedCache(m_imageCache);
    auto* animWrap = new QHBoxLayout();
    animWrap->setContentsMargins(0, 4, 0, 6);
    animWrap->addStretch(1);
    animWrap->addWidget(m_animBar);
    animWrap->addStretch(1);
    m_imageStageLayout->addLayout(animWrap, 0);

    connect(m_animBar, &AnimControlBar::frameChanged, this, [this](const QImage& frame, int, int) {
        m_imageViewport->setImage(frame, false);
    });
    connect(m_animBar, &AnimControlBar::failed, this, [this](const QString& error) {
        const QImage current = m_animBar->currentFrame();
        m_animBar->clearAnimation();
        if (!current.isNull() && !m_editDoc.isDirty()) m_editDoc.replaceBaseImagePreservingSource(current);
        statusBar()->showMessage(error, 5000);
    });
    return m_animBar;
}

OverlayHudWidget* MainWindow::ensureHudCreated() {
    if (!m_hud) {
        m_hud = new OverlayHudWidget(m_mainStack);
        m_hud->setDarkTheme(ThemeManager::instance().isDarkActive());
    }
    return m_hud;
}

void MainWindow::showHud(const QString& text, int holdMs) {
    if (!text.isEmpty() && isVisible()) {
        ensureHudCreated()->showMessage(text, holdMs);
    }
}

QWidget* MainWindow::ensureWelcomePageCreated() {
    if (m_welcomePage) {
        return m_welcomePage;
    }
    m_welcomePage = new QWidget(m_mainStack);
    auto* wLay = new QVBoxLayout(m_welcomePage);
    wLay->setAlignment(Qt::AlignCenter);
    wLay->setSpacing(14);

    auto* logo = new QSvgWidget(QStringLiteral(":/icons/iris.svg"), m_welcomePage);
    logo->setFixedSize(96, 96);

    auto* titleLbl = new QLabel(QStringLiteral("Iris 轻影"), m_welcomePage);
    titleLbl->setStyleSheet(QStringLiteral("font-size: 26px; font-weight: 700;"));
    titleLbl->setAlignment(Qt::AlignCenter);

    auto* subLbl = new QLabel(
        QStringLiteral("极速轻量图片查看与编辑 · 视频与音频一体化播放\n拖放文件或文件夹到此处，或点击下方按钮立即打开"),
        m_welcomePage);
    subLbl->setProperty("muted", true);
    subLbl->setAlignment(Qt::AlignCenter);

    auto* btnRow = new QHBoxLayout();
    btnRow->setSpacing(10);
    auto* btnOpenWelcome = new QPushButton(QStringLiteral("打开媒体文件 (Ctrl+O)"), m_welcomePage);
    btnOpenWelcome->setProperty("accent", true);
    btnOpenWelcome->setFocusPolicy(Qt::TabFocus);
    btnOpenWelcome->setMinimumSize(170, 36);
    auto* btnOpenDir = new QPushButton(QStringLiteral("打开文件夹"), m_welcomePage);
    btnOpenDir->setFocusPolicy(Qt::TabFocus);
    btnOpenDir->setMinimumSize(120, 36);
    btnRow->addWidget(btnOpenWelcome);
    btnRow->addWidget(btnOpenDir);

    connect(btnOpenWelcome, &QPushButton::clicked, this, &MainWindow::actionOpenFileDialog);
    connect(btnOpenDir, &QPushButton::clicked, this, [this]() {
        const QString dir = QFileDialog::getExistingDirectory(
            this, QStringLiteral("选择媒体文件夹"), AppConfig::instance().lastOpenDirectory());
        if (!dir.isEmpty()) {
            openFolder(dir);
        }
    });

    auto* keysHint = new QLabel(
        QStringLiteral("快捷键：←/→ 切换  |  滚轮缩放  |  E 图片编辑  |  P 放大镜取色  |  B 胶片条  |  L 列表  |  I 属性  |  F11 全屏"),
        m_welcomePage);
    keysHint->setProperty("muted", true);
    keysHint->setWordWrap(true);
    keysHint->setStyleSheet(QStringLiteral("font-size: 12px;"));
    keysHint->setAlignment(Qt::AlignCenter);

    wLay->addStretch(1);
    wLay->addWidget(logo, 0, Qt::AlignHCenter);
    wLay->addWidget(titleLbl);
    wLay->addWidget(subLbl);
    wLay->addLayout(btnRow);
    wLay->addSpacing(12);
    wLay->addWidget(keysHint);
    wLay->addStretch(1);

    m_mainStack->addWidget(m_welcomePage);
    return m_welcomePage;
}

EditToolbar* MainWindow::ensureEditToolbarCreated() {
    if (m_editToolbar) {
        return m_editToolbar;
    }
    m_editToolbar = new EditToolbar(m_sideDrawer);
    m_sideDrawer->addWidget(m_editToolbar);

    connect(m_editToolbar, &EditToolbar::toolSelected, this, [this](CanvasTool t) {
        if (t != CanvasTool::MagnifierPicker && m_actMagnifier->isChecked()) {
            m_actMagnifier->blockSignals(true);
            m_actMagnifier->setChecked(false);
            m_actMagnifier->blockSignals(false);
        }
        m_imageViewport->setTool(t);
    });
    connect(m_editToolbar, &EditToolbar::cropAspectChanged, m_imageViewport, &ImageViewportWidget::setCropAspect);
    connect(m_editToolbar, &EditToolbar::cropConfirmRequested, m_imageViewport, &ImageViewportWidget::confirmCrop);
    connect(m_editToolbar, &EditToolbar::cropCancelRequested, m_imageViewport, &ImageViewportWidget::cancelCrop);
    connect(m_editToolbar, &EditToolbar::rotate90Requested, this, [this](bool cw) {
        freezeAnimatedFrameForEdit();
        if (m_editToolbar) m_editToolbar->resetRotationPreview();
        m_editDoc.applyRotate90(cw);
        showHud(cw ? QStringLiteral("顺时针旋转 90°") : QStringLiteral("逆时针旋转 90°"));
    });
    connect(m_editToolbar, &EditToolbar::rotationPreviewChanged, this, [this](double deg) {
        if (std::fabs(deg) >= 0.05) {
            freezeAnimatedFrameForEdit();
        }
        m_imageViewport->setPreviewRotation(deg);
    });
    connect(m_editToolbar, &EditToolbar::rotateArbitraryRequested, this, [this](double deg) {
        freezeAnimatedFrameForEdit();
        m_imageViewport->setPreviewRotation(0.0);
        m_editDoc.applyRotateArbitrary(deg);
        showHud(QStringLiteral("已应用旋转 %1°").arg(deg, 0, 'f', 1));
    });
    connect(m_editToolbar, &EditToolbar::flipRequested, this, [this](bool h, bool v) {
        freezeAnimatedFrameForEdit();
        m_editDoc.applyFlip(h, v);
        showHud(h ? QStringLiteral("已水平翻转") : QStringLiteral("已垂直翻转"));
    });
    connect(m_editToolbar, &EditToolbar::resizeRequested, this, [this](const QSize& sz) {
        freezeAnimatedFrameForEdit();
        m_editDoc.applyResize(sz);
        if (m_editDoc.baseImage().size() != sz) {
            showHud(QStringLiteral("无法调整到此尺寸，请减小目标宽高"), 1800);
            return;
        }
        showHud(QStringLiteral("已缩放至 %1 × %2").arg(sz.width()).arg(sz.height()));
    });
    connect(m_editToolbar, &EditToolbar::liveColorChanged, this, [this](const ColorAdjustments& adj) {
        if (!adj.isIdentity()) {
            freezeAnimatedFrameForEdit();
        }
        m_editDoc.setLiveColor(adj);
    });
    connect(m_editToolbar, &EditToolbar::commitLiveColorRequested, this, [this]() {
        if (!m_editDoc.liveColor().isIdentity()) {
            m_editDoc.commitLiveColor(currentImageForExport());
            showHud(m_editDoc.liveColor().isIdentity() ? QStringLiteral("已应用调色")
                                                       : QStringLiteral("内存不足，未应用调色"));
        }
    });
    connect(m_editToolbar, &EditToolbar::resetLiveColorRequested, &m_editDoc, &EditDocument::resetLiveColor);
    connect(m_editToolbar, &EditToolbar::annotationStyleChanged, m_imageViewport, &ImageViewportWidget::setAnnotationStyle);
    connect(m_editToolbar, &EditToolbar::undoRequested, this, &MainWindow::performUndo);
    connect(m_editToolbar, &EditToolbar::redoRequested, this, &MainWindow::performRedo);
    connect(m_editToolbar, &EditToolbar::saveCopyRequested, this, [this]() { actionSaveCopyAs(); });
    connect(m_editToolbar, &EditToolbar::overwriteSaveRequested, this, &MainWindow::actionSaveOverwrite);
    connect(m_editToolbar, &EditToolbar::copyImageRequested, this, &MainWindow::actionCopyCurrentImage);

    syncEditor();
    return m_editToolbar;
}

PlaylistPanel* MainWindow::ensurePlaylistPanelCreated() {
    if (m_playlistPanel) {
        return m_playlistPanel;
    }
    m_playlistPanel = new PlaylistPanel(&m_files, m_sideDrawer);
    m_sideDrawer->addWidget(m_playlistPanel);
    connect(m_playlistPanel, &PlaylistPanel::fileSelected, this, [this](const QString& path) {
        if (m_isVideoSnapshotDraft ||
            QDir::cleanPath(path).compare(QDir::cleanPath(m_currentFilePath), Qt::CaseInsensitive) != 0) {
            openFile(path, false);
        }
    });
    connect(m_playlistPanel, &PlaylistPanel::filterChanged, this, [this] {
        if (m_filmstrip) m_filmstrip->setFilter(&m_playlistPanel->filter());
        updateWindowTitleAndStatus();
    });
    if (m_filmstrip) m_filmstrip->setFilter(&m_playlistPanel->filter());
    m_playlistPanel->setActiveIndex(m_currentIndex);
    return m_playlistPanel;
}

MetadataPanel* MainWindow::ensureMetadataPanelCreated() {
    if (m_metadataPanel) {
        return m_metadataPanel;
    }
    m_metadataPanel = new MetadataPanel(m_sideDrawer);
    m_sideDrawer->addWidget(m_metadataPanel);
    return m_metadataPanel;
}

FilmstripWidget* MainWindow::ensureFilmstripCreated() {
    if (m_filmstrip) {
        return m_filmstrip;
    }
    m_filmstrip = new FilmstripWidget(m_imageCache, &m_files, centralWidget());
    m_filmstrip->setVisible(false);
    m_filmstrip->setCompact(height() < 560);
    if (m_playlistPanel) m_filmstrip->setFilter(&m_playlistPanel->filter());
    m_outerVLayout->addWidget(m_filmstrip, 0);
    connect(m_filmstrip, &FilmstripWidget::entryActivated, this, [this](int index) {
        if (index >= 0 && index < m_files.entries().size()) {
            const QString target = m_files.entries()[index].filePath;
            if (m_isVideoSnapshotDraft ||
                QDir::cleanPath(target).compare(QDir::cleanPath(m_currentFilePath), Qt::CaseInsensitive) != 0) {
                openFile(target, false, index);
            }
        }
    });
    m_filmstrip->setActiveIndex(m_currentIndex);
    return m_filmstrip;
}

void MainWindow::setupStatusBar() {
    auto* sb = statusBar();
    sb->setSizeGripEnabled(false);

    m_statusFile = new FileLabel(QStringLiteral("就绪"), sb);
    m_statusFile->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_statusFile->setTextFormat(Qt::PlainText);
    m_statusFile->setIndent(0);
    m_statusInfo = new QLabel(sb);
    m_statusInfo->setProperty("muted", true);
    m_statusZoom = new QLabel(sb);
    m_statusPixel = new QLabel(sb);
    m_statusPixel->setProperty("muted", true);

    m_statusZoom->setFixedWidth(68);
    m_statusZoom->setAlignment(Qt::AlignCenter);
    QFont monoFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    monoFont.setPointSize(9);
    m_statusPixel->setFont(monoFont);
    m_statusPixel->setFixedWidth(310);
    m_statusPixel->setAlignment(Qt::AlignCenter);

    sb->addWidget(m_statusFile, 1);
    sb->addPermanentWidget(m_statusPixel);
    sb->addPermanentWidget(m_statusInfo);
    sb->addPermanentWidget(m_statusZoom);
}

void MainWindow::setupConnections() {
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this](bool isDark) {
        m_imageViewport->setDarkTheme(isDark);
        layoutCommands(true);
        if (m_hud) {
            m_hud->setDarkTheme(isDark);
        }
    });

    connect(&m_scanner, &FolderScanner::scanFinished, this,
            [this](const QString& dirPath, const QVector<MediaEntry>& entries, int, quint64, const PathIndex& paths) {
                if (dirPath.compare(m_currentDir, Qt::CaseInsensitive) != 0) return;
                const bool openFirst = std::exchange(m_openFirstAfterScan, false);
                m_files.resetDirectory(entries, paths);
                // The user may have moved on since the scan started.
                m_currentIndex = m_files.rowForPath(m_currentFilePath);
                syncSelection();
                if (openFirst && m_currentFilePath.isEmpty() && !m_isVideoSnapshotDraft) {
                    if (!entries.isEmpty()) openFile(entries.first().filePath, false, 0);
                    else emit contentFailed();
                } else {
                    preloadNeighbors();
                }
                updateToolbarState();
                updateWindowTitleAndStatus();
            });

    connect(m_imageCache.data(), &ImageCache::imageReady, this,
            [this](const QString& path, const LoadedImage& loaded, quint64 token, const ImageCache::Tracker& owner) {
                if (!m_loadingImage || !matchesRequest(path, token, owner)) return;
                if (!loaded.ok || loaded.image.isNull()) {
                    cancelPendingRequests();
                    resetDocument(false);
                    m_failedImagePath = path;
                    m_currentFilePath.clear();
                    m_currentKind = MediaKind::Unknown;
                    m_currentIndex = -1;
                    syncSelection();
                    if (m_drawerMode == SideDrawerMode::Editor) setSideDrawer(SideDrawerMode::Hidden);
                    m_mainStack->setCurrentWidget(ensureWelcomePageCreated());
                    updateToolbarState();
                    updateWindowTitleAndStatus();
                    statusBar()->showMessage(QStringLiteral("加载失败：%1  %2")
                                                 .arg(QFileInfo(path).fileName(), loaded.errorMessage), 5000);
                    emit contentFailed();
                    return;
                }
                displayLoadedImage(loaded, true);
                preloadNeighbors();
            });

    connect(m_imageCache.data(), &ImageCache::imageUpgraded, this, &MainWindow::onImageStage2Upgraded);

    connect(m_imageViewport, &ImageViewportWidget::imagePainted, this, [this] {
        if (!m_awaitingPaint || m_loadingImage || !MediaTypes::isImageKind(m_currentKind)) return;
        m_awaitingPaint = false;
        emit contentPresented();
    });
    connect(m_imageViewport, &ImageViewportWidget::zoomChanged, this, [this](double z) {
        const int pct = static_cast<int>(std::lround(z * 100.0));
        m_statusZoom->setText(QStringLiteral("%1%").arg(pct));
        if (!m_suppressZoomHud && MediaTypes::isImageKind(m_currentKind) &&
            m_imageViewport->currentFitMode() == FitMode::Custom) {
            showHud(QStringLiteral("%1%").arg(pct), 650);
        }
    });
    connect(m_imageViewport, &ImageViewportWidget::navigateRequested, this, [this](int delta) {
        navigateBy(delta);
    });
    connect(m_imageViewport, &ImageViewportWidget::doubleClicked, this, &MainWindow::toggleFullscreenMode);
    connect(m_imageViewport, &ImageViewportWidget::renderBackendChanged, this, [this](const QString& name, bool) {
        m_statusBackend = name;
        updateWindowTitleAndStatus();
    });
    connect(m_imageViewport, &ImageViewportWidget::hoverPixelChanged, this,
            [this](const QPoint& pt, const QColor& col, bool valid) {
                if (!valid || m_statusPixel->isHidden()) {
                    m_statusPixel->clear();
                    return;
                }
                m_statusPixel->setText(QStringLiteral("(%1,%2) %3 RGB(%4,%5,%6)")
                                           .arg(pt.x()).arg(pt.y())
                                           .arg(col.name(QColor::HexRgb).toUpper())
                                           .arg(col.red()).arg(col.green()).arg(col.blue()));
            });
    connect(m_imageViewport, &ImageViewportWidget::colorPicked, this, [this](const QColor& col, const QPoint& pt) {
        const QString hex = col.name(QColor::HexRgb).toUpper();
        FileOperations::copyTextToClipboard(hex);
        showHud(QStringLiteral("已复制 %1").arg(hex), 1000);
        statusBar()->showMessage(
            QStringLiteral("已取色并复制 %1  RGB(%2,%3,%4) @ (%5,%6)")
                .arg(hex).arg(col.red()).arg(col.green()).arg(col.blue()).arg(pt.x()).arg(pt.y()),
            3000);
    });
    connect(m_imageViewport, &ImageViewportWidget::cropConfirmed, this, [this](const QRect& rect) {
        if (!m_editDoc.hasImage()) return;
        freezeAnimatedFrameForEdit();
        m_editDoc.applyCrop(rect);
        if (m_editToolbar) m_editToolbar->resetToolToPan();
        m_imageViewport->setTool(CanvasTool::Pan);
        showHud(QStringLiteral("已裁剪至 %1 × %2").arg(rect.width()).arg(rect.height()));
    });
    connect(m_imageViewport, &ImageViewportWidget::cropCancelled, this, [this]() {
        if (m_editToolbar) m_editToolbar->resetToolToPan();
        m_imageViewport->setTool(CanvasTool::Pan);
    });
    connect(m_imageViewport, &ImageViewportWidget::annotationCompleted, this, [this](const AnnotationItem& item) {
        if (!m_editDoc.hasImage()) return;
        freezeAnimatedFrameForEdit();
        m_editDoc.applyAnnotation(item);
    });

    connect(&m_editDoc, &EditDocument::historyChanged, this, &MainWindow::syncEditor);
    connect(&m_editDoc, &EditDocument::baseImageChanged, this, [this](const QImage& img) {
        if (!img.isNull()) {
            // Preserve exact zoom & pan for same-size edits (annotation, flip, color undo/redo),
            // and automatically re-fit when dimensions change (crop, rotate, resize undo/redo).
            m_suppressZoomHud = true;
            m_imageViewport->setImage(img, false, true);
            m_suppressZoomHud = false;
            if (m_editToolbar) m_editToolbar->syncImageSize(img.size());
        }
        if (m_editToolbar) {
            m_editToolbar->syncUndoRedoState(
                m_editDoc.undoStack()->canUndo(),
                m_editDoc.undoStack()->canRedo(),
                m_editDoc.isDirty(),
                canOverwrite());
        }
        updateToolbarState();
        updateWindowTitleAndStatus();
    });
    connect(&m_editDoc, &EditDocument::liveColorChanged, this, [this](const ColorAdjustments& adj) {
        m_imageViewport->setColorAdjustments(adj);
        if (m_editToolbar) {
            m_editToolbar->syncColorAdjustments(adj);
            m_editToolbar->syncUndoRedoState(
                m_editDoc.undoStack()->canUndo(),
                m_editDoc.undoStack()->canRedo(),
                m_editDoc.isDirty(),
                canOverwrite());
        }
        updateWindowTitleAndStatus();
    });
    connect(&m_editDoc, &EditDocument::dirtyStateChanged, this, [this](bool) {
        if (m_editToolbar) {
            m_editToolbar->syncUndoRedoState(
                m_editDoc.undoStack()->canUndo(),
                m_editDoc.undoStack()->canRedo(),
                m_editDoc.isDirty(),
                canOverwrite());
        }
        updateWindowTitleAndStatus();
    });
}

void MainWindow::freezeAnimatedFrameForEdit() {
    if (!m_animBar || !m_animBar->hasAnimation()) {
        return;
    }
    const QImage activeFrame = m_animBar->currentFrame();
    m_animBar->clearAnimation();
    m_currentKind = MediaKind::Image;
    if (!activeFrame.isNull() && !m_editDoc.isDirty()) {
        m_editDoc.replaceBaseImagePreservingSource(activeFrame);
    }
    showHud(QStringLiteral("已截取当前动图帧进入编辑"), 1100);
}

void MainWindow::performUndo() {
    if (!MediaTypes::isImageKind(m_currentKind) || !m_editDoc.undoStack()->canUndo()) {
        return;
    }
    const QString label = m_editDoc.undoStack()->undoText();
    m_editDoc.undoStack()->undo();
    if (!label.isEmpty()) {
        showHud(QStringLiteral("撤销：%1").arg(label));
    }
}

void MainWindow::performRedo() {
    if (!MediaTypes::isImageKind(m_currentKind) || !m_editDoc.undoStack()->canRedo()) {
        return;
    }
    const QString label = m_editDoc.undoStack()->redoText();
    m_editDoc.undoStack()->redo();
    if (!label.isEmpty()) {
        showHud(QStringLiteral("重做：%1").arg(label));
    }
}

void MainWindow::updateToolbarState() {
    const bool hasImage = MediaTypes::isImageKind(m_currentKind) && (m_editDoc.hasImage() || m_isShowingProgressivePreview);
    const bool canExport = hasImage && m_editDoc.hasImage();
    const bool hasVideo = (m_currentKind == MediaKind::Video);
    const bool hasRealFile = !m_loadingImage && !m_isShowingProgressivePreview &&
                             !m_currentFilePath.isEmpty() && !m_isVideoSnapshotDraft;
    const bool canNavigate = m_files.entries().size() > 1;

    m_actPrev->setEnabled(canNavigate);
    m_actNext->setEnabled(canNavigate);

    m_actZoomOut->setEnabled(hasImage);
    m_actZoomFit->setEnabled(hasImage);
    m_actZoom100->setEnabled(hasImage);
    m_actZoomIn->setEnabled(hasImage);
    m_actMagnifier->setEnabled(hasImage);
    m_actEdit->setEnabled(hasImage || m_loadingImage);

    if (!hasImage && !m_loadingImage && m_actMagnifier->isChecked()) {
        m_actMagnifier->blockSignals(true);
        m_actMagnifier->setChecked(false);
        m_actMagnifier->blockSignals(false);
        m_imageViewport->setTool(CanvasTool::Pan);
    }

    m_actFilmstrip->setEnabled(!m_files.entries().isEmpty());

    if (m_actFileCopy) m_actFileCopy->setEnabled(canExport || hasVideo);
    if (m_actFileSaveAs) m_actFileSaveAs->setEnabled(canExport || hasVideo);
    if (m_actFileRename) m_actFileRename->setEnabled(hasRealFile);
    if (m_actFileReveal) m_actFileReveal->setEnabled(hasRealFile);
    if (m_actFileTrash) m_actFileTrash->setEnabled(hasRealFile);
    layoutCommands();
}

MediaPlayerView* MainWindow::ensureMediaPlayerCreated(IMediaBackend* backend) {
    if (m_mediaView) {
        return m_mediaView;
    }
    m_mediaView = new MediaPlayerView(m_mainStack, backend);
    m_mainStack->addWidget(m_mediaView);

    connect(m_mediaView, &MediaPlayerView::playbackReady, this, [this] {
        if (!m_awaitingPaint || !MediaTypes::isMediaPlaybackKind(m_currentKind)) return;
        m_awaitingPaint = false;
        emit contentPresented();
    });
    connect(m_mediaView, &MediaPlayerView::playbackFailed, this, [this] {
        if (!m_awaitingPaint || !MediaTypes::isMediaPlaybackKind(m_currentKind)) return;
        m_awaitingPaint = false;
        emit contentFailed();
    });
    connect(m_mediaView, &MediaPlayerView::prevRequested, this, [this]() { navigateBy(-1); });
    connect(m_mediaView, &MediaPlayerView::nextRequested, this, [this]() { navigateBy(1); });
    connect(m_mediaView, &MediaPlayerView::mediaFinishedForAutoAdvance, this, [this]() {
        if (MediaTypes::isMediaPlaybackKind(m_currentKind) && !QApplication::activeModalWidget()) navigateBy(1, true);
    });
    connect(m_mediaView, &MediaPlayerView::fullscreenToggleRequested, this, &MainWindow::toggleFullscreenMode);
    connect(m_mediaView, &MediaPlayerView::statusNotification, this, [this](const QString& msg) {
        statusBar()->showMessage(msg, 3500);
    });
    connect(m_mediaView, &MediaPlayerView::hudNotification, this, [this](const QString& msg) {
        showHud(msg, 850);
    });
    connect(m_mediaView, &MediaPlayerView::metadataUpdated, this, [this](const MediaTrackInfo& info) {
        if (MediaTypes::isMediaPlaybackKind(m_currentKind) && m_metadataPanel && m_drawerMode == SideDrawerMode::Metadata) {
            m_metadataPanel->showMediaMetadata(info, MediaTypes::mediaKindLabel(m_currentKind));
        }
    });
    connect(m_mediaView, &MediaPlayerView::screenshotSaveRequested, this,
            [this](const QImage& frame, const QString& stem) {
                if (actionSaveCopyAs(frame, stem)) {
                    showHud(QStringLiteral("视频截图已保存"), 1100);
                    statusBar()->showMessage(QStringLiteral("视频截图已保存"), 3000);
                }
            });
    connect(m_mediaView, &MediaPlayerView::screenshotToEditorRequested, this,
            [this](const QImage& frame, const QString& stem) {
                if (frame.isNull() || m_currentKind != MediaKind::Video) return;
                const auto originPath = m_currentFilePath;
                const auto position = m_mediaView->positionMs();
                cancelPendingRequests();
                resetDocument(false);
                m_returnVideoPath = originPath;
                m_returnVideoPosition = position;
                m_isVideoSnapshotDraft = true;
                m_snapshotSuggestedStem = stem;
                m_snapshotOriginDir = m_currentDir;
                m_currentFilePath.clear();
                m_currentKind = MediaKind::Image;
                m_currentIndex = -1;
                syncSelection();
                m_suppressZoomHud = true;
                {
                    const QSignalBlocker blocker(m_editDoc);
                    m_editDoc.load(frame, QString(), true);
                }
                m_mainStack->setCurrentWidget(m_imageStage);
                m_imageViewport->setImage(frame, true);
                m_imageViewport->setColorAdjustments(ColorAdjustments{});
                m_suppressZoomHud = false;
                setSideDrawer(SideDrawerMode::Editor);
                syncEditor();
                updateToolbarState();
                updateWindowTitleAndStatus();
                showHud(QStringLiteral("已截取视频画面进入编辑"), 1200);
                statusBar()->showMessage(QStringLiteral("可另存截图，也可以点击「返回视频」继续播放"), 4500);
            });

    return m_mediaView;
}

void MainWindow::overrideRenderModeForSession(RenderEngineMode mode) {
    m_sessionRenderOverride = mode;
    if (m_imageViewport->renderEngineMode() == mode) return;
    m_imageViewport->setRenderEngineMode(mode);
    m_statusBackend = m_imageViewport->activeBackendName();
}

void MainWindow::openInitialTarget(const QString& path) {
    if (path.isEmpty()) {
        if (m_currentFilePath.isEmpty() && !m_isVideoSnapshotDraft)
            m_mainStack->setCurrentWidget(ensureWelcomePageCreated());
        return;
    }
    const QFileInfo fi(path);
    if (fi.isDir()) openFolder(fi.absoluteFilePath());
    else openFile(path);
    if (AppConfig::instance().showFilmstripByDefault() && !m_filmstrip && !m_currentDir.isEmpty())
        m_actFilmstrip->setChecked(true);
}

void MainWindow::cancelPendingRequests() {
    if (m_imageCache) {
        m_imageCache->cancelRequests(m_imageTokenTracker);
        m_imageCache->cancelRequests(m_neighborTracker);
    }
    m_imageRequestToken = m_imageTokenTracker->load();
    ++(*m_metadataToken);
    m_loadingImage = false;
    m_awaitingPaint = false;
    m_openFirstAfterScan = false;
}

void MainWindow::resetDocument(bool keepPixels) {
    if (m_mediaView) m_mediaView->releaseCurrentMedia();
    if (m_animBar) m_animBar->clearAnimation();
    m_isShowingProgressivePreview = false;
    m_upgradeFailed = false;
    m_isVideoSnapshotDraft = false;
    m_snapshotOriginDir.clear();
    m_snapshotSuggestedStem.clear();
    m_returnVideoPath.clear();
    m_returnVideoPosition = 0;
    m_protectMultiFrame = false;
    m_openFirstAfterScan = false;
    m_sourceStamp = {};
    m_failedImagePath.clear();
    m_lastDecoderUsed.clear();
    m_lastFormatName.clear();
    m_lastOriginalSize = {};
    m_lastFrameCount = 1;
    m_lastDecodeMs = -1;
    ++(*m_metadataToken);
    if (m_metadataPanel) m_metadataPanel->clear();

    const QSignalBlocker blocker(m_editDoc);
    if (m_editDoc.hasImage()) m_editDoc.clear();
    m_imageViewport->resetInteraction();
    if (m_editToolbar) {
        m_editToolbar->resetToolToPan();
        m_editToolbar->resetRotationPreview();
    }
    m_imageViewport->setTool(m_actMagnifier->isChecked() ? CanvasTool::MagnifierPicker : CanvasTool::Pan);
    m_imageViewport->setPreviewRotation(0);
    m_imageViewport->setColorAdjustments({});
    m_statusPixel->clear();
    if (!keepPixels) {
        m_imageViewport->setImage({}, false);
        m_statusZoom->clear();
    }
}

void MainWindow::syncSelection() {
    if (m_playlistPanel) m_playlistPanel->setActiveIndex(m_currentIndex);
    if (m_filmstrip) m_filmstrip->setActiveIndex(m_currentIndex);
}

void MainWindow::preloadNeighbors() {
    if (m_currentIndex >= 0 && !m_loadingImage && !m_isVideoSnapshotDraft &&
        MediaTypes::isImageKind(m_currentKind)) {
        m_imageCache->preloadNeighbors(m_files.entries(), m_currentIndex, 2, m_lastNavDirection, m_neighborTracker);
    }
}

void MainWindow::openFolder(const QString& dirPath) {
    emit targetRequested();
    if (!QFileInfo(dirPath).isDir() || !confirmDiscardOrSaveEdits()) {
        emit contentFailed();
        return;
    }
    cancelPendingRequests();
    resetDocument(false);
    m_currentDir = QDir::cleanPath(QFileInfo(dirPath).absoluteFilePath());
    m_currentFilePath.clear();
    m_currentKind = MediaKind::Unknown;
    m_currentIndex = -1;
    m_files.resetDirectory();
    syncSelection();
    if (m_drawerMode == SideDrawerMode::Editor) setSideDrawer(SideDrawerMode::Hidden);
    m_mainStack->setCurrentWidget(ensureWelcomePageCreated());
    updateToolbarState();
    updateWindowTitleAndStatus();
    AppConfig::instance().setLastOpenDirectory(m_currentDir);
    m_openFirstAfterScan = true;
    m_scanner.scanAsync(m_currentDir);
}

bool MainWindow::canOverwrite() const {
    return !m_loadingImage && !m_isShowingProgressivePreview && !m_isVideoSnapshotDraft &&
        !m_protectMultiFrame && m_editDoc.hasImage() && m_sourceStamp.valid() &&
        !m_currentFilePath.isEmpty() && m_editDoc.sourcePath() == m_currentFilePath;
}

bool MainWindow::checkSourceVersion() {
    if (!m_sourceStamp.valid() || FileStamp::read(m_currentFilePath) != m_sourceStamp) {
        QMessageBox::warning(this, QStringLiteral("文件已更改"),
                             QStringLiteral("源文件已在其他窗口或程序中修改，请另存副本或重新打开。"));
        return false;
    }
    return true;
}

void MainWindow::syncEditor() {
    if (!m_editToolbar) return;
    m_editToolbar->setEnabled(m_editDoc.hasImage() && !m_loadingImage && !m_isShowingProgressivePreview);
    if (m_editDoc.hasImage()) {
        m_editToolbar->syncImageSize(m_editDoc.baseImage().size());
        m_editToolbar->syncColorAdjustments(m_editDoc.liveColor());
    }
    m_editToolbar->syncUndoRedoState(m_editDoc.undoStack()->canUndo(), m_editDoc.undoStack()->canRedo(),
                                     m_editDoc.isDirty(), canOverwrite());
}

bool MainWindow::confirmDiscardOrSaveEdits() {
    if (!m_editDoc.isDirty()) {
        return true;
    }
    QMessageBox box(this);
    box.setWindowTitle(m_isVideoSnapshotDraft ? QStringLiteral("未保存的视频截图")
                                              : QStringLiteral("未保存的图片修改"));
    box.setText(m_isVideoSnapshotDraft
                    ? QStringLiteral("当前视频截图尚未保存，切换或关闭前希望如何处理？")
                    : QStringLiteral("当前图片有尚未保存的编辑内容，切换或关闭前希望如何处理？"));
    box.setIcon(QMessageBox::Question);

    auto* btnSaveCopy = box.addButton(QStringLiteral("另存为副本"), QMessageBox::AcceptRole);
    QPushButton* btnOverwrite = nullptr;
    if (canOverwrite()) {
        btnOverwrite = box.addButton(QStringLiteral("覆盖原图"), QMessageBox::DestructiveRole);
    }
    auto* btnDiscard = box.addButton(QStringLiteral("放弃修改"), QMessageBox::DestructiveRole);
    auto* btnCancel = box.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
    box.setDefaultButton(btnSaveCopy);
    box.setEscapeButton(btnCancel);
    box.exec();

    if (box.clickedButton() == btnCancel || !box.clickedButton()) {
        return false;
    }
    if (box.clickedButton() == btnSaveCopy) {
        return actionSaveCopyAs();
    }
    if (btnOverwrite && box.clickedButton() == btnOverwrite) {
        return actionSaveOverwrite();
    }
    return box.clickedButton() == btnDiscard;
}

void MainWindow::openFile(QString filePath, bool triggerFolderScan, int knownRow, qint64 startAtMs) {
    // Own the path across modal dialogs. A folder scan can replace the model while we wait.
    if (filePath.isEmpty()) return;
    if (triggerFolderScan || !m_currentFilePath.isEmpty() || m_isVideoSnapshotDraft) emit targetRequested();
    QFileInfo fi(filePath);
    const QString absPath = QDir::cleanPath(fi.absoluteFilePath());
    const MediaKind kind = MediaTypes::detectKind(absPath, false);
    // The worker validates the file again. Avoid an extra stat on every known image row.
    const bool knownImage = knownRow >= 0 && MediaTypes::isImageKind(kind) && !m_editDoc.isDirty();
    if (kind == MediaKind::Unknown || (!knownImage && !fi.isFile())) {
        syncSelection();
        if (m_currentFilePath.isEmpty() && !m_isVideoSnapshotDraft)
            m_mainStack->setCurrentWidget(ensureWelcomePageCreated());
        statusBar()->showMessage(QStringLiteral("文件不可用或格式不支持：%1").arg(filePath), 3500);
        emit contentFailed();
        return;
    }
    if (!confirmDiscardOrSaveEdits()) {
        emit contentFailed();
        syncSelection();
        return;
    }

    const QString newDir = QDir::cleanPath(fi.absolutePath());
    const bool dirChanged = newDir.compare(m_currentDir, Qt::CaseInsensitive) != 0;
    const bool image = MediaTypes::isImageKind(kind);
    if (!image) cancelPendingRequests();
    resetDocument(image && MediaTypes::isImageKind(m_currentKind));
    m_currentFilePath = absPath;
    m_currentDir = newDir;
    m_currentKind = kind;
    m_awaitingPaint = true;
    if (dirChanged) {
        m_imageCache->cancelRequests(m_neighborTracker);
        m_files.resetDirectory();
    }
    m_currentIndex = knownRow >= 0 && knownRow < m_files.rowCount() && m_files.entries().at(knownRow).filePath == absPath
        ? knownRow : m_files.rowForPath(absPath);
    AppConfig::instance().setLastOpenDirectory(m_currentDir);

    if (image) {
        m_loadingImage = true;
        m_mainStack->setCurrentWidget(m_imageStage);
        // requestImage atomically switches subscriptions, including a possible in-flight preload.
        const auto state = m_imageCache->requestImage(absPath, ++m_imageRequestToken, m_imageTokenTracker);
        if (m_currentIndex < 0 || state == ImageCache::RequestState::Started) {
            // A cold miss gets the decoder to itself until its first image is ready.
            m_imageCache->cancelRequests(m_neighborTracker);
        } else if (state == ImageCache::RequestState::Joined) {
            m_imageCache->preloadNeighbors(m_files.entries(), m_currentIndex, 2, m_lastNavDirection, m_neighborTracker);
        }
        if (m_loadingImage) {
            syncEditor();
            updateToolbarState();
            updateWindowTitleAndStatus();
        }
    } else {
        m_sourceStamp = FileStamp::read(absPath);
        if (m_drawerMode == SideDrawerMode::Editor) setSideDrawer(SideDrawerMode::Hidden);
        auto* player = ensureMediaPlayerCreated();
        m_mainStack->setCurrentWidget(player);
        player->setFullscreenMode(isFullScreen());
        player->openMedia(absPath, kind, startAtMs);
        m_lastDecoderUsed = QStringLiteral("Qt Multimedia (FFmpeg)");
        updateToolbarState();
        updateWindowTitleAndStatus();
        refreshMetadataPanelIfVisible();
    }
    syncSelection();
    if (triggerFolderScan || dirChanged) m_scanner.scanAsync(m_currentDir, absPath);
}

bool MainWindow::matchesRequest(const QString& path, quint64 token, const ImageCache::Tracker& owner) const {
    return owner == m_imageTokenTracker && token == m_imageRequestToken && token == owner->load()
        && path.compare(m_currentFilePath, Qt::CaseInsensitive) == 0
        && MediaTypes::isImageKind(m_currentKind) && !m_isVideoSnapshotDraft && !m_editDoc.isDirty();
}

void MainWindow::displayLoadedImage(const LoadedImage& loaded, bool resetView) {
    m_loadingImage = false;
    m_upgradeFailed = false;
    m_sourceStamp = loaded.stamp;
    m_lastDecoderUsed = loaded.decoderUsed;
    m_lastFormatName = loaded.formatName;
    m_lastOriginalSize = loaded.originalSize.isValid() ? loaded.originalSize : loaded.image.size();
    m_lastFrameCount = std::max(loaded.totalFrameCount, 1);
    m_lastDecodeMs = loaded.decodeTimeMs;
    m_isShowingProgressivePreview = loaded.isProgressivePreview;
    m_protectMultiFrame = loaded.isAnimated() || m_lastFrameCount > 1;

    // A progressive preview is display-only. It is never an editable document.
    if (!m_isShowingProgressivePreview) {
        const QSignalBlocker blocker(m_editDoc);
        m_editDoc.load(loaded.image, m_currentFilePath);
    }
    m_suppressZoomHud = true;
    m_imageViewport->showSource(loaded.image,
        m_isShowingProgressivePreview ? m_lastOriginalSize : loaded.image.size(),
        !resetView || m_keepImageView);
    m_suppressZoomHud = false;

    if (loaded.isAnimated()) {
        m_currentKind = MediaKind::AnimatedImage;
        ensureAnimBarCreated()->setAnimation(loaded, m_imageCache->memoryBudgetMB() * 1024LL * 1024 / 8);
    }
    syncEditor();
    updateToolbarState();
    updateWindowTitleAndStatus();
    refreshMetadataPanelIfVisible();
    emit imageDecoded(loaded.decodeTimeMs, m_isShowingProgressivePreview, loaded.cacheHit);
}

void MainWindow::onImageStage2Upgraded(const QString& path, const LoadedImage& full, quint64 token,
                                       const ImageCache::Tracker& owner) {
    if (!m_isShowingProgressivePreview || !matchesRequest(path, token, owner)) return;
    if (!full.ok || full.image.isNull() || full.isProgressivePreview || full.stamp != m_sourceStamp) {
        m_upgradeFailed = true;
        emit upgradeFailed();
        statusBar()->showMessage(QStringLiteral("原图加载失败，当前仅供预览。按 E 重试或重新打开文件。"), 6000);
        return;
    }
    displayLoadedImage(full, false);
}

void MainWindow::refreshMetadataPanelIfVisible() {
    if (m_drawerMode != SideDrawerMode::Metadata || !m_metadataPanel) {
        return;
    }
    if (!m_loadingImage && MediaTypes::isImageKind(m_currentKind) && !m_currentFilePath.isEmpty() && !m_isVideoSnapshotDraft) {
        requestAsyncMetadata(m_currentFilePath,
                             m_lastOriginalSize,
                             m_lastFrameCount,
                             m_lastFormatName,
                             m_lastDecoderUsed,
                             m_lastDecodeMs);
    } else if (MediaTypes::isMediaPlaybackKind(m_currentKind) && m_mediaView) {
        m_metadataPanel->showMediaMetadata(m_mediaView->currentTrackInfo(), MediaTypes::mediaKindLabel(m_currentKind));
    } else {
        m_metadataPanel->clear();
    }
}

void MainWindow::requestAsyncMetadata(const QString& filePath,
                                      const QSize& dims,
                                      int frames,
                                      const QString& format,
                                      const QString& decoderUsed,
                                      qint64 decodeMs) {
    const quint64 token = m_metadataToken->fetch_add(1, std::memory_order_relaxed) + 1;
    QPointer<MainWindow> self(this);
    auto tokenPtr = m_metadataToken;
    auto alive = m_alive;

    QThreadPool::globalInstance()->start(
        [self, tokenPtr, alive, filePath, dims, frames, format, decoderUsed, decodeMs, token]() {
            if (!alive->load(std::memory_order_acquire) ||
                tokenPtr->load(std::memory_order_relaxed) != token) {
                return;
            }
            ImageMetadata meta = ImageMetadataReader::read(filePath, dims, frames, format);
            if (!alive->load(std::memory_order_acquire) ||
                tokenPtr->load(std::memory_order_relaxed) != token) {
                return;
            }
            if (auto* app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(
                    app,
                    [self, alive, tokenPtr, meta = std::move(meta), decoderUsed, decodeMs, token]() {
                        if (self && alive->load(std::memory_order_acquire) &&
                            tokenPtr->load(std::memory_order_relaxed) == token &&
                            self->m_drawerMode == SideDrawerMode::Metadata && self->m_metadataPanel) {
                            self->m_metadataPanel->showImageMetadata(meta, decoderUsed, decodeMs);
                        }
                    },
                    Qt::QueuedConnection);
            }
        });
}

void MainWindow::navigateBy(int delta, bool autoAdvance) {
    const auto* filter = m_playlistPanel ? &m_playlistPanel->filter() : nullptr;
    const int count = filter ? filter->rowCount() : m_files.rowCount();
    if (!count || !delta) return;
    m_lastNavDirection = delta > 0 ? 1 : -1;
    const int anchor = m_failedImagePath.isEmpty() ? m_currentIndex : m_files.rowForPath(m_failedImagePath);
    const int current = filter ? filter->visibleRow(anchor) : anchor;
    const auto source = [filter](int pos) { return filter ? filter->sourceRow(pos) : pos; };
    int pos = current < 0 ? (delta > 0 ? 0 : count - 1) : ((current + delta) % count + count) % count;
    if (autoAdvance) {
        const bool shuffle = m_mediaView && m_mediaView->loopMode() == LoopMode::Shuffle;
        int chosen = -1;
        int candidates = 0;
        for (int i = 0; i < count; ++i) {
            const int candidate = (pos + i) % count;
            if (!MediaTypes::isMediaPlaybackKind(m_files.entries().at(source(candidate)).kind)) continue;
            if (!shuffle) { chosen = candidate; break; }
            if (candidate != current && QRandomGenerator::global()->bounded(++candidates) == 0)
                chosen = candidate;
        }
        if (shuffle && chosen < 0) chosen = current;
        if (chosen < 0) return;
        pos = chosen;
    }
    const int row = source(pos);
    if (!autoAdvance && row == m_currentIndex && !m_isVideoSnapshotDraft) return;
    openFile(m_files.entries().at(row).filePath, false, row);
}

void MainWindow::setSideDrawer(SideDrawerMode mode) {
    const bool preparing = m_loadingImage || m_isShowingProgressivePreview;
    if (mode == SideDrawerMode::Editor && !preparing && (!MediaTypes::isImageKind(m_currentKind) || !m_editDoc.hasImage())) {
        statusBar()->showMessage(QStringLiteral("请先打开图片，或在视频播放时选择「截图 → 送入图片编辑器」进入图片编辑器"), 3000);
        m_actEdit->setChecked(false);
        return;
    }

    if (m_drawerMode == SideDrawerMode::Editor && mode != SideDrawerMode::Editor) {
        if (m_editToolbar) {
            m_editToolbar->resetRotationPreview();
        }
        m_imageViewport->setPreviewRotation(0.0);
    }

    m_drawerMode = mode;
    updateWindowTitleAndStatus();
    m_actEdit->setChecked(mode == SideDrawerMode::Editor);
    m_actPlaylist->setChecked(mode == SideDrawerMode::Playlist);
    m_actMetadata->setChecked(mode == SideDrawerMode::Metadata);

    if (mode == SideDrawerMode::Hidden) {
        m_sideDrawer->setVisible(false);
        if (!m_actMagnifier->isChecked()) {
            m_imageViewport->setTool(CanvasTool::Pan);
        }
        return;
    }

    const bool wasHidden = m_sideDrawer->isHidden();
    if (mode == SideDrawerMode::Editor) {
        if (preparing) {
            statusBar()->showMessage(QStringLiteral("正在加载原图，完成后即可编辑。"), 2500);
            if (m_upgradeFailed) {
                m_upgradeFailed = false;
                m_imageCache->requestStage2Upgrade(m_currentFilePath, m_imageRequestToken, m_imageTokenTracker);
            }
        }
        m_imageViewport->activateGpuOnDemandIfAuto();
        m_sideDrawer->setCurrentWidget(ensureEditToolbarCreated());
    } else if (mode == SideDrawerMode::Playlist) {
        m_sideDrawer->setCurrentWidget(ensurePlaylistPanelCreated());
    } else if (mode == SideDrawerMode::Metadata) {
        m_sideDrawer->setCurrentWidget(ensureMetadataPanelCreated());
        refreshMetadataPanelIfVisible();
    }
    if (wasHidden) {
        m_sideDrawer->show();
        const int space = m_splitter->width() - m_splitter->handleWidth();
        m_splitter->setSizes({std::max(128, space - m_drawerWidth), m_drawerWidth});
    }
}

void MainWindow::toggleViewLock() {
    if (!MediaTypes::isImageKind(m_currentKind)) return;
    m_keepImageView = !m_keepImageView;
    updateWindowTitleAndStatus();
    showHud(m_keepImageView ? QStringLiteral("切图时保持缩放与位置")
                            : QStringLiteral("切图时自动适应窗口"));
}

void MainWindow::toggleFullscreenMode() {
    if (isFullScreen()) {
        m_topBar->setVisible(true);
        statusBar()->setVisible(true);
        if (m_wasMaximizedBeforeFs) {
            showMaximized();
        } else {
            showNormal();
        }
        if (m_mediaView) {
            m_mediaView->setFullscreenMode(false);
        }
    } else {
        m_wasMaximizedBeforeFs = isMaximized();
        m_topBar->setVisible(false);
        statusBar()->setVisible(false);
        showFullScreen();
        if (m_mediaView) {
            m_mediaView->setFullscreenMode(true);
        }
    }
}

void MainWindow::actionOpenFileDialog() {
    const QString path = QFileDialog::getOpenFileName(
        this,
        QStringLiteral("打开媒体文件"),
        AppConfig::instance().lastOpenDirectory(),
        MediaTypes::openFileDialogFilter());
    if (!path.isEmpty()) {
        openFile(path, true);
    }
}

QImage MainWindow::currentImageForExport() const {
    if (m_loadingImage || m_isShowingProgressivePreview || !m_editDoc.hasImage()) return {};
    if (m_animBar && m_animBar->hasAnimation()) return m_animBar->currentFrame();
    const auto ready = m_imageViewport->adjustedImage(m_editDoc.baseImage(), m_editDoc.liveColor());
    return ready.isNull() ? m_editDoc.composedImage() : ready;
}

bool MainWindow::actionSaveOverwrite() {
    if (m_loadingImage || m_isShowingProgressivePreview || !m_editDoc.hasImage()) return false;
    if (m_protectMultiFrame || m_isVideoSnapshotDraft) return actionSaveCopyAs();
    if (!m_editDoc.isDirty()) return true; // Never re-encode an untouched lossy file.
    if (!canOverwrite()) return actionSaveCopyAs();
    if (!checkSourceVersion()) return false;

    const QString target = m_editDoc.sourcePath();
    if (AppConfig::instance().confirmBeforeOverwrite() && !m_editDoc.hasConfirmedOverwriteForCurrentFile()) {
        const auto ans = QMessageBox::question(
            this,
            QStringLiteral("确认覆盖原图"),
            QStringLiteral("即将用编辑后的内容覆盖原始文件：\n%1\n\n是否确认覆盖？（你也可以选择「否」后点击「另存副本」保护原图）")
                .arg(QFileInfo(target).fileName()),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
        if (ans != QMessageBox::Yes) return false;
    }

    const QImage finalImg = currentImageForExport();
    QString err;
    if (!ImageProcessor::saveImage(finalImg, target, QString(), 94, &err, &m_sourceStamp)) {
        QMessageBox::warning(this, QStringLiteral("覆盖保存失败"), err);
        return false;
    }

    m_sourceStamp = FileStamp::read(target);
    m_editDoc.setConfirmedOverwriteForCurrentFile(true);
    m_editDoc.markSavedClean(finalImg);
    m_imageCache->invalidate(target);
    showHud(QStringLiteral("已覆盖保存原图"), 1000);
    statusBar()->showMessage(QStringLiteral("已安全覆盖保存：%1").arg(QFileInfo(target).fileName()), 3500);
    return true;
}

bool MainWindow::actionSaveCopyAs(const QImage& explicitImage, const QString& suggestedStem) {
    QImage img = explicitImage;
    QString stem = suggestedStem;
    if (img.isNull()) {
        if (MediaTypes::isImageKind(m_currentKind) && m_editDoc.hasImage()) {
            img = currentImageForExport();
        } else if (m_currentKind == MediaKind::Video && m_mediaView) {
            img = m_mediaView->captureCurrentVideoFrame();
            if (stem.isEmpty() && !m_currentFilePath.isEmpty()) {
                stem = QFileInfo(m_currentFilePath).completeBaseName() + QStringLiteral("_snap");
            }
        }
    }
    if (img.isNull()) {
        return false;
    }

    QString dir = !m_currentDir.isEmpty()
        ? m_currentDir
        : (!m_snapshotOriginDir.isEmpty() ? m_snapshotOriginDir : AppConfig::instance().lastOpenDirectory());
    if (stem.isEmpty()) {
        if (m_isVideoSnapshotDraft && !m_snapshotSuggestedStem.isEmpty()) {
            stem = m_snapshotSuggestedStem;
        } else if (!m_currentFilePath.isEmpty()) {
            stem = QFileInfo(m_currentFilePath).completeBaseName() + QStringLiteral("_edited");
        } else {
            stem = QStringLiteral("iris_image");
        }
    }

    const QString defaultPath = QDir::cleanPath(dir + QLatin1Char('/') + stem + QStringLiteral(".png"));
    QString selectedFilter;
    const QString savePath = QFileDialog::getSaveFileName(
        this,
        QStringLiteral("另存为图片（支持格式转换）"),
        defaultPath,
        ImageProcessor::saveFileDialogFilter(),
        &selectedFilter);
    if (savePath.isEmpty()) {
        return false;
    }

    const QFileInfo destination(savePath);
    if (!m_currentFilePath.isEmpty() &&
        (destination.absoluteFilePath().compare(m_currentFilePath, Qt::CaseInsensitive) == 0 ||
         (destination.exists() && destination.canonicalFilePath().compare(
             QFileInfo(m_currentFilePath).canonicalFilePath(), Qt::CaseInsensitive) == 0))) {
        QMessageBox::warning(this, QStringLiteral("另存副本"), QStringLiteral("请选择与原文件不同的路径。"));
        return false;
    }
    const auto expected = FileStamp::read(savePath);
    int quality = 92;
    const QString ext = QFileInfo(savePath).suffix().toLower();
    if (ext == QStringLiteral("jpg") || ext == QStringLiteral("jpeg") || ext == QStringLiteral("webp")) {
        bool ok = false;
        quality = QInputDialog::getInt(
            this,
            QStringLiteral("导出压缩质量"),
            QStringLiteral("设置 %1 图像保存质量（1 ~ 100，数值越高质量越好）：").arg(ext.toUpper()),
            92, 10, 100, 1, &ok);
        if (!ok) {
            return false;
        }
    }

    QString err;
    if (!ImageProcessor::saveImage(img, savePath, ext, quality, &err, &expected)) {
        QMessageBox::warning(this, QStringLiteral("保存失败"), err);
        return false;
    }

    m_imageCache->invalidate(savePath);
    if (explicitImage.isNull() && MediaTypes::isImageKind(m_currentKind)) {
        m_editDoc.markSavedClean(img);
        if (m_isVideoSnapshotDraft) {
            m_isVideoSnapshotDraft = false;
            m_currentFilePath = destination.absoluteFilePath();
            m_sourceStamp = FileStamp::read(m_currentFilePath);
            m_editDoc.setSourcePath(m_currentFilePath);
            if (m_currentDir.compare(destination.absolutePath(), Qt::CaseInsensitive) != 0) m_files.resetDirectory();
            m_currentDir = destination.absolutePath();
            m_currentIndex = m_files.rowForPath(m_currentFilePath);
            m_lastOriginalSize = img.size();
            m_lastFormatName = ext.toUpper();
            syncSelection();
            syncEditor();
            updateToolbarState();
            updateWindowTitleAndStatus();
        }
    }
    showHud(QStringLiteral("已另存副本"), 1000);
    statusBar()->showMessage(QStringLiteral("已另存副本至：%1").arg(savePath), 4000);

    if (QDir::cleanPath(QFileInfo(savePath).absolutePath()).compare(m_currentDir, Qt::CaseInsensitive) == 0) {
        m_scanner.scanAsync(m_currentDir, m_currentFilePath);
    }
    return true;
}

void MainWindow::actionCopyCurrentImage() {
    if (MediaTypes::isImageKind(m_currentKind) && m_editDoc.hasImage()) {
        FileOperations::copyImageToClipboard(currentImageForExport());
        showHud(QStringLiteral("已复制图像到剪贴板"));
        statusBar()->showMessage(QStringLiteral("已复制当前图像到剪贴板"), 2500);
    } else if (m_currentKind == MediaKind::Video && m_mediaView) {
        const QImage frame = m_mediaView->captureCurrentVideoFrame();
        if (!frame.isNull()) {
            FileOperations::copyImageToClipboard(frame);
            showHud(QStringLiteral("已复制当前视频帧"));
            statusBar()->showMessage(QStringLiteral("已复制当前视频画面到剪贴板"), 2500);
        }
    }
}

void MainWindow::actionRenameCurrentFile() {
    if (m_loadingImage || m_isShowingProgressivePreview || m_currentFilePath.isEmpty() || m_isVideoSnapshotDraft) {
        return;
    }
    const QString oldPath = m_currentFilePath;
    QFileInfo fi(oldPath);
    bool ok = false;
    const QString newName = QInputDialog::getText(
        this,
        QStringLiteral("重命名文件"),
        QStringLiteral("请输入新文件名："),
        QLineEdit::Normal,
        fi.fileName(),
        &ok);
    if (!ok || newName.trimmed().isEmpty()) {
        return;
    }

    if (oldPath != m_currentFilePath || !checkSourceVersion()) return;
    const bool wasAnimated = m_animBar && m_animBar->hasAnimation();
    if (wasAnimated) m_animBar->clearAnimation();
    const bool isMediaPlayback = MediaTypes::isMediaPlaybackKind(m_currentKind);
    qint64 savedMediaPos = 0;
    qint64 savedMediaDur = 0;
    if (m_mediaView && isMediaPlayback) {
        savedMediaDur = m_mediaView->currentTrackInfo().durationMs;
        m_mediaView->releaseCurrentMedia();
        savedMediaPos = AppConfig::instance().playbackPosition(oldPath);
    }

    QString newPath, err;
    if (!FileOperations::renameFile(oldPath, newName, &newPath, &err)) {
        if (m_mediaView && isMediaPlayback) {
            m_mediaView->openMedia(oldPath, m_currentKind);
        }
        if (wasAnimated) openFile(oldPath, false);
        QMessageBox::warning(this, QStringLiteral("重命名失败"), err);
        return;
    }

    cancelPendingRequests();
    m_imageCache->invalidate(oldPath);
    m_imageCache->invalidate(newPath);
    m_currentFilePath = newPath;
    m_sourceStamp = FileStamp::read(newPath);
    m_files.renameEntry(m_currentIndex, newPath);
    if (wasAnimated) {
        openFile(newPath);
        return;
    }
    if (m_editDoc.hasImage()) {
        m_editDoc.setSourcePath(newPath);
    }
    if (m_mediaView && isMediaPlayback) {
        if (savedMediaPos > 2000 && savedMediaDur > 5000) {
            AppConfig::instance().savePlaybackPosition(newPath, savedMediaPos, savedMediaDur);
        }
        m_mediaView->openMedia(newPath, m_currentKind);
    }
    m_scanner.scanAsync(m_currentDir, newPath);
    updateWindowTitleAndStatus();
    refreshMetadataPanelIfVisible();
    showHud(QStringLiteral("已重命名"));
    statusBar()->showMessage(QStringLiteral("已重命名为：%1").arg(QFileInfo(newPath).fileName()), 3000);
}

void MainWindow::actionDeleteCurrentFile() {
    if (m_loadingImage || m_isShowingProgressivePreview || m_currentFilePath.isEmpty() || m_isVideoSnapshotDraft) {
        return;
    }
    const QString target = m_currentFilePath;
    const auto ans = QMessageBox::question(
        this,
        QStringLiteral("移至回收站"),
        QStringLiteral("确定将以下文件移入系统回收站吗？\n%1").arg(QFileInfo(target).fileName()),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (ans != QMessageBox::Yes || target != m_currentFilePath || !confirmDiscardOrSaveEdits() ||
        target != m_currentFilePath || !checkSourceVersion()) return;

    const bool wasAnimated = m_animBar && m_animBar->hasAnimation();
    if (wasAnimated) m_animBar->clearAnimation();
    const bool isMediaPlayback = MediaTypes::isMediaPlaybackKind(m_currentKind);
    if (m_mediaView && isMediaPlayback) {
        m_mediaView->releaseCurrentMedia();
    }

    QString err;
    if (!FileOperations::moveToTrash(target, &err)) {
        if (m_mediaView && isMediaPlayback) {
            m_mediaView->openMedia(target, m_currentKind);
        }
        if (wasAnimated) openFile(target, false);
        QMessageBox::warning(this, QStringLiteral("删除失败"), err);
        return;
    }

    m_scanner.cancel();
    cancelPendingRequests();
    m_imageCache->invalidate(target);
    resetDocument(false);
    m_files.removeEntry(m_currentIndex);
    const int nextIdx = std::min(m_currentIndex, m_files.rowCount() - 1);
    m_currentFilePath.clear();
    m_currentKind = MediaKind::Unknown;
    m_currentIndex = -1;
    syncSelection();
    if (nextIdx >= 0) {
        openFile(m_files.entries().at(nextIdx).filePath, false, nextIdx);
    } else {
        if (m_drawerMode == SideDrawerMode::Editor) {
            setSideDrawer(SideDrawerMode::Hidden);
        }
        m_mainStack->setCurrentWidget(ensureWelcomePageCreated());
        m_statusZoom->clear();
        m_statusPixel->clear();
        if (m_metadataPanel) m_metadataPanel->clear();
        updateToolbarState();
        updateWindowTitleAndStatus();
    }
    m_scanner.scanAsync(m_currentDir, m_currentFilePath);
    statusBar()->showMessage(QStringLiteral("已移入回收站：%1").arg(QFileInfo(target).fileName()), 3000);
}

void MainWindow::actionOpenSettings() {
    SettingsDialog dlg(m_imageViewport->activeBackendName(), *m_imageCache, this);
    connect(&dlg, &SettingsDialog::settingsApplied, this, [this]() {
        m_sessionRenderOverride.reset();
        applySettings();
        emit settingsAppliedByUser();
    });
    connect(&dlg, &SettingsDialog::cacheCleared, this, [this]() {
        statusBar()->showMessage(QStringLiteral("已清空图像内存缓存"), 2500);
    });
    dlg.exec();
}

void MainWindow::applySettings() {
    auto& cfg = AppConfig::instance();
    ThemeManager::instance().applyTheme(cfg.themeMode());
    m_imageViewport->setDarkTheme(ThemeManager::instance().isDarkActive());
    if (m_hud) {
        m_hud->setDarkTheme(ThemeManager::instance().isDarkActive());
    }
    m_imageViewport->setWheelActionMode(cfg.wheelActionMode());
    const RenderEngineMode targetRender = m_sessionRenderOverride.value_or(cfg.renderEngineMode());
    if (m_imageViewport->renderEngineMode() != targetRender) {
        m_imageViewport->setRenderEngineMode(targetRender);
    }
    m_imageCache->setMemoryBudgetMB(cfg.cacheBudgetMB());
    m_statusBackend = m_imageViewport->activeBackendName();
}

void MainWindow::updateWindowTitleAndStatus() {
    if (m_currentFilePath.isEmpty() && !m_isVideoSnapshotDraft) {
        setWindowTitle(QStringLiteral("Iris 轻影"));
        m_statusFile->setText(QStringLiteral("就绪 — 拖放图片、视频或音频文件即可快速打开"));
        m_statusInfo->clear();
        m_statusFile->setToolTip({});
        return;
    }

    const QString dirtyMark = m_editDoc.isDirty() ? QStringLiteral("* ") : QString();
    const QString name = m_isVideoSnapshotDraft
        ? QStringLiteral("[视频截图] %1").arg(m_snapshotSuggestedStem)
        : QFileInfo(m_currentFilePath).fileName();

    QString posStr;
    if (!m_isVideoSnapshotDraft && m_currentIndex >= 0 && !m_files.entries().isEmpty()) {
        posStr = QStringLiteral(" (%1/%2)").arg(m_currentIndex + 1).arg(m_files.entries().size());
    }

    setWindowTitle(QStringLiteral("%1%2%3 — Iris 轻影").arg(dirtyMark, name, posStr));

    const QString details = QDir::toNativeSeparators(m_currentFilePath);
    m_statusFile->setToolTip(details.isEmpty() ? name : details);
    m_statusFile->setText(name);
    QString info;
    if (m_loadingImage) {
        info = QStringLiteral("正在加载…");
    } else if (MediaTypes::isImageKind(m_currentKind)) {
        const QSize size = (m_isShowingProgressivePreview && m_lastOriginalSize.isValid())
            ? m_lastOriginalSize : m_editDoc.baseImage().size();
        if (m_editDoc.isDirty()) info = QStringLiteral("未保存    ");
        else if (m_isShowingProgressivePreview) info = m_upgradeFailed
            ? QStringLiteral("原图加载失败    ") : QStringLiteral("预览    ");
        else if (m_drawerMode == SideDrawerMode::Editor) info = QStringLiteral("原图就绪    ");
        if (m_keepImageView) info += QStringLiteral("视野锁定    ");
        if (size.isValid()) info += QStringLiteral("%1 × %2").arg(size.width()).arg(size.height());
        QString diagnostic = m_statusBackend;
        if (m_lastDecodeMs >= 0 && !m_isVideoSnapshotDraft)
            diagnostic += QStringLiteral("\n解码 %1 ms · %2").arg(m_lastDecodeMs).arg(m_lastDecoderUsed);
        m_statusZoom->setToolTip(diagnostic);
    } else {
        info = MediaTypes::mediaKindLabel(m_currentKind);
    }
    if (m_playlistPanel && m_playlistPanel->filter().active() && !m_isVideoSnapshotDraft) {
        const auto& filter = m_playlistPanel->filter();
        const int row = filter.visibleRow(m_currentIndex);
        info += row < 0 ? QStringLiteral("    筛选 %1 项").arg(filter.rowCount())
                        : QStringLiteral("    筛选 %1 / %2").arg(row+1).arg(filter.rowCount());
    } else if (!posStr.isEmpty()) {
        info += QStringLiteral("    %1 / %2").arg(m_currentIndex+1).arg(m_files.rowCount());
    }
    m_statusInfo->setText(info);
}

void MainWindow::showEvent(QShowEvent* event) {
    QMainWindow::showEvent(event);
    if (!m_titleBarRegistered) {
        m_titleBarRegistered = true;
        setFocus(Qt::OtherFocusReason);
        ThemeManager::instance().registerWindow(this);
    }
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event) {
    if (event->mimeData()->hasUrls()) {
        event->acceptProposedAction();
    }
}

void MainWindow::dropEvent(QDropEvent* event) {
    const auto urls = event->mimeData()->urls();
    if (urls.isEmpty()) {
        return;
    }
    const QString localPath = urls.first().toLocalFile();
    if (localPath.isEmpty()) {
        return;
    }
    QFileInfo fi(localPath);
    if (fi.isDir()) {
        openFolder(localPath);
    } else if (fi.isFile()) {
        openFile(localPath, true);
    }
}

void MainWindow::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Escape && m_drawerMode != SideDrawerMode::Hidden &&
        !isFullScreen() && m_imageViewport->tool() != CanvasTool::Crop && !m_actMagnifier->isChecked()) {
        setSideDrawer(SideDrawerMode::Hidden);
        m_mainStack->currentWidget()->setFocus();
        return;
    }
    if (qobject_cast<QLineEdit*>(focusWidget()) || qobject_cast<QAbstractSpinBox*>(focusWidget())) {
        QMainWindow::keyPressEvent(event);
        return;
    }

    const Qt::KeyboardModifiers mods = event->modifiers();
    const int key = event->key();

    if (mods == Qt::ControlModifier) {
        if (key == Qt::Key_C) { actionCopyCurrentImage(); return; }
        if (key == Qt::Key_S) { actionSaveOverwrite(); return; }
        if (key == Qt::Key_Z) { performUndo(); return; }
        if (key == Qt::Key_Y) { performRedo(); return; }
        if (key == Qt::Key_Comma) { actionOpenSettings(); return; }
        if (key == Qt::Key_Left) { navigateBy(-1); return; }
        if (key == Qt::Key_Right) { navigateBy(1); return; }
    } else if (mods == (Qt::ControlModifier | Qt::ShiftModifier)) {
        if (key == Qt::Key_S) { actionSaveCopyAs(); return; }
        if (key == Qt::Key_Z) { performRedo(); return; }
    }

    if (key == Qt::Key_Escape) {
        if (m_imageViewport->tool() == CanvasTool::Crop) {
            m_imageViewport->cancelCrop();
            return;
        }
        if (isFullScreen()) {
            toggleFullscreenMode();
            return;
        }
        if (m_actMagnifier->isChecked()) {
            m_actMagnifier->setChecked(false);
            return;
        }
    }

    if (key == Qt::Key_F11 || (key == Qt::Key_F && mods == Qt::NoModifier)) {
        toggleFullscreenMode();
        return;
    }
    if (key == Qt::Key_F2) { actionRenameCurrentFile(); return; }
    if (key == Qt::Key_Delete) { actionDeleteCurrentFile(); return; }
    if (key == Qt::Key_PageUp) { navigateBy(-1); return; }
    if (key == Qt::Key_PageDown) { navigateBy(1); return; }

    if (mods == Qt::NoModifier) {
        if (key == Qt::Key_V) { toggleViewLock(); return; }
        if (key == Qt::Key_E) {
            setSideDrawer(m_drawerMode == SideDrawerMode::Editor && !m_upgradeFailed ? SideDrawerMode::Hidden : SideDrawerMode::Editor);
            return;
        }
        if (key == Qt::Key_L) {
            setSideDrawer(m_drawerMode == SideDrawerMode::Playlist ? SideDrawerMode::Hidden : SideDrawerMode::Playlist);
            return;
        }
        if (key == Qt::Key_I) {
            setSideDrawer(m_drawerMode == SideDrawerMode::Metadata ? SideDrawerMode::Hidden : SideDrawerMode::Metadata);
            return;
        }
        if (key == Qt::Key_B && !m_files.entries().isEmpty()) {
            m_actFilmstrip->toggle();
            return;
        }
        if (key == Qt::Key_P && MediaTypes::isImageKind(m_currentKind) && m_editDoc.hasImage()) {
            m_actMagnifier->toggle();
            return;
        }
    }

    if (MediaTypes::isMediaPlaybackKind(m_currentKind) && m_mediaView) {
        if (key == Qt::Key_Space) { m_mediaView->togglePlayPause(); return; }
        if (key == Qt::Key_Left) { m_mediaView->seekRelativeMs(-5000); return; }
        if (key == Qt::Key_Right) { m_mediaView->seekRelativeMs(5000); return; }
        if (key == Qt::Key_Up) { m_mediaView->adjustVolumePercent(5); return; }
        if (key == Qt::Key_Down) { m_mediaView->adjustVolumePercent(-5); return; }
        if (key == Qt::Key_M) { m_mediaView->toggleMute(); return; }
    } else if (MediaTypes::isImageKind(m_currentKind) || m_files.rowCount() > 0) {
        if (key == Qt::Key_Left) { navigateBy(-1); return; }
        if (key == Qt::Key_Right) { navigateBy(1); return; }
        if (!m_editDoc.hasImage() && !m_isShowingProgressivePreview) return;
        if (key == Qt::Key_Space && m_animBar && m_animBar->hasAnimation()) { m_animBar->togglePlayPause(); return; }
        if (key == Qt::Key_Plus || key == Qt::Key_Equal || key == Qt::Key_Up) { m_imageViewport->zoomIn(); return; }
        if (key == Qt::Key_Minus || key == Qt::Key_Down) { m_imageViewport->zoomOut(); return; }
        if (key == Qt::Key_0) {
            m_suppressZoomHud = true;
            m_imageViewport->fitToWindow();
            m_suppressZoomHud = false;
            showHud(QStringLiteral("适应窗口 (%1%)")
                        .arg(static_cast<int>(std::lround(m_imageViewport->displayZoom() * 100.0))));
            return;
        }
        if (key == Qt::Key_1) {
            m_suppressZoomHud = true;
            m_imageViewport->setActualPixels();
            m_suppressZoomHud = false;
            showHud(QStringLiteral("1:1 原始像素 (100%)"));
            return;
        }
    }

    QMainWindow::keyPressEvent(event);
}

void MainWindow::closeEvent(QCloseEvent* event) {
    if (!m_updateCloseApproved && !confirmDiscardOrSaveEdits()) {
        event->ignore();
        return;
    }
    if (m_mediaView) {
        m_mediaView->stopAndSaveProgress();
    }
    cancelPendingRequests();
    m_scanner.cancel();
    AppConfig::instance().save();
    QMainWindow::closeEvent(event);
}

} // namespace iris
