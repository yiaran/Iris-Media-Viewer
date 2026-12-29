#include "ui/PlaylistPanel.h"

#include <QComboBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QVBoxLayout>

namespace iris {

PlaylistPanel::PlaylistPanel(MediaListModel* files, QWidget* parent)
    : QWidget(parent), m_filter(files, this) {
    setProperty("sidePanel", true);

    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(10, 10, 10, 10);
    lay->setSpacing(8);

    auto* header = new QLabel(QStringLiteral("文件列表"), this);
    header->setProperty("heading", true);
    lay->addWidget(header);

    auto* filterRow = new QHBoxLayout();
    filterRow->setSpacing(6);
    m_filterCombo = new QComboBox(this);
    m_filterCombo->setFocusPolicy(Qt::TabFocus);
    m_filterCombo->addItem(QStringLiteral("全部媒体"), static_cast<int>(MediaFilter::All));
    m_filterCombo->addItem(QStringLiteral("仅图片"), static_cast<int>(MediaFilter::ImagesOnly));
    m_filterCombo->addItem(QStringLiteral("仅视频"), static_cast<int>(MediaFilter::VideosOnly));
    m_filterCombo->addItem(QStringLiteral("仅音频"), static_cast<int>(MediaFilter::AudioOnly));
    m_countLabel = new QLabel(QStringLiteral("0 项"), this);
    m_countLabel->setProperty("muted", true);
    filterRow->addWidget(m_filterCombo, 1);
    filterRow->addWidget(m_countLabel);
    lay->addLayout(filterRow);

    m_searchEdit = new QLineEdit(this);
    m_searchEdit->setPlaceholderText(QStringLiteral("筛选文件名..."));
    m_searchEdit->setClearButtonEnabled(true);
    lay->addWidget(m_searchEdit);

    m_list = new QListView(this);
    m_list->setObjectName(QStringLiteral("playlistList"));
    m_list->setModel(&m_filter);
    m_list->setTextElideMode(Qt::ElideMiddle);
    m_list->setUniformItemSizes(true);
    m_list->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_list->setAlternatingRowColors(false);
    lay->addWidget(m_list, 1);

    connect(m_filterCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() {
        rebuildVisibleList();
        emit filterChanged(activeFilter());
    });
    connect(m_searchEdit, &QLineEdit::textChanged, this, [this]() {
        rebuildVisibleList();
        emit filterChanged(activeFilter());
    });
    connect(m_list, &QListView::clicked, this, [this](const QModelIndex& idx) {
        if (idx.isValid()) emit fileSelected(idx.data(Qt::UserRole).toString());
    });
    connect(files, &QAbstractItemModel::modelReset, this, &PlaylistPanel::rebuildVisibleList);
    connect(files, &QAbstractItemModel::rowsRemoved, this, &PlaylistPanel::rebuildVisibleList);
    connect(files, &QAbstractItemModel::dataChanged, this, &PlaylistPanel::rebuildVisibleList);
    rebuildVisibleList();
    m_list->installEventFilter(this);
}

bool PlaylistPanel::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_list && event->type() == QEvent::KeyPress) {
        auto* ke = static_cast<QKeyEvent*>(event);
        if (ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) {
            if (auto idx = m_list->currentIndex(); idx.isValid()) {
                emit fileSelected(idx.data(Qt::UserRole).toString());
                return true;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

MediaFilter PlaylistPanel::activeFilter() const {
    return static_cast<MediaFilter>(m_filterCombo->currentData().toInt());
}

void PlaylistPanel::setActiveIndex(int row) {
    m_activeIndex = row;
    const auto idx = m_filter.index(m_filter.visibleRow(row), 0);
    m_list->setCurrentIndex(idx);
    if (idx.isValid()) m_list->scrollTo(idx, QAbstractItemView::EnsureVisible);
    else m_list->clearSelection();
}

void PlaylistPanel::rebuildVisibleList() {
    m_filter.apply(activeFilter(), m_searchEdit->text().trimmed());
    m_countLabel->setText(QStringLiteral("%1 项").arg(m_filter.rowCount()));
    setActiveIndex(m_activeIndex);
}

} // namespace iris
