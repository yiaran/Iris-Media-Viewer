#pragma once

#include <QString>

class QWidget;

namespace iris {

class WinIntegration {
public:
    // Synchronize Windows 10/11 native DWM title bar appearance with Dark/Light theme
    static void applyDarkTitleBar(QWidget* window, bool dark);

    // Resolve lightweight Iris.exe launcher vs Qt IrisHost.exe in same directory
    static QString resolveLauncherExePath(const QString& currentExePath);
    static QString resolveHostExePath(const QString& currentExePath);

    // User-level (HKCU) file association registration without requiring Administrator UAC
    static bool registerUserFileAssociations(const QString& exePath,
                                             bool associateImages,
                                             bool associateVideos,
                                             bool associateAudio,
                                             QString* errorOut = nullptr);

    static bool unregisterUserFileAssociations(QString* errorOut = nullptr);
    static bool isFileAssociationRegistered();
    static bool openWindowsDefaultAppsSettings();

    // Optional delayed silent auto-start into tray warm-standby (HKCU\...\Run)
    static bool setBackgroundAutoStartEnabled(bool enable,
                                              const QString& hostExePath,
                                              int delayMs = 12000,
                                              QString* errorOut = nullptr);
    static bool commandTargets(const QString& command, const QString& exePath);
    static void refreshRegisteredVersion();
    static bool isBackgroundAutoStartEnabled(const QString& hostExePath);

    // Runtime performance & foreground helpers for warm resident host
    static void trimWorkingSet();
    static void bringWindowToForeground(QWidget* window);
    static void setBurstHighPriority(bool high);
};

} // namespace iris
