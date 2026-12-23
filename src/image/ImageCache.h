#pragma once

#include "core/MediaTypes.h"
#include "image/ImageLoader.h"

#include <QMutex>
#include <QObject>
#include <QSet>
#include <QSize>
#include <QThreadPool>
#include <QVector>
#include <atomic>
#include <list>
#include <memory>
#include <optional>
#include <unordered_map>

namespace iris {

// Thread-safe byte-budgeted LRU cache + progressive Stage 1/2 foreground loader + directional preloader
class ImageCache : public QObject {
    Q_OBJECT

public:
    explicit ImageCache(QObject* parent = nullptr);
    ~ImageCache() override;

    void setMemoryBudgetMB(int mb);
    int memoryBudgetMB() const;
    qint64 currentBytesUsed() const;
    int cachedCount() const;

    // Synchronous O(1) cache lookup (promotes entry to MRU)
    std::optional<LoadedImage> get(const QString& filePath);
    void put(const QString& filePath, const LoadedImage& image);
    void invalidate(const QString& filePath);
    void clear();

    // High-priority progressive foreground load:
    // - Emits imageReady() immediately with Stage 1 preview (or full image if <=4K static / cached)
    // - If Stage 1 was a preview or Frame 0 of animation, automatically runs Stage 2 and emits imageUpgraded()
    // - Optional per-window tokenTracker prevents multiple windows sharing one ImageCache from cancelling each other
    void requestImage(const QString& filePath,
                      quint64 requestToken,
                      std::shared_ptr<std::atomic<quint64>> windowTokenTracker = nullptr,
                      int previewMaxDim = 2560);

    // Explicitly request Stage 2 full-resolution / full-animation upgrade after a direct Stage 1 load
    void requestStage2Upgrade(const QString& filePath,
                              quint64 requestToken,
                              std::shared_ptr<std::atomic<quint64>> windowTokenTracker = nullptr);

    // Direction-aware background preload of adjacent images
    void preloadNeighbors(const QVector<MediaEntry>& entries, int currentIndex, int radius = 2, int direction = 1);

    // Thumbnail cache & async thumbnail request
    std::optional<QImage> getThumbnail(const QString& filePath);
    void requestThumbnail(const QString& filePath, const QSize& targetSize);
    void clearThumbnails();

signals:
    void imageReady(const QString& filePath, const iris::LoadedImage& image, quint64 requestToken);
    void imageUpgraded(const QString& filePath, const iris::LoadedImage& fullImage, quint64 requestToken);
    void thumbnailReady(const QString& filePath, const QImage& thumbnail);

private:
    struct LruItem {
        QString key;
        LoadedImage value;
        qint64 bytes = 0;
    };

    static QString normalizeKey(const QString& filePath);
    void evictIfNeededLocked();

    mutable QMutex m_mutex;
    qint64 m_budgetBytes = 384LL * 1024 * 1024;
    qint64 m_usedBytes = 0;

    std::list<LruItem> m_lruList;
    std::unordered_map<QString, std::list<LruItem>::iterator> m_lruMap;
    QSet<QString> m_inflightPreloads;

    struct ThumbItem {
        QString key;
        QImage image;
    };
    static constexpr int kMaxThumbEntries = 600;
    mutable QMutex m_thumbMutex;
    std::list<ThumbItem> m_thumbList;
    std::unordered_map<QString, std::list<ThumbItem>::iterator> m_thumbMap;
    QSet<QString> m_inflightThumbs;

    std::shared_ptr<std::atomic<bool>> m_alive = std::make_shared<std::atomic<bool>>(true);
    std::shared_ptr<std::atomic<bool>> m_shutdown = std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<std::atomic<quint64>> m_defaultTokenTracker = std::make_shared<std::atomic<quint64>>(0);
    std::shared_ptr<std::atomic<quint64>> m_preloadGen = std::make_shared<std::atomic<quint64>>(0);

    QThreadPool m_foregroundPool;
    QThreadPool m_backgroundPool;
};

} // namespace iris
