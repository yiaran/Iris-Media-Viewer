#include "core/WinIntegration.h"

#include "core/AppVersion.h"
#include "core/IrisRegistrySpec.h"
#include "core/MediaTypes.h"

#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QUrl>
#include <QWidget>

#ifdef Q_OS_WIN
#include <windows.h>
#include <dwmapi.h>
#include <shlobj.h>
#endif

namespace iris {

namespace {
#ifdef Q_OS_WIN
constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
constexpr DWORD kDwmwaUseImmersiveDarkModeLegacy = 19;

bool writeRegString(HKEY root, const QString& subKey, const QString& valueName, const QString& data) {
    HKEY hKey = nullptr;
    const std::wstring wSubKey = subKey.toStdWString();
    const LONG rc = RegCreateKeyExW(
        root, wSubKey.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
        KEY_WRITE, nullptr, &hKey, nullptr);
    if (rc != ERROR_SUCCESS) {
        return false;
    }
    const std::wstring wName = valueName.toStdWString();
    const std::wstring wData = data.toStdWString();
    const DWORD bytes = static_cast<DWORD>((wData.size() + 1) * sizeof(wchar_t));
    const LONG wr = RegSetValueExW(
        hKey,
        valueName.isEmpty() ? nullptr : wName.c_str(),
        0,
        REG_SZ,
        reinterpret_cast<const BYTE*>(wData.c_str()),
        bytes);
    RegCloseKey(hKey);
    return wr == ERROR_SUCCESS;
}

void deleteRegTreeQuiet(HKEY root, const QString& subKey) {
    const std::wstring wSubKey = subKey.toStdWString();
    RegDeleteTreeW(root, wSubKey.c_str());
}

void deleteRegValueQuiet(HKEY root, const QString& subKey, const QString& valueName) {
    HKEY hKey = nullptr;
    const std::wstring wSubKey = subKey.toStdWString();
    if (RegOpenKeyExW(root, wSubKey.c_str(), 0, KEY_SET_VALUE, &hKey) == ERROR_SUCCESS) {
        const std::wstring wName = valueName.toStdWString();
        RegDeleteValueW(hKey, wName.c_str());
        RegCloseKey(hKey);
    }
}
#endif
} // namespace

void WinIntegration::applyDarkTitleBar(QWidget* window, bool dark) {
#ifdef Q_OS_WIN
    if (!window) {
        return;
    }
    const HWND hwnd = reinterpret_cast<HWND>(window->winId());
    if (!hwnd) {
        return;
    }
    const BOOL value = dark ? TRUE : FALSE;
    if (FAILED(DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkMode, &value, sizeof(value)))) {
        DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkModeLegacy, &value, sizeof(value));
    }
#else
    Q_UNUSED(window);
    Q_UNUSED(dark);
#endif
}

QString WinIntegration::resolveLauncherExePath(const QString& currentExePath) {
    const QFileInfo fi(currentExePath);
    const QString siblingLauncher = QDir::cleanPath(fi.absolutePath() + QStringLiteral("/Iris.exe"));
    if (QFileInfo::exists(siblingLauncher)) {
        return siblingLauncher;
    }
    return fi.absoluteFilePath();
}

QString WinIntegration::resolveHostExePath(const QString& currentExePath) {
    const QFileInfo fi(currentExePath);
    const QString siblingHost = QDir::cleanPath(fi.absolutePath() + QStringLiteral("/IrisHost.exe"));
    if (QFileInfo::exists(siblingHost)) {
        return siblingHost;
    }
    return fi.absoluteFilePath();
}

bool WinIntegration::registerUserFileAssociations(const QString& exePath,
                                                  bool associateImages,
                                                  bool associateVideos,
                                                  bool associateAudio,
                                                  QString* errorOut) {
#ifdef Q_OS_WIN
    const QString nativeExe = QDir::toNativeSeparators(QFileInfo(resolveLauncherExePath(exePath)).absoluteFilePath());
    if (!QFileInfo::exists(nativeExe)) {
        if (errorOut) {
            *errorOut = QStringLiteral("未找到可执行文件路径：%1").arg(nativeExe);
        }
        return false;
    }

    const QString command = QStringLiteral("\"%1\" \"%2\"").arg(nativeExe, QStringLiteral("%1"));
    const QString iconRef = QStringLiteral("\"%1\",0").arg(nativeExe);

    // 1. Register Applications\Iris.exe for Windows "Open With" dialog
    bool ok = true;
    ok &= writeRegString(HKEY_CURRENT_USER, QStringLiteral("Software\\Classes\\Applications\\Iris.exe"),
                         QStringLiteral("FriendlyAppName"), QStringLiteral("Iris 轻影"));
    ok &= writeRegString(HKEY_CURRENT_USER, QStringLiteral("Software\\Classes\\Applications\\Iris.exe\\DefaultIcon"),
                         QString(), iconRef);
    ok &= writeRegString(HKEY_CURRENT_USER, QStringLiteral("Software\\Classes\\Applications\\Iris.exe\\shell\\open\\command"),
                         QString(), command);

    // 2. Register Capabilities + RegisteredApplications (Windows 10/11 Default Apps integration)
    const QString capRoot = QStringLiteral("Software\\Iris\\Capabilities");
    ok &= writeRegString(HKEY_CURRENT_USER, capRoot, QStringLiteral("ApplicationName"), QStringLiteral("Iris 轻影"));
    ok &= writeRegString(HKEY_CURRENT_USER, capRoot, QStringLiteral("ApplicationDescription"),
                         QStringLiteral("轻便高性能图片、视频与音频播放器"));
    ok &= writeRegString(HKEY_CURRENT_USER, QStringLiteral("Software\\RegisteredApplications"),
                         QStringLiteral("Iris"), capRoot);

    auto registerGroup = [&](const QString& progId, const QString& friendlyType, const QStringList& exts) {
        const QString progRoot = QStringLiteral("Software\\Classes\\") + progId;
        ok &= writeRegString(HKEY_CURRENT_USER, progRoot, QString(), friendlyType);
        ok &= writeRegString(HKEY_CURRENT_USER, progRoot + QStringLiteral("\\DefaultIcon"), QString(), iconRef);
        ok &= writeRegString(HKEY_CURRENT_USER, progRoot + QStringLiteral("\\shell\\open\\command"), QString(), command);

        for (const QString& ext : exts) {
            const QString dotExt = QStringLiteral(".") + ext;
            ok &= writeRegString(HKEY_CURRENT_USER,
                                 QStringLiteral("Software\\Classes\\") + dotExt + QStringLiteral("\\OpenWithProgids"),
                                 progId, QString());
            ok &= writeRegString(HKEY_CURRENT_USER,
                                 capRoot + QStringLiteral("\\FileAssociations"),
                                 dotExt, progId);
            ok &= writeRegString(HKEY_CURRENT_USER,
                                 QStringLiteral("Software\\Classes\\Applications\\Iris.exe\\SupportedTypes"),
                                 dotExt, QString());
        }
    };

    if (associateImages) {
        registerGroup(QStringLiteral("Iris.Image"), QStringLiteral("Iris 图片文件"), MediaTypes::imageExtensions());
    }
    if (associateVideos) {
        registerGroup(QStringLiteral("Iris.Video"), QStringLiteral("Iris 视频文件"), MediaTypes::videoExtensions());
    }
    if (associateAudio) {
        registerGroup(QStringLiteral("Iris.Audio"), QStringLiteral("Iris 音频文件"), MediaTypes::audioExtensions());
    }

    // 3. Register HKCU Uninstall entry if Uninstall.exe is present alongside Iris.exe
    const QString uninstallerPath = QDir::toNativeSeparators(
        QFileInfo(nativeExe).absolutePath() + QLatin1Char('/') + QStringLiteral("Uninstall.exe"));
    if (QFileInfo::exists(uninstallerPath)) {
        const QString uninstKey = QStringLiteral("Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Iris");
        writeRegString(HKEY_CURRENT_USER, uninstKey, QStringLiteral("DisplayName"), QStringLiteral("Iris 轻影"));
        writeRegString(HKEY_CURRENT_USER, uninstKey, QStringLiteral("DisplayVersion"), appinfo::currentVersion());
        writeRegString(HKEY_CURRENT_USER, uninstKey, QStringLiteral("Publisher"), QStringLiteral("Iris Project"));
        writeRegString(HKEY_CURRENT_USER, uninstKey, QStringLiteral("DisplayIcon"), iconRef);
        writeRegString(HKEY_CURRENT_USER, uninstKey, QStringLiteral("InstallLocation"),
                       QDir::toNativeSeparators(QFileInfo(nativeExe).absolutePath()));
        writeRegString(HKEY_CURRENT_USER, uninstKey, QStringLiteral("UninstallString"),
                       QStringLiteral("\"%1\"").arg(uninstallerPath));
        writeRegString(HKEY_CURRENT_USER, uninstKey, QStringLiteral("QuietUninstallString"),
                       QStringLiteral("\"%1\" --silent").arg(uninstallerPath));
    }

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    if (!ok && errorOut) {
        *errorOut = QStringLiteral("部分注册表项写入失败。");
    }
    return ok;
#else
    Q_UNUSED(exePath);
    Q_UNUSED(associateImages);
    Q_UNUSED(associateVideos);
    Q_UNUSED(associateAudio);
    if (errorOut) {
        *errorOut = QStringLiteral("当前平台不支持 Windows 文件关联。");
    }
    return false;
#endif
}

bool WinIntegration::unregisterUserFileAssociations(QString* errorOut) {
#ifdef Q_OS_WIN
    const QStringList allExts = MediaTypes::allSupportedExtensions();
    for (const QString& ext : allExts) {
        const QString key = QStringLiteral("Software\\Classes\\.") + ext + QStringLiteral("\\OpenWithProgids");
        deleteRegValueQuiet(HKEY_CURRENT_USER, key, QStringLiteral("Iris.Image"));
        deleteRegValueQuiet(HKEY_CURRENT_USER, key, QStringLiteral("Iris.Video"));
        deleteRegValueQuiet(HKEY_CURRENT_USER, key, QStringLiteral("Iris.Audio"));
    }

    deleteRegTreeQuiet(HKEY_CURRENT_USER, QStringLiteral("Software\\Classes\\Iris.Image"));
    deleteRegTreeQuiet(HKEY_CURRENT_USER, QStringLiteral("Software\\Classes\\Iris.Video"));
    deleteRegTreeQuiet(HKEY_CURRENT_USER, QStringLiteral("Software\\Classes\\Iris.Audio"));
    deleteRegTreeQuiet(HKEY_CURRENT_USER, QStringLiteral("Software\\Classes\\Applications\\Iris.exe"));
    deleteRegTreeQuiet(HKEY_CURRENT_USER, QStringLiteral("Software\\Iris"));
    deleteRegTreeQuiet(HKEY_CURRENT_USER, QStringLiteral("Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Iris"));
    deleteRegValueQuiet(HKEY_CURRENT_USER, QStringLiteral("Software\\RegisteredApplications"), QStringLiteral("Iris"));

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    Q_UNUSED(errorOut);
    return true;
#else
    if (errorOut) {
        *errorOut = QStringLiteral("当前平台不支持。");
    }
    return false;
#endif
}

bool WinIntegration::isFileAssociationRegistered() {
#ifdef Q_OS_WIN
    HKEY hKey = nullptr;
    const LONG rc = RegOpenKeyExW(
        HKEY_CURRENT_USER,
        L"Software\\Iris\\Capabilities",
        0,
        KEY_READ,
        &hKey);
    if (rc == ERROR_SUCCESS) {
        RegCloseKey(hKey);
        return true;
    }
    return false;
#else
    return false;
#endif
}

bool WinIntegration::openWindowsDefaultAppsSettings() {
#ifdef Q_OS_WIN
    return QDesktopServices::openUrl(QUrl(QStringLiteral("ms-settings:defaultapps")));
#else
    return false;
#endif
}

bool WinIntegration::setBackgroundAutoStartEnabled(bool enable,
                                                   const QString& hostExePath,
                                                   int delayMs,
                                                   QString* errorOut) {
#ifdef Q_OS_WIN
    const QString runKey = QStringLiteral("Software\\Microsoft\\Windows\\CurrentVersion\\Run");
    const QString valName = QString::fromWCharArray(regspec::kAutoStartValueName);
    if (!enable) {
        deleteRegValueQuiet(HKEY_CURRENT_USER, runKey, valName);
        return true;
    }

    const QString nativeHost = QDir::toNativeSeparators(QFileInfo(resolveHostExePath(hostExePath)).absoluteFilePath());
    if (!QFileInfo::exists(nativeHost)) {
        if (errorOut) {
            *errorOut = QStringLiteral("未找到后台宿主程序：%1").arg(nativeHost);
        }
        return false;
    }
    const QString cmd = QStringLiteral("\"%1\" --background --delay-ms %2").arg(nativeHost).arg(qMax(0, delayMs));
    if (!writeRegString(HKEY_CURRENT_USER, runKey, valName, cmd)) {
        if (errorOut) {
            *errorOut = QStringLiteral("写入用户开机自启注册表项失败。");
        }
        return false;
    }
    return true;
#else
    Q_UNUSED(enable);
    Q_UNUSED(hostExePath);
    Q_UNUSED(delayMs);
    Q_UNUSED(errorOut);
    return false;
#endif
}

bool WinIntegration::isBackgroundAutoStartEnabled() {
#ifdef Q_OS_WIN
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                      0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    const LONG rc = RegQueryValueExW(hKey, regspec::kAutoStartValueName, nullptr, &type, nullptr, nullptr);
    RegCloseKey(hKey);
    return rc == ERROR_SUCCESS;
#else
    return false;
#endif
}

void WinIntegration::trimWorkingSet() {
#ifdef Q_OS_WIN
    // Ask Windows memory manager to trim unused physical pages while keeping hot code pages in Standby list
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
#endif
}

void WinIntegration::bringWindowToForeground(QWidget* window) {
#ifdef Q_OS_WIN
    if (!window) {
        return;
    }
    const HWND hwnd = reinterpret_cast<HWND>(window->winId());
    if (!hwnd) {
        return;
    }
    if (IsIconic(hwnd)) {
        ShowWindow(hwnd, SW_RESTORE);
    }
    SetForegroundWindow(hwnd);
    BringWindowToTop(hwnd);
#else
    Q_UNUSED(window);
#endif
}

void WinIntegration::setBurstHighPriority(bool high) {
#ifdef Q_OS_WIN
    SetPriorityClass(GetCurrentProcess(), high ? ABOVE_NORMAL_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS);
#else
    Q_UNUSED(high);
#endif
}

} // namespace iris
