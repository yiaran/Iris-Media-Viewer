#include "ui/PlaylistPanel.h"

#include <QComboBox>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QVBoxLayout>

namespace iris {

PlaylistPanel::PlaylistPanel(QWidget* parent)
    : QWidget(parent) {
    setProperty("sidePanel", true);
    setMinimumWidth(265);
    setMaximumWidth(340);

    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(10, 10, 10, 10);
    lay->setSpacing(8);

    auto* header = new QLabel(QStringLiteral("同目录播放列表"), this);
    header->setProperty("heading", true);
    lay->addWidget(header);

    auto* filterRow = new QHBoxLayout();
    filterRow->setSpacing(6);
    m_filterCombo = new QComboBox(this);
    m_filterCombo->setFocusPolicy(Qt::NoFocus);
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

    m_list = new QListWidget(this);
    m_list->setAlternatingRowColors(false);
    lay->addWidget(m_list, 1);

    connect(m_filterCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() {
        rebuildVisibleList();
        emit filterChanged(activeFilter());
    });
    connect(m_searchEdit, &QLineEdit::textChanged, this, [this]() {
        rebuildVisibleList();
    });
    connect(m_list, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (!m_suppress && item) {
            emit fileSelected(item->data(Qt::UserRole).toString());
        }
    });
    m_list->installEventFilter(this);
}

bool PlaylistPanel::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_list && event->type() == QEvent::KeyPress) {
        auto* ke = static_cast<QKeyEvent*>(event);
        if (ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) {
            if (auto* item = m_list->currentItem(); !m_suppress && item) {
                emit fileSelected(item->data(Qt::UserRole).toString());
                return true;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

MediaFilter PlaylistPanel::activeFilter() const {
    return static_cast<MediaFilter>(m_filterCombo->currentData().toInt());
}

void PlaylistPanel::setEntries(const QVector<MediaEntry>& allEntries, const QString& activePath) {
    m_allEntries = allEntries;
    m_activePath = QDir::cleanPath(QFileInfo(activePath).absoluteFilePath()).toLower();
    rebuildVisibleList();
}

void PlaylistPanel::setActivePath(const QString& activePath) {
    m_activePath = QDir::cleanPath(QFileInfo(activePath).absoluteFilePath()).toLower();
    m_suppress = true;
    for (int i = 0; i < m_list->count(); ++i) {
        auto* item = m_list->item(i);
        const QString p = QDir::cleanPath(QFileInfo(item->data(Qt::UserRole).toString()).absoluteFilePath()).toLower();
        if (p == m_activePath) {
            m_list->setCurrentRow(i);
            m_list->scrollToItem(item, QAbstractItemView::EnsureVisible);
            break;
        }
    }
    m_suppress = false;
}

void PlaylistPanel::rebuildVisibleList() {
    m_suppress = true;
    m_list->clear();

    const MediaFilter filter = activeFilter();
    const QString query = m_searchEdit->text().trimmed();
    int activeRow = -1;

    for (const MediaEntry& e : m_allEntries) {
        if (!MediaTypes::matchesFilter(e.kind, filter)) {
            continue;
        }
        if (!query.isEmpty() && !e.fileName.contains(query, Qt::CaseInsensitive)) {
            continue;
        }

        const QString badge = QStringLiteral("[%1] ").arg(MediaTypes::mediaKindLabel(e.kind));
        auto* item = new QListWidgetItem(badge + e.fileName);
        item->setData(Qt::UserRole, e.filePath);
        item->setToolTip(QStringLiteral("%1\n大小：%2")
                             .arg(e.filePath, MediaTypes::formatFileSize(e.fileSize)));
        m_list->addItem(item);

        const QString norm = QDir::cleanPath(QFileInfo(e.filePath).absoluteFilePath()).toLower();
        if (!m_activePath.isEmpty() && norm == m_activePath) {
            activeRow = m_list->count() - 1;
        }
    }

    m_countLabel->setText(QStringLiteral("%1 项").arg(m_list->count()));
    if (activeRow >= 0) {
        m_list->setCurrentRow(activeRow);
        m_list->scrollToItem(m_list->item(activeRow), QAbstractItemView::EnsureVisible);
    }
    m_suppress = false;
}

} // namespace iris
