#include "core/AppConfig.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QMutexLocker>
#include <QSettings>
#include <QStandardPaths>
#include <algorithm>

namespace iris {

namespace {
QString historyKey(const QString& file) { return QDir::cleanPath(QFileInfo(file).absoluteFilePath()).toLower(); }
} // namespace

AppConfig& AppConfig::instance() {
    static AppConfig s_instance;
    return s_instance;
}

AppConfig::AppConfig() {
    // Support portable mode if a "portable.flag" file exists alongside Iris.exe
    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty() && QFileInfo::exists(appDir + QStringLiteral("/portable.flag"))) {
        m_storageDir = appDir + QStringLiteral("/IrisData");
    } else {
        m_storageDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        if (m_storageDir.isEmpty()) {
            m_storageDir = QDir::tempPath() + QStringLiteral("/Iris");
        }
    }
    m_store.reset(m_storageDir);
    load();
    if (auto* app = QCoreApplication::instance()) {
        // A startup probe or a forwarded invocation can exit without app.exec().
        // Join writers while Qt's settings/file infrastructure is still alive.
        qAddPostRoutine([] { AppConfig::instance().flush(); });
        QObject::connect(app, &QCoreApplication::aboutToQuit, app, [this] {
            save();
            if (!flush()) qWarning("Iris: settings or playback history could not be persisted.");
        });
    }
}

void AppConfig::setStorageDirectory(const QString& dirPath) {
    m_store.reset(dirPath);
    {
        QMutexLocker locker(&m_mutex);
        m_storageDir = dirPath;
    }
    load();
}

QString AppConfig::storageDirectory() const {
    QMutexLocker locker(&m_mutex);
    return m_storageDir;
}

QString AppConfig::configFilePath() const {
    return m_storageDir + QStringLiteral("/config.ini");
}

void AppConfig::load() {
    // A deliberate reload synchronizes local writes. The ordinary media path
    // never reloads settings or waits for a file lock.
    if (!m_store.flush()) return;
    QMutexLocker locker(&m_mutex);
    if (!QFileInfo::exists(configFilePath())) {
        // Skip lock-file disk I/O during cold start when no persisted config exists yet
        m_themeMode = ThemeMode::System;
        m_renderMode = RenderEngineMode::AutoGpu;
        m_wheelMode = WheelActionMode::Zoom;
        m_cacheBudgetMB = 384;
        m_confirmBeforeOverwrite = true;
        m_showFilmstrip = false;
        m_keepResidentInBackground = true;
        m_autoStartInBackground = false;
        m_multiWindowOnOpen = true;
        m_autoCheckUpdates = false;
        m_lastUpdateCheckEpochSec = 0;
        m_skippedUpdateVersion.clear();
        m_updateRepoSlug.clear();
        m_loopMode = LoopMode::ListLoop;
        m_defaultVolume = 0.85f;
        m_defaultMuted = false;
        m_lastOpenDir.clear();
        m_saved = snapshot();
        return;
    }

    QSettings settings(configFilePath(), QSettings::IniFormat);
    m_themeMode = static_cast<ThemeMode>(
        std::clamp(settings.value(QStringLiteral("ui/themeMode"), 0).toInt(), 0, 2));
    m_renderMode = static_cast<RenderEngineMode>(
        std::clamp(settings.value(QStringLiteral("performance/renderEngineMode"), 0).toInt(), 0, 2));
    m_wheelMode = static_cast<WheelActionMode>(
        std::clamp(settings.value(QStringLiteral("viewer/wheelActionMode"), 0).toInt(), 0, 1));
    m_cacheBudgetMB = std::clamp(
        settings.value(QStringLiteral("performance/cacheBudgetMB"), 384).toInt(), 64, 2048);
    m_confirmBeforeOverwrite = settings.value(QStringLiteral("editor/confirmBeforeOverwrite"), true).toBool();
    m_showFilmstrip = settings.value(QStringLiteral("ui/showFilmstripByDefault"), false).toBool();
    m_keepResidentInBackground = settings.value(QStringLiteral("performance/keepResidentInBackground"), true).toBool();
    m_autoStartInBackground = settings.value(QStringLiteral("performance/autoStartInBackground"), false).toBool();
    m_multiWindowOnOpen = settings.value(QStringLiteral("performance/multiWindowOnOpen"), true).toBool();
    m_autoCheckUpdates = settings.value(QStringLiteral("updates/autoCheckUpdates"), false).toBool();
    m_lastUpdateCheckEpochSec = settings.value(QStringLiteral("updates/lastCheckEpochSec"), 0).toLongLong();
    m_skippedUpdateVersion = settings.value(QStringLiteral("updates/skippedVersion")).toString();
    m_updateRepoSlug = settings.value(QStringLiteral("updates/repoSlug")).toString();
    m_loopMode = static_cast<LoopMode>(
        std::clamp(settings.value(QStringLiteral("media/loopMode"), 0).toInt(), 0, 3));
    m_defaultVolume = std::clamp(
        settings.value(QStringLiteral("media/defaultVolume"), 0.85).toFloat(), 0.0f, 1.0f);
    m_defaultMuted = settings.value(QStringLiteral("media/defaultMuted"), false).toBool();
    m_lastOpenDir = settings.value(QStringLiteral("general/lastOpenDirectory")).toString();

    m_saved = snapshot();
}

QVariantMap AppConfig::snapshot() const {
    QVariantMap result;
    result.insert(QStringLiteral("ui/themeMode"), static_cast<int>(m_themeMode));
    result.insert(QStringLiteral("performance/renderEngineMode"), static_cast<int>(m_renderMode));
    result.insert(QStringLiteral("viewer/wheelActionMode"), static_cast<int>(m_wheelMode));
    result.insert(QStringLiteral("performance/cacheBudgetMB"), m_cacheBudgetMB);
    result.insert(QStringLiteral("editor/confirmBeforeOverwrite"), m_confirmBeforeOverwrite);
    result.insert(QStringLiteral("ui/showFilmstripByDefault"), m_showFilmstrip);
    result.insert(QStringLiteral("performance/keepResidentInBackground"), m_keepResidentInBackground);
    result.insert(QStringLiteral("performance/autoStartInBackground"), m_autoStartInBackground);
    result.insert(QStringLiteral("performance/multiWindowOnOpen"), m_multiWindowOnOpen);
    result.insert(QStringLiteral("updates/autoCheckUpdates"), m_autoCheckUpdates);
    result.insert(QStringLiteral("updates/lastCheckEpochSec"), m_lastUpdateCheckEpochSec);
    result.insert(QStringLiteral("updates/skippedVersion"), m_skippedUpdateVersion);
    result.insert(QStringLiteral("updates/repoSlug"), m_updateRepoSlug);
    result.insert(QStringLiteral("media/loopMode"), static_cast<int>(m_loopMode));
    result.insert(QStringLiteral("media/defaultVolume"), static_cast<double>(m_defaultVolume));
    result.insert(QStringLiteral("media/defaultMuted"), m_defaultMuted);
    result.insert(QStringLiteral("general/lastOpenDirectory"), m_lastOpenDir);
    return result;
}

void AppConfig::save() {
    QMutexLocker locker(&m_mutex);
    const auto state = snapshot();
    QVariantMap changed;
    for (auto it = state.cbegin(); it != state.cend(); ++it) {
        if (m_saved.value(it.key()) != it.value()) changed.insert(it.key(), it.value());
    }
    m_saved = state;
    m_store.saveSettings(changed);
}

bool AppConfig::flush() { return m_store.flush(); }

ThemeMode AppConfig::themeMode() const {
    QMutexLocker locker(&m_mutex);
    return m_themeMode;
}

void AppConfig::setThemeMode(ThemeMode mode) {
    QMutexLocker locker(&m_mutex);
    m_themeMode = mode;
}

RenderEngineMode AppConfig::renderEngineMode() const {
    QMutexLocker locker(&m_mutex);
    return m_renderMode;
}

void AppConfig::setRenderEngineMode(RenderEngineMode mode) {
    QMutexLocker locker(&m_mutex);
    m_renderMode = mode;
}

WheelActionMode AppConfig::wheelActionMode() const {
    QMutexLocker locker(&m_mutex);
    return m_wheelMode;
}

void AppConfig::setWheelActionMode(WheelActionMode mode) {
    QMutexLocker locker(&m_mutex);
    m_wheelMode = mode;
}

int AppConfig::cacheBudgetMB() const {
    QMutexLocker locker(&m_mutex);
    return m_cacheBudgetMB;
}

void AppConfig::setCacheBudgetMB(int mb) {
    QMutexLocker locker(&m_mutex);
    m_cacheBudgetMB = std::clamp(mb, 64, 2048);
}

bool AppConfig::confirmBeforeOverwrite() const {
    QMutexLocker locker(&m_mutex);
    return m_confirmBeforeOverwrite;
}

void AppConfig::setConfirmBeforeOverwrite(bool confirm) {
    QMutexLocker locker(&m_mutex);
    m_confirmBeforeOverwrite = confirm;
}

bool AppConfig::showFilmstripByDefault() const {
    QMutexLocker locker(&m_mutex);
    return m_showFilmstrip;
}

void AppConfig::setShowFilmstripByDefault(bool show) {
    QMutexLocker locker(&m_mutex);
    m_showFilmstrip = show;
}

bool AppConfig::keepResidentInBackground() const {
    QMutexLocker locker(&m_mutex);
    return m_keepResidentInBackground;
}

void AppConfig::setKeepResidentInBackground(bool keepResident) {
    QMutexLocker locker(&m_mutex);
    m_keepResidentInBackground = keepResident;
}

bool AppConfig::autoStartInBackground() const {
    QMutexLocker locker(&m_mutex);
    return m_autoStartInBackground;
}

void AppConfig::setAutoStartInBackground(bool autoStart) {
    QMutexLocker locker(&m_mutex);
    m_autoStartInBackground = autoStart;
}

bool AppConfig::multiWindowOnOpen() const {
    QMutexLocker locker(&m_mutex);
    return m_multiWindowOnOpen;
}

void AppConfig::setMultiWindowOnOpen(bool multiWindow) {
    QMutexLocker locker(&m_mutex);
    m_multiWindowOnOpen = multiWindow;
}

bool AppConfig::autoCheckUpdates() const {
    QMutexLocker locker(&m_mutex);
    return m_autoCheckUpdates;
}

void AppConfig::setAutoCheckUpdates(bool enabled) {
    QMutexLocker locker(&m_mutex);
    m_autoCheckUpdates = enabled;
}

qint64 AppConfig::lastUpdateCheckEpochSec() const {
    QMutexLocker locker(&m_mutex);
    return m_lastUpdateCheckEpochSec;
}

void AppConfig::setLastUpdateCheckEpochSec(qint64 epochSec) {
    QMutexLocker locker(&m_mutex);
    m_lastUpdateCheckEpochSec = epochSec;
}

QString AppConfig::skippedUpdateVersion() const {
    QMutexLocker locker(&m_mutex);
    return m_skippedUpdateVersion;
}

void AppConfig::setSkippedUpdateVersion(const QString& version) {
    QMutexLocker locker(&m_mutex);
    m_skippedUpdateVersion = version.trimmed();
}

QString AppConfig::updateRepoSlug() const {
    QMutexLocker locker(&m_mutex);
    return m_updateRepoSlug;
}

void AppConfig::setUpdateRepoSlug(const QString& slug) {
    QMutexLocker locker(&m_mutex);
    m_updateRepoSlug = slug.trimmed();
}

LoopMode AppConfig::loopMode() const {
    QMutexLocker locker(&m_mutex);
    return m_loopMode;
}

void AppConfig::setLoopMode(LoopMode mode) {
    QMutexLocker locker(&m_mutex);
    m_loopMode = mode;
}

float AppConfig::defaultVolume() const {
    QMutexLocker locker(&m_mutex);
    return m_defaultVolume;
}

void AppConfig::setDefaultVolume(float vol) {
    QMutexLocker locker(&m_mutex);
    m_defaultVolume = std::clamp(vol, 0.0f, 1.0f);
}

bool AppConfig::defaultMuted() const {
    QMutexLocker locker(&m_mutex);
    return m_defaultMuted;
}

void AppConfig::setDefaultMuted(bool muted) {
    QMutexLocker locker(&m_mutex);
    m_defaultMuted = muted;
}

QString AppConfig::lastOpenDirectory() const {
    QMutexLocker locker(&m_mutex);
    return m_lastOpenDir;
}

void AppConfig::setLastOpenDirectory(const QString& dir) {
    QMutexLocker locker(&m_mutex);
    m_lastOpenDir = dir;
}

qint64 AppConfig::playbackPosition(const QString& filePath) const {
    return m_store.position(historyKey(filePath));
}

void AppConfig::withPlaybackPosition(const QString& filePath, QObject* context,
                                     std::function<void(qint64)> callback) {
    m_store.withPosition(historyKey(filePath), context, std::move(callback));
}

void AppConfig::savePlaybackPosition(const QString& filePath, qint64 positionMs, qint64 durationMs) {
    if (filePath.isEmpty()) return;
    if (positionMs < 2000 || (durationMs > 5000 && (durationMs - positionMs < 2000 || positionMs >= durationMs * 0.96)))
        positionMs = 0;
    m_store.savePosition(historyKey(filePath), positionMs);
}

void AppConfig::clearPlaybackHistory() { m_store.clearHistory(); }

} // namespace iris
