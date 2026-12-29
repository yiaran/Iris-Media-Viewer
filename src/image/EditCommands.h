#pragma once

#include "image/ImageProcessor.h"

#include <QImage>
#include <QObject>
#include <QString>
#include <QPointer>
#include <QVector>

namespace iris {

class EditDocument;
class ImageCache;

// One reversible state per command. A brush stroke normally retains only the
// changed pixels. Geometric edits swap whole implicitly shared images.
class ImageHistory {
public:
    explicit ImageHistory(EditDocument* doc) : m_doc(doc) {}
    void undo();
    void redo();
    bool canUndo() const { return m_index > 0; }
    bool canRedo() const { return m_index < m_states.size(); }
    QString undoText() const { return canUndo() ? m_states.at(m_index-1).label : QString(); }
    QString redoText() const { return canRedo() ? m_states.at(m_index).label : QString(); }
    int count() const { return int(m_states.size()); }
    qint64 bytes() const { return m_bytes; }
    bool isClean() const { return m_clean == m_index; }

private:
    friend class EditDocument;
    struct Step {
        QImage pixels;
        QString label;
        QRect region;
        QImage::Format format = QImage::Format_Invalid;
    };
    void clear();
    void setClean() { m_clean = m_index; }
    void push(const QImage& result, const QString& label, bool annotation = false);
    void exchange(int step, int newIndex);
    void trim();
    EditDocument* m_doc;
    QVector<Step> m_states;
    qint64 m_bytes = 0;
    int m_index = 0;
    int m_clean = 0;
};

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
    int currentUndoLimit() const;
    void setSharedCache(ImageCache* cache);

    void setLiveColor(const ColorAdjustments& adj);
    void commitLiveColor(const QImage& composed = {});
    void resetLiveColor();

    // Destructive operations retain only data needed to reverse each step.
    void applyCrop(const QRect& rect);
    void applyRotate90(bool clockwise);
    void applyRotateArbitrary(double angleDegrees);
    void applyFlip(bool horizontal, bool vertical);
    void applyResize(const QSize& newSize);
    void applyAnnotation(const AnnotationItem& item);

    void markSavedClean(const QImage& composed = {});

    ImageHistory* undoStack() { return &m_undoStack; }
    const ImageHistory* undoStack() const { return &m_undoStack; }

signals:
    void historyChanged();
    void baseImageChanged(const QImage& baseImage);
    void liveColorChanged(const iris::ColorAdjustments& adjustments);
    void dirtyStateChanged(bool dirty);

private:
    friend class ImageHistory;

    void setBaseImageInternal(const QImage& img);
    bool ensureLiveColorCommittedBeforeTransform();
    void emitDirtyIfChanged();

    QString m_sourcePath;
    QImage m_baseImage;
    ColorAdjustments m_liveColor;
    ImageHistory m_undoStack;
    QPointer<ImageCache> m_cache;
    qint64 m_undoBudgetBytes = 256LL * 1024 * 1024;
    bool m_unsavedDraft = false;
    bool m_lastDirty = false;
    bool m_overwriteConfirmed = false;
};

} // namespace iris
