#pragma once

#include "core/MediaTypes.h"

#include <QVector>
#include <QWidget>

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;

namespace iris {

class PlaylistPanel : public QWidget {
    Q_OBJECT

public:
    explicit PlaylistPanel(QWidget* parent = nullptr);

    void setEntries(const QVector<MediaEntry>& allEntries, const QString& activePath);
    void setActivePath(const QString& activePath);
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
    QListWidget* m_list = nullptr;

    QVector<MediaEntry> m_allEntries;
    QString m_activePath;
    bool m_suppress = false;
};

} // namespace iris
