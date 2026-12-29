#include "core/AppConfig.h"
#include "core/AppVersion.h"
#include "update/UpdatePackage.h"
#include "core/WinIntegration.h"
#include "ui/MainWindow.h"
#include "ui/LaunchMetrics.h"
#include "ui/ThemeManager.h"
#include "ui/WarmHostManager.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QElapsedTimer>
#include <QFile>
#include <QDir>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QMessageBox>
#include <QProgressDialog>
#include <QtConcurrentRun>
#include <QIcon>
#include <QImageReader>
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
    // QImageReader's allocation limit is process-wide. Set it once before any worker starts.
    QImageReader::setAllocationLimit(1024);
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
    QCommandLineOption upgradeFolder(QStringLiteral("upgrade-folder"),
        QStringLiteral("从当前便携包升级另一个已退出的 Iris 目录"));
    parser.addOption(upgradeFolder);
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
        iris::MainWindow window(sessionOverride, initialTarget);
        const qint64 tAfterWindowCtor = startupTimer.elapsed();
        auto* log = new iris::LaunchMetrics(&window, parser.value(benchOpt), startupTimer, true);
        log->setColdStart(tAfterAppInit, tAfterWindowCtor);
        window.openInitialTarget(initialTarget);
        log->opened(initialTarget.isEmpty());
        window.show();
        return app.exec();
    }

    if (parser.isSet(upgradeFolder)) {
        // One-time bridge for 1.1.0, which only knew how to download an archive.
        const QString target = QFileDialog::getExistingDirectory(nullptr, QStringLiteral("请选择已退出的旧版 Iris.exe 所在目录"));
        if (target.isEmpty()) return 0;
        if (QMessageBox::question(nullptr, QStringLiteral("覆盖升级"),
                QStringLiteral("使用当前 v%1 升级以下目录并启动新版？\n%2\n\n仅替换校验过的程序文件，保留设置和个人文件。")
                    .arg(iris::appinfo::currentVersion(), QDir::toNativeSeparators(target)),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return 0;
        QString error;
        const auto package = iris::UpdatePackage::create(target, error);
        if (package) {
            QProgressDialog progress(QStringLiteral("正在校验两个版本的文件…"), QStringLiteral("取消"), 0, 0);
            progress.setWindowTitle(QStringLiteral("升级 Iris"));
            QFutureWatcher<QString> watcher;
            QObject::connect(&watcher, &QFutureWatcher<QString>::finished, &progress, &QDialog::accept);
            watcher.setFuture(QtConcurrent::run([package, source = app.applicationDirPath()] {
                QString reason;
                package->stageLocal(source, reason);
                return reason;
            }));
            if (progress.exec() != QDialog::Accepted) return 0;
            error = watcher.result();
            if (error.isEmpty() && package->launch(error)) return 0;
        }
        QMessageBox::warning(nullptr, QStringLiteral("无法升级"), error);
        return 1;
    }

    iris::WarmHostManager hostManager(&app);
    iris::UpdatePackage::finishRestart();

    if (!parser.isSet(noIpcOpt)) hostManager.enableUpdateSchedule();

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

    const quint64 launchTick = parser.isSet(warmLogOpt) ? qEnvironmentVariable("IRIS_LAUNCH_TICK").toULongLong() : 0;
    hostManager.openTargetWindow(initialTarget, sessionOverride, launchTick, parser.value(warmLogOpt), false);

    // Defer high-DPI SVG window icon update until after first paint (app.rc supplies native iris.ico)
    QTimer::singleShot(80, &app, [&app]() {
        app.setWindowIcon(QIcon(QStringLiteral(":/icons/iris.svg")));
    });

    return app.exec();
}
