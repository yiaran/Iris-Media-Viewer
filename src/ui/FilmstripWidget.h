#pragma once

#include "core/MediaTypes.h"

#include <QHash>
#include <QIcon>
#include <QVector>
#include <QWidget>

class QListWidget;

namespace iris {

class ImageCache;

class FilmstripWidget : public QWidget {
    Q_OBJECT

public:
    explicit FilmstripWidget(ImageCache* cache, QWidget* parent = nullptr);

    void setEntries(const QVector<MediaEntry>& entries, int activeIndex);
    void setActiveIndex(int index);
    void refreshEntryThumbnail(const QString& filePath);

signals:
    void entryActivated(int index);

protected:
    void showEvent(QShowEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void requestVisibleThumbnails();
    QIcon makePlaceholderIcon(MediaKind kind) const;
    QIcon makeThumbIcon(const QImage& img) const;

    ImageCache* m_cache = nullptr;
    QListWidget* m_list = nullptr;
    QVector<MediaEntry> m_entries;
    QHash<QString, int> m_pathToRow;
    bool m_suppressSelection = false;
};

} // namespace iris
