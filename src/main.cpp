#include "core/AppConfig.h"
#include "core/AppVersion.h"
#include "core/UpdateChecker.h"
#include "core/WinIntegration.h"
#include "ui/MainWindow.h"
#include "ui/ThemeManager.h"
#include "ui/UpdateDialog.h"
#include "ui/WarmHostManager.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QIcon>
#include <QSurfaceFormat>
#include <QTextStream>
#include <QTimer>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {

int parsePreAppDelayMs(int argc, char* argv[]) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (QString::fromLocal8Bit(argv[i]).compare(QStringLiteral("--delay-ms"), Qt::CaseInsensitive) == 0) {
            bool ok = false;
            const int v = QString::fromLocal8Bit(argv[i + 1]).toInt(&ok);
            if (ok && v > 0) {
                return qMin(v, 120000);
            }
        }
    }
    return 0;
}

} // namespace

int main(int argc, char* argv[]) {
    // Support delayed silent boot warmup BEFORE initializing Qt/GUI so Windows boot stays 0% affected!
    const int bootDelayMs = parsePreAppDelayMs(argc, argv);
    if (bootDelayMs > 0) {
#ifdef Q_OS_WIN
        Sleep(static_cast<DWORD>(bootDelayMs));
#endif
    }

    QGuiApplication::setHighDpiScaleFactorRoundingPolicy(
        Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);

    // Select Fusion style before QApplication construction to skip loading qmodernwindowsstyle.dll
    if (qEnvironmentVariableIsEmpty("QT_STYLE_OVERRIDE")) {
        qputenv("QT_STYLE_OVERRIDE", "Fusion");
    }

    QSurfaceFormat fmt;
    fmt.setRenderableType(QSurfaceFormat::OpenGL);
    fmt.setSwapBehavior(QSurfaceFormat::DoubleBuffer);
    fmt.setSamples(0);
    fmt.setDepthBufferSize(0);
    fmt.setStencilBufferSize(0);
    QSurfaceFormat::setDefaultFormat(fmt);

    QElapsedTimer startupTimer;
    startupTimer.start();

    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("Iris"));
    app.setApplicationDisplayName(QStringLiteral("Iris 轻影"));
    app.setOrganizationName(QStringLiteral("Iris"));
    app.setApplicationVersion(iris::appinfo::currentVersion());

    iris::ThemeManager::instance().applyTheme(iris::AppConfig::instance().themeMode());

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Iris 轻影 — 轻便高性能图片、视频与音频播放器"));
    parser.addHelpOption();
    parser.addVersionOption();
    QCommandLineOption cpuOpt(QStringLiteral("cpu"), QStringLiteral("本次启动强制使用 CPU 兼容优化渲染模式"));
    QCommandLineOption gpuOpt(QStringLiteral("gpu"), QStringLiteral("本次启动强制使用 GPU 硬件加速渲染模式"));
    QCommandLineOption bgOpt(QStringLiteral("background"), QStringLiteral("静默启动至系统托盘后台预热待命"));
    QCommandLineOption delayOpt(QStringLiteral("delay-ms"), QStringLiteral("启动前延迟毫秒数（配合开机自启）"), QStringLiteral("ms"));
    QCommandLineOption noIpcOpt(QStringLiteral("no-ipc"), QStringLiteral("本次以独立进程运行，不注册后台宿主"));
    QCommandLineOption benchOpt(QStringLiteral("startup-log"),
                                QStringLiteral("将冷启动耗时写入指定文件后自动退出（用于性能测试）"),
                                QStringLiteral("logfile"));
    QCommandLineOption warmLogOpt(QStringLiteral("warm-log"),
                                  QStringLiteral("记录热启动端到端耗时日志"),
                                  QStringLiteral("logfile"));
    parser.addOption(cpuOpt);
    parser.addOption(gpuOpt);
    parser.addOption(bgOpt);
    parser.addOption(delayOpt);
    parser.addOption(noIpcOpt);
    parser.addOption(benchOpt);
    parser.addOption(warmLogOpt);
    parser.addPositionalArgument(QStringLiteral("target"), QStringLiteral("要打开的媒体文件或文件夹路径"), QStringLiteral("[target]"));
    parser.process(app);

    std::optional<iris::RenderEngineMode> sessionOverride;
    if (parser.isSet(cpuOpt)) {
        sessionOverride = iris::RenderEngineMode::CpuSoftware;
    } else if (parser.isSet(gpuOpt)) {
        sessionOverride = iris::RenderEngineMode::GpuOpenGL;
    }

    const QStringList args = parser.positionalArguments();
    const QString initialTarget = args.isEmpty() ? QString() : args.first();

    // Cold-start benchmark mode: standalone non-resident run for clean apples-to-apples measurement
    if (parser.isSet(benchOpt)) {
        const qint64 tAfterAppInit = startupTimer.elapsed();
        iris::MainWindow window(sessionOverride, !initialTarget.isEmpty());
        const qint64 tAfterWindowCtor = startupTimer.elapsed();
        if (!initialTarget.isEmpty()) {
            window.openInitialTarget(initialTarget);
        }
        const qint64 tAfterOpenTarget = startupTimer.elapsed();
        window.show();

        const QString logPath = parser.value(benchOpt);
        QTimer::singleShot(0, &window, [logPath, startupTimer, tAfterAppInit, tAfterWindowCtor, tAfterOpenTarget, &app]() {
            const qint64 tFirstEventLoop = startupTimer.elapsed();
            QFile f(logPath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
                QTextStream out(&f);
                out << "appInitMs=" << tAfterAppInit << "\n"
                    << "windowCtorMs=" << tAfterWindowCtor << "\n"
                    << "openTargetMs=" << tAfterOpenTarget << "\n"
                    << "firstPaintReadyMs=" << tFirstEventLoop << "\n";
            }
            iris::WinIntegration::setBurstHighPriority(false);
            app.quit();
        });
        return app.exec();
    }

    iris::WarmHostManager hostManager;

    // Silent background warmup mode (e.g., Windows startup auto-warm)
    if (parser.isSet(bgOpt)) {
        if (!iris::AppConfig::instance().keepResidentInBackground() || !hostManager.tryAcquireHostRole()) {
            return 0;
        }
        iris::WinIntegration::setBurstHighPriority(false);
        hostManager.startInBackground();
        QTimer::singleShot(120, &app, [&app]() {
            app.setWindowIcon(QIcon(QStringLiteral(":/icons/iris.svg")));
        });
        return app.exec();
    }

    // Normal launch: if user enabled resident mode (and --no-ipc was not forced), promote to warm host
    if (!parser.isSet(noIpcOpt) && iris::AppConfig::instance().keepResidentInBackground()) {
        if (hostManager.tryAcquireHostRole()) {
            hostManager.syncResidentConfiguration();
        }
    }

    hostManager.openTargetWindow(initialTarget, sessionOverride, 0, parser.value(warmLogOpt), false);

    // Defer high-DPI SVG window icon update until after first paint (app.rc supplies native iris.ico)
    QTimer::singleShot(80, &app, [&app]() {
        app.setWindowIcon(QIcon(QStringLiteral(":/icons/iris.svg")));
    });

    // Optional silent update check (OFF by default; only runs after 15s idle and >= 24h since last check)
    if (iris::AppConfig::instance().autoCheckUpdates()) {
        QTimer::singleShot(15000, &hostManager, [&hostManager]() {
            const auto& cfg = iris::AppConfig::instance();
            if (!cfg.autoCheckUpdates()) {
                return;
            }
            const qint64 nowSec = QDateTime::currentSecsSinceEpoch();
            if (cfg.lastUpdateCheckEpochSec() > 0 && (nowSec - cfg.lastUpdateCheckEpochSec()) < 86400) {
                return;
            }
            auto* checker = new iris::UpdateChecker(&hostManager);
            QObject::connect(checker, &iris::UpdateChecker::updateAvailable, &hostManager,
                             [checker](const iris::ReleaseInfo& info, bool) {
                                 checker->deleteLater();
                                 if (iris::AppConfig::instance().skippedUpdateVersion() == info.version) {
                                     return;
                                 }
                                 iris::UpdateDialog dlg(info, nullptr);
                                 dlg.exec();
                             });
            QObject::connect(checker, &iris::UpdateChecker::upToDate, checker, &QObject::deleteLater);
            QObject::connect(checker, &iris::UpdateChecker::checkFailed, checker, &QObject::deleteLater);
            checker->checkLatestRelease(QString(), true);
        });
    }

    return app.exec();
}
