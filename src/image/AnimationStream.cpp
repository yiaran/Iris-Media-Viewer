#include "image/AnimationStream.h"
#include "image/ImageCache.h"

#include "image/WicImageDecoder.h"
#include <QImageReader>
#include <QPainter>
#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <utility>

namespace iris {

struct AnimationStream::Session {
    QString path;
    FileStamp stamp;
    bool wic = false;
    std::atomic_bool canceled = false;
    std::mutex mutex;
    std::condition_variable wake;
    int wanted = -1;
};

AnimationStream::AnimationStream(QObject* parent) : QObject(parent) {
    m_pool.setMaxThreadCount(1);
    m_pool.setExpiryTimeout(1000);
}

AnimationStream::~AnimationStream() {
    stop();
    m_pool.waitForDone();
}

void AnimationStream::setSharedCache(ImageCache* cache) {
    if (m_cache == cache) return;
    if (m_cache) {
        m_cache->account(this, 0);
        disconnect(m_cache, nullptr, this, nullptr);
    }
    m_cache = cache;
    if (cache) {
        connect(cache, &ImageCache::budgetChanged, this, &AnimationStream::rebalance);
        connect(cache, &ImageCache::renderCachesCleared, this, [this] {
            m_history.clear();
            m_next = {};
            m_nextIndex = -1;
            m_dropPrefetch = m_fetching >= 0;
            rebalance();
        });
    }
    rebalance();
}

void AnimationStream::rebalance() {
    qint64 space = m_historyLimit;
    if (m_cache) {
        const auto available = m_cache->availableFor(this);
        if (m_next.pixels.sizeInBytes() > available) {
            m_next = {};
            m_nextIndex = -1;
        }
        space = std::min(space, available - m_next.pixels.sizeInBytes());
    }
    m_history.setMaxCost(space);
    if (m_cache) m_cache->account(this, m_history.totalCost() + m_next.pixels.sizeInBytes());
}

void AnimationStream::start(const LoadedImage& first, qint64 historyBytes) {
    stop();
    if (!first.animated || first.totalFrameCount <= 1 || first.image.isNull()) return;
    m_count = first.totalFrameCount;
    m_first = {first.image, first.firstDelayMs};
    m_current = m_first;
    m_historyLimit = std::clamp<qint64>(historyBytes, 0, 64LL * 1024 * 1024);
    rebalance();
    m_session = std::make_shared<Session>();
    m_session->path = first.filePath;
    m_session->stamp = first.stamp;
    m_session->wic = first.wic;
    m_pool.start([this, session = m_session]() { decode(session); });
    pump();
}

void AnimationStream::stop() {
    if (m_session) {
        {
            std::lock_guard guard(m_session->mutex);
            m_session->canceled = true;
        }
        m_session->wake.notify_one();
        m_session.reset();
        m_pool.clear();
    }
    m_history.clear();
    if (m_cache) m_cache->account(this, 0);
    m_first = m_current = m_next = {};
    m_count = m_index = 0;
    m_requested = m_fetching = m_nextIndex = -1;
}

void AnimationStream::request(int index) {
    if (!m_session || index < 0 || index >= m_count) return;
    m_requested = index;
    pump();
}

void AnimationStream::fetch(int index) {
    // Only one frame can be queued back to the GUI at once, even if it is stalled.
    if (m_fetching != -1) return;
    m_fetching = index;
    m_dropPrefetch = false;
    {
        std::lock_guard guard(m_session->mutex);
        m_session->wanted = index;
    }
    m_session->wake.notify_one();
}

void AnimationStream::pump() {
    if (!m_session) return;
    if (m_requested >= 0) {
        Frame ready;
        if (m_requested == 0) ready = m_first;
        else if (m_requested == m_index) ready = m_current;
        else if (m_requested == m_nextIndex) ready = m_next;
        else if (const auto* hit = m_history.object(m_requested)) ready = *hit;
        else {
            fetch(m_requested);
            return;
        }
        m_next = {};
        m_nextIndex = -1;
        m_history.remove(m_requested);
        rebalance();
        if (m_index != 0 && m_index != m_requested) {
            m_history.insert(m_index, new Frame(m_current), std::max<qsizetype>(256, m_current.pixels.sizeInBytes()));
        }
        if (m_cache) m_cache->account(this, m_history.totalCost());
        m_index = m_requested;
        m_requested = -1;
        m_current = ready;
        emit frameChanged(ready.pixels, m_index, m_count);
        if (!m_session || m_requested >= 0) return;
    }
    const int ahead = (m_index + 1) % m_count;
    if (ahead != 0 && ahead != m_nextIndex && !m_history.contains(ahead) &&
        (!m_cache || m_current.pixels.sizeInBytes() <= m_cache->availableFor(this))) fetch(ahead);
}

void AnimationStream::decode(const std::shared_ptr<Session>& session) {
    std::unique_ptr<QImageReader> reader;
    QImage canvas;
    int cursor = -1;
    for (;;) {
        int target;
        {
            std::unique_lock lock(session->mutex);
            session->wake.wait(lock, [&]() { return session->canceled || session->wanted >= 0; });
            if (session->canceled) return;
            target = session->wanted;
            session->wanted = -1;
        }
        Frame result;
        if (cursor >= target) {
            reader.reset();
            canvas = {};
            cursor = -1;
        }
        if (session->stamp.valid() && FileStamp::read(session->path) != session->stamp) {
            QMetaObject::invokeMethod(this, [this, session]() {
                if (session != m_session) return;
                m_fetching = m_requested = -1;
                m_session.reset();
                emit failed(QStringLiteral("动图文件已改变，请重新打开。"));
            }, Qt::QueuedConnection);
            return;
        }
        if (!session->wic && !reader) {
            reader = std::make_unique<QImageReader>(session->path);
            reader->setAutoTransform(true);
        }
        // Seeking backwards on sequential formats replays without retaining intermediate frames.
        while (cursor < target && !session->canceled) {
            ++cursor;
            if (reader) {
                result.pixels = reader->read();
                result.delay = std::max(20, reader->nextImageDelay());
            } else {
                const auto f = WicImageDecoder::decode(session->path, 0, cursor);
                if (!f.ok) { result = {}; break; }
                if (canvas.isNull() || (f.image.size() == canvas.size() && f.offset.isNull())) canvas = f.image;
                else {
                    QPainter painter(&canvas);
                    painter.drawImage(f.offset, f.image);
                }
                result = {canvas, f.delayMs};
            }
            if (result.pixels.isNull()) break;
        }
        if (session->canceled) return;
        if (!result.pixels.isNull() && result.pixels.format() != QImage::Format_RGB32) {
            result.pixels.convertTo(QImage::Format_ARGB32_Premultiplied);
        }
        QMetaObject::invokeMethod(this, [this, session, target, result = std::move(result)]() {
            if (session != m_session) return;
            m_fetching = -1;
            if (result.pixels.isNull()) {
                m_requested = -1;
                emit failed(QStringLiteral("动图帧解码失败。"));
                return;
            }
            if (m_requested < 0 && (m_dropPrefetch ||
                (m_cache && result.pixels.sizeInBytes() > m_cache->availableFor(this)))) return;
            m_next = result;
            m_nextIndex = target;
            if (m_requested != target) rebalance();
            pump();
        }, Qt::QueuedConnection);
    }
}

} // namespace iris
