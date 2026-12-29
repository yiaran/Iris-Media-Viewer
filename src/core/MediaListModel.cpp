#include "core/MediaListModel.h"

#include <QDir>
#include <QFileInfo>

namespace iris {

int MediaListModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : int(m_entries.size());
}

QVariant MediaListModel::data(const QModelIndex& idx, int role) const {
    if (!idx.isValid() || idx.row() >= m_entries.size()) return {};
    const auto& e = m_entries.at(idx.row());
    if (role == Qt::DisplayRole || role == Qt::ToolTipRole || role == FileNameRole) return e.fileName;
    if (role == Qt::UserRole) return e.filePath;
    return {};
}

void MediaListModel::resetDirectory(const QVector<MediaEntry>& entries, const PathIndex& paths) {
    beginResetModel();
    m_entries = entries;
    m_rows = paths;
    if (m_rows.isEmpty()) {
        m_rows.reserve(entries.size());
        for (int i = 0; i < entries.size(); ++i) m_rows.insert(entries.at(i).filePath.toLower(), i);
    }
    endResetModel();
}

int MediaListModel::rowForPath(const QString& path) const {
    return path.isEmpty() ? -1 : m_rows.value(QDir::cleanPath(path).toLower(), -1);
}

void MediaListModel::removeEntry(int row) {
    if (row < 0 || row >= m_entries.size()) return;
    beginRemoveRows({}, row, row);
    m_rows.remove(m_entries.at(row).filePath.toLower());
    m_entries.removeAt(row);
    for (auto it = m_rows.begin(); it != m_rows.end(); ++it) {
        if (it.value() > row) --it.value();
    }
    endRemoveRows();
}

void MediaListModel::renameEntry(int row, const QString& path) {
    if (row < 0 || row >= m_entries.size()) return;
    m_rows.remove(m_entries.at(row).filePath.toLower());
    m_entries[row] = FolderScanner::makeEntry(path);
    m_rows.insert(path.toLower(), row);
    emit dataChanged(index(row), index(row));
}

PlaylistFilter::PlaylistFilter(MediaListModel* files, QObject* parent)
    : QSortFilterProxyModel(parent), m_files(files) {
    setSourceModel(files);
}

void PlaylistFilter::apply(MediaFilter type, const QString& query) {
    if (m_type == type && m_query == query) return;
    beginFilterChange();
    m_type = type;
    m_query = query;
    endFilterChange(Direction::Rows);
}

bool PlaylistFilter::filterAcceptsRow(int row, const QModelIndex&) const {
    const auto& e = m_files->entries().at(row);
    return MediaTypes::matchesFilter(e.kind, m_type)
        && (m_query.isEmpty() || e.fileName.contains(m_query, Qt::CaseInsensitive));
}

int PlaylistFilter::visibleRow(int sourceRow) const {
    return mapFromSource(m_files->index(sourceRow)).row();
}

int PlaylistFilter::sourceRow(int visibleRow) const {
    return mapToSource(index(visibleRow, 0)).row();
}

QVariant PlaylistFilter::data(const QModelIndex& idx, int role) const {
    if (idx.isValid() && (role == Qt::DisplayRole || role == Qt::ToolTipRole)) {
        const int row = mapToSource(idx).row();
        if (row < 0) return {};
        const auto& e = m_files->entries().at(row);
        if (role == Qt::DisplayRole) return QStringLiteral("[%1] ").arg(MediaTypes::mediaKindLabel(e.kind)) + e.fileName;
        return QStringLiteral("%1\n大小：%2").arg(e.filePath, MediaTypes::formatFileSize(e.fileSize));
    }
    return QSortFilterProxyModel::data(idx, role);
}

} // namespace iris
