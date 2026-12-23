#include "ui/FilmstripWidget.h"

#include "image/ImageCache.h"
#include "ui/ThemeManager.h"

#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QFontMetrics>
#include <QListWidget>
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
    explicit FilmstripItemDelegate(QObject* parent = nullptr)
        : QStyledItemDelegate(parent) {}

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

        const QIcon icon = qvariant_cast<QIcon>(index.data(Qt::DecorationRole));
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

        const QString rawText = index.data(Qt::DisplayRole).toString();
        const QFontMetrics fm(font);
        const QString elided = fm.elidedText(rawText, Qt::ElideMiddle, static_cast<int>(textRect.width()));
        painter->drawText(textRect, Qt::AlignHCenter | Qt::AlignVCenter | Qt::TextSingleLine, elided);

        painter->restore();
    }
};

} // namespace

FilmstripWidget::FilmstripWidget(ImageCache* cache, QWidget* parent)
    : QWidget(parent)
    , m_cache(cache) {
    setProperty("bottomPanel", true);
    setFixedHeight(114);

    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(6, 4, 6, 4);
    lay->setSpacing(0);

    m_list = new QListWidget(this);
    m_list->setObjectName(QStringLiteral("filmstripList"));
    m_list->setFocusPolicy(Qt::NoFocus);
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
    m_list->setItemDelegate(new FilmstripItemDelegate(m_list));
    m_list->viewport()->installEventFilter(this);

    lay->addWidget(m_list);

    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this](bool) {
        m_list->viewport()->update();
    });

    connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) {
        if (!m_suppressSelection && row >= 0 && row < m_entries.size()) {
            emit entryActivated(row);
        }
    });
    connect(m_list->horizontalScrollBar(), &QScrollBar::valueChanged, this, [this]() {
        requestVisibleThumbnails();
    });

    if (m_cache) {
        connect(m_cache, &ImageCache::thumbnailReady, this, [this](const QString& path, const QImage& thumb) {
            const QString key = QDir::cleanPath(QFileInfo(path).absoluteFilePath()).toLower();
            auto it = m_pathToRow.constFind(key);
            if (it != m_pathToRow.constEnd()) {
                const int row = it.value();
                if (auto* item = m_list->item(row)) {
                    item->setIcon(makeThumbIcon(thumb));
                }
            }
        });
    }
}

void FilmstripWidget::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    requestVisibleThumbnails();
}

bool FilmstripWidget::eventFilter(QObject* watched, QEvent* event) {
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

void FilmstripWidget::setEntries(const QVector<MediaEntry>& entries, int activeIndex) {
    m_suppressSelection = true;
    m_entries = entries;
    m_pathToRow.clear();
    m_list->clear();

    for (int i = 0; i < entries.size(); ++i) {
        const MediaEntry& e = entries[i];
        const QString key = QDir::cleanPath(QFileInfo(e.filePath).absoluteFilePath()).toLower();
        m_pathToRow.insert(key, i);

        auto* item = new QListWidgetItem();
        item->setText(e.fileName);
        item->setToolTip(e.fileName);
        item->setSizeHint(kItemSize);

        if (m_cache && MediaTypes::isImageKind(e.kind)) {
            if (auto cached = m_cache->getThumbnail(e.filePath)) {
                item->setIcon(makeThumbIcon(*cached));
            } else {
                item->setIcon(makePlaceholderIcon(e.kind));
            }
        } else {
            item->setIcon(makePlaceholderIcon(e.kind));
        }
        m_list->addItem(item);
    }

    if (activeIndex >= 0 && activeIndex < m_entries.size()) {
        m_list->setCurrentRow(activeIndex);
        m_list->scrollToItem(m_list->item(activeIndex), QAbstractItemView::PositionAtCenter);
    }
    m_suppressSelection = false;
    requestVisibleThumbnails();
}

void FilmstripWidget::setActiveIndex(int index) {
    if (index < 0 || index >= m_entries.size()) {
        return;
    }
    m_suppressSelection = true;
    m_list->setCurrentRow(index);
    m_list->scrollToItem(m_list->item(index), QAbstractItemView::EnsureVisible);
    m_suppressSelection = false;
    requestVisibleThumbnails();
}

void FilmstripWidget::refreshEntryThumbnail(const QString& filePath) {
    if (!m_cache) {
        return;
    }
    m_cache->requestThumbnail(filePath, kThumbSize * 2);
}

void FilmstripWidget::requestVisibleThumbnails() {
    if (!m_cache || !isVisible() || m_entries.isEmpty()) {
        return;
    }
    const QModelIndex firstIdx = m_list->indexAt(QPoint(4, 16));
    const QModelIndex lastIdx = m_list->indexAt(QPoint(std::max(8, m_list->viewport()->width() - 4), 16));
    int startRow = firstIdx.isValid() ? std::max(0, firstIdx.row() - 4) : 0;
    int endRow = lastIdx.isValid()
        ? std::min(static_cast<int>(m_entries.size()) - 1, lastIdx.row() + 6)
        : std::min(static_cast<int>(m_entries.size()) - 1, startRow + 18);

    for (int r = startRow; r <= endRow; ++r) {
        const MediaEntry& e = m_entries[r];
        if (!MediaTypes::isImageKind(e.kind)) {
            continue;
        }
        if (!m_cache->getThumbnail(e.filePath).has_value()) {
            m_cache->requestThumbnail(e.filePath, kThumbSize * 2);
        }
    }
}

} // namespace iris
