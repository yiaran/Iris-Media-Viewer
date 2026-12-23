#include "image/ImageCache.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QMetaObject>
#include <QMutexLocker>
#include <QPointer>
#include <QThread>
#include <algorithm>

namespace iris {

ImageCache::ImageCache(QObject* parent)
    : QObject(parent) {
    qRegisterMetaType<iris::LoadedImage>("iris::LoadedImage");

    const int cores = std::max(2, QThread::idealThreadCount());
    m_foregroundPool.setMaxThreadCount(std::clamp(cores / 2, 2, 4));
    m_backgroundPool.setMaxThreadCount(std::clamp(cores / 2, 2, 4));
}

ImageCache::~ImageCache() {
    m_alive->store(false, std::memory_order_release);
    m_shutdown->store(true, std::memory_order_release);
    m_defaultTokenTracker->fetch_add(1, std::memory_order_relaxed);
    m_preloadGen->fetch_add(1, std::memory_order_relaxed);
    m_foregroundPool.clear();
    m_backgroundPool.clear();
    m_foregroundPool.waitForDone();
    m_backgroundPool.waitForDone();
}

QString ImageCache::normalizeKey(const QString& filePath) {
    return QDir::cleanPath(QFileInfo(filePath).absoluteFilePath()).toLower();
}

void ImageCache::setMemoryBudgetMB(int mb) {
    QMutexLocker locker(&m_mutex);
    m_budgetBytes = static_cast<qint64>(std::clamp(mb, 64, 2048)) * 1024LL * 1024LL;
    evictIfNeededLocked();
}

int ImageCache::memoryBudgetMB() const {
    QMutexLocker locker(&m_mutex);
    return static_cast<int>(m_budgetBytes / (1024LL * 1024LL));
}

qint64 ImageCache::currentBytesUsed() const {
    QMutexLocker locker(&m_mutex);
    return m_usedBytes;
}

int ImageCache::cachedCount() const {
    QMutexLocker locker(&m_mutex);
    return static_cast<int>(m_lruMap.size());
}

void ImageCache::evictIfNeededLocked() {
    while (m_usedBytes > m_budgetBytes && m_lruList.size() > 1) {
        const auto& victim = m_lruList.back();
        m_usedBytes -= victim.bytes;
        m_lruMap.erase(victim.key);
        m_lruList.pop_back();
    }
}

std::optional<LoadedImage> ImageCache::get(const QString& filePath) {
    const QString key = normalizeKey(filePath);
    QMutexLocker locker(&m_mutex);
    auto it = m_lruMap.find(key);
    if (it == m_lruMap.end()) {
        return std::nullopt;
    }
    m_lruList.splice(m_lruList.begin(), m_lruList, it->second);
    return it->second->value;
}

void ImageCache::put(const QString& filePath, const LoadedImage& image) {
    // Only cache complete full-res / full-animation images in the LRU pool
    if (!image.ok || image.image.isNull() || image.needsStage2Upgrade()) {
        return;
    }
    const QString key = normalizeKey(filePath);
    const qint64 bytes = std::max<qint64>(1, image.estimatedBytes());

    QMutexLocker locker(&m_mutex);
    auto it = m_lruMap.find(key);
    if (it != m_lruMap.end()) {
        m_usedBytes -= it->second->bytes;
        it->second->value = image;
        it->second->bytes = bytes;
        m_usedBytes += bytes;
        m_lruList.splice(m_lruList.begin(), m_lruList, it->second);
    } else {
        if (bytes > m_budgetBytes && !m_lruList.empty()) {
            return;
        }
        m_lruList.push_front(LruItem{key, image, bytes});
        m_lruMap.emplace(key, m_lruList.begin());
        m_usedBytes += bytes;
    }
    evictIfNeededLocked();
}

void ImageCache::invalidate(const QString& filePath) {
    const QString key = normalizeKey(filePath);
    {
        QMutexLocker locker(&m_mutex);
        auto it = m_lruMap.find(key);
        if (it != m_lruMap.end()) {
            m_usedBytes -= it->second->bytes;
            m_lruList.erase(it->second);
            m_lruMap.erase(it);
        }
    }
    {
        QMutexLocker locker(&m_thumbMutex);
        auto it = m_thumbMap.find(key);
        if (it != m_thumbMap.end()) {
            m_thumbList.erase(it->second);
            m_thumbMap.erase(it);
        }
    }
}

void ImageCache::clear() {
    QMutexLocker locker(&m_mutex);
    m_lruMap.clear();
    m_lruList.clear();
    m_usedBytes = 0;
}

void ImageCache::requestImage(const QString& filePath,
                              quint64 requestToken,
                              std::shared_ptr<std::atomic<quint64>> windowTokenTracker,
                              int previewMaxDim) {
    auto tracker = windowTokenTracker ? std::move(windowTokenTracker) : m_defaultTokenTracker;
    tracker->store(requestToken, std::memory_order_release);

    if (auto cached = get(filePath)) {
        emit imageReady(filePath, *cached, requestToken);
        return;
    }

    QPointer<ImageCache> self(this);
    auto alive = m_alive;

    m_foregroundPool.start([this, self, alive, tracker, filePath, requestToken, previewMaxDim]() {
        if (!alive->load(std::memory_order_acquire) ||
            tracker->load(std::memory_order_acquire) != requestToken) {
            return;
        }

        LoadedImage stage1 = ImageLoader::loadFastFirstStage(filePath, previewMaxDim);
        if (!alive->load(std::memory_order_acquire)) {
            return;
        }
        if (stage1.ok && !stage1.needsStage2Upgrade()) {
            put(filePath, stage1);
        }
        if (tracker->load(std::memory_order_acquire) != requestToken) {
            return;
        }

        const bool needUpgrade = stage1.ok && stage1.needsStage2Upgrade();
        if (auto* app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(
                app,
                [self, alive, tracker, filePath, stage1 = std::move(stage1), requestToken]() {
                    if (self && alive->load(std::memory_order_acquire) &&
                        tracker->load(std::memory_order_acquire) == requestToken) {
                        emit self->imageReady(filePath, stage1, requestToken);
                    }
                },
                Qt::QueuedConnection);
        }

        if (needUpgrade) {
            requestStage2Upgrade(filePath, requestToken, tracker);
        }
    });
}

void ImageCache::requestStage2Upgrade(const QString& filePath,
                                      quint64 requestToken,
                                      std::shared_ptr<std::atomic<quint64>> windowTokenTracker) {
    auto tracker = windowTokenTracker ? std::move(windowTokenTracker) : m_defaultTokenTracker;
    QPointer<ImageCache> self(this);
    auto alive = m_alive;
    auto shutdown = m_shutdown;

    m_backgroundPool.start([this, self, alive, shutdown, tracker, filePath, requestToken]() {
        if (!alive->load(std::memory_order_acquire) ||
            tracker->load(std::memory_order_acquire) != requestToken) {
            return;
        }

        LoadedImage full = ImageLoader::load(filePath, shutdown.get());
        if (!alive->load(std::memory_order_acquire) || !full.ok) {
            return;
        }
        put(filePath, full);

        if (tracker->load(std::memory_order_acquire) != requestToken) {
            return;
        }
        if (auto* app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(
                app,
                [self, alive, tracker, filePath, full = std::move(full), requestToken]() {
                    if (self && alive->load(std::memory_order_acquire) &&
                        tracker->load(std::memory_order_acquire) == requestToken) {
                        emit self->imageUpgraded(filePath, full, requestToken);
                    }
                },
                Qt::QueuedConnection);
        }
    });
}

void ImageCache::preloadNeighbors(const QVector<MediaEntry>& entries, int currentIndex, int radius, int direction) {
    if (entries.isEmpty() || currentIndex < 0 || currentIndex >= entries.size() || radius <= 0) {
        return;
    }

    const quint64 gen = m_preloadGen->fetch_add(1, std::memory_order_relaxed) + 1;
    const int dir = (direction >= 0) ? 1 : -1;

    QVector<int> offsets;
    offsets.reserve(radius * 2);
    offsets.append(dir * 1);
    if (radius >= 2) {
        offsets.append(dir * 2);
    }
    offsets.append(-dir * 1);
    for (int d = 3; d <= radius; ++d) {
        offsets.append(dir * d);
    }
    for (int d = 2; d <= radius; ++d) {
        offsets.append(-dir * d);
    }

    auto alive = m_alive;
    auto shutdown = m_shutdown;
    auto preloadGen = m_preloadGen;

    for (int delta : offsets) {
        const int idx = currentIndex + delta;
        if (idx < 0 || idx >= entries.size()) {
            continue;
        }
        const MediaEntry& entry = entries[idx];
        if (!MediaTypes::isImageKind(entry.kind)) {
            continue;
        }

        const QString key = normalizeKey(entry.filePath);
        {
            QMutexLocker locker(&m_mutex);
            if (m_lruMap.find(key) != m_lruMap.end() || m_inflightPreloads.contains(key)) {
                continue;
            }
            m_inflightPreloads.insert(key);
        }

        const QString path = entry.filePath;
        m_backgroundPool.start([this, alive, shutdown, preloadGen, gen, path, key]() {
            struct Guard {
                ImageCache* cache;
                QString k;
                ~Guard() {
                    QMutexLocker locker(&cache->m_mutex);
                    cache->m_inflightPreloads.remove(k);
                }
            } guard{this, key};

            if (!alive->load(std::memory_order_acquire) ||
                preloadGen->load(std::memory_order_relaxed) != gen) {
                return;
            }
            LoadedImage loaded = ImageLoader::load(path, shutdown.get());
            if (alive->load(std::memory_order_acquire) && loaded.ok) {
                put(path, loaded);
            }
        });
    }
}

std::optional<QImage> ImageCache::getThumbnail(const QString& filePath) {
    const QString key = normalizeKey(filePath);
    QMutexLocker locker(&m_thumbMutex);
    auto it = m_thumbMap.find(key);
    if (it == m_thumbMap.end()) {
        return std::nullopt;
    }
    m_thumbList.splice(m_thumbList.begin(), m_thumbList, it->second);
    return it->second->image;
}

void ImageCache::requestThumbnail(const QString& filePath, const QSize& targetSize) {
    if (auto cached = getThumbnail(filePath)) {
        emit thumbnailReady(filePath, *cached);
        return;
    }

    const QString key = normalizeKey(filePath);
    {
        QMutexLocker locker(&m_thumbMutex);
        if (m_inflightThumbs.contains(key)) {
            return;
        }
        m_inflightThumbs.insert(key);
    }

    QPointer<ImageCache> self(this);
    auto alive = m_alive;

    m_backgroundPool.start([this, self, alive, filePath, key, targetSize]() {
        struct Guard {
            ImageCache* cache;
            QString k;
            ~Guard() {
                QMutexLocker locker(&cache->m_thumbMutex);
                cache->m_inflightThumbs.remove(k);
            }
        } guard{this, key};

        if (!alive->load(std::memory_order_acquire)) {
            return;
        }
        QImage thumb = ImageLoader::loadThumbnail(filePath, targetSize);
        if (!alive->load(std::memory_order_acquire) || thumb.isNull()) {
            return;
        }
        {
            QMutexLocker locker(&m_thumbMutex);
            auto it = m_thumbMap.find(key);
            if (it != m_thumbMap.end()) {
                it->second->image = thumb;
                m_thumbList.splice(m_thumbList.begin(), m_thumbList, it->second);
            } else {
                m_thumbList.push_front(ThumbItem{key, thumb});
                m_thumbMap.emplace(key, m_thumbList.begin());
                while (m_thumbList.size() > kMaxThumbEntries) {
                    const QString victim = m_thumbList.back().key;
                    m_thumbMap.erase(victim);
                    m_thumbList.pop_back();
                }
            }
        }
        if (auto* app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(
                app,
                [self, alive, filePath, thumb]() {
                    if (self && alive->load(std::memory_order_acquire)) {
                        emit self->thumbnailReady(filePath, thumb);
                    }
                },
                Qt::QueuedConnection);
        }
    });
}

void ImageCache::clearThumbnails() {
    QMutexLocker locker(&m_thumbMutex);
    m_thumbMap.clear();
    m_thumbList.clear();
}

} // namespace iris
