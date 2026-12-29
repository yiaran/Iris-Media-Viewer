#pragma once

#include "core/MediaListModel.h"

#include <QWidget>

class QComboBox;
class QLabel;
class QLineEdit;
class QListView;

namespace iris {

class PlaylistPanel : public QWidget {
    Q_OBJECT

public:
    explicit PlaylistPanel(MediaListModel* files, QWidget* parent = nullptr);

    void setActiveIndex(int index);
    PlaylistFilter& filter() { return m_filter; }
    const PlaylistFilter& filter() const { return m_filter; }
    MediaFilter activeFilter() const;

signals:
    void fileSelected(const QString& filePath);
    void filterChanged(iris::MediaFilter filter);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void rebuildVisibleList();

    QComboBox* m_filterCombo = nullptr;
    QLineEdit* m_searchEdit = nullptr;
    QLabel* m_countLabel = nullptr;
    QListView* m_list = nullptr;

    PlaylistFilter m_filter;
    int m_activeIndex = -1;
};

} // namespace iris
