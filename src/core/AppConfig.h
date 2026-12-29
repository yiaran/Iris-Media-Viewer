#pragma once

#include "core/StateStore.h"
#include <QMutex>
#include <QString>
#include <QtTypes>

namespace iris {

enum class ThemeMode {
    System = 0,
    Dark = 1,
    Light = 2
};

enum class RenderEngineMode {
    AutoGpu = 0,
    GpuOpenGL = 1,
    CpuSoftware = 2
};

enum class WheelActionMode {
    Zoom = 0,
    Navigate = 1
};

enum class LoopMode {
    ListLoop = 0,
    SingleLoop = 1,
    Shuffle = 2,
    PlayOnce = 3
};

class AppConfig {
public:
    static AppConfig& instance();

    // Custom storage directory (primarily for automated tests)
    void setStorageDirectory(const QString& dirPath);
    QString storageDirectory() const;

    void load();
    void save();
    bool flush();

    ThemeMode themeMode() const;
    void setThemeMode(ThemeMode mode);

    RenderEngineMode renderEngineMode() const;
    void setRenderEngineMode(RenderEngineMode mode);

    WheelActionMode wheelActionMode() const;
    void setWheelActionMode(WheelActionMode mode);

    int cacheBudgetMB() const;
    void setCacheBudgetMB(int mb);

    bool confirmBeforeOverwrite() const;
    void setConfirmBeforeOverwrite(bool confirm);

    bool showFilmstripByDefault() const;
    void setShowFilmstripByDefault(bool show);

    bool keepResidentInBackground() const;
    void setKeepResidentInBackground(bool keepResident);

    bool autoStartInBackground() const;
    void setAutoStartInBackground(bool autoStart);

    bool multiWindowOnOpen() const;
    void setMultiWindowOnOpen(bool multiWindow);

    bool autoCheckUpdates() const;
    void setAutoCheckUpdates(bool enabled);

    qint64 lastUpdateCheckEpochSec() const;
    void setLastUpdateCheckEpochSec(qint64 epochSec);

    QString skippedUpdateVersion() const;
    void setSkippedUpdateVersion(const QString& version);

    QString updateRepoSlug() const;
    void setUpdateRepoSlug(const QString& slug);

    LoopMode loopMode() const;
    void setLoopMode(LoopMode mode);

    float defaultVolume() const;
    void setDefaultVolume(float vol);

    bool defaultMuted() const;
    void setDefaultMuted(bool muted);

    QString lastOpenDirectory() const;
    void setLastOpenDirectory(const QString& dir);

    // Multi-process safe playback position memory (milliseconds)
    qint64 playbackPosition(const QString& filePath) const;
    void withPlaybackPosition(const QString& filePath, QObject* context,
                              std::function<void(qint64)> callback);
    void savePlaybackPosition(const QString& filePath, qint64 positionMs, qint64 durationMs);
    void clearPlaybackHistory();

private:
    AppConfig();

    QString configFilePath() const;
    QVariantMap snapshot() const;
    QVariantMap m_saved;
    StateStore m_store;

    mutable QMutex m_mutex;
    QString m_storageDir;

    ThemeMode m_themeMode = ThemeMode::System;
    RenderEngineMode m_renderMode = RenderEngineMode::AutoGpu;
    WheelActionMode m_wheelMode = WheelActionMode::Zoom;
    int m_cacheBudgetMB = 384;
    bool m_confirmBeforeOverwrite = true;
    bool m_showFilmstrip = false;
    bool m_keepResidentInBackground = true;
    bool m_autoStartInBackground = false;
    bool m_multiWindowOnOpen = true;
    bool m_autoCheckUpdates = false;
    qint64 m_lastUpdateCheckEpochSec = 0;
    QString m_skippedUpdateVersion;
    QString m_updateRepoSlug;
    LoopMode m_loopMode = LoopMode::ListLoop;
    float m_defaultVolume = 0.85f;
    bool m_defaultMuted = false;
    QString m_lastOpenDir;
};

} // namespace iris
