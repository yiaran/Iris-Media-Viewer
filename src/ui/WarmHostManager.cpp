#include "ui/WarmHostManager.h"

#include "core/AppVersion.h"
#include "core/IrisRegistrySpec.h"
#include "core/UpdateChecker.h"
#include "core/WinIntegration.h"
#include "ui/MainWindow.h"
#include "ui/SettingsDialog.h"
#include "ui/ThemeManager.h"
#include "ui/UpdateDialog.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QIcon>
#include <QImageReader>
#include <QMenu>
#include <QMessageBox>
#include <QMetaObject>
#include <QPixmap>
#include <QSystemTrayIcon>
#include <QTextStream>
#include <QTimer>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace iris {

namespace {
constexpr const wchar_t* kHostMutexName = L"Local\\IrisWarmHostMutex_v1";
} // namespace

WarmHostManager::WarmHostManager(QObject* parent)
    : QObject(parent)
    , m_sharedCache(this) {
    m_sharedCache.setMemoryBudgetMB(AppConfig::instance().cacheBudgetMB());

    m_standbyTimer = new QTimer(this);
    m_standbyTimer->setSingleShot(true);
    connect(m_standbyTimer, &QTimer::timeout, this, &WarmHostManager::ensureStandbyWindowNow);

    m_trimTimer = new QTimer(this);
    m_trimTimer->setSingleShot(true);
    connect(m_trimTimer, &QTimer::timeout, this, [this]() {
        if (m_residentActive && m_activeWindows.isEmpty()) {
            m_sharedCache.clear();
            m_sharedCache.clearThumbnails();
            WinIntegration::trimWorkingSet();
        }
    });

    m_priorityRestoreTimer = new QTimer(this);
    m_priorityRestoreTimer->setSingleShot(true);
    connect(m_priorityRestoreTimer, &QTimer::timeout, this, []() {
        WinIntegration::setBurstHighPriority(false);
    });
}

WarmHostManager::~WarmHostManager() {
    stopPipeServer();
    destroyStandbyWindow();
    teardownTrayIcon();
    WinIntegration::setBurstHighPriority(false);
#ifdef Q_OS_WIN
    if (m_hostMutex) {
        CloseHandle(static_cast<HANDLE>(m_hostMutex));
        m_hostMutex = nullptr;
    }
#endif
}

bool WarmHostManager::tryAcquireHostRole() {
    if (m_ownsHostRole) {
        return true;
    }
#ifdef Q_OS_WIN
    HANDLE hMutex = CreateMutexW(nullptr, FALSE, kHostMutexName);
    if (!hMutex) {
        return false;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(hMutex);
        return false;
    }
    m_hostMutex = hMutex;
    m_ownsHostRole = true;
    return true;
#else
    return false;
#endif
}

void WarmHostManager::triggerBurstPriority() {
    WinIntegration::setBurstHighPriority(true);
    m_priorityRestoreTimer->start(300);
}

void WarmHostManager::syncResidentConfiguration() {
    auto& cfg = AppConfig::instance();
    m_sharedCache.setMemoryBudgetMB(cfg.cacheBudgetMB());

    // Keep Windows auto-start registry synced with user choice (never auto-start if resident mode is OFF)
    const bool wantResident = cfg.keepResidentInBackground();
    const bool wantAutoStart = wantResident && cfg.autoStartInBackground();
    if (WinIntegration::isBackgroundAutoStartEnabled() != wantAutoStart) {
        WinIntegration::setBackgroundAutoStartEnabled(
            wantAutoStart, QCoreApplication::applicationFilePath());
    }

    if (!m_ownsHostRole) {
        if (wantResident && tryAcquireHostRole()) {
            // Successfully promoted to warm host
        } else {
            m_residentActive = false;
            QApplication::setQuitOnLastWindowClosed(true);
            return;
        }
    }

    if (wantResident) {
        m_residentActive = true;
        QApplication::setQuitOnLastWindowClosed(false);
        setupTrayIcon();
        startPipeServer();
        if (!m_standbyWindow) {
            scheduleStandbyReplenish(250);
        }
    } else {
        m_residentActive = false;
        m_standbyTimer->stop();
        m_trimTimer->stop();
        stopPipeServer();
        destroyStandbyWindow();
        teardownTrayIcon();
        QApplication::setQuitOnLastWindowClosed(true);

        if (m_activeWindows.isEmpty() && !m_quitting) {
            QCoreApplication::quit();
        }
    }
}

void WarmHostManager::startInBackground() {
    if (!m_ownsHostRole) {
        return;
    }
    m_residentActive = true;
    QApplication::setQuitOnLastWindowClosed(false);
    setupTrayIcon();
    startPipeServer();

    // Pre-warm image plugins + 1 hidden polished MainWindow + offscreen font/glyph cache
    // (1x1 offscreen render warms DirectWrite CJK glyph tables & QSS layout without ever flashing on screen!)
    QTimer::singleShot(40, this, [this]() {
        (void)QImageReader::supportedImageFormats();
        ensureStandbyWindowNow();
        if (m_standbyWindow) {
            (void)m_standbyWindow->winId();
            QPixmap tiny(1, 1);
            tiny.fill(Qt::transparent);
            m_standbyWindow->render(&tiny, QPoint(), QRegion(0, 0, 1, 1));
        }
        scheduleIdleMemoryTrim(250);
    });
}

void WarmHostManager::setupTrayIcon() {
    if (m_trayIcon || !QSystemTrayIcon::isSystemTrayAvailable()) {
        return;
    }
    m_trayMenu = new QMenu();
    auto* actNew = m_trayMenu->addAction(QStringLiteral("打开 Iris 窗口"));
    auto* actSettings = m_trayMenu->addAction(QStringLiteral("设置..."));
    auto* actCheckUpd = m_trayMenu->addAction(QStringLiteral("检查更新..."));
    auto* actTrim = m_trayMenu->addAction(QStringLiteral("立即释放闲置内存"));
    m_trayMenu->addSeparator();
    auto* actQuit = m_trayMenu->addAction(QStringLiteral("彻底退出 Iris（关闭后台）"));

    connect(actNew, &QAction::triggered, this, [this]() {
        openTargetWindow(QString(), std::nullopt, 0, QString(), false);
    });
    connect(actCheckUpd, &QAction::triggered, this, [this]() {
        auto* checker = new UpdateChecker(this);
        connect(checker, &UpdateChecker::updateAvailable, this, [this, checker](const ReleaseInfo& info, bool) {
            checker->deleteLater();
            QWidget* parent = (!m_activeWindows.isEmpty() && m_activeWindows.last()) ? m_activeWindows.last().data() : nullptr;
            UpdateDialog dlg(info, parent);
            dlg.exec();
        });
        connect(checker, &UpdateChecker::upToDate, this, [checker](const QString& cur, const QString&, bool) {
            checker->deleteLater();
            QMessageBox::information(nullptr, QStringLiteral("检查更新"),
                                     QStringLiteral("当前 Iris 轻影已是最新版本（v%1）。").arg(cur));
        });
        connect(checker, &UpdateChecker::checkFailed, this, [checker](const QString& err, bool) {
            checker->deleteLater();
            QMessageBox::warning(nullptr, QStringLiteral("检查更新"), err);
        });
        checker->checkLatestRelease(QString(), false);
    });
    connect(actSettings, &QAction::triggered, this, [this]() {
        SettingsDialog dlg(QStringLiteral("后台待命中"), m_sharedCache.currentBytesUsed(), nullptr);
        connect(&dlg, &SettingsDialog::settingsApplied, this, &WarmHostManager::broadcastSettingsChanged);
        connect(&dlg, &SettingsDialog::clearCacheRequested, this, [this]() {
            m_sharedCache.clear();
            m_sharedCache.clearThumbnails();
            WinIntegration::trimWorkingSet();
        });
        dlg.exec();
    });
    connect(actTrim, &QAction::triggered, this, [this]() {
        m_sharedCache.clear();
        m_sharedCache.clearThumbnails();
        WinIntegration::trimWorkingSet();
    });
    connect(actQuit, &QAction::triggered, this, &WarmHostManager::quitCompletely);

    m_trayIcon = new QSystemTrayIcon(QIcon(QStringLiteral(":/icons/iris.svg")), this);
    m_trayIcon->setToolTip(QStringLiteral("Iris 轻影（极速后台待命中）"));
    m_trayIcon->setContextMenu(m_trayMenu);
    connect(m_trayIcon, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
        if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) {
            if (!m_activeWindows.isEmpty() && m_activeWindows.last()) {
                WinIntegration::bringWindowToForeground(m_activeWindows.last());
            } else {
                openTargetWindow(QString(), std::nullopt, 0, QString(), false);
            }
        }
    });
    m_trayIcon->show();
}

void WarmHostManager::teardownTrayIcon() {
    if (m_trayIcon) {
        m_trayIcon->hide();
        m_trayIcon->deleteLater();
        m_trayIcon = nullptr;
    }
    if (m_trayMenu) {
        m_trayMenu->deleteLater();
        m_trayMenu = nullptr;
    }
}

void WarmHostManager::scheduleStandbyReplenish(int delayMs) {
    if (!m_residentActive || m_quitting || m_standbyWindow) {
        return;
    }
    m_standbyTimer->start(delayMs);
}

void WarmHostManager::ensureStandbyWindowNow() {
    if (!m_residentActive || m_quitting || m_standbyWindow) {
        return;
    }
    // Pre-build & pre-polish 1 lightweight hidden MainWindow (deferWelcomePage=true skips SVG welcome page)
    auto* win = new MainWindow(std::nullopt, true, &m_sharedCache);
    win->setAttribute(Qt::WA_DeleteOnClose, true);
    win->ensurePolished();
    m_standbyWindow = win;
}

void WarmHostManager::destroyStandbyWindow() {
    if (m_standbyWindow) {
        MainWindow* w = m_standbyWindow.data();
        m_standbyWindow.clear();
        w->deleteLater();
    }
}

void WarmHostManager::scheduleIdleMemoryTrim(int delayMs) {
    if (m_residentActive && m_activeWindows.isEmpty()) {
        m_trimTimer->start(delayMs);
    }
}

MainWindow* WarmHostManager::openTargetWindow(const QString& targetPath,
                                              std::optional<RenderEngineMode> sessionOverride,
                                              quint64 launcherStartTickMs,
                                              const QString& warmLogPath,
                                              bool allowReuseExisting) {
    triggerBurstPriority();
    m_trimTimer->stop();

    // Clean any expired window pointers
    for (int i = m_activeWindows.size() - 1; i >= 0; --i) {
        if (m_activeWindows[i].isNull()) {
            m_activeWindows.removeAt(i);
        }
    }

    const bool reuse = allowReuseExisting &&
                       !AppConfig::instance().multiWindowOnOpen() &&
                       !m_activeWindows.isEmpty();

    MainWindow* win = nullptr;
    bool fromStandby = false;

    if (reuse) {
        win = m_activeWindows.last().data();
        if (sessionOverride.has_value()) {
            win->overrideRenderModeForSession(*sessionOverride);
        }
        if (!targetPath.isEmpty()) {
            win->openInitialTarget(targetPath);
        }
        win->show();
        WinIntegration::bringWindowToForeground(win);
    } else {
        if (m_standbyWindow) {
            win = m_standbyWindow.data();
            m_standbyWindow.clear();
            fromStandby = true;
            if (sessionOverride.has_value()) {
                win->overrideRenderModeForSession(*sessionOverride);
            }
        } else {
            win = new MainWindow(sessionOverride, !targetPath.isEmpty(), &m_sharedCache);
            win->setAttribute(Qt::WA_DeleteOnClose, true);
        }

        m_activeWindows.append(win);
        connect(win, &MainWindow::settingsAppliedByUser, this, &WarmHostManager::broadcastSettingsChanged);
        connect(win, &QObject::destroyed, this, [this, win]() {
            onVisibleWindowClosed(win);
        });

        win->openInitialTarget(targetPath);
        win->show();
        WinIntegration::bringWindowToForeground(win);

        if (m_residentActive) {
            scheduleStandbyReplenish(350);
        }
    }

    if (!warmLogPath.isEmpty()) {
        QTimer::singleShot(0, win, [warmLogPath, launcherStartTickMs, fromStandby]() {
#ifdef Q_OS_WIN
            const quint64 nowMs = static_cast<quint64>(GetTickCount64());
            const quint64 elapsed = (launcherStartTickMs > 0 && nowMs >= launcherStartTickMs)
                ? (nowMs - launcherStartTickMs)
                : 0;
#else
            const quint64 elapsed = 0;
#endif
            QFile f(warmLogPath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
                QTextStream out(&f);
                out << "warmLaunchTotalMs=" << elapsed << "\n"
                    << "usedStandbyWindow=" << (fromStandby ? 1 : 0) << "\n";
            }
        });
    }

    return win;
}

void WarmHostManager::onVisibleWindowClosed(MainWindow* win) {
    for (int i = m_activeWindows.size() - 1; i >= 0; --i) {
        if (m_activeWindows[i].isNull() || m_activeWindows[i].data() == win) {
            m_activeWindows.removeAt(i);
        }
    }

    if (m_quitting) {
        if (m_activeWindows.isEmpty()) {
            QCoreApplication::quit();
        }
        return;
    }

    if (m_activeWindows.isEmpty()) {
        if (m_residentActive) {
            if (!m_standbyWindow) {
                scheduleStandbyReplenish(120);
            }
            scheduleIdleMemoryTrim(300);
        } else {
            destroyStandbyWindow();
            QCoreApplication::quit();
        }
    }
}

void WarmHostManager::broadcastSettingsChanged() {
    auto& cfg = AppConfig::instance();
    ThemeManager::instance().applyTheme(cfg.themeMode());
    m_sharedCache.setMemoryBudgetMB(cfg.cacheBudgetMB());

    for (const auto& wPtr : m_activeWindows) {
        if (wPtr) {
            wPtr->applySettings();
        }
    }
    if (m_standbyWindow) {
        m_standbyWindow->applySettings();
    }

    syncResidentConfiguration();
}

void WarmHostManager::quitCompletely() {
    m_quitting = true;
    m_standbyTimer->stop();
    m_trimTimer->stop();

    // Ask every open window to close cleanly (honoring unsaved-edit confirmation prompts!)
    const auto snapshot = m_activeWindows;
    for (const auto& wPtr : snapshot) {
        if (wPtr && !wPtr->close()) {
            m_quitting = false;
            return; // User canceled closing a window with unsaved edits
        }
    }

    stopPipeServer();
    destroyStandbyWindow();
    teardownTrayIcon();
    m_sharedCache.clear();
    m_sharedCache.clearThumbnails();
    AppConfig::instance().save();
    QCoreApplication::quit();
}

void WarmHostManager::startPipeServer() {
#ifdef Q_OS_WIN
    if (m_pipeRunning.load(std::memory_order_acquire)) {
        return;
    }
    m_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!m_stopEvent) {
        return;
    }
    m_pipeRunning.store(true, std::memory_order_release);
    m_pipeThread = std::thread(&WarmHostManager::pipeServerLoop, this);
#endif
}

void WarmHostManager::stopPipeServer() {
#ifdef Q_OS_WIN
    if (!m_pipeRunning.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    if (m_stopEvent) {
        SetEvent(static_cast<HANDLE>(m_stopEvent));
    }
    if (m_pipeThread.joinable()) {
        m_pipeThread.join();
    }
    if (m_stopEvent) {
        CloseHandle(static_cast<HANDLE>(m_stopEvent));
        m_stopEvent = nullptr;
    }
#endif
}

void WarmHostManager::pipeServerLoop() {
#ifdef Q_OS_WIN
    HANDLE hStop = static_cast<HANDLE>(m_stopEvent);
    HANDLE hIoEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!hIoEvent) {
        return;
    }

    while (m_pipeRunning.load(std::memory_order_acquire)) {
        HANDLE hPipe = CreateNamedPipeW(
            regspec::kWarmHostPipeName,
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
            PIPE_UNLIMITED_INSTANCES,
            4096,
            4096,
            0,
            nullptr);
        if (hPipe == INVALID_HANDLE_VALUE) {
            Sleep(50);
            continue;
        }

        ResetEvent(hIoEvent);
        OVERLAPPED ov{};
        ov.hEvent = hIoEvent;

        BOOL connected = ConnectNamedPipe(hPipe, &ov);
        if (!connected) {
            const DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                HANDLE waits[2] = {hStop, hIoEvent};
                const DWORD wr = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (wr != WAIT_OBJECT_0 + 1) {
                    CancelIoEx(hPipe, &ov);
                    CloseHandle(hPipe);
                    break;
                }
                DWORD dummy = 0;
                connected = GetOverlappedResult(hPipe, &ov, &dummy, FALSE);
            } else if (err == ERROR_PIPE_CONNECTED) {
                connected = TRUE;
            }
        }

        if (connected && m_pipeRunning.load(std::memory_order_acquire)) {
            char buf[4096] = {};
            DWORD readBytes = 0;
            ResetEvent(hIoEvent);
            OVERLAPPED rOv{};
            rOv.hEvent = hIoEvent;
            BOOL rOk = ReadFile(hPipe, buf, sizeof(buf) - 1, &readBytes, &rOv);
            if (!rOk && GetLastError() == ERROR_IO_PENDING) {
                HANDLE waits[2] = {hStop, hIoEvent};
                if (WaitForMultipleObjects(2, waits, FALSE, 1000) == WAIT_OBJECT_0 + 1) {
                    rOk = GetOverlappedResult(hPipe, &rOv, &readBytes, FALSE);
                } else {
                    CancelIoEx(hPipe, &rOv);
                }
            }

            if (rOk && readBytes > 0) {
                const QString line = QString::fromUtf8(buf, static_cast<int>(readBytes)).trimmed();
                // Send immediate OK ack so Iris.exe launcher exits in < 1 ms
                static const char kAck[] = "OK\n";
                DWORD written = 0;
                ResetEvent(hIoEvent);
                OVERLAPPED wOv{};
                wOv.hEvent = hIoEvent;
                if (!WriteFile(hPipe, kAck, sizeof(kAck) - 1, &written, &wOv) &&
                    GetLastError() == ERROR_IO_PENDING) {
                    WaitForSingleObject(hIoEvent, 500);
                }

                // Parse protocol: OPEN\t<render>\t<startTickMs>\t<warmLogPath>\t<absTargetPath>
                const QStringList parts = line.split(QLatin1Char('\t'));
                if (!parts.isEmpty() && parts[0] == QStringLiteral("OPEN")) {
                    std::optional<RenderEngineMode> overrideMode;
                    if (parts.size() >= 2) {
                        if (parts[1] == QStringLiteral("cpu")) overrideMode = RenderEngineMode::CpuSoftware;
                        else if (parts[1] == QStringLiteral("gpu")) overrideMode = RenderEngineMode::GpuOpenGL;
                    }
                    const quint64 startTick = (parts.size() >= 3) ? parts[2].toULongLong() : 0;
                    const QString warmLog = (parts.size() >= 4) ? parts[3] : QString();
                    const QString target = (parts.size() >= 5) ? parts[4] : QString();

                    if (auto* app = QCoreApplication::instance()) {
                        QMetaObject::invokeMethod(
                            app,
                            [this, target, overrideMode, startTick, warmLog]() {
                                if (!m_quitting) {
                                    openTargetWindow(target, overrideMode, startTick, warmLog, true);
                                }
                            },
                            Qt::QueuedConnection);
                    }
                }
            }
            DisconnectNamedPipe(hPipe);
        }
        CloseHandle(hPipe);
    }

    CloseHandle(hIoEvent);
#endif
}

} // namespace iris
