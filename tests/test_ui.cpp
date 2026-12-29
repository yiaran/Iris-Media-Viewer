#include "core/AppConfig.h"
#include "core/MediaListModel.h"
#include "image/ImageViewportWidget.h"
#include "media/MediaPlayerView.h"
#include "ui/AnimControlBar.h"
#include "ui/EditToolbar.h"
#include "ui/FilmstripWidget.h"
#include "ui/MainWindow.h"
#include "ui/PlaylistPanel.h"
#include "ui/SettingsDialog.h"
#include "ui/ThemeManager.h"
#include "ui/UpdateDialog.h"
#include "update/UpdatePackage.h"
#include "ui/WarmHostManager.h"

#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QFile>
#include <QFileDialog>
#include <QFontDatabase>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QSplitter>
#include <QToolBar>
#include <QToolButton>
#include <QListView>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollBar>
#include <QSlider>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QtTest>

namespace iris {

class FakeMediaBackend final : public IMediaBackend {
public:
    QWidget* videoWidget() override { return video; }
    QString backendName() const override { return QStringLiteral("test"); }
    void open(const QString& file, qint64 resume) override {
        path = file;
        resumeAt = position = resume;
        emit durationChanged(durationMs());
        play();
    }
    void play() override { state = PlaybackState::Playing; emit playbackStateChanged(state); }
    void pause() override { state = PlaybackState::Paused; emit playbackStateChanged(state); }
    void stop() override {
        state = PlaybackState::Stopped;
        position = 0;
        emit positionChanged(0);
        emit playbackStateChanged(state);
    }
    void releaseSource() override {
        ++releases;
        stop();
        path.clear();
        emit durationChanged(0);
    }
    void seek(qint64 pos) override { position = pos; emit positionChanged(pos); }
    void setPlaybackRate(double) override {}
    double playbackRate() const override { return 1; }
    void setVolume(float) override {}
    float volume() const override { return 1; }
    void setMuted(bool) override {}
    bool isMuted() const override { return true; }
    PlaybackState playbackState() const override { return state; }
    qint64 positionMs() const override { return position; }
    qint64 durationMs() const override { return 120000; }
    MediaTrackInfo trackInfo() const override { MediaTrackInfo t; t.filePath = path; t.durationMs = durationMs(); return t; }
    QImage captureVideoFrame() const override { return {}; }

    QWidget* video = new QWidget;
    QString path;
    qint64 resumeAt = 0;
    qint64 position = 0;
    int releases = 0;
    PlaybackState state = PlaybackState::Stopped;
};

class MainWindowTest : public QObject {
    Q_OBJECT
    QTemporaryDir config;

    static QString photo(const QTemporaryDir& dir, const QString& name, Qt::GlobalColor color,
                         QSize size = {120, 80}) {
        QImage image(size, QImage::Format_RGB32);
        image.fill(color);
        const auto path = dir.filePath(name);
        return image.save(path) ? path : QString();
    }
    static void saveLayout(QWidget& widget, const QString& name) {
        const auto dir = qEnvironmentVariable("IRIS_LAYOUT_SNAPSHOTS");
        if (!dir.isEmpty()) QVERIFY(widget.grab().save(QDir(dir).filePath(name + ".png")));
    }
    static QByteArray read(const QString& path) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) return {};
        return f.readAll();
    }
    static void answer(const QString& button = {}) {
        QTimer::singleShot(0, qApp, [button] {
            auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if (!box) { QTest::qFail("Expected a modal confirmation dialog", __FILE__, __LINE__); return; }
            if (button.isEmpty()) { QTest::keyClick(box, Qt::Key_Escape); return; }
            for (auto* b : box->buttons()) {
                if (b->text() == button) { b->click(); return; }
            }
            box->reject();
            QTest::qFail("Missing confirmation button", __FILE__, __LINE__);
        });
    }
    static void waitForImage(MainWindow& w, const QString& path) {
        QTRY_VERIFY_WITH_TIMEOUT(!w.m_loadingImage && w.m_editDoc.hasImage(), 5000);
        QCOMPARE(w.m_currentFilePath, path);
        QCOMPARE(w.m_editDoc.sourcePath(), path);
    }

private slots:
    void fullColorTracksCurrentImageAndAdjustments() {
        ImageCache cache;
        ImageViewportWidget view(RenderEngineMode::CpuSoftware);
        view.setSharedCache(&cache);
        QImage first(3840, 2160, QImage::Format_RGB32);
        first.fill(Qt::darkCyan);
        view.setImage(first);
        ColorAdjustments a, b;
        a.invert = true;
        b.brightness = 0.3f;
        view.setColorAdjustments(a);
        QVERIFY(view.adjustedImage(first, a).isNull());
        QVERIFY(cache.currentBytesUsed() > 0);
        QTest::qWait(123);
        view.setColorAdjustments(b);
        QVERIFY(view.adjustedImage(first, a).isNull());
        QVERIFY(view.adjustedImage(first, b).isNull());
        QTRY_VERIFY_WITH_TIMEOUT(!view.adjustedImage(first, b).isNull(), 6000);
        QCOMPARE(view.adjustedImage(first, b), ImageProcessor::applyColorAdjustments(first, b));
        view.setColorAdjustments(a);
        QTest::qWait(123);
        QImage other(101, 79, QImage::Format_RGB32);
        other.fill(Qt::blue);
        view.setImage(other);
        QTest::qWait(140);
        QVERIFY(view.adjustedImage(first, a).isNull());
        QCOMPARE(view.adjustedImage(other, a), ImageProcessor::applyColorAdjustments(other, a));
        view.setColorAdjustments({});
        QVERIFY(view.adjustedImage(other, a).isNull());
        QCOMPARE(cache.currentBytesUsed(), 0);
    }

    void initTestCase() {
        QVERIFY(config.isValid());
        auto& cfg = AppConfig::instance();
        cfg.setStorageDirectory(config.path());
        cfg.load();
        cfg.setConfirmBeforeOverwrite(false);
        cfg.setMultiWindowOnOpen(false);
        cfg.setKeepResidentInBackground(false);
        if (QApplication::platformName() == "offscreen") {
            const auto fonts = qEnvironmentVariable("SystemRoot") + "/Fonts/";
            const int id = QFontDatabase::addApplicationFont(fonts + "msyh.ttc");
            const auto families = QFontDatabase::applicationFontFamilies(id);
            if (!families.isEmpty()) QApplication::setFont(QFont(families.first(), 9));
            QFontDatabase::addApplicationFont(fonts + "consola.ttf");
        }
        ThemeManager::instance().applyTheme(ThemeMode::Light);
        QApplication::setQuitOnLastWindowClosed(false);
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    }

    void settingsLayoutAndCacheUsage() {
        ImageCache cache;
        EditDocument doc;
        doc.setSharedCache(&cache);
        QImage frame(800, 600, QImage::Format_RGB32);
        frame.fill(Qt::white);
        doc.load(frame, "test.png");
        doc.applyRotate90(true);
        const auto bytes = cache.currentBytesUsed();
        QVERIFY(bytes > 0);
        SettingsDialog settings("CPU (QPainter)", cache);
        settings.resize(550, 520);
        settings.show();
        auto* tabs = settings.findChild<QTabWidget*>();
        QVERIFY(tabs);
        for (int i = 0; i < tabs->count(); ++i) {
            tabs->setCurrentIndex(i);
            QCoreApplication::processEvents();
            saveLayout(settings, QStringLiteral("settings-%1").arg(i));
            for (auto* button : settings.findChildren<QPushButton*>()) {
                if (button->isVisible()) {
                    QVERIFY(settings.rect().contains(QRect(button->mapTo(&settings, QPoint()), button->size())));
                    QVERIFY(button->width() >= button->fontMetrics().horizontalAdvance(button->text()));
                }
            }
        }
        tabs->setCurrentIndex(1);
        auto* usage = settings.findChild<QLabel*>("cacheUsage");
        QVERIFY(usage);
        QSignalSpy cleared(&settings, &SettingsDialog::cacheCleared);
        for (auto* b : settings.findChildren<QPushButton*>())
            if (b->text() == QStringLiteral("清空图像缓存")) b->click();
        QCOMPARE(cleared.size(), 1);
        QCOMPARE(cache.currentBytesUsed(), bytes);
        QCOMPARE(usage->text(), MediaTypes::formatFileSize(bytes));
        QVERIFY(doc.undoStack()->canUndo());
        settings.reject();
    }

    void physicalPixelsPreviewAndLockedNavigation() {
        ImageViewportWidget view(RenderEngineMode::CpuSoftware);
        view.resize(427, 309);
        view.show();
        QCoreApplication::processEvents();
        QImage pixels(721, 513, QImage::Format_RGB32);
        for (int row = 0; row < pixels.height(); ++row) {
            auto* scan = reinterpret_cast<QRgb*>(pixels.scanLine(row));
            for (int x = 0; x < pixels.width(); ++x) scan[x] = (x & 1) ? qRgb(255,0,0) : qRgb(0,0,255);
        }
        view.setImage(pixels);
        view.setActualPixels();
        QCOMPARE(view.displayZoom(), 1.0);
        QCOMPARE(view.currentZoom() * view.devicePixelRatioF(), 1.0);
        const auto screen = view.grab().toImage();
        const int y = screen.height()/2;
        for (int x = screen.width()/2-20; x < screen.width()/2+20; ++x) {
            const QColor color = screen.pixelColor(x, y);
            QVERIFY(color == QColor(Qt::red) || color == QColor(Qt::blue));
            QVERIFY(color != screen.pixelColor(x+1, y));
        }
        view.showSource(pixels.scaled(360, 256), pixels.size(), false);
        view.setActualPixels();
        const double width = view.currentZoom() * 360;
        view.showSource(pixels, pixels.size(), true);
        QCOMPARE(view.displayZoom(), 1.0);
        QVERIFY(qAbs(width - view.currentZoom()*pixels.width()) < 0.001);

        QTemporaryDir dir;
        const auto a = photo(dir, "a.png", Qt::blue, QSize(910, 540));
        const auto b = photo(dir, "b.png", Qt::green, QSize(1820, 1620));
        MainWindow w(RenderEngineMode::CpuSoftware, {});
        w.openInitialTarget(a);
        waitForImage(w, a);
        QTRY_COMPARE(w.m_files.rowCount(), 2);
        auto* controller = w.m_imageViewport->findChild<CanvasInteraction*>();
        QVERIFY(controller);
        controller->state().panOffset = {45.5, -27};
        controller->state().fitMode = FitMode::Custom;
        controller->state().zoom = 1.5;
        QTest::keyClick(&w, Qt::Key_V);
        w.navigateBy(1);
        waitForImage(w, b);
        QCOMPARE(controller->state().panOffset, QPointF(91, -81));
        QCOMPARE(controller->state().zoom, 1.5);
        QTest::keyClick(&w, Qt::Key_V);
        w.navigateBy(-1);
        waitForImage(w, a);
        QCOMPARE(controller->state().fitMode, FitMode::FitToWindow);
        QCOMPARE(controller->state().panOffset, QPointF());
    }

    void adaptiveLayoutAndStatus() {
        QTemporaryDir dir;
        const auto path = photo(dir, QString(85, 'a') + QStringLiteral("_原始照片.png"), Qt::darkCyan, {1200, 750});
        photo(dir, "b.png", Qt::blue);
        MainWindow w(RenderEngineMode::CpuSoftware, {});
        w.show();
        w.openInitialTarget(path);
        waitForImage(w, path);
        QTRY_COMPARE(w.m_files.rowCount(), 2);
        QVERIFY(!w.m_mediaView);
        QCOMPARE(w.m_statusFile->text(), QFileInfo(path).fileName());
        QVERIFY(w.m_statusInfo->text().contains(QStringLiteral("1200 × 750")));
        QVERIFY(!w.m_statusZoom->toolTip().isEmpty());
        for (const int width : {1220, 1100, 940, 850, 730, 650, 560, 500, 470, 430, 400}) {
            w.resize(width, 500);
            QCoreApplication::processEvents();
            saveLayout(w, QStringLiteral("viewer-%1").arg(width));
            QCOMPARE(w.width(), width);
            QVERIFY(w.m_statusFile->width() > 0);
            QCOMPARE(w.m_statusPixel->isVisible(), width >= 890);
            for (auto* button : w.m_topBar->findChildren<QToolButton*>()) {
                if (button->objectName() == "qt_toolbar_ext_button") {
                    QVERIFY2(!button->isVisible(), qPrintable(QString::number(width)));
                }
                if (button->isVisible()) QVERIFY(w.m_topBar->rect().contains(button->geometry()));
            }
        }
        w.resize(1090, 700);
        w.setSideDrawer(MainWindow::SideDrawerMode::Editor);
        QCoreApplication::processEvents();
        QVERIFY(w.m_statusInfo->text().contains(QStringLiteral("原图就绪")));
        const auto fileRect = w.m_statusFile->geometry();
        emit w.m_imageViewport->hoverPixelChanged({999, 499}, QColor(255, 180, 128), true);
        QCoreApplication::processEvents();
        QCOMPARE(w.m_statusFile->geometry(), fileRect);
        QVERIFY(w.m_splitter->handle(1)->isVisible());
        w.m_splitter->setSizes({650, 410});
        QCoreApplication::processEvents();
        QVERIFY(w.m_sideDrawer->width() >= 400);
        saveLayout(w, "editor-light");
        ThemeManager::instance().applyTheme(ThemeMode::Dark);
        w.resize(665, 448);
        QCoreApplication::processEvents();
        saveLayout(w, "editor-dark");
        QVERIFY(w.m_mainStack->width() >= 180);
        QVERIFY(w.m_sideDrawer->width() >= 300);
        QTest::keyClick(&w, Qt::Key_Escape);
        QVERIFY(!w.m_sideDrawer->isVisible());
        ThemeManager::instance().applyTheme(ThemeMode::Light);
    }

    void videoOverlayAndClickHandling() {
        auto* backend = new FakeMediaBackend;
        MediaPlayerView player(nullptr, backend);
        player.openMedia(config.filePath("overlay.mp4"), MediaKind::Video, 42000);
        player.show();
        backend->seek(42000);
        player.m_seekSlider->setFocus();
        QTest::keyClick(player.m_seekSlider, Qt::Key_Right);
        QCOMPARE(backend->positionMs(), 47000);
        QTest::keyClick(player.m_seekSlider, Qt::Key_Left);
        QCOMPARE(backend->positionMs(), 42000);
        QTest::keyClick(player.m_seekSlider, Qt::Key_PageDown);
        QCOMPARE(backend->positionMs(), 32000);
        for (int width : {1080, 820, 740, 595, 510, 395, 300, 205, 180}) {
            player.resize(width, 380);
            QCoreApplication::processEvents();
            saveLayout(player, QStringLiteral("video-%1").arg(width));
            QCOMPARE(player.width(), width);
            for (auto* control : player.m_controlsBar->findChildren<QPushButton*>()) {
                if (control->isVisible()) QVERIFY(player.m_controlsBar->rect().contains(control->geometry()));
            }
        }
        player.resize(960, 540);
        QSignalSpy fullscreen(&player, &MediaPlayerView::fullscreenToggleRequested);
        QTest::mouseClick(backend->video, Qt::LeftButton);
        QTest::mouseDClick(backend->video, Qt::LeftButton);
        QCOMPARE(fullscreen.count(), 1);
        QVERIFY(!player.m_videoClick.isActive());
        QCOMPARE(backend->state, PlaybackState::Playing);
        player.setFullscreenMode(true);
        backend->video->setFocus();
        QCoreApplication::processEvents();
        const auto fullVideo = backend->video->size();
        QCOMPARE(fullVideo, player.size());
        QVERIFY(player.m_controlsBar->isVisible());
        player.m_controlsBar->setAttribute(Qt::WA_UnderMouse, false);
        player.hideFullscreenControlsIfIdle();
        QCoreApplication::processEvents();
        QVERIFY(!player.m_controlsBar->isVisible());
        QCOMPARE(backend->video->size(), fullVideo);
        QTest::mouseMove(backend->video, QPoint(35, 35));
        QTRY_VERIFY(player.m_controlsBar->isVisible());
        QCOMPARE(backend->video->size(), fullVideo);
        QTest::mouseClick(backend->video, Qt::LeftButton);
        QTRY_COMPARE(backend->state, PlaybackState::Paused);
        player.setFullscreenMode(false);
        QCoreApplication::processEvents();
        QVERIFY(backend->video->height() < fullVideo.height());
        player.openMedia(config.filePath("test.mp3"), MediaKind::Audio, 0);
        QVERIFY(player.m_btnShot->isHidden());
    }

    void snapshotBackUsesExactTimestamp() {
        QTemporaryDir dir;
        QFile clip(dir.filePath("resume.mp4"));
        QVERIFY(clip.open(QIODevice::WriteOnly));
        clip.close();
        MainWindow w(RenderEngineMode::CpuSoftware, {});
        auto* backend = new FakeMediaBackend;
        auto* player = w.ensureMediaPlayerCreated(backend);
        w.show();
        w.openInitialTarget(clip.fileName());
        QTRY_COMPARE(backend->path, clip.fileName());
        QVERIFY(!w.m_actZoomIn->isVisible() && !w.m_actFullscreen->isVisible() && !w.m_actNext->isVisible());
        saveLayout(w, "playback");
        // Below the normal history threshold, so falling back to history would lose this point.
        backend->seek(1287);
        QImage frame(500, 300, QImage::Format_RGB32);
        frame.fill(Qt::darkCyan);
        emit player->screenshotToEditorRequested(frame, "snapshot");
        QVERIFY(w.m_actReturnVideo->isVisible());
        answer();
        w.m_actReturnVideo->trigger();
        QVERIFY(w.m_isVideoSnapshotDraft && w.m_editDoc.isDirty());
        answer(QStringLiteral("放弃修改"));
        w.m_actReturnVideo->trigger();
        QCOMPARE(w.m_currentKind, MediaKind::Video);
        QCOMPARE(backend->path, clip.fileName());
        QCOMPARE(backend->resumeAt, 1287);
        QVERIFY(!w.m_actReturnVideo->isVisible());
    }

    void updateOffersFullArchiveOnlyOnFailure() {
        QTemporaryDir dir;
        QFile manifest(dir.filePath("iris-payload.sha256"));
        QVERIFY(manifest.open(QIODevice::WriteOnly));
        manifest.close();
        ReleaseInfo info;
        info.full = {"https://example.invalid/full.zip", QByteArray(32, 'a'), 20000};
        info.patch = {"https://example.invalid/patch.zip", QByteArray(32, 'b'), 2500};
        UpdateDialog dialog(info);
        QString error;
        for (bool canceled : {true, false}) {
            dialog.m_package = UpdatePackage::create(dir.path(), error);
            QVERIFY(dialog.m_package);
            const auto folder = QFileInfo(dialog.m_package->archivePath()).absolutePath();
            dialog.setBusy(true, {});
            emit dialog.m_downloader.downloadFinished(false, {}, "test", canceled);
            QVERIFY(!QDir(folder).exists());
            QVERIFY(!dialog.m_downloader.isDownloading());
            QVERIFY(dialog.m_btnInstall->isEnabled());
            QCOMPARE(dialog.m_usePatch, canceled);
            QCOMPARE(dialog.m_btnInstall->text(), canceled ? QStringLiteral("下载并更新") : QStringLiteral("改用完整包"));
        }
    }

    void updateUsesTrustedActionsAndKeepsDrafts() {
        ReleaseInfo info;
        info.tagName = "v1.2.1";
        info.version = "1.2.1";
        info.assetName = "Iris_Portable_v1.2.1_win64.zip";
        info.assetDownloadUrl = "https://example.invalid/full.zip";
        info.assetSizeBytes = 26121540;
        info.releaseNotes = QStringLiteral("优化快速切图时的响应。\n改进全屏控制栏的键盘操作。");
        UpdateDialog downloadOnly(info);
        downloadOnly.show();
        const auto installButton = [](QWidget& dialog) -> QPushButton* {
            for (auto* b : dialog.findChildren<QPushButton*>())
                if (b->text().contains(QStringLiteral("下载并更新"))) return b;
            return nullptr;
        };
        QVERIFY(installButton(downloadOnly) && installButton(downloadOnly)->isHidden());
        downloadOnly.close();
        info.full = {info.assetDownloadUrl, QByteArray(32, 'a'), info.assetSizeBytes};
        info.patch = {"https://example.invalid/patch.zip", QByteArray(32, 'b'), 790000};
        UpdateDialog install(info);
        install.show();
        QCoreApplication::processEvents();
        QVERIFY(installButton(install) && installButton(install)->isVisible());
        saveLayout(install, "update");
        install.close();

        QTemporaryDir dir;
        const auto a = photo(dir, "first.png", Qt::red);
        const auto b = photo(dir, "next.png", Qt::blue);
        QFile manifest(dir.filePath("iris-payload.sha256"));
        QVERIFY(manifest.open(QIODevice::WriteOnly));
        manifest.close();
        QString error;
        auto pending = UpdatePackage::create(dir.path(), error);
        QVERIFY(pending);
        const auto stage = QFileInfo(pending->archivePath()).absolutePath();
        WarmHostManager host;
        auto* left = host.openTargetWindow(a, RenderEngineMode::CpuSoftware, 0, {}, false);
        auto* right = host.openTargetWindow(b, RenderEngineMode::CpuSoftware, 0, {}, false);
        waitForImage(*left, a);
        waitForImage(*right, b);
        for (auto* w : {left, right}) w->m_editDoc.applyRotate90(true);
        QTimer::singleShot(0, qApp, [] {
            auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            QVERIFY(box);
            for (auto* button : box->buttons()) {
                if (button->text() == QStringLiteral("放弃修改")) {
                    answer();
                    button->click();
                    return;
                }
            }
            box->reject();
            QFAIL("Missing discard button");
        });
        host.restartToUpdate(pending);
        pending.reset();
        QVERIFY(!QFileInfo::exists(stage));
        for (auto* w : {left, right}) {
            QVERIFY(w->isVisible() && w->m_editDoc.isDirty());
            QVERIFY(!w->m_updateCloseApproved);
            w->m_editDoc.markSavedClean();
            w->close();
        }
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    void sharedCacheDoesNotCrossWindows() {
        QTemporaryDir dir;
        const QString a = photo(dir, "a.png", Qt::red);
        const QString b = photo(dir, "b.png", Qt::blue);
        const QString c = photo(dir, "c.png", Qt::green);
        const QString d = photo(dir, "d.png", Qt::yellow);
        ImageCache cache;
        MainWindow left(RenderEngineMode::CpuSoftware, {}, &cache);
        MainWindow right(RenderEngineMode::CpuSoftware, {}, &cache);
        left.openInitialTarget(a);
        right.openInitialTarget(b);
        left.openInitialTarget(c);
        right.openInitialTarget(d);
        QCOMPARE(left.m_imageRequestToken, right.m_imageRequestToken);
        // A delivery for the same path and token but the wrong window is still stale.
        auto fake = ImageLoader::load(a);
        emit cache.imageReady(c, fake, left.m_imageRequestToken, right.m_imageTokenTracker);
        emit cache.imageReady(a, fake, left.m_imageRequestToken, left.m_imageTokenTracker);
        QVERIFY(left.m_loadingImage);
        waitForImage(left, c);
        waitForImage(right, d);
        QCOMPARE(left.m_editDoc.baseImage().pixelColor(0, 0), QColor(Qt::green));
        QCOMPARE(right.m_editDoc.baseImage().pixelColor(0, 0), QColor(Qt::yellow));
        left.m_editDoc.applyRotate90(true);
        emit cache.imageReady(c, fake, left.m_imageRequestToken, left.m_imageTokenTracker);
        QVERIFY(left.m_editDoc.isDirty());
        QCOMPARE(left.m_editDoc.undoStack()->count(), 1);
    }

    void reuseCancelEscapeAndDiscard() {
        QTemporaryDir dir;
        const auto a = photo(dir, "a.png", Qt::red);
        const auto b = photo(dir, "b.png", Qt::blue);
        WarmHostManager host;
        auto* w = host.openTargetWindow(a, RenderEngineMode::CpuSoftware);
        waitForImage(*w, a);
        QTRY_COMPARE(w->m_files.rowCount(), 2);
        w->m_editDoc.applyRotate90(true);
        w->ensurePlaylistPanelCreated();
        w->ensureFilmstripCreated();
        for (const auto& response : {QString(), QStringLiteral("取消")}) {
            answer(response);
            QCOMPARE(host.openTargetWindow(b), w);
            QVERIFY(w->m_editDoc.isDirty());
            QCOMPARE(w->m_editDoc.sourcePath(), a);
            QCOMPARE(w->m_currentIndex, 0);
            QCOMPARE(w->m_editDoc.baseImage().size(), QSize(80, 120));
        }
        answer();
        host.quitCompletely();
        QVERIFY(w->isVisible());
        QVERIFY(w->m_editDoc.isDirty());
        answer(QStringLiteral("放弃修改"));
        QCOMPARE(host.openTargetWindow(b), w);
        waitForImage(*w, b);
        QVERIFY(!w->m_editDoc.isDirty());
        QVERIFY(w->close());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    void loadFailureAndEmptyFolder() {
        QTemporaryDir dir, empty;
        const auto a = photo(dir, "a.png", Qt::cyan);
        QFile bad(dir.filePath("bad.png"));
        QVERIFY(bad.open(QIODevice::WriteOnly));
        bad.write("not an image");
        bad.close();
        MainWindow w(RenderEngineMode::CpuSoftware, {});
        w.openInitialTarget(a);
        waitForImage(w, a);
        QSignalSpy failed(&w, &MainWindow::contentFailed);
        w.openInitialTarget(bad.fileName());
        QVERIFY(!w.m_actFileTrash->isEnabled());
        QTRY_COMPARE(failed.size(), 1);
        QVERIFY(!w.m_editDoc.hasImage());
        QVERIFY(w.m_currentFilePath.isEmpty());
        QCOMPARE(w.m_currentIndex, -1);
        w.openInitialTarget(a);
        const auto stale = w.m_imageRequestToken;
        w.openInitialTarget(empty.path());
        emit w.m_imageCache->imageReady(a, ImageLoader::load(a), stale, w.m_imageTokenTracker);
        QTRY_VERIFY(!w.m_openFirstAfterScan);
        QCOMPARE(w.m_files.rowCount(), 0);
        QVERIFY(!w.m_editDoc.hasImage());
        QCOMPARE(w.m_currentKind, MediaKind::Unknown);
    }

    void navigationPastCorruptImages() {
        QTemporaryDir dir;
        const auto a = photo(dir, "a.png", Qt::red);
        const auto c = photo(dir, "c.png", Qt::green);
        QFile bad(dir.filePath("b.png"));
        QVERIFY(bad.open(QIODevice::WriteOnly));
        bad.write("broken image");
        bad.close();
        MainWindow w(RenderEngineMode::CpuSoftware, a);
        w.openInitialTarget(a);
        waitForImage(w, a);
        QTRY_COMPARE(w.m_files.rowCount(), 3);
        QSignalSpy errors(&w, &MainWindow::contentFailed);
        w.navigateBy(1);
        QTRY_COMPARE(errors.size(), 1);
        QVERIFY(w.m_currentFilePath.isEmpty() && !w.m_actFileTrash->isEnabled());
        w.navigateBy(1);
        waitForImage(w, c);
        w.navigateBy(-1);
        QTRY_COMPARE(errors.size(), 2);
        w.navigateBy(-1);
        waitForImage(w, a);
    }

    void previewReadOnlyAndViewPreserved() {
        QTemporaryDir dir;
        const auto path = photo(dir, "large.jpg", Qt::blue, {5120, 2880});
        QVERIFY(!path.isEmpty());
        const auto bytes = read(path);
        auto preview = ImageLoader::loadFastFirstStage(path);
        QVERIFY(preview.isProgressivePreview);
        preview.stamp = FileStamp::read(path);
        MainWindow w(RenderEngineMode::CpuSoftware, {});
        w.m_imageCache->put(path, preview);
        w.openInitialTarget(path);
        QVERIFY(w.m_isShowingProgressivePreview);
        QVERIFY(!w.m_editDoc.hasImage());
        w.setSideDrawer(MainWindow::SideDrawerMode::Editor);
        QVERIFY(!w.m_editToolbar->isEnabled());
        QVERIFY(!w.actionSaveOverwrite());
        QVERIFY(!w.actionSaveCopyAs());
        QCOMPARE(read(path), bytes);
        w.m_imageViewport->zoomIn();
        w.m_imageViewport->resetInteraction();
        const double displayed = w.m_imageViewport->currentZoom() * preview.image.width();
        const auto token = w.m_imageRequestToken;
        w.onImageStage2Upgraded(path, {}, token, w.m_imageTokenTracker);
        QVERIFY(w.m_upgradeFailed);
        QVERIFY(!w.canOverwrite());
        auto wrong = preview;
        wrong.isProgressivePreview = false;
        wrong.stamp.bytes++;
        w.onImageStage2Upgraded(path, wrong, token, w.m_imageTokenTracker);
        QVERIFY(!w.canOverwrite());
        QTest::keyClick(&w, Qt::Key_E);
        waitForImage(w, path);
        QVERIFY(!w.m_isShowingProgressivePreview);
        QVERIFY(w.m_editToolbar->isEnabled());
        QCOMPARE(w.m_editDoc.baseImage().size(), QSize(5120, 2880));
        QVERIFY(std::abs(w.m_imageViewport->currentZoom() * 5120 - displayed) < 0.001);
        QVERIFY(w.actionSaveOverwrite());
        QCOMPARE(read(path), bytes);
    }

    void conflictingSavesKeepSecondDraft() {
        QTemporaryDir dir;
        const auto path = photo(dir, "shared.png", Qt::red);
        MainWindow a(RenderEngineMode::CpuSoftware, {}), b(RenderEngineMode::CpuSoftware, {});
        a.openInitialTarget(path);
        b.openInitialTarget(path);
        waitForImage(a, path);
        waitForImage(b, path);
        a.m_editDoc.applyRotate90(true);
        b.m_editDoc.applyResize({60,40});
        QVERIFY(a.actionSaveOverwrite());
        QVERIFY(!a.m_editDoc.isDirty());
        const auto bytes = read(path);
        answer();
        QVERIFY(!b.actionSaveOverwrite());
        QVERIFY(b.m_editDoc.isDirty());
        QCOMPARE(read(path), bytes);
        QCOMPARE(QImage(path).size(), QSize(80, 120));
    }

    void saveCopyFailureStopsSwitch() {
        QTemporaryDir dir;
        const auto a = photo(dir, "a.png", Qt::red);
        const auto b = photo(dir, "b.png", Qt::blue);
        const auto invalid = dir.filePath("unsupported.iris_unknown");
        const auto original = read(a);
        MainWindow w(RenderEngineMode::CpuSoftware, a);
        w.openInitialTarget(a);
        waitForImage(w, a);
        w.m_editDoc.applyRotate90(true);
        bool sawWarning = false;
        QTimer::singleShot(0, &w, [&] {
            auto* question = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            QVERIFY(question);
            QTimer::singleShot(0, &w, [&] {
                auto* dialog = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                dialog->selectFile(invalid);
                QTimer::singleShot(0, &w, [&] {
                    auto* warning = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                    QVERIFY(warning);
                    sawWarning = warning->windowTitle() == QStringLiteral("保存失败");
                    warning->accept();
                });
                static_cast<QDialog*>(dialog)->accept();
            });
            question->defaultButton()->click();
        });
        w.openInitialTarget(b);
        QVERIFY(sawWarning);
        QVERIFY(!QFileInfo::exists(invalid));
        QCOMPARE(read(a), original);
        QCOMPARE(w.m_currentFilePath, a);
        QCOMPARE(w.m_editDoc.sourcePath(), a);
        QCOMPARE(w.m_editDoc.baseImage().size(), QSize(80, 120));
        QVERIFY(w.m_editDoc.isDirty());
        QVERIFY(w.m_editDoc.undoStack()->canUndo());
    }

    void activeEditorAndSnapshotAreProtected() {
        QTemporaryDir dir;
        const auto p = photo(dir, "photo.png", Qt::green);
        MainWindow w(RenderEngineMode::CpuSoftware, {});
        auto* player = w.ensureMediaPlayerCreated();
        w.m_currentKind = MediaKind::Video;
        QImage frame(240, 110, QImage::Format_RGB32);
        frame.fill(Qt::cyan);
        emit player->screenshotToEditorRequested(frame, QStringLiteral("example_frame"));
        QVERIFY(w.m_isVideoSnapshotDraft && w.m_editDoc.isDirty());
        answer();
        w.openInitialTarget(p);
        QVERIFY(w.m_isVideoSnapshotDraft && w.m_editDoc.isDirty());
        QCOMPARE(w.m_editDoc.baseImage(), frame);
        answer(QStringLiteral("放弃修改"));
        w.openInitialTarget(p);
        waitForImage(w, p);
        QVERIFY(!w.m_isVideoSnapshotDraft);
        QVERIFY(w.m_editToolbar->isEnabled());
    }

    void pictureToVideoDropsLateResults() {
        QTemporaryDir dir;
        const auto a = photo(dir, "a.png", Qt::red);
        QFile file(dir.filePath("bad.mp4"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("invalid");
        file.close();
        MainWindow w(RenderEngineMode::CpuSoftware, {});
        w.openInitialTarget(a);
        const auto token = w.m_imageRequestToken;
        w.openInitialTarget(file.fileName());
        emit w.m_imageCache->imageReady(a, ImageLoader::load(a), token, w.m_imageTokenTracker);
        QCoreApplication::processEvents();
        QCOMPARE(w.m_currentKind, MediaKind::Video);
        QCOMPARE(w.m_currentFilePath, file.fileName());
        QVERIFY(!w.m_editDoc.hasImage());
        QCOMPARE(w.m_mainStack->currentWidget(), w.m_mediaView);
    }

    void selectionAndFilterUseSourceRows() {
        QTemporaryDir dir;
        const QString first = photo(dir, "a_keep.png", Qt::green);
        photo(dir, "b_other.png", Qt::blue);
        const QString last = photo(dir, "c_keep.png", Qt::red);
        MainWindow w(RenderEngineMode::CpuSoftware, {});
        w.openInitialTarget(first);
        waitForImage(w, first);
        QTRY_COMPARE(w.m_files.rowCount(), 3);
        w.show();
        auto* strip = w.ensureFilmstripCreated();
        strip->show();
        auto* panel = w.ensurePlaylistPanelCreated();
        panel->findChild<QLineEdit*>()->setText(QStringLiteral("keep"));
        QCOMPARE(strip->m_list->model()->rowCount(), 2);
        QCOMPARE(strip->sourceRow(1), 2);
        QCOMPARE(strip->visibleRow(1), -1);
        QVERIFY(w.m_statusInfo->text().contains(QStringLiteral("筛选")));
        QCOMPARE(panel->filter().rowCount(), 2);
        w.navigateBy(1);
        waitForImage(w, last);
        QCOMPARE(w.m_currentIndex, 2);
        QCOMPARE(strip->m_list->currentIndex().row(), 1);
        w.navigateBy(1);
        waitForImage(w, first);
        QCOMPARE(w.m_currentIndex, 0);
        strip->m_list->setCurrentIndex(strip->m_list->model()->index(1, 0));
        QTest::keyClick(strip->m_list, Qt::Key_Return);
        waitForImage(w, last);
        panel->findChild<QLineEdit*>()->clear();
        QCOMPARE(strip->m_list->model()->rowCount(), 3);
        QCOMPARE(strip->m_list->currentIndex().row(), 2);
        panel->findChild<QLineEdit*>()->setText(QStringLiteral("missing"));
        QCOMPARE(strip->m_list->model()->rowCount(), 0);
        w.navigateBy(1);
        QCOMPARE(w.m_currentIndex, 2);
    }

    void boundedFilmstrip() {
        MainWindow w(RenderEngineMode::CpuSoftware, {});
        QVector<MediaEntry> entries;
        for (int i = 0; i < 10000; ++i) {
            MediaEntry entry;
            entry.fileName = QString::number(i) + ".mp4";
            entry.filePath = config.filePath(entry.fileName);
            entry.kind = MediaKind::Video;
            entries.append(entry);
        }
        w.m_files.resetDirectory(entries);
        w.m_currentIndex = 9970;
        auto* strip = w.ensureFilmstripCreated();
        w.show();
        strip->show();
        strip->setActiveIndex(9970);
        auto* list = strip->findChild<QListView*>();
        QVERIFY(list);
        QTRY_VERIFY(list->horizontalScrollBar()->value() > 900000);
        QTRY_VERIFY(strip->m_firstRow > 9900);
        QVERIFY(strip->m_lastRow - strip->m_firstRow < 40);
        QCOMPARE(strip->iconAt(12).cacheKey(), strip->iconAt(9970).cacheKey());
        QCOMPARE(strip->m_placeholders.size(), 1);
        strip->hide();
        QVERIFY(strip->m_icons.isEmpty());
    }

    void multiFrameSourceStaysProtectedAfterFreeze() {
        QTemporaryDir dir;
        const QString path = dir.filePath("animated.gif");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QByteArray::fromHex("47494638396101000100800000000000ffffff"
                                      "21f90400640000002c0000000001000100000202440100"
                                      "21f90400640000002c00000000010001000002024c01003b"));
        file.close();
        const auto original = read(path);
        MainWindow w(RenderEngineMode::CpuSoftware, path);
        w.openInitialTarget(path);
        waitForImage(w, path);
        QVERIFY(w.m_animBar && w.m_animBar->hasAnimation());
        w.m_animBar->stepFrame(1);
        QTRY_COMPARE(w.currentImageForExport().pixelColor(0, 0), QColor(Qt::white));
        w.freezeAnimatedFrameForEdit();
        w.m_editDoc.applyResize({5, 5});
        QVERIFY(w.m_editDoc.isDirty());
        QVERIFY(!w.canOverwrite());
        QCOMPARE(w.m_editDoc.baseImage().pixelColor(0, 0), QColor(Qt::white));
        QCOMPARE(read(path), original);
    }

    void staticDecoderCannotFlattenAnimatedPng() {
        QTemporaryDir dir;
        QFile file(dir.filePath("two-frames.png"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        // A valid one-pixel APNG with one red frame and one blue frame.
        const auto original = QByteArray::fromHex(
            "89504e470d0a1a0a0000000d49484452000000010000000108060000001f15c489"
            "000000086163544c0000000200000000f38d93700000001a6663544c000000000000000100000001"
            "0000000000000000000100010000562adf310000000d49444154789c63f8cfc0f01f00050001ff89993d1d"
            "0000001a6663544c0000000100000001000000010000000000000000000100010000cd5935e5"
            "000000116664415400000002789c636060f8ff1f00030201fff57ba5d70000000049454e44ae426082");
        QCOMPARE(file.write(original), original.size());
        file.close();
        MainWindow w(RenderEngineMode::CpuSoftware, file.fileName());
        w.openInitialTarget(file.fileName());
        waitForImage(w, file.fileName());
        QCOMPARE(w.m_lastFrameCount, 2);
        QVERIFY(!w.canOverwrite());
        QCOMPARE(read(file.fileName()), original);
    }

    void canceledDeleteKeepsDocument() {
        QTemporaryDir dir;
        const auto a = photo(dir, "image.png", Qt::green);
        MainWindow w(RenderEngineMode::CpuSoftware, a);
        w.openInitialTarget(a);
        waitForImage(w, a);
        w.m_editDoc.applyRotate90(true);
        QTimer::singleShot(0, qApp, [] {
            auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            QVERIFY(box);
            answer();
            box->button(QMessageBox::Yes)->click();
        });
        w.actionDeleteCurrentFile();
        QVERIFY(QFileInfo::exists(a));
        QVERIFY(w.m_editDoc.isDirty());
        QCOMPARE(w.m_editDoc.sourcePath(), a);
    }

    void firstPaintRequiresRealContent() {
        QTemporaryDir dir;
        const auto path = photo(dir, "p.png", Qt::red);
        MainWindow w(RenderEngineMode::CpuSoftware, {});
        QSignalSpy presented(&w, &MainWindow::contentPresented);
        QSignalSpy ready(&w, &MainWindow::imageDecoded);
        w.show();
        QCoreApplication::processEvents();
        QCOMPARE(presented.size(), 0);
        w.openInitialTarget(path);
        QCOMPARE(presented.size(), 0);
        QTRY_COMPARE(presented.size(), 1);
        QCOMPARE(ready.size(), 1);
        QVERIFY(!ready.first()[2].toBool());
        w.openInitialTarget(path);
        QCOMPARE(ready.size(), 2);
        QVERIFY(ready.last()[2].toBool());
        QTRY_COMPARE(presented.size(), 2);
    }

    void playbackProgress_data() {
        QTest::addColumn<int>("scenario");
        QTest::newRow("direct-close") << 0;
        QTest::newRow("switch-image-close") << 1;
        QTest::newRow("switch-image-reopen") << 2;
        QTest::newRow("normal-end") << 3;
        QTest::newRow("pending-resume") << 4;
    }

    void playbackProgress() {
        QFETCH(int, scenario);
        auto& cfg = AppConfig::instance();
        const QString path = config.filePath(QStringLiteral("track%1.mp4").arg(scenario));
        auto* backend = new FakeMediaBackend;
        {
            MediaPlayerView player(nullptr, backend);
            player.setLoopMode(LoopMode::PlayOnce);
            player.openMedia(path, MediaKind::Video);
            QTRY_COMPARE(backend->path, path);
            backend->seek(45000);
            if (scenario == 3) emit backend->mediaEnded();
            if (scenario == 1 || scenario == 2 || scenario == 4) player.releaseCurrentMedia();
            if (scenario == 2 || scenario == 4) {
                player.openMedia(path, MediaKind::Video);
                QTRY_COMPARE(backend->resumeAt, 45000);
                if (scenario == 4) backend->position = 0;
            }
            player.stopAndSaveProgress();
            player.stopAndSaveProgress();
            QCOMPARE(backend->releases, (scenario == 2 || scenario == 4) ? 2 : 1);
        }
        QCOMPARE(cfg.playbackPosition(path), scenario == 3 ? 0 : 45000);
    }
};

} // namespace iris

QTEST_MAIN(iris::MainWindowTest)
#include "test_ui.moc"
