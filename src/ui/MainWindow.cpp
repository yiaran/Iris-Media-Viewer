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
#include <QPushButton>
#include <QRandomGenerator>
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

namespace iris {

MainWindow::MainWindow(std::optional<RenderEngineMode> sessionRenderOverride,
                       bool hasInitialTarget,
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

    setWindowTitle(QStringLiteral("Iris 轻影"));
    setAcceptDrops(true);
    resize(1220, 780);

    const auto& cfg = AppConfig::instance();
    m_imageCache->setMemoryBudgetMB(cfg.cacheBudgetMB());

    setupToolBar();
    setupCentralArea(hasInitialTarget);
    setupStatusBar();
    setupConnections();

    m_imageViewport->setDarkTheme(ThemeManager::instance().isDarkActive());
    m_imageViewport->setWheelActionMode(cfg.wheelActionMode());
    m_statusBackend->setText(m_imageViewport->activeBackendName());
    updateToolbarState();
}

MainWindow::~MainWindow() {
    m_alive->store(false, std::memory_order_release);
    m_imageTokenTracker->fetch_add(1, std::memory_order_relaxed);
    m_metadataToken->fetch_add(1, std::memory_order_relaxed);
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

    auto addBarAction = [this](const QString& text) -> QAction* {
        QAction* act = m_topBar->addAction(text);
        if (QWidget* w = m_topBar->widgetForAction(act)) {
            w->setFocusPolicy(Qt::NoFocus);
        }
        return act;
    };

    auto* actOpen = addBarAction(QStringLiteral("打开"));
    actOpen->setShortcut(QKeySequence::Open);
    connect(actOpen, &QAction::triggered, this, &MainWindow::actionOpenFileDialog);

    m_topBar->addSeparator();

    m_actPrev = addBarAction(QStringLiteral("上一个"));
    m_actNext = addBarAction(QStringLiteral("下一个"));
    connect(m_actPrev, &QAction::triggered, this, [this]() { navigateBy(-1); });
    connect(m_actNext, &QAction::triggered, this, [this]() { navigateBy(1); });

    m_topBar->addSeparator();

    m_actZoomOut = addBarAction(QStringLiteral("缩小"));
    m_actZoomFit = addBarAction(QStringLiteral("适配"));
    m_actZoom100 = addBarAction(QStringLiteral("1:1"));
    m_actZoomIn = addBarAction(QStringLiteral("放大"));

    connect(m_actZoomOut, &QAction::triggered, this, [this]() { m_imageViewport->zoomOut(); });
    connect(m_actZoomFit, &QAction::triggered, this, [this]() {
        m_suppressZoomHud = true;
        m_imageViewport->fitToWindow();
        m_suppressZoomHud = false;
        showHud(QStringLiteral("适应窗口 (%1%)")
                    .arg(static_cast<int>(std::lround(m_imageViewport->currentZoom() * 100.0))));
    });
    connect(m_actZoom100, &QAction::triggered, this, [this]() {
        m_suppressZoomHud = true;
        m_imageViewport->setActualPixels();
        m_suppressZoomHud = false;
        showHud(QStringLiteral("1:1 原始像素 (100%)"));
    });
    connect(m_actZoomIn, &QAction::triggered, this, [this]() { m_imageViewport->zoomIn(); });

    m_topBar->addSeparator();

    m_actMagnifier = addBarAction(QStringLiteral("放大镜取色"));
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

    m_btnFileOps = new QPushButton(QStringLiteral("文件操作 ▾"), m_topBar);
    m_btnFileOps->setFocusPolicy(Qt::NoFocus);
    auto* fileMenu = new QMenu(m_btnFileOps);
    m_actFileCopy = fileMenu->addAction(QStringLiteral("复制图像到剪贴板 (Ctrl+C)"));
    m_actFileSaveAs = fileMenu->addAction(QStringLiteral("另存副本 / 转换格式... (Ctrl+Shift+S)"));
    fileMenu->addSeparator();
    m_actFileRename = fileMenu->addAction(QStringLiteral("重命名 (F2)"));
    m_actFileReveal = fileMenu->addAction(QStringLiteral("在资源管理器中定位"));
    m_actFileTrash = fileMenu->addAction(QStringLiteral("移至回收站 (Delete)"));
    m_btnFileOps->setMenu(fileMenu);
    m_topBar->addWidget(m_btnFileOps);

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
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    m_topBar->addWidget(spacer);

    m_actFilmstrip = addBarAction(QStringLiteral("胶片条"));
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

    m_actPlaylist = addBarAction(QStringLiteral("列表"));
    m_actPlaylist->setCheckable(true);
    m_actPlaylist->setToolTip(QStringLiteral("同目录播放列表 (L)"));
    connect(m_actPlaylist, &QAction::triggered, this, [this](bool checked) {
        setSideDrawer(checked ? SideDrawerMode::Playlist : SideDrawerMode::Hidden);
    });

    m_actMetadata = addBarAction(QStringLiteral("属性"));
    m_actMetadata->setCheckable(true);
    m_actMetadata->setToolTip(QStringLiteral("查看 EXIF 与媒体元数据 (I)"));
    connect(m_actMetadata, &QAction::triggered, this, [this](bool checked) {
        setSideDrawer(checked ? SideDrawerMode::Metadata : SideDrawerMode::Hidden);
    });

    auto* actSettings = addBarAction(QStringLiteral("设置"));
    connect(actSettings, &QAction::triggered, this, &MainWindow::actionOpenSettings);

    m_actFullscreen = addBarAction(QStringLiteral("全屏"));
    connect(m_actFullscreen, &QAction::triggered, this, &MainWindow::toggleFullscreenMode);
}

void MainWindow::setupCentralArea(bool deferWelcomePage) {
    auto* central = new QWidget(this);
    m_outerVLayout = new QVBoxLayout(central);
    m_outerVLayout->setContentsMargins(0, 0, 0, 0);
    m_outerVLayout->setSpacing(0);

    auto* middleH = new QHBoxLayout();
    middleH->setContentsMargins(0, 0, 0, 0);
    middleH->setSpacing(0);

    m_mainStack = new QStackedWidget(central);

    // Image viewer stage (always ready for instant photo display; AnimControlBar created lazily)
    m_imageStage = new QWidget(m_mainStack);
    m_imageStageLayout = new QVBoxLayout(m_imageStage);
    m_imageStageLayout->setContentsMargins(0, 0, 0, 0);
    m_imageStageLayout->setSpacing(0);

    m_imageViewport = new ImageViewportWidget(
        m_sessionRenderOverride.value_or(AppConfig::instance().renderEngineMode()),
        m_imageStage);
    m_imageStageLayout->addWidget(m_imageViewport, 1);

    m_mainStack->addWidget(m_imageStage);

    if (!deferWelcomePage) {
        m_mainStack->setCurrentWidget(ensureWelcomePageCreated());
    } else {
        m_mainStack->setCurrentWidget(m_imageStage);
    }

    middleH->addWidget(m_mainStack, 1);

    // Right collapsible drawer shell (individual panels created lazily on first open!)
    m_sideDrawer = new QStackedWidget(central);
    m_sideDrawer->setVisible(false);
    middleH->addWidget(m_sideDrawer, 0);

    m_outerVLayout->addLayout(middleH, 1);
    setCentralWidget(central);
}

AnimControlBar* MainWindow::ensureAnimBarCreated() {
    if (m_animBar) {
        return m_animBar;
    }
    m_animBar = new AnimControlBar(m_imageStage);
    auto* animWrap = new QHBoxLayout();
    animWrap->setContentsMargins(0, 4, 0, 6);
    animWrap->addStretch(1);
    animWrap->addWidget(m_animBar);
    animWrap->addStretch(1);
    m_imageStageLayout->addLayout(animWrap, 0);

    connect(m_animBar, &AnimControlBar::frameChanged, this, [this](const QImage& frame, int, int) {
        m_imageViewport->setImage(frame, false);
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
    btnOpenWelcome->setFocusPolicy(Qt::NoFocus);
    btnOpenWelcome->setMinimumSize(170, 36);
    auto* btnOpenDir = new QPushButton(QStringLiteral("打开文件夹"), m_welcomePage);
    btnOpenDir->setFocusPolicy(Qt::NoFocus);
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
            m_editDoc.commitLiveColor();
            showHud(QStringLiteral("调色已应用到历史栈"));
        }
    });
    connect(m_editToolbar, &EditToolbar::resetLiveColorRequested, &m_editDoc, &EditDocument::resetLiveColor);
    connect(m_editToolbar, &EditToolbar::annotationStyleChanged, m_imageViewport, &ImageViewportWidget::setAnnotationStyle);
    connect(m_editToolbar, &EditToolbar::undoRequested, this, &MainWindow::performUndo);
    connect(m_editToolbar, &EditToolbar::redoRequested, this, &MainWindow::performRedo);
    connect(m_editToolbar, &EditToolbar::saveCopyRequested, this, [this]() { actionSaveCopyAs(); });
    connect(m_editToolbar, &EditToolbar::overwriteSaveRequested, this, &MainWindow::actionSaveOverwrite);
    connect(m_editToolbar, &EditToolbar::copyImageRequested, this, &MainWindow::actionCopyCurrentImage);

    if (m_editDoc.hasImage()) {
        m_editToolbar->syncImageSize(m_editDoc.baseImage().size());
        m_editToolbar->syncColorAdjustments(m_editDoc.liveColor());
    }
    m_editToolbar->syncUndoRedoState(
        m_editDoc.undoStack()->canUndo(),
        m_editDoc.undoStack()->canRedo(),
        m_editDoc.isDirty(),
        !m_editDoc.sourcePath().isEmpty() && !m_isVideoSnapshotDraft);
    return m_editToolbar;
}

PlaylistPanel* MainWindow::ensurePlaylistPanelCreated() {
    if (m_playlistPanel) {
        return m_playlistPanel;
    }
    m_playlistPanel = new PlaylistPanel(m_sideDrawer);
    m_sideDrawer->addWidget(m_playlistPanel);
    connect(m_playlistPanel, &PlaylistPanel::fileSelected, this, [this](const QString& path) {
        if (m_isVideoSnapshotDraft ||
            QDir::cleanPath(path).compare(QDir::cleanPath(m_currentFilePath), Qt::CaseInsensitive) != 0) {
            openFile(path, false);
        }
    });
    m_playlistPanel->setEntries(m_folderEntries, m_currentFilePath);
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
    m_filmstrip = new FilmstripWidget(m_imageCache, centralWidget());
    m_filmstrip->setVisible(false);
    m_outerVLayout->addWidget(m_filmstrip, 0);
    connect(m_filmstrip, &FilmstripWidget::entryActivated, this, [this](int index) {
        if (index >= 0 && index < m_folderEntries.size()) {
            const QString target = m_folderEntries[index].filePath;
            if (m_isVideoSnapshotDraft ||
                QDir::cleanPath(target).compare(QDir::cleanPath(m_currentFilePath), Qt::CaseInsensitive) != 0) {
                openFile(target, false);
            }
        }
    });
    m_filmstrip->setEntries(m_folderEntries, m_currentIndex);
    return m_filmstrip;
}

void MainWindow::setupStatusBar() {
    auto* sb = statusBar();
    sb->setSizeGripEnabled(false);

    m_statusFile = new QLabel(QStringLiteral("就绪"), sb);
    m_statusPerf = new QLabel(sb);
    m_statusZoom = new QLabel(sb);
    m_statusPixel = new QLabel(sb);
    m_statusBackend = new QLabel(m_imageViewport->activeBackendName(), sb);

    m_statusZoom->setMinimumWidth(68);
    m_statusZoom->setAlignment(Qt::AlignCenter);
    QFont monoFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    monoFont.setPointSize(9);
    m_statusPixel->setFont(monoFont);

    sb->addWidget(m_statusFile, 1);
    sb->addPermanentWidget(m_statusPixel);
    sb->addPermanentWidget(m_statusPerf);
    sb->addPermanentWidget(m_statusZoom);
    sb->addPermanentWidget(m_statusBackend);
}

void MainWindow::setupConnections() {
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this](bool isDark) {
        m_imageViewport->setDarkTheme(isDark);
        if (m_hud) {
            m_hud->setDarkTheme(isDark);
        }
    });

    connect(&m_scanner, &FolderScanner::scanFinished, this,
            [this](const QString& dirPath, const QVector<MediaEntry>& entries, int focusIndex, quint64) {
                if (QDir::cleanPath(dirPath).compare(QDir::cleanPath(m_currentDir), Qt::CaseInsensitive) != 0) {
                    return;
                }
                m_folderEntries = entries;
                m_currentIndex = focusIndex;
                if (m_playlistPanel) {
                    m_playlistPanel->setEntries(entries, m_currentFilePath);
                }
                if (m_filmstrip) {
                    m_filmstrip->setEntries(entries, m_currentIndex);
                }

                if (m_currentIndex >= 0 && MediaTypes::isImageKind(m_currentKind) && !m_isVideoSnapshotDraft) {
                    m_imageCache->preloadNeighbors(m_folderEntries, m_currentIndex, 2, m_lastNavDirection);
                } else if (m_currentFilePath.isEmpty() && !m_isVideoSnapshotDraft && !entries.isEmpty()) {
                    openFile(entries.first().filePath, false);
                }
                updateToolbarState();
                updateWindowTitleAndStatus();
            });

    connect(m_imageCache, &ImageCache::imageReady, this,
            [this](const QString&, const LoadedImage& loaded, quint64 token) {
                if (token != m_imageRequestToken) {
                    return;
                }
                if (!loaded.ok) {
                    m_statusFile->setText(QStringLiteral("加载失败：%1").arg(loaded.errorMessage));
                    QMessageBox::warning(this, QStringLiteral("无法打开图片"), loaded.errorMessage);
                    return;
                }
                displayLoadedImage(loaded, true);
                if (m_currentIndex >= 0) {
                    m_imageCache->preloadNeighbors(m_folderEntries, m_currentIndex, 2, m_lastNavDirection);
                }
            });

    connect(m_imageCache, &ImageCache::imageUpgraded, this, &MainWindow::onImageStage2Upgraded);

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
        m_statusBackend->setText(name);
    });
    connect(m_imageViewport, &ImageViewportWidget::hoverPixelChanged, this,
            [this](const QPoint& pt, const QColor& col, bool valid) {
                if (!valid) {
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
        freezeAnimatedFrameForEdit();
        m_editDoc.applyAnnotation(item);
    });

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
                !m_editDoc.sourcePath().isEmpty() && !m_isVideoSnapshotDraft);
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
                !m_editDoc.sourcePath().isEmpty() && !m_isVideoSnapshotDraft);
        }
        updateWindowTitleAndStatus();
    });
    connect(&m_editDoc, &EditDocument::dirtyStateChanged, this, [this](bool) {
        if (m_editToolbar) {
            m_editToolbar->syncUndoRedoState(
                m_editDoc.undoStack()->canUndo(),
                m_editDoc.undoStack()->canRedo(),
                m_editDoc.isDirty(),
                !m_editDoc.sourcePath().isEmpty() && !m_isVideoSnapshotDraft);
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
    const bool hasImage = MediaTypes::isImageKind(m_currentKind) && m_editDoc.hasImage();
    const bool hasVideo = (m_currentKind == MediaKind::Video);
    const bool hasRealFile = !m_currentFilePath.isEmpty() && !m_isVideoSnapshotDraft;
    const bool canNavigate = m_folderEntries.size() > 1;

    m_actPrev->setEnabled(canNavigate);
    m_actNext->setEnabled(canNavigate);

    m_actZoomOut->setEnabled(hasImage);
    m_actZoomFit->setEnabled(hasImage);
    m_actZoom100->setEnabled(hasImage);
    m_actZoomIn->setEnabled(hasImage);
    m_actMagnifier->setEnabled(hasImage);
    m_actEdit->setEnabled(hasImage);

    if (!hasImage && m_actMagnifier->isChecked()) {
        m_actMagnifier->blockSignals(true);
        m_actMagnifier->setChecked(false);
        m_actMagnifier->blockSignals(false);
        m_imageViewport->setTool(CanvasTool::Pan);
    }

    m_actFilmstrip->setEnabled(!m_folderEntries.isEmpty());

    if (m_actFileCopy) m_actFileCopy->setEnabled(hasImage || hasVideo);
    if (m_actFileSaveAs) m_actFileSaveAs->setEnabled(hasImage || hasVideo);
    if (m_actFileRename) m_actFileRename->setEnabled(hasRealFile);
    if (m_actFileReveal) m_actFileReveal->setEnabled(hasRealFile);
    if (m_actFileTrash) m_actFileTrash->setEnabled(hasRealFile);
    if (m_btnFileOps) m_btnFileOps->setEnabled(hasImage || hasVideo || hasRealFile);
}

MediaPlayerView* MainWindow::ensureMediaPlayerCreated() {
    if (m_mediaView) {
        return m_mediaView;
    }
    m_mediaView = new MediaPlayerView(m_mainStack);
    m_mainStack->addWidget(m_mediaView);

    connect(m_mediaView, &MediaPlayerView::prevRequested, this, [this]() { navigateBy(-1); });
    connect(m_mediaView, &MediaPlayerView::nextRequested, this, [this]() { navigateBy(1); });
    connect(m_mediaView, &MediaPlayerView::mediaFinishedForAutoAdvance, this, [this]() {
        navigateBy(1, true);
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
                    showHud(QStringLiteral("视频截图已保存并复制"), 1100);
                    statusBar()->showMessage(QStringLiteral("视频截图已保存并复制到剪贴板"), 3000);
                }
            });
    connect(m_mediaView, &MediaPlayerView::screenshotToEditorRequested, this,
            [this](const QImage& frame, const QString& stem) {
                m_isVideoSnapshotDraft = true;
                m_snapshotSuggestedStem = stem;
                m_snapshotOriginDir = m_currentDir;
                m_currentFilePath.clear();
                m_currentKind = MediaKind::Image;
                if (m_animBar) m_animBar->clearAnimation();
                m_suppressZoomHud = true;
                m_editDoc.load(frame, QString(), true);
                m_mainStack->setCurrentWidget(m_imageStage);
                m_imageViewport->setImage(frame, true);
                m_imageViewport->setColorAdjustments(ColorAdjustments{});
                m_suppressZoomHud = false;
                setSideDrawer(SideDrawerMode::Editor);
                ensureEditToolbarCreated()->syncImageSize(frame.size());
                updateToolbarState();
                updateWindowTitleAndStatus();
                showHud(QStringLiteral("已截取视频画面进入编辑"), 1200);
                statusBar()->showMessage(QStringLiteral("已截取当前视频画面送入图片编辑器，编辑后可点击「另存副本」保存"), 4500);
            });

    return m_mediaView;
}

void MainWindow::overrideRenderModeForSession(RenderEngineMode mode) {
    m_sessionRenderOverride = mode;
    m_imageViewport->setRenderEngineMode(mode);
    m_statusBackend->setText(m_imageViewport->activeBackendName());
}

void MainWindow::openInitialTarget(const QString& path) {
    if (path.isEmpty()) {
        m_mainStack->setCurrentWidget(ensureWelcomePageCreated());
        updateToolbarState();
        return;
    }
    QFileInfo fi(path);
    if (!fi.exists()) {
        m_mainStack->setCurrentWidget(ensureWelcomePageCreated());
        updateToolbarState();
        return;
    }
    if (fi.isDir()) {
        openFolder(fi.absoluteFilePath());
        return;
    }

    // FAST PATH: decode Stage 1 (instant preview for >4K / Frame 0 for GIF, or full-res for <=4K)
    // and upgrade seamlessly in background if needed!
    const QString absPath = QDir::cleanPath(fi.absoluteFilePath());
    const MediaKind kind = MediaTypes::detectKind(absPath, false);
    if (MediaTypes::isImageKind(kind)) {
        m_currentFilePath = absPath;
        m_currentDir = QDir::cleanPath(fi.absolutePath());
        m_currentKind = kind;
        m_isVideoSnapshotDraft = false;
        const quint64 token = ++m_imageRequestToken;
        m_imageTokenTracker->store(token, std::memory_order_release);

        if (auto cached = m_imageCache->get(absPath)) {
            displayLoadedImage(*cached, true);
        } else {
            LoadedImage loaded = ImageLoader::loadFastFirstStage(absPath);
            if (loaded.ok) {
                if (!loaded.needsStage2Upgrade()) {
                    m_imageCache->put(absPath, loaded);
                }
                displayLoadedImage(loaded, true);
                if (loaded.needsStage2Upgrade()) {
                    m_imageCache->requestStage2Upgrade(absPath, token, m_imageTokenTracker);
                }
            } else {
                m_statusFile->setText(QStringLiteral("打开失败：%1").arg(loaded.errorMessage));
                updateToolbarState();
            }
        }

        QTimer::singleShot(0, this, [this, dir = m_currentDir, file = absPath]() {
            if (AppConfig::instance().showFilmstripByDefault()) {
                m_actFilmstrip->setChecked(true);
            }
            m_scanner.scanAsync(dir, file);
        });
    } else if (MediaTypes::isMediaPlaybackKind(kind)) {
        openFile(absPath, true);
        if (AppConfig::instance().showFilmstripByDefault()) {
            m_actFilmstrip->setChecked(true);
        }
    } else {
        m_mainStack->setCurrentWidget(ensureWelcomePageCreated());
        updateToolbarState();
    }
}

void MainWindow::openFolder(const QString& dirPath) {
    if (!confirmDiscardOrSaveEdits()) {
        return;
    }
    m_currentDir = QDir::cleanPath(dirPath);
    m_currentFilePath.clear();
    m_isVideoSnapshotDraft = false;
    m_currentIndex = -1;
    AppConfig::instance().setLastOpenDirectory(m_currentDir);
    m_scanner.scanAsync(m_currentDir);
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
    if (!m_editDoc.sourcePath().isEmpty() && !m_isVideoSnapshotDraft) {
        btnOverwrite = box.addButton(QStringLiteral("覆盖原图"), QMessageBox::DestructiveRole);
    }
    auto* btnDiscard = box.addButton(QStringLiteral("放弃修改"), QMessageBox::RejectRole);
    auto* btnCancel = box.addButton(QStringLiteral("取消"), QMessageBox::NoRole);
    box.setDefaultButton(btnSaveCopy);
    box.exec();

    if (box.clickedButton() == btnCancel || !box.clickedButton()) {
        return false;
    }
    if (box.clickedButton() == btnSaveCopy) {
        return actionSaveCopyAs();
    }
    if (btnOverwrite && box.clickedButton() == btnOverwrite) {
        actionSaveOverwrite();
        return !m_editDoc.isDirty();
    }
    Q_UNUSED(btnDiscard);
    return true;
}

void MainWindow::openFile(const QString& filePath, bool triggerFolderScan) {
    if (filePath.isEmpty()) {
        return;
    }
    if (!confirmDiscardOrSaveEdits()) {
        // Re-sync auxiliary selection lists if user canceled switching away
        if (m_filmstrip && m_currentIndex >= 0) {
            m_filmstrip->setActiveIndex(m_currentIndex);
        }
        if (m_playlistPanel && !m_currentFilePath.isEmpty()) {
            m_playlistPanel->setActivePath(m_currentFilePath);
        }
        return;
    }

    QFileInfo fi(filePath);
    if (!fi.exists() || !fi.isFile()) {
        statusBar()->showMessage(QStringLiteral("文件不存在：%1").arg(filePath), 3000);
        return;
    }

    const QString absPath = QDir::cleanPath(fi.absoluteFilePath());
    const MediaKind kind = MediaTypes::detectKind(absPath, false);
    if (kind == MediaKind::Unknown) {
        QMessageBox::information(this, QStringLiteral("不支持的格式"),
                                 QStringLiteral("Iris 暂不支持该文件格式：%1").arg(fi.fileName()));
        return;
    }

    const QString newDir = QDir::cleanPath(fi.absolutePath());
    const bool dirChanged = newDir.compare(m_currentDir, Qt::CaseInsensitive) != 0;

    if (m_editToolbar) {
        m_editToolbar->resetRotationPreview();
    }
    m_imageViewport->setPreviewRotation(0.0);

    m_currentFilePath = absPath;
    m_currentDir = newDir;
    m_currentKind = kind;
    m_isVideoSnapshotDraft = false;
    AppConfig::instance().setLastOpenDirectory(m_currentDir);

    if (!dirChanged && !m_folderEntries.isEmpty()) {
        const QString lower = absPath.toLower();
        for (int i = 0; i < m_folderEntries.size(); ++i) {
            if (m_folderEntries[i].filePath.toLower() == lower) {
                m_currentIndex = i;
                break;
            }
        }
        if (m_playlistPanel) m_playlistPanel->setActivePath(absPath);
        if (m_filmstrip) m_filmstrip->setActiveIndex(m_currentIndex);
    }

    if (MediaTypes::isImageKind(kind)) {
        if (m_mediaView) {
            m_mediaView->stopAndSaveProgress();
        }
        m_mainStack->setCurrentWidget(m_imageStage);
        const quint64 token = ++m_imageRequestToken;
        m_imageTokenTracker->store(token, std::memory_order_release);
        if (auto cached = m_imageCache->get(absPath)) {
            displayLoadedImage(*cached, true);
            if (m_currentIndex >= 0) {
                m_imageCache->preloadNeighbors(m_folderEntries, m_currentIndex, 2, m_lastNavDirection);
            }
        } else {
            m_statusFile->setText(QStringLiteral("正在解码 %1...").arg(fi.fileName()));
            m_imageCache->requestImage(absPath, token, m_imageTokenTracker);
        }
    } else if (MediaTypes::isMediaPlaybackKind(kind)) {
        if (m_animBar) m_animBar->clearAnimation();
        m_editDoc.clear();
        if (m_drawerMode == SideDrawerMode::Editor) {
            setSideDrawer(SideDrawerMode::Hidden);
        }
        auto* player = ensureMediaPlayerCreated();
        m_mainStack->setCurrentWidget(player);
        player->setFullscreenMode(isFullScreen());
        player->openMedia(absPath, kind);
        m_lastDecoderUsed = QStringLiteral("Qt Multimedia (FFmpeg)");
        m_lastDecodeMs = -1;
        m_statusZoom->clear();
        m_statusPixel->clear();
        updateToolbarState();
        updateWindowTitleAndStatus();
        refreshMetadataPanelIfVisible();
    }

    if (triggerFolderScan || dirChanged) {
        m_scanner.scanAsync(m_currentDir, absPath);
    }
}

void MainWindow::displayLoadedImage(const LoadedImage& loaded, bool resetView) {
    m_mainStack->setCurrentWidget(m_imageStage);
    m_lastDecoderUsed = loaded.decoderUsed;
    m_lastFormatName = loaded.formatName;
    m_lastOriginalSize = loaded.originalSize.isValid() ? loaded.originalSize : loaded.image.size();
    m_lastFrameCount = std::max(loaded.totalFrameCount, static_cast<int>(loaded.frames.size()));
    m_lastDecodeMs = loaded.decodeTimeMs;
    m_isShowingProgressivePreview = loaded.isProgressivePreview;

    if (m_editToolbar) {
        m_editToolbar->resetToolToPan();
        m_editToolbar->resetRotationPreview();
    }
    m_imageViewport->setTool(m_actMagnifier->isChecked() ? CanvasTool::MagnifierPicker : CanvasTool::Pan);

    m_suppressZoomHud = true;
    m_editDoc.load(loaded.image, loaded.filePath, false);
    m_imageViewport->setImage(loaded.image, resetView);
    m_imageViewport->setColorAdjustments(ColorAdjustments{});
    m_suppressZoomHud = false;

    if (loaded.frames.size() > 1) {
        m_currentKind = MediaKind::AnimatedImage;
        ensureAnimBarCreated()->setAnimation(loaded.frames, loaded.frameDelaysMs);
    } else if (m_animBar) {
        m_animBar->clearAnimation();
    }

    updateToolbarState();
    updateWindowTitleAndStatus();
    refreshMetadataPanelIfVisible();
}

void MainWindow::onImageStage2Upgraded(const QString& path, const LoadedImage& fullLoaded, quint64 token) {
    if (token != m_imageRequestToken || !fullLoaded.ok || m_isVideoSnapshotDraft) {
        return;
    }
    if (QDir::cleanPath(path).compare(QDir::cleanPath(m_currentFilePath), Qt::CaseInsensitive) != 0) {
        return;
    }

    if (fullLoaded.frames.size() > 1 && !m_editDoc.isDirty()) {
        m_currentKind = MediaKind::AnimatedImage;
        m_lastFrameCount = static_cast<int>(fullLoaded.frames.size());
        m_lastDecoderUsed = fullLoaded.decoderUsed;
        m_lastDecodeMs = fullLoaded.decodeTimeMs;
        ensureAnimBarCreated()->setAnimation(fullLoaded.frames, fullLoaded.frameDelaysMs);
        updateWindowTitleAndStatus();
        refreshMetadataPanelIfVisible();
        return;
    }

    if (m_isShowingProgressivePreview && !m_editDoc.isDirty()) {
        m_isShowingProgressivePreview = false;
        m_lastDecoderUsed = fullLoaded.decoderUsed;
        m_lastOriginalSize = fullLoaded.originalSize.isValid() ? fullLoaded.originalSize : fullLoaded.image.size();
        m_lastDecodeMs = fullLoaded.decodeTimeMs;

        const bool wasFit = (m_imageViewport->currentFitMode() == FitMode::FitToWindow);
        m_suppressZoomHud = true;
        m_editDoc.load(fullLoaded.image, fullLoaded.filePath, false);
        m_imageViewport->setImage(fullLoaded.image, wasFit, !wasFit);
        m_suppressZoomHud = false;

        updateWindowTitleAndStatus();
        refreshMetadataPanelIfVisible();
    }
}

void MainWindow::ensureFullResolutionLoadedForEdit() {
    if (!m_isShowingProgressivePreview || m_currentFilePath.isEmpty() || m_isVideoSnapshotDraft) {
        return;
    }
    LoadedImage full = ImageLoader::load(m_currentFilePath);
    if (full.ok && !full.image.isNull()) {
        m_imageCache->put(m_currentFilePath, full);
        m_isShowingProgressivePreview = false;
        m_lastDecoderUsed = full.decoderUsed;
        m_lastOriginalSize = full.originalSize.isValid() ? full.originalSize : full.image.size();
        m_lastDecodeMs = full.decodeTimeMs;
        m_suppressZoomHud = true;
        m_editDoc.load(full.image, full.filePath, false);
        m_imageViewport->setImage(full.image, true);
        m_suppressZoomHud = false;
        updateWindowTitleAndStatus();
    }
}

void MainWindow::refreshMetadataPanelIfVisible() {
    if (m_drawerMode != SideDrawerMode::Metadata || !m_metadataPanel) {
        return;
    }
    if (MediaTypes::isImageKind(m_currentKind) && !m_currentFilePath.isEmpty() && !m_isVideoSnapshotDraft) {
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
                            self->m_metadataPanel) {
                            self->m_metadataPanel->showImageMetadata(meta, decoderUsed, decodeMs);
                        }
                    },
                    Qt::QueuedConnection);
            }
        });
}

void MainWindow::navigateBy(int delta, bool respectShuffle) {
    if (m_folderEntries.isEmpty()) {
        return;
    }
    m_lastNavDirection = (delta >= 0) ? 1 : -1;

    const MediaFilter activeFilter = m_playlistPanel ? m_playlistPanel->activeFilter() : MediaFilter::All;
    QVector<int> eligible;
    eligible.reserve(m_folderEntries.size());
    for (int i = 0; i < m_folderEntries.size(); ++i) {
        if (MediaTypes::matchesFilter(m_folderEntries[i].kind, activeFilter)) {
            eligible.append(i);
        }
    }
    if (eligible.isEmpty()) {
        return;
    }

    if (respectShuffle && m_mediaView && m_mediaView->loopMode() == LoopMode::Shuffle && eligible.size() > 1) {
        int pick = eligible[QRandomGenerator::global()->bounded(eligible.size())];
        if (pick == m_currentIndex) {
            pick = eligible[(eligible.indexOf(pick) + 1) % eligible.size()];
        }
        openFile(m_folderEntries[pick].filePath, false);
        return;
    }

    int pos = eligible.indexOf(m_currentIndex);
    if (pos < 0) {
        pos = 0;
    } else {
        const int n = eligible.size();
        pos = ((pos + delta) % n + n) % n;
    }
    openFile(m_folderEntries[eligible[pos]].filePath, false);
}

void MainWindow::setSideDrawer(SideDrawerMode mode) {
    if (mode == SideDrawerMode::Editor && (!MediaTypes::isImageKind(m_currentKind) || !m_editDoc.hasImage())) {
        statusBar()->showMessage(QStringLiteral("请先打开图片，或在视频播放时点击「截图编辑」进入图片编辑器"), 3000);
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

    m_sideDrawer->setVisible(true);
    if (mode == SideDrawerMode::Editor) {
        ensureFullResolutionLoadedForEdit();
        m_imageViewport->activateGpuOnDemandIfAuto();
        m_sideDrawer->setCurrentWidget(ensureEditToolbarCreated());
    } else if (mode == SideDrawerMode::Playlist) {
        m_sideDrawer->setCurrentWidget(ensurePlaylistPanelCreated());
    } else if (mode == SideDrawerMode::Metadata) {
        m_sideDrawer->setCurrentWidget(ensureMetadataPanelCreated());
        refreshMetadataPanelIfVisible();
    }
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

void MainWindow::actionSaveOverwrite() {
    if (!m_editDoc.hasImage()) {
        return;
    }
    if (m_editDoc.sourcePath().isEmpty() || m_isVideoSnapshotDraft) {
        actionSaveCopyAs();
        return;
    }

    const QString target = m_editDoc.sourcePath();
    if (AppConfig::instance().confirmBeforeOverwrite() && !m_editDoc.hasConfirmedOverwriteForCurrentFile()) {
        const auto ans = QMessageBox::question(
            this,
            QStringLiteral("确认覆盖原图"),
            QStringLiteral("即将用编辑后的内容覆盖原始文件：\n%1\n\n是否确认覆盖？（你也可以选择「否」后点击「另存副本」保护原图）")
                .arg(QFileInfo(target).fileName()),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
        if (ans != QMessageBox::Yes) {
            return;
        }
        m_editDoc.setConfirmedOverwriteForCurrentFile(true);
    }

    const QImage finalImg = m_editDoc.composedImage();
    QString err;
    if (!ImageProcessor::saveImage(finalImg, target, QString(), 94, &err)) {
        QMessageBox::warning(this, QStringLiteral("覆盖保存失败"), err);
        return;
    }

    m_editDoc.markSavedClean();
    m_imageCache->invalidate(target);
    if (m_filmstrip) {
        m_filmstrip->refreshEntryThumbnail(target);
    }
    showHud(QStringLiteral("已覆盖保存原图"), 1000);
    statusBar()->showMessage(QStringLiteral("已安全覆盖保存：%1").arg(QFileInfo(target).fileName()), 3500);
}

bool MainWindow::actionSaveCopyAs(const QImage& explicitImage, const QString& suggestedStem) {
    QImage img = explicitImage;
    QString stem = suggestedStem;
    if (img.isNull()) {
        if (MediaTypes::isImageKind(m_currentKind) && m_editDoc.hasImage()) {
            img = m_editDoc.composedImage();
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
    if (!ImageProcessor::saveImage(img, savePath, ext, quality, &err)) {
        QMessageBox::warning(this, QStringLiteral("保存失败"), err);
        return false;
    }

    if (explicitImage.isNull() && MediaTypes::isImageKind(m_currentKind)) {
        m_editDoc.markSavedClean();
        if (m_isVideoSnapshotDraft) {
            m_isVideoSnapshotDraft = false;
            m_editDoc.setSourcePath(savePath);
            m_currentFilePath = savePath;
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
        FileOperations::copyImageToClipboard(m_editDoc.composedImage());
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
    if (m_currentFilePath.isEmpty() || m_isVideoSnapshotDraft) {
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
        QMessageBox::warning(this, QStringLiteral("重命名失败"), err);
        return;
    }

    m_imageCache->invalidate(oldPath);
    m_currentFilePath = newPath;
    if (m_currentIndex >= 0 && m_currentIndex < m_folderEntries.size()) {
        m_folderEntries[m_currentIndex].filePath = newPath;
        m_folderEntries[m_currentIndex].fileName = QFileInfo(newPath).fileName();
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
    if (m_currentFilePath.isEmpty() || m_isVideoSnapshotDraft) {
        return;
    }
    const QString target = m_currentFilePath;
    const auto ans = QMessageBox::question(
        this,
        QStringLiteral("移至回收站"),
        QStringLiteral("确定将以下文件移入系统回收站吗？\n%1").arg(QFileInfo(target).fileName()),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (ans != QMessageBox::Yes) {
        return;
    }

    const bool isMediaPlayback = MediaTypes::isMediaPlaybackKind(m_currentKind);
    if (m_mediaView && isMediaPlayback) {
        m_mediaView->releaseCurrentMedia();
    }

    QString err;
    if (!FileOperations::moveToTrash(target, &err)) {
        if (m_mediaView && isMediaPlayback) {
            m_mediaView->openMedia(target, m_currentKind);
        }
        QMessageBox::warning(this, QStringLiteral("删除失败"), err);
        return;
    }

    m_imageCache->invalidate(target);
    m_editDoc.clear();
    if (m_animBar) m_animBar->clearAnimation();
    if (m_editToolbar) m_editToolbar->resetRotationPreview();
    m_imageViewport->setPreviewRotation(0.0);

    QString nextPath;
    int nextIdx = -1;
    if (m_currentIndex >= 0 && m_currentIndex < m_folderEntries.size()) {
        m_folderEntries.removeAt(m_currentIndex);
        if (!m_folderEntries.isEmpty()) {
            nextIdx = std::min(m_currentIndex, static_cast<int>(m_folderEntries.size()) - 1);
            nextPath = m_folderEntries[nextIdx].filePath;
        }
    }

    m_currentFilePath.clear();
    m_currentKind = MediaKind::Unknown;
    m_currentIndex = -1;
    m_isVideoSnapshotDraft = false;

    if (m_playlistPanel) m_playlistPanel->setEntries(m_folderEntries, nextPath);
    if (m_filmstrip) m_filmstrip->setEntries(m_folderEntries, nextIdx);

    if (!nextPath.isEmpty()) {
        openFile(nextPath, false);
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
    statusBar()->showMessage(QStringLiteral("已移入回收站：%1").arg(QFileInfo(target).fileName()), 3000);
}

void MainWindow::actionOpenSettings() {
    SettingsDialog dlg(m_imageViewport->activeBackendName(), m_imageCache->currentBytesUsed(), this);
    connect(&dlg, &SettingsDialog::settingsApplied, this, [this]() {
        m_sessionRenderOverride.reset();
        applySettings();
        emit settingsAppliedByUser();
    });
    connect(&dlg, &SettingsDialog::clearCacheRequested, this, [this]() {
        m_imageCache->clear();
        m_imageCache->clearThumbnails();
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
    m_statusBackend->setText(m_imageViewport->activeBackendName());
}

void MainWindow::updateWindowTitleAndStatus() {
    if (m_currentFilePath.isEmpty() && !m_isVideoSnapshotDraft) {
        setWindowTitle(QStringLiteral("Iris 轻影"));
        m_statusFile->setText(QStringLiteral("就绪 — 拖放图片、视频或音频文件即可快速打开"));
        m_statusPerf->clear();
        return;
    }

    const QString dirtyMark = m_editDoc.isDirty() ? QStringLiteral("* ") : QString();
    const QString name = m_isVideoSnapshotDraft
        ? QStringLiteral("[视频截图] %1").arg(m_snapshotSuggestedStem)
        : QFileInfo(m_currentFilePath).fileName();

    QString posStr;
    if (!m_isVideoSnapshotDraft && m_currentIndex >= 0 && !m_folderEntries.isEmpty()) {
        posStr = QStringLiteral(" (%1/%2)").arg(m_currentIndex + 1).arg(m_folderEntries.size());
    }

    setWindowTitle(QStringLiteral("%1%2%3 — Iris 轻影").arg(dirtyMark, name, posStr));

    if (MediaTypes::isImageKind(m_currentKind) && m_editDoc.hasImage()) {
        const QSize sz = (m_isShowingProgressivePreview && m_lastOriginalSize.isValid())
            ? m_lastOriginalSize
            : m_editDoc.baseImage().size();
        m_statusFile->setText(QStringLiteral("%1%2  |  %3 × %4")
                                  .arg(dirtyMark, name)
                                  .arg(sz.width())
                                  .arg(sz.height()));
        if (m_lastDecodeMs >= 0 && !m_isVideoSnapshotDraft) {
            m_statusPerf->setText(QStringLiteral("解码 %1 ms [%2]").arg(m_lastDecodeMs).arg(m_lastDecoderUsed));
        } else {
            m_statusPerf->clear();
        }
    } else {
        m_statusFile->setText(QStringLiteral("[%1] %2%3")
                                  .arg(MediaTypes::mediaKindLabel(m_currentKind), name, posStr));
        m_statusPerf->setText(m_lastDecoderUsed);
    }
}

void MainWindow::showEvent(QShowEvent* event) {
    QMainWindow::showEvent(event);
    if (!m_titleBarRegistered) {
        m_titleBarRegistered = true;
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
        if (key == Qt::Key_E) {
            setSideDrawer(m_drawerMode == SideDrawerMode::Editor ? SideDrawerMode::Hidden : SideDrawerMode::Editor);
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
        if (key == Qt::Key_B && !m_folderEntries.isEmpty()) {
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
    } else if (MediaTypes::isImageKind(m_currentKind) && m_editDoc.hasImage()) {
        if (key == Qt::Key_Left) { navigateBy(-1); return; }
        if (key == Qt::Key_Right) { navigateBy(1); return; }
        if (key == Qt::Key_Space && m_animBar && m_animBar->hasAnimation()) { m_animBar->togglePlayPause(); return; }
        if (key == Qt::Key_Plus || key == Qt::Key_Equal || key == Qt::Key_Up) { m_imageViewport->zoomIn(); return; }
        if (key == Qt::Key_Minus || key == Qt::Key_Down) { m_imageViewport->zoomOut(); return; }
        if (key == Qt::Key_0) {
            m_suppressZoomHud = true;
            m_imageViewport->fitToWindow();
            m_suppressZoomHud = false;
            showHud(QStringLiteral("适应窗口 (%1%)")
                        .arg(static_cast<int>(std::lround(m_imageViewport->currentZoom() * 100.0))));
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
    if (!confirmDiscardOrSaveEdits()) {
        event->ignore();
        return;
    }
    if (m_mediaView) {
        m_mediaView->stopAndSaveProgress();
    }
    AppConfig::instance().save();
    QMainWindow::closeEvent(event);
}

} // namespace iris
