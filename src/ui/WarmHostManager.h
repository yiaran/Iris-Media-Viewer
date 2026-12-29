#pragma once

#include "core/AppConfig.h"
#include "image/ImageCache.h"

#include <QObject>
#include <QPointer>
#include <QVector>
#include <atomic>
#include <optional>
#include <thread>

class QMenu;
class QSystemTrayIcon;
class QTimer;

namespace iris {

class MainWindow;
class UpdatePackage;
class UpdateChecker;

// Manages optional low-footprint background residency, Named Pipe IPC listener,
// single pre-warmed standby MainWindow pool, shared ImageCache, and system tray icon.
class WarmHostManager : public QObject {
    Q_OBJECT

public:
    explicit WarmHostManager(QObject* parent = nullptr);
    ~WarmHostManager() override;

    // Acquire per-user single-host mutex (returns true if this process owns the warm host role)
    bool tryAcquireHostRole();
    bool ownsHostRole() const { return m_ownsHostRole; }

    ImageCache* sharedCache() { return &m_sharedCache; }

    // Synchronize resident mode, tray icon, pipe server, and standby window with AppConfig
    void syncResidentConfiguration();

    // Start in silent background warm-standby mode (no visible window yet)
    void startInBackground();

    // Open a file/folder or welcome window (reuses standby window for instant < 50ms display!)
    MainWindow* openTargetWindow(const QString& targetPath,
                                 std::optional<RenderEngineMode> sessionOverride = std::nullopt,
                                 quint64 launcherStartTickMs = 0,
                                 const QString& warmLogPath = QString(),
                                 bool allowReuseExisting = true);

    void enableUpdateSchedule();
    void broadcastSettingsChanged();
    void quitCompletely();
    void restartToUpdate(const std::shared_ptr<UpdatePackage>& package);

private:
    void refreshUpdateSchedule();
    void checkForUpdates(bool silent);
    void startPipeServer();
    void stopPipeServer();
    void pipeServerLoop();

    void setupTrayIcon();
    void teardownTrayIcon();
    void scheduleStandbyReplenish(int delayMs);
    void ensureStandbyWindowNow();
    void destroyStandbyWindow();
    void onVisibleWindowClosed(MainWindow* win);
    void scheduleIdleMemoryTrim(int delayMs);
    void triggerBurstPriority();

    ImageCache m_sharedCache;

    bool m_ownsHostRole = false;
    bool m_residentActive = false;
    std::atomic_bool m_quitting{false};

    QVector<QPointer<MainWindow>> m_activeWindows;
    QPointer<MainWindow> m_standbyWindow;

    QSystemTrayIcon* m_trayIcon = nullptr;
    QMenu* m_trayMenu = nullptr;
    QTimer* m_updateTimer = nullptr;
    QPointer<UpdateChecker> m_activeCheck;
    bool m_scheduleEnabled = false;
    QTimer* m_standbyTimer = nullptr;
    QTimer* m_trimTimer = nullptr;
    QTimer* m_priorityRestoreTimer = nullptr;

    // Win32 handles stored as void* to avoid polluting headers with <windows.h>
    void* m_exitRequest = nullptr;
    void* m_exitDeclined = nullptr;
    void* m_hostMutex = nullptr;
    void* m_stopEvent = nullptr;
    std::atomic<bool> m_pipeRunning{false};
    std::thread m_pipeThread;
};

} // namespace iris
