#pragma once

#include "core/MediaTypes.h"
#include "image/ImageLoader.h"

#include <QCache>
#include <QHash>
#include <QObject>
#include <QThreadPool>
#include <atomic>
#include <memory>
#include <optional>

namespace iris {

// Bookkeeping and result delivery run on the owning (GUI) thread. Workers only
// see immutable job parameters and cancellation flags, never the LRU or a widget.
class ImageCache : public QObject {
    Q_OBJECT

public:
    using Tracker = std::shared_ptr<std::atomic<quint64>>;
    explicit ImageCache(QObject* parent = nullptr);
    ~ImageCache() override;

    void setMemoryBudgetMB(int mb);
    int memoryBudgetMB() const { return m_budgetMB; }
    // Reusable allocations in this host. Excludes visible images, GPU textures and
    // decoder scratch buffers, which cannot be reclaimed by trimming an LRU.
    qint64 currentBytesUsed() const { return m_images.totalCost() + m_thumbs.totalCost() + m_auxBytes; }
    qint64 availableFor(const QObject* owner) const;
    void account(QObject* owner, qint64 bytes);
    int cachedCount() const { return int(m_images.size()); }

    std::optional<LoadedImage> get(const QString& filePath);
    void put(const QString& filePath, const LoadedImage& image);
    void invalidate(const QString& filePath);
    void clear();

    void prepareFirstImage(const QString& path, const Tracker& owner);
    enum class RequestState { Cached, Joined, Started };
    RequestState requestImage(const QString& path, quint64 token, Tracker owner = {}, int previewMaxDim = 2560);
    void requestStage2Upgrade(const QString& path, quint64 token, Tracker owner);
    void cancelRequests(const Tracker& owner);
    void preloadNeighbors(const QVector<MediaEntry>& entries, int currentIndex, int radius = 2,
                          int direction = 1, Tracker owner = {});

    std::optional<QImage> getThumbnail(const QString& filePath);
    void requestThumbnail(const QString& filePath, const QSize& targetSize);
    void requestVisibleThumbnails(const QStringList& paths, const QSize& size, const Tracker& owner);
    void clearThumbnails();

signals:
    void budgetChanged();
    void renderCachesCleared();
    void imageReady(const QString& path, const iris::LoadedImage& image, quint64 token, const Tracker& owner);
    void imageUpgraded(const QString& path, const iris::LoadedImage& image, quint64 token, const Tracker& owner);
    void thumbnailReady(const QString& filePath, const QImage& thumbnail);
    void thumbnailInvalidated(const QString& filePath);
    void thumbnailsCleared();

private:
    struct Subscriber {
        Tracker owner;
        quint64 token;
        bool preload;
        bool current() const { return owner->load() == token; }
    };
    struct Job {
        QString path;
        int previewDim = 0; // 0 = full resolution
        std::atomic_bool started{false};
        std::atomic_bool canceled{false};
        QVector<Subscriber> subscribers;
        bool cacheResult = true;
        bool invalidated = false;
        bool foreground = false;
    };
    struct ThumbJob {
        std::shared_ptr<std::atomic_bool> canceled;
        QVector<Subscriber> subscribers;
    };
    struct Thumbnail {
        QImage image;
        FileStamp stamp;
    };
    using JobPtr = std::shared_ptr<Job>;
    static QString normalizeKey(const QString& path);
    RequestState subscribe(const QString& path, int previewDim, const Subscriber& subscriber,
                           bool urgent = false, bool cacheResult = true);
    void schedule(const QString& key, const JobPtr& job);
    void finish(const QString& key, const JobPtr& job, LoadedImage loaded);
    void prune();
    void adjustImageBudget();
    void subscribeThumbnail(const QString& path, const QSize& size, const Tracker& owner);
    void pruneThumbnails();

    int m_budgetMB = 384;
    QHash<const QObject*, qint64> m_aux;
    qint64 m_auxBytes = 0;
    QCache<QString, LoadedImage> m_images;
    QCache<QString, Thumbnail> m_thumbs;
    QHash<QString, JobPtr> m_jobs;
    QHash<QString, ThumbJob> m_thumbnailJobs;
    Tracker m_defaultThumbOwner = std::make_shared<std::atomic<quint64>>(0);
    Tracker m_defaultOwner = std::make_shared<std::atomic<quint64>>(0);
    QThreadPool m_foregroundPool;
    QThreadPool m_backgroundPool;
};

} // namespace iris
