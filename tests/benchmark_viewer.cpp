// Manual CPU benchmark. Run against a dedicated input directory with one file for
// first-paint tests or several images of the same kind for navigation tests.
// Usage: iris_viewer_bench INPUT OUTPUT.csv [FLIPS] [hit|miss|browse|filmstrip]
#include "core/AppConfig.h"
#include "image/CpuImageCanvas.h"
#include "ui/MainWindow.h"
#include "ui/ThemeManager.h"

#include <QAction>
#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QKeyEvent>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTextStream>
#include <QTimer>
#ifdef Q_OS_WIN
#include <windows.h>
#include <psapi.h>
#endif

namespace iris {
class ViewerBenchmark final : public QApplication {
public:
    using QApplication::QApplication;

    bool notify(QObject* receiver, QEvent* event) override {
        const bool canvas = waiting && event->type() == QEvent::Paint && qobject_cast<CpuImageCanvas*>(receiver);
        const bool result = QApplication::notify(receiver, event);
        // Count completed CPU paint callbacks, never the blank window or retained old pixels.
        if (canvas && waiting && !window->m_currentFilePath.isEmpty() &&
            (window->m_isShowingProgressivePreview || (window->m_editDoc.hasImage() &&
             window->m_editDoc.sourcePath() == window->m_currentFilePath))) {
            if (firstUs < 0) firstUs = clock.nsecsElapsed() / 1000;
            if (!window->m_isShowingProgressivePreview) {
                fullUs = clock.nsecsElapsed() / 1000;
                waiting = false;
                loop.quit();
            }
        }
        return result;
    }

    int run(const QElapsedTimer& start) {
        const auto args = arguments();
        if (args.size() < 3) return 2;
        const QString input = QFileInfo(args[1]).absoluteFilePath();
        const int flips = args.value(3).toInt();
        const QString mode = args.value(4);
        QTemporaryDir settings;
        if (!settings.isValid()) return 3;
        AppConfig::instance().setStorageDirectory(settings.path());
        AppConfig::instance().load();
        ThemeManager::instance().applyTheme(ThemeMode::System);
        // After the window destructor and outside every measured interval,
        // join pending saves before removing the disposable settings directory.
        const auto flush = qScopeGuard([] { AppConfig::instance().flush(); });
        MainWindow w(RenderEngineMode::CpuSoftware, input);
        window = &w;
        QTimer timeout;
        timeout.setSingleShot(true);
        connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
        QString csv;
        QTextStream out(&csv);
        out << "Step,DispatchUs,FirstUs,FullUs,WorkingSet,PrivateBytes,PeakWorkingSet,PeakCommit\n";
        for (int i = 0; i <= flips; ++i) {
            if (i && mode == "miss") w.m_imageCache->clear();
            waiting = true;
            firstUs = fullUs = -1;
            if (i == 0) {
                clock = start;
                w.openInitialTarget(input);
            } else {
                clock.start();
                QKeyEvent next(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
                QApplication::sendEvent(&w, &next);
            }
            const auto dispatchUs = clock.nsecsElapsed() / 1000;
            if (i == 0) w.show();
            timeout.start(20000);
            if (waiting) loop.exec();
            timeout.stop();
            if (waiting) return 4;
            if (!i && flips > 0) {
                QElapsedTimer deadline;
                deadline.start();
                while (w.m_currentIndex < 0 && deadline.elapsed() < 10000) wait(5);
                if (w.m_currentIndex < 0) return 5;
                if (mode == "filmstrip") {
                    w.m_actFilmstrip->setChecked(true);
                    w.m_actPlaylist->trigger();
                }
                wait(500);
            }
            out << i << "," << dispatchUs << "," << firstUs << "," << fullUs;
#ifdef Q_OS_WIN
            PROCESS_MEMORY_COUNTERS_EX memory{};
            GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory));
            out << "," << memory.WorkingSetSize << "," << memory.PrivateUsage << ","
                << memory.PeakWorkingSetSize << "," << memory.PeakPagefileUsage;
#endif
            out << "\n";
            if (i && mode != "browse") wait(mode == "miss" ? 180 : 16);
        }
        window = nullptr;
        QFile file(args[2]);
        if (!file.open(QIODevice::WriteOnly) || file.write(csv.toUtf8()) < 0) return 6;
        return 0;
    }

private:
    static void wait(int ms) {
        QEventLoop events;
        QTimer::singleShot(ms, &events, &QEventLoop::quit);
        events.exec();
    }
    MainWindow* window = nullptr;
    QElapsedTimer clock;
    QEventLoop loop;
    qint64 firstUs = -1, fullUs = -1;
    bool waiting = false;
};
} // namespace iris

int main(int argc, char* argv[]) {
    qputenv("QT_STYLE_OVERRIDE", "Fusion");
    QElapsedTimer start;
    start.start();
    iris::ViewerBenchmark app(argc, argv);
    return app.run(start);
}
