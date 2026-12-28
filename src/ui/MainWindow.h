#pragma once

#include "core/AppConfig.h"
#include "core/FolderScanner.h"
#include "core/MediaListModel.h"
#include "image/EditCommands.h"
#include "image/ImageCache.h"
#include "image/ImageMetadata.h"

#include <QMainWindow>
#include <QPointer>
#include <atomic>
#include <memory>
#include <optional>

class QAction;
class QLabel;
class QPushButton;
class QStackedWidget;
class QToolBar;
class QVBoxLayout;

namespace iris {

class AnimControlBar;
class EditToolbar;
class FilmstripWidget;
class ImageViewportWidget;
class MediaPlayerView;
class MetadataPanel;
class OverlayHudWidget;
class PlaylistPanel;

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(std::optional<RenderEngineMode> sessionRenderOverride = std::nullopt,
                        const QString& pendingPath = {},
                        ImageCache* sharedCache = nullptr,
                        QWidget* parent = nullptr);
    ~MainWindow() override;

    // Fast cold-start entry point when launched with a file or folder argument
    void openInitialTarget(const QString& path);
    void overrideRenderModeForSession(RenderEngineMode mode);
    void applySettings();

signals:
    void settingsAppliedByUser();
    void imageDecoded(qint64 decodeMs, bool preview, bool cacheHit);
    void contentPresented();
    void contentFailed();
    void upgradeFailed();
    void targetRequested();

protected:
    void showEvent(QShowEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void closeEvent(QCloseEvent* event) override;

private:
    friend class ViewerBenchmark;
    enum class SideDrawerMode {
        Hidden = 0,
        Editor,
        Playlist,
        Metadata
    };

    void setupToolBar();
    void setupCentralArea();
    void setupStatusBar();
    void setupConnections();

    // Lazy-initialized heavy subsystems & collapsible panels for blazing cold start
    QWidget* ensureWelcomePageCreated();
    AnimControlBar* ensureAnimBarCreated();
    EditToolbar* ensureEditToolbarCreated();
    PlaylistPanel* ensurePlaylistPanelCreated();
    MetadataPanel* ensureMetadataPanelCreated();
    FilmstripWidget* ensureFilmstripCreated();
    MediaPlayerView* ensureMediaPlayerCreated();
    OverlayHudWidget* ensureHudCreated();
    void showHud(const QString& text, int holdMs = 900);

    friend class MainWindowTest;

    bool confirmDiscardOrSaveEdits();
    bool canOverwrite() const;
    bool checkSourceVersion();
    void cancelPendingRequests();
    void resetDocument(bool keepPixels);
    void syncSelection();
    void preloadNeighbors();
    void syncEditor();
    bool matchesRequest(const QString& path, quint64 token, const ImageCache::Tracker& owner) const;
    QImage currentImageForExport() const;
    void freezeAnimatedFrameForEdit();
    void openFile(QString filePath, bool triggerFolderScan = true, int knownRow = -1);
    void openFolder(const QString& dirPath);
    void displayLoadedImage(const LoadedImage& loaded, bool resetView);
    void onImageStage2Upgraded(const QString& path, const LoadedImage& fullLoaded, quint64 token,
                              const ImageCache::Tracker& owner);
    void refreshMetadataPanelIfVisible();
    void requestAsyncMetadata(const QString& filePath, const QSize& dims, int frames, const QString& format,
                              const QString& decoderUsed, qint64 decodeMs);

    void navigateBy(int delta, bool respectShuffle = false);
    void setSideDrawer(SideDrawerMode mode);
    void toggleFullscreenMode();
    void updateToolbarState();
    void performUndo();
    void performRedo();

    // File & edit actions
    void actionOpenFileDialog();
    bool actionSaveOverwrite();
    bool actionSaveCopyAs(const QImage& explicitImage = QImage(), const QString& suggestedStem = QString());
    void actionCopyCurrentImage();
    void actionRenameCurrentFile();
    void actionDeleteCurrentFile();
    void actionOpenSettings();
    void updateWindowTitleAndStatus();

    // Core engines
    FolderScanner m_scanner;
    std::unique_ptr<ImageCache> m_ownedCache;
    QPointer<ImageCache> m_imageCache;
    EditDocument m_editDoc;

    // Top toolbar & actions
    QToolBar* m_topBar = nullptr;
    QAction* m_actPrev = nullptr;
    QAction* m_actNext = nullptr;
    QAction* m_actZoomOut = nullptr;
    QAction* m_actZoomFit = nullptr;
    QAction* m_actZoom100 = nullptr;
    QAction* m_actZoomIn = nullptr;
    QAction* m_actMagnifier = nullptr;
    QAction* m_actEdit = nullptr;
    QPushButton* m_btnFileOps = nullptr;
    QAction* m_actFileCopy = nullptr;
    QAction* m_actFileSaveAs = nullptr;
    QAction* m_actFileRename = nullptr;
    QAction* m_actFileReveal = nullptr;
    QAction* m_actFileTrash = nullptr;
    QAction* m_actFilmstrip = nullptr;
    QAction* m_actPlaylist = nullptr;
    QAction* m_actMetadata = nullptr;
    QAction* m_actFullscreen = nullptr;

    // Central stages
    QVBoxLayout* m_outerVLayout = nullptr;
    QStackedWidget* m_mainStack = nullptr;
    QWidget* m_welcomePage = nullptr;
    QWidget* m_imageStage = nullptr;
    QVBoxLayout* m_imageStageLayout = nullptr;
    ImageViewportWidget* m_imageViewport = nullptr;
    AnimControlBar* m_animBar = nullptr;
    MediaPlayerView* m_mediaView = nullptr;
    OverlayHudWidget* m_hud = nullptr;

    // Collapsible auxiliary panels (lazy-created on first open!)
    QStackedWidget* m_sideDrawer = nullptr;
    EditToolbar* m_editToolbar = nullptr;
    PlaylistPanel* m_playlistPanel = nullptr;
    MetadataPanel* m_metadataPanel = nullptr;
    FilmstripWidget* m_filmstrip = nullptr;
    SideDrawerMode m_drawerMode = SideDrawerMode::Hidden;

    // Status bar widgets
    QLabel* m_statusFile = nullptr;
    QLabel* m_statusPerf = nullptr;
    QLabel* m_statusZoom = nullptr;
    QLabel* m_statusPixel = nullptr;
    QLabel* m_statusBackend = nullptr;

    // Session state
    QString m_currentDir;
    QString m_currentFilePath;
    QString m_failedImagePath; // Navigation anchor only. Never a target for file operations.
    MediaKind m_currentKind = MediaKind::Unknown;
    MediaListModel m_files;
    int m_currentIndex = -1;
    int m_lastNavDirection = 1;
    quint64 m_imageRequestToken = 0;
    ImageCache::Tracker m_imageTokenTracker = std::make_shared<std::atomic<quint64>>(0);
    // A page turn changes the visible request but can retain several prefetch jobs.
    ImageCache::Tracker m_neighborTracker = std::make_shared<std::atomic<quint64>>(0);
    std::shared_ptr<std::atomic<quint64>> m_metadataToken = std::make_shared<std::atomic<quint64>>(0);
    std::shared_ptr<std::atomic<bool>> m_alive = std::make_shared<std::atomic<bool>>(true);
    QString m_lastDecoderUsed;
    QString m_lastFormatName;
    QSize m_lastOriginalSize;
    int m_lastFrameCount = 1;
    qint64 m_lastDecodeMs = -1;
    FileStamp m_sourceStamp;
    bool m_loadingImage = false;
    bool m_openFirstAfterScan = false;
    bool m_awaitingPaint = false;
    bool m_upgradeFailed = false;
    bool m_protectMultiFrame = false;
    bool m_isShowingProgressivePreview = false;
    bool m_isVideoSnapshotDraft = false;
    QString m_snapshotSuggestedStem;
    QString m_snapshotOriginDir;
    bool m_wasMaximizedBeforeFs = false;
    bool m_titleBarRegistered = false;
    bool m_suppressZoomHud = false;
    std::optional<RenderEngineMode> m_sessionRenderOverride;
};

} // namespace iris
