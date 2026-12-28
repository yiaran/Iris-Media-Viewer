#pragma once

#include "image/ImageProcessor.h"

#include <QImage>
#include <QObject>
#include <QString>
#include <QUndoCommand>
#include <QUndoStack>

namespace iris {

class EditDocument : public QObject {
    Q_OBJECT

public:
    explicit EditDocument(QObject* parent = nullptr);

    void load(const QImage& image, const QString& sourcePath, bool unsavedDraft = false);
    void clear();
    void replaceBaseImagePreservingSource(const QImage& image);

    bool hasImage() const { return !m_baseImage.isNull(); }
    QString sourcePath() const { return m_sourcePath; }
    void setSourcePath(const QString& path) { m_sourcePath = path; }

    const QImage& baseImage() const { return m_baseImage; }
    const ColorAdjustments& liveColor() const { return m_liveColor; }
    QImage composedImage() const;

    bool isDirty() const;
    bool isUnsavedDraft() const { return m_unsavedDraft; }
    void setUnsavedDraft(bool draft);
    bool hasConfirmedOverwriteForCurrentFile() const { return m_overwriteConfirmed; }
    void setConfirmedOverwriteForCurrentFile(bool confirmed) { m_overwriteConfirmed = confirmed; }

    // Memory-capped undo history (prevents runaway RAM usage on 4K/8K editing)
    void setUndoMemoryBudgetMB(int mb);
    int undoMemoryBudgetMB() const;
    int currentUndoLimit() const { return m_undoStack.undoLimit(); }

    void setLiveColor(const ColorAdjustments& adj);
    void commitLiveColor(const QImage& composed = {});
    void resetLiveColor();

    // Command-pattern destructive operations pushed onto QUndoStack
    void applyCrop(const QRect& rect);
    void applyRotate90(bool clockwise);
    void applyRotateArbitrary(double angleDegrees);
    void applyFlip(bool horizontal, bool vertical);
    void applyResize(const QSize& newSize);
    void applyAnnotation(const AnnotationItem& item);

    void markSavedClean(const QImage& composed = {});

    QUndoStack* undoStack() { return &m_undoStack; }
    const QUndoStack* undoStack() const { return &m_undoStack; }

signals:
    void baseImageChanged(const QImage& baseImage);
    void liveColorChanged(const iris::ColorAdjustments& adjustments);
    void dirtyStateChanged(bool dirty);

private:
    friend class ReplaceImageCommand;

    void setBaseImageInternal(const QImage& img);
    bool ensureLiveColorCommittedBeforeTransform();
    void updateUndoLimitForImage(const QImage& img);
    void emitDirtyIfChanged();

    QString m_sourcePath;
    QImage m_baseImage;
    ColorAdjustments m_liveColor;
    QUndoStack m_undoStack;
    qint64 m_undoBudgetBytes = 256LL * 1024 * 1024;
    bool m_unsavedDraft = false;
    bool m_lastDirty = false;
    bool m_overwriteConfirmed = false;
};

} // namespace iris
