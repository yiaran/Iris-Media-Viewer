#pragma once

#include "image/ImageCache.h"
#include <QPointer>

#include <QHash>
#include <QIcon>
#include <QTimer>
#include <QWidget>

class QListView;

namespace iris {

class MediaListModel;
class PlaylistFilter;

class FilmstripWidget : public QWidget {
    Q_OBJECT

public:
    explicit FilmstripWidget(ImageCache* cache, MediaListModel* files, QWidget* parent = nullptr);

    ~FilmstripWidget() override;
    void setActiveIndex(int index);
    void setFilter(PlaylistFilter* filter);
    void setCompact(bool compact);
    void refreshEntryThumbnail(const QString& filePath);

signals:
    void entryActivated(int index);

protected:
    void hideEvent(QHideEvent* event) override;
    void showEvent(QShowEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    friend class MainWindowTest;
    int sourceRow(int row) const;
    int visibleRow(int row) const;
    void requestVisibleThumbnails();
    QIcon iconAt(int row);
    QIcon makePlaceholderIcon(MediaKind kind) const;
    QIcon makeThumbIcon(const QImage& img) const;

    QPointer<ImageCache> m_cache;
    ImageCache::Tracker m_requests = std::make_shared<std::atomic<quint64>>(0);
    QListView* m_list = nullptr;
    MediaListModel* m_files;
    QPointer<PlaylistFilter> m_filter;
    QTimer m_refresh;
    QHash<MediaKind, QIcon> m_placeholders;
    QHash<int, QIcon> m_icons;
    int m_firstRow = 0;
    int m_lastRow = -1;
    int m_activeIndex = -1;
};

} // namespace iris
