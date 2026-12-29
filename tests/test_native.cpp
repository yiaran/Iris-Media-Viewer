// Opt-in checks for a Windows desktop with real OpenGL and Qt Multimedia.
// IRIS_TEST_VIDEO should point to a disposable, locally generated silent clip.
#include "core/AppConfig.h"
#include "image/GpuImageCanvas.h"
#include "image/ImageViewportWidget.h"
#include "media/MediaPlayerView.h"
#include "ui/MainWindow.h"
#include "ui/ThemeManager.h"

#include <QApplication>
#include <QAbstractButton>
#include <QTemporaryDir>
#include <QVideoWidget>
#include <QtTest>
#include <windows.h>

using namespace iris;

class NativeTest final : public QObject {
    Q_OBJECT
    QTemporaryDir config;

private slots:
    void initTestCase() {
        QVERIFY(config.isValid());
        QVERIFY(QApplication::platformName() == QStringLiteral("windows"));
        auto& cfg = AppConfig::instance();
        cfg.setStorageDirectory(config.path());
        cfg.setKeepResidentInBackground(false);
        cfg.setLoopMode(LoopMode::PlayOnce);
        cfg.setDefaultMuted(true);
        QApplication::setQuitOnLastWindowClosed(false);
        ThemeManager::instance().applyTheme(ThemeMode::Dark);
    }

    void gpuChannelsAndTextureReuse() {
        ImageViewportWidget view(RenderEngineMode::GpuOpenGL);
        view.resize(720, 480);
        QSignalSpy painted(&view, &ImageViewportWidget::imagePainted);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QImage source(2048, 1280, QImage::Format_RGB32);
        for (const auto color : {QColor(221, 25, 49), QColor(18, 88, 193), QColor(26, 195, 55)}) {
            source.fill(color);
            painted.clear();
            view.setImage(source);
            QTRY_VERIFY_WITH_TIMEOUT(!painted.isEmpty(), 5000);
            auto* canvas = view.findChild<GpuImageCanvas*>();
            if (!view.isUsingHardwareAcceleration() || !canvas) QSKIP("Driver fell back to CPU");
            qInfo() << view.activeBackendName();
            const auto pixels = canvas->grabFramebuffer();
            QVERIFY(!pixels.isNull());
            const auto actual = pixels.pixelColor(pixels.width()/2, pixels.height()/2);
            QVERIFY(qAbs(actual.red()-color.red()) <= 2 && qAbs(actual.green()-color.green()) <= 2 &&
                    qAbs(actual.blue()-color.blue()) <= 2);
            view.setActualPixels();
            source = source.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        }
        view.setImage({});
        view.setImage(source.scaled(309, 231));
        QTRY_VERIFY(view.isUsingHardwareAcceleration());
    }

    void fullscreenVideoAndKeys() {
        const auto path = qEnvironmentVariable("IRIS_TEST_VIDEO");
        QVERIFY(QFileInfo(path).isFile());
        MainWindow w(RenderEngineMode::CpuSoftware, {});
        QSignalSpy ready(&w, &MainWindow::contentPresented);
        w.resize(920, 570);
        w.openInitialTarget(path);
        w.show();
        QTRY_VERIFY_WITH_TIMEOUT(!ready.isEmpty(), 12000);
        auto* player = w.findChild<MediaPlayerView*>();
        auto* backend = w.findChild<IMediaBackend*>();
        auto* surface = w.findChild<QVideoWidget*>();
        QVERIFY(player && backend && surface);
        QWidget* controls = nullptr;
        for (auto* child : player->findChildren<QWidget*>(Qt::FindDirectChildrenOnly))
            if (child->property("mediaControls").toBool()) controls = child;
        QVERIFY(controls);
        QTRY_VERIFY(!player->captureCurrentVideoFrame().isNull());
        QTRY_COMPARE(backend->playbackState(), PlaybackState::Playing);
        QVERIFY(!qobject_cast<QAbstractButton*>(QApplication::focusWidget()));
        QTest::keyClick(&w, Qt::Key_Space);
        QTRY_COMPARE(backend->playbackState(), PlaybackState::Paused);
        QTest::mouseClick(surface, Qt::LeftButton);
        QTest::mouseDClick(surface, Qt::LeftButton);
        QTRY_VERIFY(w.isFullScreen());
        QTRY_COMPARE(surface->size(), player->size());
        QTest::qWait(QApplication::doubleClickInterval() + 50);
        QCOMPARE(backend->playbackState(), PlaybackState::Paused);
        QVERIFY(controls->isVisible());
        QVERIFY(controls->testAttribute(Qt::WA_NativeWindow));
        HWND panel = reinterpret_cast<HWND>(controls->winId());
        HWND parent = GetParent(panel);
        RECT bounds{};
        QVERIFY(GetWindowRect(panel, &bounds));
        POINT pt{(bounds.left+bounds.right)/2, (bounds.top+bounds.bottom)/2};
        QVERIFY(ScreenToClient(parent, &pt));
        QVERIFY(ChildWindowFromPointEx(parent, pt, CWP_SKIPINVISIBLE | CWP_SKIPTRANSPARENT) == panel);
        const QSize original = surface->size();
        QTest::keyClick(&w, Qt::Key_Space);
        QTRY_COMPARE(backend->playbackState(), PlaybackState::Playing);
        QTRY_VERIFY_WITH_TIMEOUT(!controls->isVisible(), 4500);
        QCOMPARE(surface->size(), original);
        QMouseEvent move(QEvent::MouseMove, QPointF(10, 10), QPointF(10, 10),
                         Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(surface, &move);
        QTRY_VERIFY(controls->isVisible());
        QCOMPARE(surface->size(), original);
        QTest::keyClick(&w, Qt::Key_Escape);
        QTRY_VERIFY(!w.isFullScreen());
        QTRY_VERIFY(surface->height() < player->height());
        w.close();
    }

    void cleanupTestCase() {
        auto& cfg = AppConfig::instance();
        cfg.save();
        QVERIFY(cfg.flush());
    }
};

QTEST_MAIN(NativeTest)
#include "test_native.moc"
