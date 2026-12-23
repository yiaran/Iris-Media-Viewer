#include "core/AppConfig.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QMutexLocker>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <algorithm>

namespace iris {

namespace {
constexpr int kMaxHistoryEntries = 500;
constexpr int kLockTimeoutMs = 1500;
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
    load();
}

void AppConfig::setStorageDirectory(const QString& dirPath) {
    QMutexLocker locker(&m_mutex);
    m_storageDir = dirPath;
    QDir().mkpath(m_storageDir);
}

QString AppConfig::storageDirectory() const {
    QMutexLocker locker(&m_mutex);
    return m_storageDir;
}

QString AppConfig::configFilePath() const {
    return m_storageDir + QStringLiteral("/config.ini");
}

QString AppConfig::historyFilePath() const {
    return m_storageDir + QStringLiteral("/playback_history.json");
}

QString AppConfig::historyLockPath() const {
    return m_storageDir + QStringLiteral("/playback_history.lock");
}

QString AppConfig::configLockPath() const {
    return m_storageDir + QStringLiteral("/config.lock");
}

void AppConfig::load() {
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
        return;
    }

    QLockFile lock(configLockPath());
    lock.setStaleLockTime(5000);
    lock.tryLock(kLockTimeoutMs);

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

    if (lock.isLocked()) {
        lock.unlock();
    }
}

void AppConfig::save() {
    QMutexLocker locker(&m_mutex);
    QDir().mkpath(m_storageDir);

    QLockFile lock(configLockPath());
    lock.setStaleLockTime(5000);
    if (!lock.tryLock(kLockTimeoutMs)) {
        return;
    }

    QSettings settings(configFilePath(), QSettings::IniFormat);
    settings.setValue(QStringLiteral("ui/themeMode"), static_cast<int>(m_themeMode));
    settings.setValue(QStringLiteral("performance/renderEngineMode"), static_cast<int>(m_renderMode));
    settings.setValue(QStringLiteral("viewer/wheelActionMode"), static_cast<int>(m_wheelMode));
    settings.setValue(QStringLiteral("performance/cacheBudgetMB"), m_cacheBudgetMB);
    settings.setValue(QStringLiteral("editor/confirmBeforeOverwrite"), m_confirmBeforeOverwrite);
    settings.setValue(QStringLiteral("ui/showFilmstripByDefault"), m_showFilmstrip);
    settings.setValue(QStringLiteral("performance/keepResidentInBackground"), m_keepResidentInBackground);
    settings.setValue(QStringLiteral("performance/autoStartInBackground"), m_autoStartInBackground);
    settings.setValue(QStringLiteral("performance/multiWindowOnOpen"), m_multiWindowOnOpen);
    settings.setValue(QStringLiteral("updates/autoCheckUpdates"), m_autoCheckUpdates);
    settings.setValue(QStringLiteral("updates/lastCheckEpochSec"), m_lastUpdateCheckEpochSec);
    settings.setValue(QStringLiteral("updates/skippedVersion"), m_skippedUpdateVersion);
    settings.setValue(QStringLiteral("updates/repoSlug"), m_updateRepoSlug);
    settings.setValue(QStringLiteral("media/loopMode"), static_cast<int>(m_loopMode));
    settings.setValue(QStringLiteral("media/defaultVolume"), static_cast<double>(m_defaultVolume));
    settings.setValue(QStringLiteral("media/defaultMuted"), m_defaultMuted);
    settings.setValue(QStringLiteral("general/lastOpenDirectory"), m_lastOpenDir);
    settings.sync();

    lock.unlock();
}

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

QHash<QString, qint64> AppConfig::readHistoryUnlocked() const {
    QHash<QString, qint64> result;
    QFile f(historyFilePath());
    if (!f.open(QIODevice::ReadOnly)) {
        return result;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) {
        return result;
    }
    const QJsonObject obj = doc.object();
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        if (it.value().isDouble()) {
            result.insert(it.key(), static_cast<qint64>(it.value().toDouble()));
        }
    }
    return result;
}

void AppConfig::writeHistoryUnlocked(const QHash<QString, qint64>& map) const {
    QJsonObject obj;
    int count = 0;
    for (auto it = map.constBegin(); it != map.constEnd(); ++it) {
        if (count++ >= kMaxHistoryEntries) {
            break;
        }
        obj.insert(it.key(), static_cast<double>(it.value()));
    }
    QSaveFile saveFile(historyFilePath());
    if (!saveFile.open(QIODevice::WriteOnly)) {
        return;
    }
    saveFile.write(QJsonDocument(obj).toJson(QJsonDocument::Compact));
    saveFile.commit();
}

qint64 AppConfig::playbackPosition(const QString& filePath) const {
    QMutexLocker locker(&m_mutex);
    if (!QFileInfo::exists(historyFilePath())) {
        return 0;
    }
    const QString key = QDir::cleanPath(QFileInfo(filePath).absoluteFilePath()).toLower();

    QLockFile lock(historyLockPath());
    lock.setStaleLockTime(5000);
    lock.tryLock(kLockTimeoutMs);
    const auto map = readHistoryUnlocked();
    if (lock.isLocked()) {
        lock.unlock();
    }
    return map.value(key, 0);
}

void AppConfig::savePlaybackPosition(const QString& filePath, qint64 positionMs, qint64 durationMs) {
    if (filePath.isEmpty()) {
        return;
    }
    QMutexLocker locker(&m_mutex);
    QDir().mkpath(m_storageDir);

    const QString key = QDir::cleanPath(QFileInfo(filePath).absoluteFilePath()).toLower();
    QLockFile lock(historyLockPath());
    lock.setStaleLockTime(5000);
    if (!lock.tryLock(kLockTimeoutMs)) {
        return;
    }

    auto map = readHistoryUnlocked();
    // If near start (<2s) or finished (>96% or remaining <2s), remove saved progress so replay starts cleanly
    if (positionMs < 2000 || (durationMs > 5000 && (durationMs - positionMs < 2000 || positionMs * 100 / durationMs >= 96))) {
        map.remove(key);
    } else {
        map.insert(key, positionMs);
    }
    writeHistoryUnlocked(map);
    lock.unlock();
}

void AppConfig::clearPlaybackHistory() {
    QMutexLocker locker(&m_mutex);
    QLockFile lock(historyLockPath());
    lock.setStaleLockTime(5000);
    if (!lock.tryLock(kLockTimeoutMs)) {
        return;
    }
    QFile::remove(historyFilePath());
    lock.unlock();
}

} // namespace iris
