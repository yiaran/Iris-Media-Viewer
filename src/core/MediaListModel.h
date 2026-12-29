#pragma once

#include "core/FolderScanner.h"

#include <QAbstractListModel>
#include <QSortFilterProxyModel>

namespace iris {

// One directory snapshot and path index shared by navigation and both list views.
class MediaListModel final : public QAbstractListModel {
public:
    using QAbstractListModel::QAbstractListModel;
    enum { FileNameRole = Qt::UserRole + 1 };
    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    const QVector<MediaEntry>& entries() const { return m_entries; }
    void resetDirectory(const QVector<MediaEntry>& entries = {}, const PathIndex& paths = {});
    void removeEntry(int row);
    void renameEntry(int row, const QString& path);
    int rowForPath(const QString& path) const;

private:
    QVector<MediaEntry> m_entries;
    PathIndex m_rows;
};

class PlaylistFilter final : public QSortFilterProxyModel {
public:
    explicit PlaylistFilter(MediaListModel* files, QObject* parent);
    void apply(MediaFilter type, const QString& query);
    bool active() const { return m_type != MediaFilter::All || !m_query.isEmpty(); }
    int visibleRow(int sourceRow) const;
    int sourceRow(int visibleRow) const;
    QVariant data(const QModelIndex& index, int role) const override;

protected:
    bool filterAcceptsRow(int row, const QModelIndex&) const override;

private:
    MediaListModel* m_files;
    MediaFilter m_type = MediaFilter::All;
    QString m_query;
};

} // namespace iris
