#pragma once

#include "image/IImageCanvas.h"
#include "image/ImageProcessor.h"

#include <QColor>
#include <QSize>
#include <QWidget>

class QButtonGroup;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QSlider;
class QSpinBox;

namespace iris {

class EditToolbar : public QWidget {
    Q_OBJECT

public:
    explicit EditToolbar(QWidget* parent = nullptr);

    void syncImageSize(const QSize& size);
    void syncColorAdjustments(const ColorAdjustments& adj);
    void syncUndoRedoState(bool canUndo, bool canRedo, bool isDirty, bool canOverwrite);
    void resetToolToPan();
    void resetRotationPreview();

    QColor currentAnnotationColor() const { return m_annotColor; }
    int currentStrokeWidth() const;
    int currentMosaicBlockSize() const;
    int currentFontSize() const;

signals:
    void toolSelected(iris::CanvasTool tool);
    void cropAspectChanged(iris::CropAspect aspect);
    void cropConfirmRequested();
    void cropCancelRequested();

    void rotate90Requested(bool clockwise);
    void rotationPreviewChanged(double angleDegrees);
    void rotateArbitraryRequested(double angleDegrees);
    void flipRequested(bool horizontal, bool vertical);
    void resizeRequested(const QSize& newSize);

    void liveColorChanged(const iris::ColorAdjustments& adj);
    void commitLiveColorRequested();
    void resetLiveColorRequested();

    void annotationStyleChanged(const QColor& color, int strokeWidth, int mosaicBlockSize, int fontSize);

    void undoRequested();
    void redoRequested();
    void saveCopyRequested();
    void overwriteSaveRequested();
    void copyImageRequested();

private:
    QWidget* buildGeometryTab();
    QWidget* buildColorTab();
    QWidget* buildAnnotateTab();
    void emitColorState();
    void emitAnnotStyle();
    void updateColorSwatchButton();

    // Geometry widgets
    QPushButton* m_btnCropToggle = nullptr;
    QComboBox* m_cropAspectCombo = nullptr;
    QPushButton* m_btnCropApply = nullptr;
    QPushButton* m_btnCropCancel = nullptr;
    QSlider* m_angleSlider = nullptr;
    QDoubleSpinBox* m_angleSpin = nullptr;
    QSpinBox* m_widthSpin = nullptr;
    QSpinBox* m_heightSpin = nullptr;
    QCheckBox* m_lockAspectCheck = nullptr;
    double m_aspectRatio = 1.0;
    bool m_updatingSize = false;
    bool m_suppressAngleSignal = false;

    // Color widgets
    QSlider* m_brightSlider = nullptr;
    QLabel* m_brightVal = nullptr;
    QSlider* m_contrastSlider = nullptr;
    QLabel* m_contrastVal = nullptr;
    QSlider* m_satSlider = nullptr;
    QLabel* m_satVal = nullptr;
    QSlider* m_tempSlider = nullptr;
    QLabel* m_tempVal = nullptr;
    QCheckBox* m_grayCheck = nullptr;
    QCheckBox* m_invertCheck = nullptr;
    bool m_suppressColorSignal = false;

    // Annotation widgets
    QButtonGroup* m_annotToolGroup = nullptr;
    QPushButton* m_btnAnnotPan = nullptr;
    QPushButton* m_btnColorCustom = nullptr;
    QSpinBox* m_strokeSpin = nullptr;
    QSpinBox* m_mosaicSpin = nullptr;
    QSpinBox* m_fontSpin = nullptr;
    QColor m_annotColor{239, 68, 68};

    // Footer actions
    QPushButton* m_btnUndo = nullptr;
    QPushButton* m_btnRedo = nullptr;
    QPushButton* m_btnSaveCopy = nullptr;
    QPushButton* m_btnOverwrite = nullptr;
    QPushButton* m_btnCopyImg = nullptr;
};

} // namespace iris
