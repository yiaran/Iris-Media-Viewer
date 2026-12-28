#include "image/EditCommands.h"

#include <algorithm>

namespace iris {

class ReplaceImageCommand : public QUndoCommand {
public:
    ReplaceImageCommand(EditDocument* doc,
                        const QImage& beforeImg,
                        const QImage& afterImg,
                        const QString& label)
        : QUndoCommand(label)
        , m_doc(doc)
        , m_before(beforeImg)
        , m_after(afterImg) {}

    void undo() override {
        m_doc->setBaseImageInternal(m_before);
    }

    void redo() override {
        m_doc->setBaseImageInternal(m_after);
    }

private:
    EditDocument* m_doc = nullptr;
    QImage m_before;
    QImage m_after;
};

EditDocument::EditDocument(QObject* parent)
    : QObject(parent) {
    m_undoStack.setUndoLimit(25);
    connect(&m_undoStack, &QUndoStack::cleanChanged, this, [this](bool) {
        emitDirtyIfChanged();
    });
}

void EditDocument::load(const QImage& image, const QString& sourcePath, bool unsavedDraft) {
    m_undoStack.clear();
    m_sourcePath = sourcePath;
    m_baseImage = image;
    m_liveColor = ColorAdjustments{};
    m_unsavedDraft = unsavedDraft;
    m_overwriteConfirmed = false;
    updateUndoLimitForImage(image);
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
    m_undoStack.setUndoLimit(25);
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
    updateUndoLimitForImage(image);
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
    updateUndoLimitForImage(m_baseImage);
}

int EditDocument::undoMemoryBudgetMB() const {
    return static_cast<int>(m_undoBudgetBytes / (1024LL * 1024LL));
}

void EditDocument::updateUndoLimitForImage(const QImage& img) {
    if (img.isNull()) {
        m_undoStack.setUndoLimit(25);
        return;
    }
    const qint64 frameBytes = std::max<qint64>(1, img.sizeInBytes());
    // Each undo step retains one additional distinct image frame (COW shares adjacent copies)
    const int computed = static_cast<int>(std::clamp<qint64>(m_undoBudgetBytes / frameBytes, 3, 25));
    if (m_undoStack.undoLimit() != computed && m_undoStack.count() == 0) {
        m_undoStack.setUndoLimit(computed);
    }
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
    const QImage before = m_baseImage;
    m_liveColor = ColorAdjustments{};
    emit liveColorChanged(m_liveColor);
    m_undoStack.push(new ReplaceImageCommand(this, before, baked, QStringLiteral("调色与滤镜")));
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
    m_undoStack.push(new ReplaceImageCommand(this, m_baseImage, cropped, QStringLiteral("裁剪图片")));
}

void EditDocument::applyRotate90(bool clockwise) {
    if (m_baseImage.isNull()) return;
    if (!ensureLiveColorCommittedBeforeTransform()) return;
    const QImage rotated = ImageProcessor::rotate90(m_baseImage, clockwise);
    if (rotated.isNull()) return;
    m_undoStack.push(new ReplaceImageCommand(
        this, m_baseImage, rotated, clockwise ? QStringLiteral("顺时针旋转 90°") : QStringLiteral("逆时针旋转 90°")));
}

void EditDocument::applyRotateArbitrary(double angleDegrees) {
    if (m_baseImage.isNull() || std::fabs(angleDegrees) < 0.05) return;
    if (!ensureLiveColorCommittedBeforeTransform()) return;
    const QImage rotated = ImageProcessor::rotateArbitrary(m_baseImage, angleDegrees);
    if (rotated.isNull()) return;
    m_undoStack.push(new ReplaceImageCommand(
        this, m_baseImage, rotated, QStringLiteral("旋转 %1°").arg(angleDegrees, 0, 'f', 1)));
}

void EditDocument::applyFlip(bool horizontal, bool vertical) {
    if (m_baseImage.isNull() || (!horizontal && !vertical)) return;
    if (!ensureLiveColorCommittedBeforeTransform()) return;
    const QImage flipped = ImageProcessor::flip(m_baseImage, horizontal, vertical);
    if (flipped.isNull()) return;
    m_undoStack.push(new ReplaceImageCommand(
        this, m_baseImage, flipped, horizontal ? QStringLiteral("水平翻转") : QStringLiteral("垂直翻转")));
}

void EditDocument::applyResize(const QSize& newSize) {
    if (m_baseImage.isNull() || newSize.isEmpty() || newSize == m_baseImage.size()) return;
    if (!ensureLiveColorCommittedBeforeTransform()) return;
    const QImage resized = ImageProcessor::resize(m_baseImage, newSize, true);
    if (resized.isNull()) return;
    m_undoStack.push(new ReplaceImageCommand(
        this, m_baseImage, resized,
        QStringLiteral("调整尺寸 (%1×%2)").arg(newSize.width()).arg(newSize.height())));
}

void EditDocument::applyAnnotation(const AnnotationItem& item) {
    if (m_baseImage.isNull() || item.type == AnnotationType::None) return;
    if (!ensureLiveColorCommittedBeforeTransform()) return;
    const QImage annotated = ImageProcessor::applyAnnotation(m_baseImage, item);
    if (annotated.isNull()) return;
    m_undoStack.push(new ReplaceImageCommand(this, m_baseImage, annotated, QStringLiteral("添加标注")));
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
