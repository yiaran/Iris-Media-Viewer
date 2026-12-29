#include "image/EditCommands.h"

#include "image/ImageCache.h"
#include <algorithm>
#include <cstring>

namespace iris {

namespace {
QRect changedRegion(const QImage& a, const QImage& b) {
    if (a.size() != b.size() || a.depth() != 32 || b.depth() != 32 ||
        (a.format() != b.format() && !(a.format() == QImage::Format_RGB32 &&
          b.format() == QImage::Format_ARGB32_Premultiplied))) return {};
    int left = a.width(), top = a.height(), right = -1, bottom = -1;
    for (int y = 0; y < a.height(); ++y) {
        const auto* before = reinterpret_cast<const QRgb*>(a.constScanLine(y));
        const auto* after = reinterpret_cast<const QRgb*>(b.constScanLine(y));
        if (std::memcmp(before, after, size_t(a.width()) * 4) == 0) continue;
        top = std::min(top, y);
        bottom = y;
        int x = 0;
        while (x < left && before[x] == after[x]) ++x;
        left = x;
        x = a.width()-1;
        while (x > right && before[x] == after[x]) --x;
        right = x;
    }
    return QRect(QPoint(left, top), QPoint(right, bottom));
}
} // namespace

void ImageHistory::clear() {
    m_states.clear();
    m_index = m_clean = 0;
    m_bytes = 0;
    if (m_doc->m_cache) m_doc->m_cache->account(m_doc, 0);
}

void ImageHistory::trim() {
    auto limit = m_doc->m_undoBudgetBytes;
    if (auto* cache = m_doc->m_cache.data()) limit = std::min(limit, cache->availableFor(m_doc));
    // Evict the most distant state, keeping all remaining commands contiguous.
    while (!m_states.isEmpty() && (m_states.size() > 25 || m_bytes > limit)) {
        if (m_index > 0 && m_index >= m_states.size() - m_index) {
            m_bytes -= m_states.first().pixels.sizeInBytes();
            m_states.removeFirst();
            --m_index;
            if (m_clean >= 0) --m_clean;
        } else {
            m_bytes -= m_states.last().pixels.sizeInBytes();
            m_states.removeLast();
            if (m_clean > m_states.size()) m_clean = -1;
        }
    }
    if (m_doc->m_cache) m_doc->m_cache->account(m_doc, m_bytes);
}

void ImageHistory::push(const QImage& result, const QString& label, bool annotation) {
    if (result.isNull()) return;
    const QImage& current = m_doc->m_baseImage;
    Step step{current, label, {}, current.format()};
    if (annotation) {
        const auto bounds = changedRegion(current, result);
        if (bounds.isValid() && qint64(bounds.width()) * bounds.height() * 4 < current.sizeInBytes() / 2) {
            const auto part = current.copy(bounds);
            if (!part.isNull()) {
                step.pixels = part;
                step.region = bounds;
            }
        }
    }
    if (m_clean > m_index) m_clean = -1;
    while (m_states.size() > m_index) {
        m_bytes -= m_states.last().pixels.sizeInBytes();
        m_states.removeLast();
    }
    m_bytes += step.pixels.sizeInBytes();
    m_states.append(std::move(step));
    ++m_index;
    trim();
    m_doc->setBaseImageInternal(result);
}

void ImageHistory::exchange(int step, int newIndex) {
    auto& state = m_states[step];
    const auto& current = m_doc->m_baseImage;
    QImage replacement;
    QImage stored;
    if (state.region.isValid()) {
        stored = current.copy(state.region);
        replacement = current.copy();
        if (stored.isNull() || replacement.isNull() || !replacement.reinterpretAsFormat(state.format)) return;
        for (int y = 0; y < state.region.height(); ++y)
            std::memcpy(replacement.scanLine(state.region.y()+y) + state.region.x()*4,
                        state.pixels.constScanLine(y), size_t(state.region.width()) * 4);
    } else {
        stored = current;
        replacement = state.pixels;
    }
    m_bytes += stored.sizeInBytes() - state.pixels.sizeInBytes();
    state.pixels = std::move(stored);
    state.format = current.format();
    m_index = newIndex;
    trim();
    m_doc->setBaseImageInternal(replacement);
}

void ImageHistory::undo() {
    if (canUndo()) exchange(m_index-1, m_index-1);
}

void ImageHistory::redo() {
    if (canRedo()) exchange(m_index, m_index+1);
}

EditDocument::EditDocument(QObject* parent) : QObject(parent), m_undoStack(this) {}

void EditDocument::setSharedCache(ImageCache* cache) {
    if (m_cache == cache) return;
    if (m_cache) {
        m_cache->account(this, 0);
        disconnect(m_cache, nullptr, this, nullptr);
    }
    m_cache = cache;
    if (cache) connect(cache, &ImageCache::budgetChanged, this, [this] {
        m_undoStack.trim();
        emit historyChanged();
    });
    m_undoStack.trim();
}

void EditDocument::load(const QImage& image, const QString& sourcePath, bool unsavedDraft) {
    m_undoStack.clear();
    m_sourcePath = sourcePath;
    m_baseImage = image;
    m_liveColor = ColorAdjustments{};
    m_unsavedDraft = unsavedDraft;
    m_overwriteConfirmed = false;
    m_undoStack.setClean();
    emit baseImageChanged(m_baseImage);
    emit liveColorChanged(m_liveColor);
    emitDirtyIfChanged();
}

void EditDocument::clear() {
    m_undoStack.clear();
    m_sourcePath.clear();
    m_baseImage = QImage();
    m_liveColor = ColorAdjustments{};
    m_unsavedDraft = false;
    m_overwriteConfirmed = false;
    emit baseImageChanged(m_baseImage);
    emit liveColorChanged(m_liveColor);
    emitDirtyIfChanged();
}

void EditDocument::replaceBaseImagePreservingSource(const QImage& image) {
    if (image.isNull()) {
        return;
    }
    m_undoStack.clear();
    m_baseImage = image;
    m_undoStack.setClean();
    emit baseImageChanged(m_baseImage);
    emitDirtyIfChanged();
}

QImage EditDocument::composedImage() const {
    if (m_baseImage.isNull() || m_liveColor.isIdentity()) {
        return m_baseImage;
    }
    return ImageProcessor::applyColorAdjustments(m_baseImage, m_liveColor);
}

bool EditDocument::isDirty() const {
    return m_unsavedDraft || !m_undoStack.isClean() || !m_liveColor.isIdentity();
}

void EditDocument::setUnsavedDraft(bool draft) {
    if (m_unsavedDraft != draft) {
        m_unsavedDraft = draft;
        emitDirtyIfChanged();
    }
}

void EditDocument::setUndoMemoryBudgetMB(int mb) {
    m_undoBudgetBytes = static_cast<qint64>(std::clamp(mb, 32, 2048)) * 1024LL * 1024LL;
    m_undoStack.trim();
    emit historyChanged();
}

int EditDocument::undoMemoryBudgetMB() const {
    return static_cast<int>(m_undoBudgetBytes / (1024LL * 1024LL));
}

int EditDocument::currentUndoLimit() const {
    if (m_baseImage.isNull()) return 25;
    return int(std::min<qint64>(25, m_undoBudgetBytes / std::max<qint64>(1, m_baseImage.sizeInBytes())));
}

void EditDocument::emitDirtyIfChanged() {
    const bool nowDirty = isDirty();
    if (nowDirty != m_lastDirty) {
        m_lastDirty = nowDirty;
        emit dirtyStateChanged(nowDirty);
    }
}

void EditDocument::setBaseImageInternal(const QImage& img) {
    m_baseImage = img;
    emit baseImageChanged(m_baseImage);
    emitDirtyIfChanged();
}

void EditDocument::setLiveColor(const ColorAdjustments& adj) {
    if (m_liveColor == adj) {
        return;
    }
    m_liveColor = adj;
    emit liveColorChanged(m_liveColor);
    emitDirtyIfChanged();
}

void EditDocument::resetLiveColor() {
    setLiveColor(ColorAdjustments{});
}

void EditDocument::commitLiveColor(const QImage& composed) {
    if (m_baseImage.isNull() || m_liveColor.isIdentity()) {
        return;
    }
    const QImage baked = composed.isNull() ? ImageProcessor::applyColorAdjustments(m_baseImage, m_liveColor) : composed;
    if (baked.isNull()) return;
    m_liveColor = ColorAdjustments{};
    emit liveColorChanged(m_liveColor);
    m_undoStack.push(baked, QStringLiteral("调色与滤镜"));
    emitDirtyIfChanged();
}

bool EditDocument::ensureLiveColorCommittedBeforeTransform() {
    if (!m_liveColor.isIdentity()) commitLiveColor();
    return m_liveColor.isIdentity();
}

void EditDocument::applyCrop(const QRect& rect) {
    if (m_baseImage.isNull()) return;
    if (!ensureLiveColorCommittedBeforeTransform()) return;
    const QImage cropped = ImageProcessor::crop(m_baseImage, rect);
    if (cropped.isNull() || cropped.size() == m_baseImage.size()) return;
    m_undoStack.push(cropped, QStringLiteral("裁剪图片"));
}

void EditDocument::applyRotate90(bool clockwise) {
    if (m_baseImage.isNull()) return;
    if (!ensureLiveColorCommittedBeforeTransform()) return;
    const QImage rotated = ImageProcessor::rotate90(m_baseImage, clockwise);
    if (rotated.isNull()) return;
    m_undoStack.push(rotated, clockwise ? QStringLiteral("顺时针旋转 90°") : QStringLiteral("逆时针旋转 90°"));
}

void EditDocument::applyRotateArbitrary(double angleDegrees) {
    if (m_baseImage.isNull() || std::fabs(angleDegrees) < 0.05) return;
    if (!ensureLiveColorCommittedBeforeTransform()) return;
    const QImage rotated = ImageProcessor::rotateArbitrary(m_baseImage, angleDegrees);
    if (rotated.isNull()) return;
    m_undoStack.push(rotated, QStringLiteral("旋转 %1°").arg(angleDegrees, 0, 'f', 1));
}

void EditDocument::applyFlip(bool horizontal, bool vertical) {
    if (m_baseImage.isNull() || (!horizontal && !vertical)) return;
    if (!ensureLiveColorCommittedBeforeTransform()) return;
    const QImage flipped = ImageProcessor::flip(m_baseImage, horizontal, vertical);
    if (flipped.isNull()) return;
    m_undoStack.push(flipped, horizontal ? QStringLiteral("水平翻转") : QStringLiteral("垂直翻转"));
}

void EditDocument::applyResize(const QSize& newSize) {
    if (m_baseImage.isNull() || newSize.isEmpty() || newSize == m_baseImage.size()) return;
    if (!ensureLiveColorCommittedBeforeTransform()) return;
    const QImage resized = ImageProcessor::resize(m_baseImage, newSize, true);
    if (resized.isNull()) return;
    m_undoStack.push(resized, QStringLiteral("调整尺寸 (%1×%2)").arg(newSize.width()).arg(newSize.height()));
}

void EditDocument::applyAnnotation(const AnnotationItem& item) {
    if (m_baseImage.isNull() || item.type == AnnotationType::None) return;
    if (!ensureLiveColorCommittedBeforeTransform()) return;
    const QImage annotated = ImageProcessor::applyAnnotation(m_baseImage, item);
    if (annotated.isNull()) return;
    m_undoStack.push(annotated, QStringLiteral("添加标注"), true);
}

void EditDocument::markSavedClean(const QImage& composed) {
    if (!m_liveColor.isIdentity()) {
        commitLiveColor(composed);
        if (!m_liveColor.isIdentity()) return;
    }
    m_unsavedDraft = false;
    m_undoStack.setClean();
    emitDirtyIfChanged();
}

} // namespace iris
