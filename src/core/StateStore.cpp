#include "core/StateStore.h"

#include <QDir>
#include <QFile>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <QSet>
#include <QSettings>
#include <QThread>
#include <QtConcurrentRun>
#include <utility>

namespace iris {
namespace {
constexpr int kMaxEntries = 500;
const QString orderKey = QStringLiteral("_iris_recent");
QString historyFile(const QString& dir) { return dir + QStringLiteral("/playback_history.json"); }
} // namespace

StateStore::StateStore() {
    m_writer.setMaxThreadCount(1);
    m_writer.setExpiryTimeout(2000);
    m_writer.setThreadPriority(QThread::LowPriority);
}

StateStore::~StateStore() { m_writer.waitForDone(); }

void StateStore::reset(const QString& directory) {
    m_writer.waitForDone();
    QMutexLocker guard(&m_mutex);
    ++m_generation;
    m_directory = directory;
    m_snapshot = {};
    m_pending = {};
    m_loaded = false;
}

void StateStore::History::trim() {
    while (oldestFirst.size() > kMaxEntries) values.remove(oldestFirst.takeFirst());
}

void StateStore::History::set(const QString& key, qint64 position) {
    oldestFirst.removeAll(key);
    if (position > 0) {
        oldestFirst.append(key);
        values.insert(key, position);
        trim();
    } else {
        values.remove(key);
    }
}

void StateStore::Pending::applyTo(History& data) const {
    if (clear) data = {};
    for (const auto& key : order) data.set(key, positions.value(key));
}

void StateStore::Pending::mergeNewer(const Pending& newer) {
    for (auto i = newer.settings.cbegin(); i != newer.settings.cend(); ++i) settings.insert(i.key(), i.value());
    if (newer.clear) {
        clear = true;
        positions.clear();
        order.clear();
    }
    for (const auto& key : newer.order) {
        order.removeAll(key);
        order.append(key);
        positions.insert(key, newer.positions.value(key));
    }
}

bool StateStore::readHistory(const QString& dir, History& snapshot) {
    QFile file(historyFile(dir));
    if (!file.exists()) return true;
    if (!file.open(QIODevice::ReadOnly) || file.size() > 16 * 1024 * 1024) return false;
    const auto doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject() || file.error() != QFile::NoError) return false;
    const auto obj = doc.object();
    // v1.1 used only path -> milliseconds. An optional non-numeric entry
    // preserves recency without breaking older readers.
    QSet<QString> seen;
    const auto order = obj.value(orderKey).toArray();
    for (const auto& entry : order) {
        const auto key = entry.toString();
        if (!seen.contains(key) && obj.value(key).toInteger() > 0) {
            seen.insert(key);
            snapshot.oldestFirst.append(key);
        }
    }
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        if (it.value().toInteger() <= 0 || it.key() == orderKey) continue;
        snapshot.values.insert(it.key(), it.value().toInteger());
        if (!seen.contains(it.key())) snapshot.oldestFirst.append(it.key());
    }
    snapshot.trim();
    return true;
}

bool StateStore::writeSettings(const QString& dir, const QVariantMap& changes) {
    QLockFile lock(dir + QStringLiteral("/config.lock"));
    if (!lock.tryLock(175)) return false;
    QSettings settings(dir + QStringLiteral("/config.ini"), QSettings::IniFormat);
    settings.setAtomicSyncRequired(true);
    settings.sync();
    if (settings.status() != QSettings::NoError) return false;
    for (auto it = changes.cbegin(); it != changes.cend(); ++it) settings.setValue(it.key(), it.value());
    settings.sync();
    return settings.status() == QSettings::NoError;
}

bool StateStore::writeHistory(const QString& dir, const Pending& changes, History& result) {
    QLockFile lock(dir + QStringLiteral("/playback_history.lock"));
    if (!lock.tryLock(175)) return false;
    if (!changes.clear && !readHistory(dir, result)) return false;
    changes.applyTo(result);
    QJsonObject obj;
    for (auto it = result.values.cbegin(); it != result.values.cend(); ++it) obj.insert(it.key(), it.value());
    if (!result.oldestFirst.isEmpty()) obj.insert(orderKey, QJsonArray::fromStringList(result.oldestFirst));
    const auto bytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    QSaveFile file(historyFile(dir));
    file.setDirectWriteFallback(false);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

void StateStore::saveSettings(const QVariantMap& changes) {
    QMutexLocker guard(&m_mutex);
    for (auto it = changes.cbegin(); it != changes.cend(); ++it) m_pending.settings.insert(it.key(), it.value());
    startLocked();
}

void StateStore::savePosition(const QString& key, qint64 position) {
    QMutexLocker guard(&m_mutex);
    m_snapshot.set(key, position);
    m_pending.positions.insert(key, position);
    m_pending.order.removeAll(key);
    m_pending.order.append(key);
    startLocked();
}

void StateStore::clearHistory() {
    QMutexLocker guard(&m_mutex);
    m_snapshot = {};
    m_loaded = true;
    m_pending.clear = true;
    m_pending.order.clear();
    m_pending.positions.clear();
    startLocked();
}

qint64 StateStore::position(const QString& key) const {
    QMutexLocker guard(&m_mutex);
    return m_snapshot.values.value(key);
}

void StateStore::withPosition(const QString& key, QObject* context, std::function<void(qint64)> callback) {
    QMutexLocker guard(&m_mutex);
    if (m_loaded || m_snapshot.values.contains(key) || m_pending.positions.contains(key) || m_inFlight.positions.contains(key)) {
        const auto value = m_snapshot.values.value(key);
        guard.unlock();
        callback(value);
        return;
    }
    const auto directory = m_directory;
    const auto generation = m_generation;
    guard.unlock();
    // Only the first media open needs a read. No history access on image startup.
    auto* watcher = new QFutureWatcher<History>(context);
    QObject::connect(watcher, &QFutureWatcher<History>::finished, context,
        [this, watcher, key, callback = std::move(callback), generation, directory]() {
            auto result = watcher->result();
            watcher->deleteLater();
            QMutexLocker lock(&m_mutex);
            if (directory != m_directory || generation != m_generation) return;
            if (!m_loaded) {
                m_inFlight.applyTo(result);
                m_pending.applyTo(result);
                m_snapshot = std::move(result);
                m_loaded = true;
            }
            const auto pos = m_snapshot.values.value(key);
            lock.unlock();
            callback(pos);
        });
    watcher->setFuture(QtConcurrent::run([directory]() {
        History result;
        readHistory(directory, result);
        return result;
    }));
}

void StateStore::startLocked() {
    if (m_pending.empty() || m_running || m_directory.isEmpty()) return;
    m_running = true;
    m_writer.start([this] { run(); });
}

void StateStore::run() {
    // Coalesce rapid pause/close/settings packets without keeping a permanent thread.
    QThread::msleep(12);
    int attempts = 0;
    for (;;) {
        QMutexLocker guard(&m_mutex);
        if (m_pending.empty() || attempts == 3) {
            m_running = false;
            return;
        }
        Pending batch = std::exchange(m_pending, {});
        m_inFlight = batch;
        const auto dir = m_directory;
        guard.unlock();
        History merged;
        const bool writable = QDir().mkpath(dir);
        const bool settingsOK = batch.settings.isEmpty() || (writable && writeSettings(dir, batch.settings));
        const bool hasHistory = batch.clear || !batch.positions.isEmpty();
        const bool historyOK = !hasHistory || (writable && writeHistory(dir, batch, merged));
        guard.relock();
        m_inFlight = {};
        if (hasHistory && historyOK) {
            m_pending.applyTo(merged);
            m_snapshot = std::move(merged);
            m_loaded = true;
        }
        if (historyOK && settingsOK) { attempts = 0; continue; }
        if (settingsOK) batch.settings.clear();
        if (historyOK) { batch.positions.clear(); batch.order.clear(); batch.clear = false; }
        batch.mergeNewer(m_pending);
        m_pending = std::move(batch);
        ++attempts;
        guard.unlock();
        if (attempts < 3) QThread::msleep(60);
    }
}

bool StateStore::flush() {
    {
        QMutexLocker guard(&m_mutex);
        startLocked();
    }
    m_writer.waitForDone();
    QMutexLocker guard(&m_mutex);
    return m_pending.empty();
}

} // namespace iris
