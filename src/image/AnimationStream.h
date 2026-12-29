#pragma once

#include "image/ImageLoader.h"

#include <QCache>
#include <QObject>
#include <QPointer>
#include <QThreadPool>
#include <memory>

namespace iris {
class ImageCache;

// One sequential decoder per playing animation. The GUI retains the first,
// displayed and next frame plus a small, byte-limited history for back-stepping.
class AnimationStream final : public QObject {
    Q_OBJECT
public:
    explicit AnimationStream(QObject* parent = nullptr);
    ~AnimationStream() override;
    void setSharedCache(ImageCache* cache);
    void start(const LoadedImage& first, qint64 historyBytes);
    void stop();
    void request(int index);
    void cancelStep() { m_requested = -1; }
    int count() const { return m_count; }
    int index() const { return m_index; }
    int delayMs() const { return m_current.delay; }
    QImage current() const { return m_current.pixels; }
    qint64 historyBytes() const { return m_history.totalCost(); }

signals:
    void frameChanged(const QImage& image, int index, int total);
    void failed(const QString& error);

private:
    struct Frame {
        QImage pixels;
        int delay = 100;
    };
    struct Session;
    void decode(const std::shared_ptr<Session>& session);
    void pump();
    void fetch(int index);
    std::shared_ptr<Session> m_session;
    QThreadPool m_pool;
    QCache<int, Frame> m_history;
    QPointer<ImageCache> m_cache;
    qint64 m_historyLimit = 0;
    void rebalance();
    Frame m_first, m_current, m_next;
    int m_count = 0;
    int m_index = 0;
    int m_nextIndex = -1;
    int m_requested = -1;
    int m_fetching = -1;
    bool m_dropPrefetch = false;
};

} // namespace iris
