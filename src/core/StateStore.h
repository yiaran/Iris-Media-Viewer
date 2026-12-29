#pragma once

#include <QHash>
#include <QMutex>
#include <QStringList>
#include <QThreadPool>
#include <QVariantMap>
#include <functional>

namespace iris {

// One writer per process. Neither interprocess locks nor disk writes hold
// the short-lived mutex used by the UI to read its current snapshot.
class StateStore {
public:
    StateStore();
    ~StateStore();
    void reset(const QString& directory);
    void saveSettings(const QVariantMap& changes);
    void savePosition(const QString& key, qint64 position);
    void clearHistory();
    qint64 position(const QString& key) const;
    void withPosition(const QString& key, QObject* context, std::function<void(qint64)> callback);
    bool flush();

private:
    struct History {
        QHash<QString, qint64> values;
        QStringList oldestFirst;
        void set(const QString& key, qint64 position);
        void trim();
    };
    struct Pending {
        QVariantMap settings;
        QHash<QString, qint64> positions;
        QStringList order;
        bool clear = false;
        bool empty() const { return settings.isEmpty() && positions.isEmpty() && !clear; }
        void applyTo(History& data) const;
        void mergeNewer(const Pending& newer);
    };
    static bool readHistory(const QString& dir, History& snapshot);
    static bool writeSettings(const QString& dir, const QVariantMap& changes);
    static bool writeHistory(const QString& dir, const Pending& changes, History& result);
    void startLocked();
    void run();

    mutable QMutex m_mutex;
    QString m_directory;
    Pending m_pending;
    Pending m_inFlight;
    History m_snapshot;
    bool m_running = false;
    bool m_loaded = false;
    quint64 m_generation = 0;
    QThreadPool m_writer;
};

} // namespace iris
