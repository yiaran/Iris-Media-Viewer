#include "ui/WarmHostManager.h"

#include "core/AppVersion.h"
#include "core/IrisRegistrySpec.h"
#include "core/HostPipe.h"
#include "core/UpdateChecker.h"
#include "update/UpdatePackage.h"
#include "core/WinIntegration.h"
#include "ui/MainWindow.h"
#include "ui/LaunchMetrics.h"
#include "ui/SettingsDialog.h"
#include "ui/ThemeManager.h"
#include "ui/UpdateDialog.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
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
#include <QWinEventNotifier>
#endif

namespace iris {

namespace {
constexpr const wchar_t* kHostMutexName = L"Local\\IrisWarmHostMutex_v1";
} // namespace

WarmHostManager::WarmHostManager(QObject* parent)
    : QObject(parent)
    , m_sharedCache(this) {
    m_sharedCache.setMemoryBudgetMB(AppConfig::instance().cacheBudgetMB());

#ifdef Q_OS_WIN
    // A per-process signal lets the matching uninstaller use the same close path as the tray menu.
    const auto id = std::to_wstring(GetCurrentProcessId());
    m_exitRequest = CreateEventW(nullptr, FALSE, FALSE, (regspec::kExitEvent + id).c_str());
    m_exitDeclined = CreateEventW(nullptr, FALSE, FALSE, (regspec::kExitDeclined + id).c_str());
    if (m_exitRequest) {
        auto* notifier = new QWinEventNotifier(m_exitRequest, this);
        connect(notifier, &QWinEventNotifier::activated, this, [this] {
            if (!m_quitting && !QApplication::activeModalWidget()) quitCompletely();
            if (!m_quitting && m_exitDeclined) SetEvent(m_exitDeclined);
        });
    }
#endif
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
    if (auto* notifier = findChild<QWinEventNotifier*>(Qt::FindDirectChildrenOnly)) delete notifier;
    if (m_exitRequest) CloseHandle(m_exitRequest);
    if (m_exitDeclined) CloseHandle(m_exitDeclined);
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
    const bool wantResident = cfg.keepResidentInBackground();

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
    connect(actCheckUpd, &QAction::triggered, this, [this] { checkForUpdates(false); });
    connect(actSettings, &QAction::triggered, this, [this]() {
        SettingsDialog dlg(QStringLiteral("后台待命中"), m_sharedCache, nullptr);
        connect(&dlg, &SettingsDialog::settingsApplied, this, &WarmHostManager::broadcastSettingsChanged);
        connect(&dlg, &SettingsDialog::cacheCleared, this, &WinIntegration::trimWorkingSet);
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
    // The welcome page stays lazy until a targetless open.
    auto* win = new MainWindow(std::nullopt, {}, &m_sharedCache);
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
    QElapsedTimer timer;
    if (!warmLogPath.isEmpty()) timer.start();
    triggerBurstPriority();
    m_trimTimer->stop();

    // Clean any expired window pointers
    for (int i = m_activeWindows.size() - 1; i >= 0; --i) {
        if (m_activeWindows[i].isNull()) {
            m_activeWindows.removeAt(i);
        }
    }

    const bool reuse = allowReuseExisting && !m_quitting && !QApplication::activeModalWidget() &&
                       !AppConfig::instance().multiWindowOnOpen() &&
                       !m_activeWindows.isEmpty() && m_activeWindows.last()->isVisible();

    MainWindow* win = nullptr;
    bool fromStandby = false;

    if (reuse) {
        win = m_activeWindows.last().data();
        if (sessionOverride.has_value()) {
            win->overrideRenderModeForSession(*sessionOverride);
        }
    } else {
        if (m_standbyWindow) {
            win = m_standbyWindow.data();
            m_standbyWindow.clear();
            fromStandby = true;
            if (sessionOverride.has_value()) {
                win->overrideRenderModeForSession(*sessionOverride);
            }
        } else {
            win = new MainWindow(sessionOverride, targetPath, &m_sharedCache);
            win->setAttribute(Qt::WA_DeleteOnClose, true);
        }

        m_activeWindows.append(win);
        connect(win, &MainWindow::updateCheckRequested, this, [this] { checkForUpdates(false); });
        connect(win, &MainWindow::settingsAppliedByUser, this, &WarmHostManager::broadcastSettingsChanged);
        connect(win, &QObject::destroyed, this, [this, win]() {
            onVisibleWindowClosed(win);
        });

        if (m_residentActive) scheduleStandbyReplenish(350);
    }

    LaunchMetrics* log = nullptr;
    if (!warmLogPath.isEmpty()) {
        log = new LaunchMetrics(win, warmLogPath, timer, false);
        log->setWarmStart(launcherStartTickMs, fromStandby);
    }
    if (!reuse || !targetPath.isEmpty()) win->openInitialTarget(targetPath);
    if (log) log->opened(targetPath.isEmpty());
    win->show();
    WinIntegration::bringWindowToForeground(win);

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

void WarmHostManager::enableUpdateSchedule() {
    m_scheduleEnabled = true;
    refreshUpdateSchedule();
}

void WarmHostManager::refreshUpdateSchedule() {
    if (!m_scheduleEnabled) return;
    if (!AppConfig::instance().autoCheckUpdates()) {
        if (m_updateTimer) {
            m_updateTimer->stop();
            m_updateTimer->deleteLater();
            m_updateTimer = nullptr;
        }
        return;
    }
    if (m_updateTimer) return;
    m_updateTimer = new QTimer(this);
    connect(m_updateTimer, &QTimer::timeout, this, [this] {
        m_updateTimer->start(60 * 60 * 1000);
        const auto last = AppConfig::instance().lastUpdateCheckEpochSec();
        if (last > 0 && QDateTime::currentSecsSinceEpoch() - last < 86400) return;
        if (QApplication::activeModalWidget()) return;
        for (const auto& w : std::as_const(m_activeWindows))
            if (w && w->isFullScreen()) return;
        checkForUpdates(true);
    });
    m_updateTimer->start(15000);
}

void WarmHostManager::checkForUpdates(bool silent) {
    if (m_quitting || m_activeCheck) return;
    auto* checker = new UpdateChecker(this);
    m_activeCheck = checker;
    connect(checker, &UpdateChecker::updateAvailable, this, [this, checker](const ReleaseInfo& info, bool quiet) {
        checker->deleteLater();
        const auto& cfg = AppConfig::instance();
        if (m_quitting || (quiet && (!cfg.autoCheckUpdates() || cfg.skippedUpdateVersion() == info.version))) return;
        // No transient parent here: a window may be closed while a download runs.
        UpdateDialog dlg(info, nullptr);
        dlg.exec();
    });
    connect(checker, &UpdateChecker::upToDate, this, [this, checker](const QString& cur, const QString&, bool quiet) {
        checker->deleteLater();
        if (!quiet && !m_quitting) QMessageBox::information(nullptr, QStringLiteral("检查更新"),
            QStringLiteral("当前 Iris 轻影已是最新版本（v%1）。").arg(cur));
    });
    connect(checker, &UpdateChecker::checkFailed, this, [this, checker](const QString& err, bool quiet) {
        checker->deleteLater();
        if (!quiet && !m_quitting) QMessageBox::warning(nullptr, QStringLiteral("检查更新"), err);
    });
    checker->checkLatestRelease({}, silent);
}

void WarmHostManager::broadcastSettingsChanged() {
    refreshUpdateSchedule();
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

void WarmHostManager::restartToUpdate(const std::shared_ptr<UpdatePackage>& package) {
    if (!package || m_quitting) return;
    // Get consent from every document before closing even the first window.
    m_quitting = true;
    const auto windows = m_activeWindows;
    for (const auto& window : windows) {
        if (window && !window->confirmDiscardOrSaveEdits()) {
            m_quitting = false;
            return;
        }
    }
    QString error;
    if (!package->launch(error)) {
        m_quitting = false;
        QMessageBox::warning(nullptr, QStringLiteral("更新未开始"), error);
        return;
    }
    for (const auto& window : windows) {
        if (window) window->m_updateCloseApproved = true;
    }
    quitCompletely();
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

    QStringList recentRequests;
    // Reuse the same instance between clients. Closing the last server handle
    // briefly removes the pipe name, losing an immediate retry or double-click.
    HANDLE pipe = INVALID_HANDLE_VALUE;
    while (m_pipeRunning.load(std::memory_order_acquire)) {
        if (pipe == INVALID_HANDLE_VALUE) {
            pipe = CreateNamedPipeW(
                regspec::kWarmHostPipeName, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                PIPE_UNLIMITED_INSTANCES, 4096, 4096, 0, nullptr);
            if (pipe == INVALID_HANDLE_VALUE) {
                if (WaitForSingleObject(hStop, 50) == WAIT_OBJECT_0) break;
                continue;
            }
        }
        ResetEvent(hIoEvent);
        OVERLAPPED io{};
        io.hEvent = hIoEvent;
        bool connected = ConnectNamedPipe(pipe, &io) != FALSE;
        if (!connected) {
            const DWORD err = GetLastError();
            DWORD dummy = 0;
            connected = err == ERROR_PIPE_CONNECTED ||
                (err == ERROR_IO_PENDING && ipc::complete(pipe, io, dummy, INFINITE, hStop));
        }
        std::string line;
        if (connected && ipc::readLine(pipe, hIoEvent, line, ipc::kMaxRequest, 1000, hStop)) {
            const auto bytes = QByteArray::fromRawData(line.data(), qsizetype(line.size()));
            const auto parts = bytes.isValidUtf8() && !bytes.contains('\0') && !bytes.contains('\r')
                ? QString::fromUtf8(bytes).split(QLatin1Char('\t')) : QStringList{};
            bool validTick = false;
            const quint64 tick = parts.value(2).toULongLong(&validTick);
            const auto mode = parts.value(1);
            const auto log = parts.value(3);
            const auto target = parts.value(4);
            const auto pid = parts.value(5).toUInt();
            const bool valid = (parts.size() == 5 || (parts.size() == 6 && pid)) &&
                parts.first() == QStringLiteral("OPEN") && validTick &&
                (mode == QStringLiteral("auto") || mode == QStringLiteral("cpu") || mode == QStringLiteral("gpu")) &&
                (log.isEmpty() || QDir::isAbsolutePath(log)) && (target.isEmpty() || QDir::isAbsolutePath(target));
            bool accepted = false;
            if (valid && m_pipeRunning && !m_quitting) {
                const auto id = QString::number(tick) + QLatin1Char('/') + QString::number(pid);
                if (pid && recentRequests.contains(id)) {
                    accepted = true;
                } else {
                    std::optional<RenderEngineMode> overrideMode;
                    if (mode == QStringLiteral("cpu")) overrideMode = RenderEngineMode::CpuSoftware;
                    if (mode == QStringLiteral("gpu")) overrideMode = RenderEngineMode::GpuOpenGL;
                    accepted = QMetaObject::invokeMethod(this, [this, target, overrideMode, tick, log] {
                        if (!m_quitting) openTargetWindow(target, overrideMode, tick, log, true);
                    }, Qt::QueuedConnection);
                    if (pid && accepted) {
                        recentRequests.append(id);
                        if (recentRequests.size() > 64) recentRequests.removeFirst();
                    }
                }
            }
            if (ipc::send(pipe, hIoEvent, accepted ? "OK\n" : "ERROR\n", 250, hStop)) {
                // Wait for the launcher to close after reading the acknowledgment.
                // DisconnectNamedPipe alone would discard any bytes still buffered.
                std::string ignored;
                ipc::readLine(pipe, hIoEvent, ignored, 16, 150, hStop);
            }
        }
        if (!connected || !DisconnectNamedPipe(pipe)) {
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
        }
    }

    if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
    CloseHandle(hIoEvent);
#endif
}

} // namespace iris
