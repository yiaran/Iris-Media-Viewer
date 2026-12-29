#include "ui/FilmstripWidget.h"

#include "image/ImageCache.h"
#include "ui/ThemeManager.h"

#include "core/MediaListModel.h"

#include <functional>
#include <QEvent>
#include <QFontMetrics>
#include <QListView>
#include <QKeyEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QScrollBar>
#include <QShowEvent>
#include <QStyledItemDelegate>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>

namespace iris {

namespace {

constexpr QSize kThumbSize(86, 54);
constexpr QSize kItemSize(104, 90);
constexpr QSize kGridSize(106, 92);

class FilmstripItemDelegate : public QStyledItemDelegate {
public:
    FilmstripItemDelegate(QObject* parent, std::function<QIcon(int)> iconAt)
        : QStyledItemDelegate(parent), m_iconAt(std::move(iconAt)) {}

    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override {
        return kItemSize;
    }

    void paint(QPainter* painter,
               const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->setRenderHint(QPainter::SmoothPixmapTransform, true);

        const bool isDark = ThemeManager::instance().isDarkActive();
        const bool selected = (option.state & QStyle::State_Selected) != 0;
        const bool hovered = (option.state & QStyle::State_MouseOver) != 0;

        // 1. Card background & selection/hover border
        const QRectF cardRect = QRectF(option.rect).adjusted(3.0, 3.0, -3.0, -3.0);
        if (selected) {
            painter->setBrush(isDark ? QColor(37, 99, 235, 68) : QColor(37, 99, 235, 32));
            painter->setPen(QPen(isDark ? QColor(59, 130, 246) : QColor(37, 99, 235), 2.0));
            painter->drawRoundedRect(cardRect.adjusted(0.5, 0.5, -0.5, -0.5), 8.0, 8.0);
        } else if (hovered) {
            painter->setBrush(isDark ? QColor(36, 41, 54) : QColor(232, 238, 248));
            painter->setPen(QPen(isDark ? QColor(62, 72, 94) : QColor(148, 163, 184), 1.0));
            painter->drawRoundedRect(cardRect.adjusted(0.5, 0.5, -0.5, -0.5), 8.0, 8.0);
        }

        // 2. Strictly top-allocated thumbnail rectangle (never overlaps text!)
        const qreal thumbX = cardRect.left() + (cardRect.width() - kThumbSize.width()) * 0.5;
        const qreal thumbY = cardRect.top() + 5.0;
        const QRectF thumbRect(thumbX, thumbY, kThumbSize.width(), kThumbSize.height());

        const QIcon icon = m_iconAt(index.row());
        if (!icon.isNull()) {
            const qreal dpr = option.widget ? std::max<qreal>(1.0, option.widget->devicePixelRatioF()) : 1.0;
            const QPixmap pm = icon.pixmap(kThumbSize, dpr);
            if (!pm.isNull()) {
                painter->drawPixmap(thumbRect.toRect(), pm);
            }
        }

        // 3. Strictly disjoint bottom filename zone with 4px vertical gap
        const qreal textTop = thumbRect.bottom() + 4.0;
        const QRectF textRect(cardRect.left() + 4.0,
                              textTop,
                              cardRect.width() - 8.0,
                              std::max(14.0, cardRect.bottom() - textTop - 3.0));

        if (option.rect.height() < kGridSize.height()) {
            painter->restore();
            return;
        }
        QFont font = option.font;
        font.setPixelSize(11);
        font.setWeight(selected ? QFont::DemiBold : QFont::Normal);
        painter->setFont(font);

        QColor textColor;
        if (selected) {
            textColor = isDark ? QColor(255, 255, 255) : QColor(30, 58, 138);
        } else {
            textColor = isDark ? QColor(214, 220, 232) : QColor(51, 65, 85);
        }
        painter->setPen(textColor);

        const QString rawText = index.data(MediaListModel::FileNameRole).toString();
        const QFontMetrics fm(font);
        const QString elided = fm.elidedText(rawText, Qt::ElideMiddle, static_cast<int>(textRect.width()));
        painter->drawText(textRect, Qt::AlignHCenter | Qt::AlignVCenter | Qt::TextSingleLine, elided);

        painter->restore();
    }

private:
    std::function<QIcon(int)> m_iconAt;
};

} // namespace

FilmstripWidget::FilmstripWidget(ImageCache* cache, MediaListModel* files, QWidget* parent)
    : QWidget(parent)
    , m_cache(cache), m_files(files) {
    setProperty("bottomPanel", true);
    setFixedHeight(114);

    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(6, 4, 6, 4);
    lay->setSpacing(0);

    m_list = new QListView(this);
    m_list->setObjectName(QStringLiteral("filmstripList"));
    m_list->setFocusPolicy(Qt::TabFocus);
    m_list->installEventFilter(this);
    m_list->setViewMode(QListView::IconMode);
    m_list->setFlow(QListView::LeftToRight);
    m_list->setWrapping(false);
    m_list->setResizeMode(QListView::Adjust);
    m_list->setMovement(QListView::Static);
    m_list->setIconSize(kThumbSize);
    m_list->setGridSize(kGridSize);
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_list->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_list->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_list->setUniformItemSizes(true);
    m_list->setSpacing(2);
    m_list->setMouseTracking(true);
    m_list->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_list->setModel(m_files);
    m_list->setItemDelegate(new FilmstripItemDelegate(m_list, [this](int row) { return iconAt(row); }));
    m_list->viewport()->installEventFilter(this);

    lay->addWidget(m_list);

    m_refresh.setSingleShot(true);
    m_refresh.setInterval(12);
    connect(&m_refresh, &QTimer::timeout, this, &FilmstripWidget::requestVisibleThumbnails);
    const auto invalidate = [this] {
        m_icons.clear();
        m_firstRow = 0;
        m_lastRow = -1;
        if (isVisible()) m_refresh.start();
    };
    connect(m_files, &QAbstractItemModel::modelReset, this, invalidate);
    connect(m_files, &QAbstractItemModel::rowsRemoved, this, invalidate);
    connect(m_files, &QAbstractItemModel::dataChanged, this, invalidate);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this](bool) {
        m_placeholders.clear();
        m_list->viewport()->update();
    });
    connect(m_list, &QListView::clicked, this, [this](const QModelIndex& idx) {
        const int row = sourceRow(idx.row());
        if (row >= 0 && row != m_activeIndex) emit entryActivated(row);
    });
    connect(m_list->horizontalScrollBar(), &QScrollBar::valueChanged, this, [this] {
        if (isVisible() && !m_refresh.isActive()) m_refresh.start();
    });

    if (m_cache) {
        connect(m_cache.data(), &ImageCache::thumbnailInvalidated, this, &FilmstripWidget::refreshEntryThumbnail);
        connect(m_cache.data(), &ImageCache::thumbnailsCleared, this, [this] {
            m_icons.clear();
            m_list->viewport()->update();
        });
        connect(m_cache.data(), &ImageCache::thumbnailReady, this, [this](const QString& path, const QImage& thumb) {
            if (!isVisible()) return;
            const int row = visibleRow(m_files->rowForPath(path));
            if (row >= m_firstRow && row <= m_lastRow) {
                m_icons.insert(row, makeThumbIcon(thumb));
                m_list->update(m_list->model()->index(row, 0));
            }
        });
    }
}

FilmstripWidget::~FilmstripWidget() {
    if (m_cache) m_cache->cancelRequests(m_requests);
}

void FilmstripWidget::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    setActiveIndex(m_activeIndex);
    m_refresh.start();
}

void FilmstripWidget::hideEvent(QHideEvent* event) {
    m_refresh.stop();
    if (m_cache) m_cache->cancelRequests(m_requests);
    m_icons.clear();
    QWidget::hideEvent(event);
}

bool FilmstripWidget::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_list && event->type() == QEvent::KeyPress) {
        const int key = static_cast<QKeyEvent*>(event)->key();
        if (key == Qt::Key_Return || key == Qt::Key_Enter) {
            const int row = sourceRow(m_list->currentIndex().row());
            if (row >= 0 && row != m_activeIndex) emit entryActivated(row);
            return true;
        }
    }
    if (watched == m_list->viewport() && event->type() == QEvent::DevicePixelRatioChange) {
        m_placeholders.clear();
        m_icons.clear();
        m_refresh.start();
    }
    if (watched == m_list->viewport() && event->type() == QEvent::Resize) m_refresh.start();
    if (watched == m_list->viewport() && event->type() == QEvent::Wheel) {
        auto* we = static_cast<QWheelEvent*>(event);
        const int delta = (we->angleDelta().y() != 0) ? we->angleDelta().y() : we->angleDelta().x();
        if (delta != 0) {
            if (auto* hBar = m_list->horizontalScrollBar()) {
                const int step = static_cast<int>(std::lround(-delta * 0.85));
                hBar->setValue(hBar->value() + step);
            }
            we->accept();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

QIcon FilmstripWidget::makePlaceholderIcon(MediaKind kind) const {
    const qreal dpr = std::max<qreal>(1.0, devicePixelRatioF());
    const int pw = static_cast<int>(std::lround(kThumbSize.width() * dpr));
    const int ph = static_cast<int>(std::lround(kThumbSize.height() * dpr));

    QPixmap pm(pw, ph);
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);

    QColor bg(34, 39, 49);
    QString tag = QStringLiteral("IMG");
    if (kind == MediaKind::Video) {
        bg = QColor(30, 58, 95);
        tag = QStringLiteral("视频");
    } else if (kind == MediaKind::Audio) {
        bg = QColor(68, 37, 88);
        tag = QStringLiteral("音频");
    } else if (kind == MediaKind::AnimatedImage) {
        tag = QStringLiteral("动图");
    } else if (kind == MediaKind::VectorImage) {
        tag = QStringLiteral("SVG");
    }

    const QRectF r(0.5, 0.5, kThumbSize.width() - 1.0, kThumbSize.height() - 1.0);
    p.setPen(QPen(QColor(255, 255, 255, 28), 1.0));
    p.setBrush(bg);
    p.drawRoundedRect(r, 5, 5);

    p.setPen(QColor(180, 194, 212));
    QFont f(QStringLiteral("Microsoft YaHei UI"), 10, QFont::Bold);
    p.setFont(f);
    p.drawText(r, Qt::AlignCenter, tag);
    return QIcon(pm);
}

QIcon FilmstripWidget::makeThumbIcon(const QImage& img) const {
    const qreal dpr = std::max<qreal>(1.0, devicePixelRatioF());
    const int pw = static_cast<int>(std::lround(kThumbSize.width() * dpr));
    const int ph = static_cast<int>(std::lround(kThumbSize.height() * dpr));

    QPixmap pm(pw, ph);
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);

    const QRectF r(0.0, 0.0, kThumbSize.width(), kThumbSize.height());
    QPainterPath clip;
    clip.addRoundedRect(r, 5, 5);
    p.setClipPath(clip);
    p.fillRect(r, QColor(22, 25, 32));

    if (!img.isNull()) {
        const QImage scaled = img.scaled(pw, ph, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        const double lw = scaled.width() / dpr;
        const double lh = scaled.height() / dpr;
        const double x = (kThumbSize.width() - lw) * 0.5;
        const double y = (kThumbSize.height() - lh) * 0.5;
        p.drawImage(QRectF(x, y, lw, lh), scaled);
    }

    p.setClipping(false);
    p.setPen(QPen(QColor(255, 255, 255, 26), 1.0));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), 5, 5);
    return QIcon(pm);
}

void FilmstripWidget::setCompact(bool compact) {
    const QSize grid = compact ? QSize(kGridSize.width(), 70) : kGridSize;
    if (m_list->gridSize() == grid) return;
    m_list->setGridSize(grid);
    setFixedHeight(grid.height() + 22);
}

void FilmstripWidget::setFilter(PlaylistFilter* filter) {
    if (m_filter != filter) {
        m_filter = filter;
        auto* previous = m_list->selectionModel();
        m_list->setModel(filter ? static_cast<QAbstractItemModel*>(filter) : m_files);
        if (previous && previous->parent() == m_list) previous->deleteLater();
    }
    m_icons.clear();
    m_firstRow = 0;
    m_lastRow = -1;
    if (!m_list->model()->rowCount() && m_cache) m_cache->cancelRequests(m_requests);
    setActiveIndex(m_activeIndex);
}

int FilmstripWidget::visibleRow(int row) const {
    return m_filter ? m_filter->visibleRow(row) : row;
}

int FilmstripWidget::sourceRow(int row) const {
    return m_filter ? m_filter->sourceRow(row) : row;
}

QIcon FilmstripWidget::iconAt(int row) {
    const int source = sourceRow(row);
    if (source < 0 || source >= m_files->rowCount()) return {};
    const auto icon = m_icons.constFind(row);
    if (icon != m_icons.cend()) return icon.value();
    const auto kind = m_files->entries().at(source).kind;
    auto& placeholder = m_placeholders[kind];
    if (placeholder.isNull()) placeholder = makePlaceholderIcon(kind);
    return placeholder;
}

void FilmstripWidget::setActiveIndex(int row) {
    m_activeIndex = row;
    if (!isVisible()) return;
    const auto idx = m_list->model()->index(visibleRow(row), 0);
    m_list->setCurrentIndex(idx);
    if (idx.isValid()) m_list->scrollTo(idx, QAbstractItemView::EnsureVisible);
    else m_list->clearSelection();
    if (!m_refresh.isActive()) m_refresh.start();
}

void FilmstripWidget::refreshEntryThumbnail(const QString& path) {
    const int row = visibleRow(m_files->rowForPath(path));
    if (row < 0) return;
    m_icons.remove(row);
    if (isVisible()) m_refresh.start();
}

void FilmstripWidget::requestVisibleThumbnails() {
    if (!m_cache || !isVisible() || !m_list->model()->rowCount()) return;
    // The horizontal scrollbar is in pixels. indexAt() may hit a gap between cards.
    const int left = m_list->horizontalScrollBar()->value();
    const int right = left + m_list->viewport()->width();
    m_firstRow = std::max(0, left / kGridSize.width() - 4);
    m_lastRow = std::min(m_list->model()->rowCount() - 1, right / kGridSize.width() + 6);
    m_icons.removeIf([this](auto it) { return it.key() < m_firstRow || it.key() > m_lastRow; });
    QStringList paths;
    for (int row = m_firstRow; row <= m_lastRow; ++row) {
        const int source = sourceRow(row);
        if (source < 0 || source >= m_files->rowCount()) continue;
        const auto& entry = m_files->entries().at(source);
        if (!m_icons.contains(row) && MediaTypes::isImageKind(entry.kind)) {
            paths.append(entry.filePath);
        }
    }
    m_cache->requestVisibleThumbnails(paths, kThumbSize * 2, m_requests);
}

} // namespace iris
