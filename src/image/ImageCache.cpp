#include "image/ImageCache.h"

#include <QDir>
#include <QFileInfo>
#include <QThread>
#include <algorithm>

namespace iris {

ImageCache::ImageCache(QObject* parent) : QObject(parent) {
    qRegisterMetaType<LoadedImage>();
    const int cores = std::max(2, QThread::idealThreadCount());
    m_foregroundPool.setMaxThreadCount(std::clamp(cores / 2, 2, 3));
    m_backgroundPool.setMaxThreadCount(std::clamp(cores / 4, 1, 2));
    m_backgroundPool.setThreadPriority(QThread::LowPriority);
    setMemoryBudgetMB(m_budgetMB);
}

ImageCache::~ImageCache() {
    for (const auto& job : std::as_const(m_jobs)) job->canceled = true;
    blockSignals(true);
    clearThumbnails();
    m_foregroundPool.clear();
    m_backgroundPool.clear();
    // No worker can post to this object beyond this point.
    m_foregroundPool.waitForDone();
    m_backgroundPool.waitForDone();
}

QString ImageCache::normalizeKey(const QString& path) {
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath()).toLower();
}

void ImageCache::setMemoryBudgetMB(int mb) {
    const auto old = m_budgetMB;
    m_budgetMB = std::clamp(mb, 64, 2048);
    adjustImageBudget();
    if (old != m_budgetMB) emit budgetChanged();
}

qint64 ImageCache::availableFor(const QObject* owner) const {
    return std::max<qint64>(0, m_budgetMB * 1024LL * 1024 - m_auxBytes + m_aux.value(owner));
}

void ImageCache::account(QObject* owner, qint64 bytes) {
    if (!owner || (bytes == 0 && !m_aux.contains(owner))) return;
    if (!m_aux.contains(owner)) {
        connect(owner, &QObject::destroyed, this, [this](QObject* object) {
            m_auxBytes -= m_aux.take(object);
            adjustImageBudget();
        });
    }
    const auto previous = m_aux.value(owner);
    if (previous == bytes) return;
    m_aux.insert(owner, bytes);
    m_auxBytes += bytes - previous;
    adjustImageBudget();
}

void ImageCache::adjustImageBudget() {
    const auto remaining = std::max<qint64>(0, m_budgetMB * 1024LL * 1024 - m_auxBytes);
    const auto thumbs = std::min<qint64>(remaining, std::min(m_budgetMB / 8, 40) * 1024LL * 1024);
    if (m_thumbs.maxCost() != thumbs) m_thumbs.setMaxCost(thumbs);
    m_images.setMaxCost(std::max<qint64>(0, remaining - m_thumbs.totalCost()));
}

std::optional<LoadedImage> ImageCache::get(const QString& path) {
    const auto key = normalizeKey(path);
    if (const auto* hit = m_images.object(key)) {
        if (!hit->stamp.valid() || hit->stamp == FileStamp::read(path)) return *hit;
        // Also revoke stale thumbnail work and notify visible filmstrips in all windows.
        invalidate(path);
    }
    return std::nullopt;
}

void ImageCache::put(const QString& path, const LoadedImage& image) {
    if (!image.ok || image.image.isNull()) return;
    const QString key = normalizeKey(path);
    const auto bytes = image.estimatedBytes();
    if (bytes > m_images.maxCost()) return;
    m_images.remove(key);
    m_images.insert(key, new LoadedImage(image), bytes);
}

void ImageCache::invalidate(const QString& path) {
    const QString key = normalizeKey(path);
    m_images.remove(key);
    m_thumbs.remove(key);
    if (auto flag = m_thumbnailJobs.take(key).canceled) *flag = true;
    emit thumbnailInvalidated(path);
    adjustImageBudget();
    for (const auto& job : std::as_const(m_jobs)) {
        if (normalizeKey(job->path) == key) job->invalidated = true;
    }
    prune();
}

void ImageCache::clear() {
    m_images.clear();
    // Visible loads may still deliver their result, but must not refill a cleared LRU.
    for (const auto& job : std::as_const(m_jobs)) job->cacheResult = false;
    prune();
    emit renderCachesCleared();
}

void ImageCache::prune() {
    for (auto it = m_jobs.begin(); it != m_jobs.end();) {
        auto& job = *it.value();
        job.subscribers.removeIf([&](const Subscriber& s) {
            return !s.current() || (s.preload && (!job.cacheResult || job.invalidated));
        });
        if (job.subscribers.isEmpty()) {
            job.canceled = true;
            it = m_jobs.erase(it);
        } else {
            ++it;
        }
    }
}

void ImageCache::cancelRequests(const Tracker& owner) {
    if (owner) ++(*owner);
    prune();
    pruneThumbnails();
}

void ImageCache::prepareFirstImage(const QString& path, const Tracker& owner) {
    if (!owner || !MediaTypes::isImageKind(MediaTypes::detectKind(path, false)) ||
        m_images.contains(normalizeKey(path))) return;
    subscribe(QDir::cleanPath(QFileInfo(path).absoluteFilePath()), 2560, {owner, owner->load(), true}, true);
}

ImageCache::RequestState ImageCache::requestImage(const QString& path, quint64 token, Tracker owner, int previewMaxDim) {
    if (!owner) owner = m_defaultOwner;
    owner->store(token);
    if (auto cached = get(path)) {
        cached->cacheHit = true;
        prune();
        emit imageReady(path, *cached, token, owner);
        if (cached->needsStage2Upgrade() && owner->load() == token) requestStage2Upgrade(path, token, owner);
        return RequestState::Cached;
    }
    // Join an in-flight neighbor before dropping this window's older subscriptions.
    const auto result = subscribe(path, std::clamp(previewMaxDim, 1024, 3840), {owner, token, false});
    prune();
    return result;
}

void ImageCache::requestStage2Upgrade(const QString& path, quint64 token, Tracker owner) {
    if (!owner || owner->load() != token) return;
    if (auto hit = get(path); hit && !hit->needsStage2Upgrade()) {
        emit imageUpgraded(path, *hit, token, owner);
        return;
    }
    subscribe(path, 0, {owner, token, false});
}

ImageCache::RequestState ImageCache::subscribe(const QString& path, int previewDim, const Subscriber& subscriber,
                                                bool urgent, bool cacheResult) {
    const auto key = normalizeKey(path) + QChar(0) + QString::number(previewDim);
    auto& slot = m_jobs[key];
    if (slot && slot->invalidated) {
        auto stale = m_jobs.take(key);
        stale->canceled = true;
        // Resolve any visible users of the stale generation with a failure.
        finish(key, stale, {});
        return subscribe(path, previewDim, subscriber, urgent, cacheResult);
    }
    const bool fresh = !slot;
    if (fresh) {
        slot = std::make_shared<Job>();
        slot->path = path;
        slot->cacheResult = cacheResult;
        slot->previewDim = previewDim;
    }
    const auto job = slot;
    for (const auto& s : std::as_const(job->subscribers)) {
        if (s.owner == subscriber.owner && s.token == subscriber.token && (!s.preload || subscriber.preload))
            return RequestState::Joined;
    }
    job->subscribers.append(subscriber);
    const bool promote = (!subscriber.preload || urgent) && !job->foreground;
    if (promote) job->foreground = true;
    if (fresh || promote) schedule(key, job);
    return fresh ? RequestState::Started : RequestState::Joined;
}

void ImageCache::schedule(const QString& key, const JobPtr& job) {
    auto& pool = job->foreground ? m_foregroundPool : m_backgroundPool;
    const int priority = job->foreground ? (job->previewDim ? 3 : 2) : 0;
    pool.start([this, key, job]() {
        // Promotion can enqueue a second runner. Only one actually decodes.
        if (job->canceled || job->started.exchange(true)) return;
        const auto version = FileStamp::read(job->path);
        LoadedImage image = job->previewDim
            ? ImageLoader::loadFastFirstStage(job->path, job->previewDim, &job->canceled)
            : ImageLoader::load(job->path, &job->canceled);
        if (job->canceled) return;
        image.stamp = version;
        if (image.ok && (!version.valid() || version != FileStamp::read(job->path))) {
            image.ok = false;
            image.errorMessage = QStringLiteral("读取期间文件发生变化，请重新打开。");
        }
        QMetaObject::invokeMethod(this, [this, key, job, image = std::move(image)]() mutable {
            if (!job->canceled) finish(key, job, std::move(image));
        }, Qt::QueuedConnection);
    }, priority);
}

void ImageCache::finish(const QString& key, const JobPtr& job, LoadedImage image) {
    if (m_jobs.value(key) == job) m_jobs.remove(key);
    if (job->invalidated) {
        image.ok = false;
        image.errorMessage = QStringLiteral("文件已被修改，请重新打开。");
    }
    if (!std::any_of(job->subscribers.cbegin(), job->subscribers.cend(),
                     [](const Subscriber& s) { return s.current(); })) return;

    if (image.ok && job->cacheResult) put(job->path, image);
    for (const auto& s : std::as_const(job->subscribers)) {
        if (s.preload || !s.current()) continue;
        if (job->previewDim) {
            emit imageReady(job->path, image, s.token, s.owner);
            if (image.ok && image.needsStage2Upgrade() && s.current()) {
                if (job->cacheResult) requestStage2Upgrade(job->path, s.token, s.owner);
                else subscribe(job->path, 0, s, true, false);
            }
        } else {
            emit imageUpgraded(job->path, image, s.token, s.owner);
        }
    }
}

void ImageCache::preloadNeighbors(const QVector<MediaEntry>& entries, int index, int radius, int direction, Tracker owner) {
    if (!owner) owner = m_defaultOwner;
    if (index < 0 || index >= entries.size() || radius < 1) return;
    const int dir = direction < 0 ? -1 : 1;
    for (auto& job : m_jobs) {
        job->subscribers.removeIf([&](const Subscriber& s) { return s.preload && s.owner == owner; });
    }
    // Keep at most two neighbors in each direction. Never predecode whole animations.
    if (m_images.maxCost() < 8LL * 1024 * 1024) { prune(); return; }
    if (m_images.maxCost() <= 128LL * 1024 * 1024) radius = 1;
    for (int delta : {dir, dir * 2, -dir, -dir * 2}) {
        int i = index + delta;
        if (std::abs(delta) > radius || i < 0 || i >= entries.size()) continue;
        const auto& entry = entries.at(i);
        if (!MediaTypes::isImageKind(entry.kind) || m_images.contains(normalizeKey(entry.filePath))) continue;
        subscribe(entry.filePath, 2560, {owner, owner->load(), true});
    }
    prune();
}

std::optional<QImage> ImageCache::getThumbnail(const QString& path) {
    const auto key = normalizeKey(path);
    if (const auto* hit = m_thumbs.object(key)) {
        if (hit->stamp == FileStamp::read(path)) return hit->image;
        m_thumbs.remove(key);
        adjustImageBudget();
        emit thumbnailInvalidated(path);
    }
    return std::nullopt;
}

void ImageCache::requestThumbnail(const QString& path, const QSize& size) {
    subscribeThumbnail(path, size, m_defaultThumbOwner);
}

void ImageCache::requestVisibleThumbnails(const QStringList& paths, const QSize& size, const Tracker& owner) {
    if (!owner) return;
    ++(*owner);
    for (const auto& path : paths) subscribeThumbnail(path, size, owner);
    // Attach this viewport before dropping its old requests so overlaps keep decoding.
    pruneThumbnails();
}

void ImageCache::pruneThumbnails() {
    for (auto it = m_thumbnailJobs.begin(); it != m_thumbnailJobs.end();) {
        it->subscribers.removeIf([](const Subscriber& s) { return !s.current(); });
        if (it->subscribers.isEmpty()) {
            *it->canceled = true;
            it = m_thumbnailJobs.erase(it);
        } else ++it;
    }
}

void ImageCache::subscribeThumbnail(const QString& path, const QSize& size, const Tracker& owner) {
    if (auto cached = getThumbnail(path)) {
        emit thumbnailReady(path, *cached);
        return;
    }
    const QString key = normalizeKey(path);
    auto& job = m_thumbnailJobs[key];
    for (const auto& s : std::as_const(job.subscribers)) if (s.owner == owner && s.current()) return;
    job.subscribers.append({owner, owner->load(), false});
    if (job.canceled) return;
    const auto canceled = job.canceled = std::make_shared<std::atomic_bool>(false);
    m_backgroundPool.start([this, path, key, size, canceled]() {
        if (*canceled) return;
        const FileStamp version = FileStamp::read(path);
        auto thumb = ImageLoader::loadThumbnail(path, size);
        if (*canceled) return;
        if (version != FileStamp::read(path)) thumb = {};
        QMetaObject::invokeMethod(this, [this, path, key, thumb, version, canceled]() {
            if (*canceled) return;
            m_thumbnailJobs.remove(key);
            if (thumb.isNull()) return;
            m_thumbs.insert(key, new Thumbnail{thumb, version}, thumb.sizeInBytes());
            adjustImageBudget();
            emit thumbnailReady(path, thumb);
        }, Qt::QueuedConnection);
    }, 1);
}

void ImageCache::clearThumbnails() {
    for (const auto& job : std::as_const(m_thumbnailJobs)) *job.canceled = true;
    m_thumbnailJobs.clear();
    m_thumbs.clear();
    adjustImageBudget();
    emit thumbnailsCleared();
}

} // namespace iris
