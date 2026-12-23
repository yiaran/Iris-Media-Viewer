#include "ui/EditToolbar.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QSpinBox>
#include <QTabWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace iris {

EditToolbar::EditToolbar(QWidget* parent)
    : QWidget(parent) {
    setProperty("sidePanel", true);
    setMinimumWidth(290);
    setMaximumWidth(360);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    auto* title = new QLabel(QStringLiteral("图片编辑工作台"), this);
    title->setProperty("heading", true);
    root->addWidget(title);

    auto* tabs = new QTabWidget(this);
    tabs->setFocusPolicy(Qt::NoFocus);
    tabs->addTab(buildGeometryTab(), QStringLiteral("几何"));
    tabs->addTab(buildColorTab(), QStringLiteral("调色"));
    tabs->addTab(buildAnnotateTab(), QStringLiteral("标注"));
    root->addWidget(tabs, 1);

    // Persistent bottom Undo/Redo & Save bar
    auto* footer = new QWidget(this);
    auto* flay = new QVBoxLayout(footer);
    flay->setContentsMargins(0, 4, 0, 0);
    flay->setSpacing(6);

    auto* histRow = new QHBoxLayout();
    histRow->setSpacing(6);
    m_btnUndo = new QPushButton(QStringLiteral("撤销"), footer);
    m_btnRedo = new QPushButton(QStringLiteral("重做"), footer);
    m_btnCopyImg = new QPushButton(QStringLiteral("复制图像"), footer);
    histRow->addWidget(m_btnUndo);
    histRow->addWidget(m_btnRedo);
    histRow->addWidget(m_btnCopyImg);
    flay->addLayout(histRow);

    auto* saveRow = new QHBoxLayout();
    saveRow->setSpacing(6);
    m_btnSaveCopy = new QPushButton(QStringLiteral("另存副本..."), footer);
    m_btnSaveCopy->setProperty("accent", true);
    m_btnOverwrite = new QPushButton(QStringLiteral("覆盖原图"), footer);
    saveRow->addWidget(m_btnSaveCopy, 1);
    saveRow->addWidget(m_btnOverwrite, 1);
    flay->addLayout(saveRow);

    root->addWidget(footer, 0);

    // Prevent buttons, sliders, checkboxes, and combos from hijacking Space/Arrow shortcuts
    for (auto* w : findChildren<QPushButton*>()) w->setFocusPolicy(Qt::NoFocus);
    for (auto* w : findChildren<QSlider*>()) w->setFocusPolicy(Qt::NoFocus);
    for (auto* w : findChildren<QCheckBox*>()) w->setFocusPolicy(Qt::NoFocus);
    for (auto* w : findChildren<QComboBox*>()) w->setFocusPolicy(Qt::NoFocus);

    connect(m_btnUndo, &QPushButton::clicked, this, &EditToolbar::undoRequested);
    connect(m_btnRedo, &QPushButton::clicked, this, &EditToolbar::redoRequested);
    connect(m_btnSaveCopy, &QPushButton::clicked, this, &EditToolbar::saveCopyRequested);
    connect(m_btnOverwrite, &QPushButton::clicked, this, &EditToolbar::overwriteSaveRequested);
    connect(m_btnCopyImg, &QPushButton::clicked, this, &EditToolbar::copyImageRequested);

    syncUndoRedoState(false, false, false, false);
}

QWidget* EditToolbar::buildGeometryTab() {
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);

    auto* page = new QWidget(scroll);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(6, 8, 6, 8);
    lay->setSpacing(10);

    // 1. Crop group
    auto* cropGroup = new QGroupBox(QStringLiteral("裁剪"), page);
    auto* cropLay = new QVBoxLayout(cropGroup);
    cropLay->setSpacing(6);

    auto* cropRow1 = new QHBoxLayout();
    m_btnCropToggle = new QPushButton(QStringLiteral("框选裁剪"), cropGroup);
    m_btnCropToggle->setCheckable(true);
    m_cropAspectCombo = new QComboBox(cropGroup);
    m_cropAspectCombo->addItem(QStringLiteral("自由比例"), static_cast<int>(CropAspect::Free));
    m_cropAspectCombo->addItem(QStringLiteral("1 : 1"), static_cast<int>(CropAspect::Square1x1));
    m_cropAspectCombo->addItem(QStringLiteral("4 : 3"), static_cast<int>(CropAspect::Ratio4x3));
    m_cropAspectCombo->addItem(QStringLiteral("16 : 9"), static_cast<int>(CropAspect::Ratio16x9));
    m_cropAspectCombo->addItem(QStringLiteral("3 : 2"), static_cast<int>(CropAspect::Ratio3x2));
    m_cropAspectCombo->addItem(QStringLiteral("原图比例"), static_cast<int>(CropAspect::Original));
    cropRow1->addWidget(m_btnCropToggle, 1);
    cropRow1->addWidget(m_cropAspectCombo, 1);
    cropLay->addLayout(cropRow1);

    auto* cropRow2 = new QHBoxLayout();
    m_btnCropApply = new QPushButton(QStringLiteral("确认裁剪"), cropGroup);
    m_btnCropApply->setProperty("accent", true);
    m_btnCropApply->setEnabled(false);
    m_btnCropCancel = new QPushButton(QStringLiteral("取消"), cropGroup);
    m_btnCropCancel->setEnabled(false);
    cropRow2->addWidget(m_btnCropApply);
    cropRow2->addWidget(m_btnCropCancel);
    cropLay->addLayout(cropRow2);

    connect(m_btnCropToggle, &QPushButton::toggled, this, [this](bool on) {
        m_btnCropApply->setEnabled(on);
        m_btnCropCancel->setEnabled(on);
        if (on) {
            emit toolSelected(CanvasTool::Crop);
        } else {
            emit toolSelected(CanvasTool::Pan);
        }
    });
    connect(m_cropAspectCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() {
        emit cropAspectChanged(static_cast<CropAspect>(m_cropAspectCombo->currentData().toInt()));
    });
    connect(m_btnCropApply, &QPushButton::clicked, this, &EditToolbar::cropConfirmRequested);
    connect(m_btnCropCancel, &QPushButton::clicked, this, [this]() {
        m_btnCropToggle->setChecked(false);
        emit cropCancelRequested();
    });

    // 2. Rotate & Flip group
    auto* rotGroup = new QGroupBox(QStringLiteral("旋转与翻转"), page);
    auto* rotLay = new QVBoxLayout(rotGroup);
    rotLay->setSpacing(6);

    auto* quickGrid = new QGridLayout();
    quickGrid->setSpacing(6);
    auto* btnRotL = new QPushButton(QStringLiteral("左转 90°"), rotGroup);
    auto* btnRotR = new QPushButton(QStringLiteral("右转 90°"), rotGroup);
    auto* btnFlipH = new QPushButton(QStringLiteral("水平翻转"), rotGroup);
    auto* btnFlipV = new QPushButton(QStringLiteral("垂直翻转"), rotGroup);
    quickGrid->addWidget(btnRotL, 0, 0);
    quickGrid->addWidget(btnRotR, 0, 1);
    quickGrid->addWidget(btnFlipH, 1, 0);
    quickGrid->addWidget(btnFlipV, 1, 1);
    rotLay->addLayout(quickGrid);

    connect(btnRotL, &QPushButton::clicked, this, [this]() { emit rotate90Requested(false); });
    connect(btnRotR, &QPushButton::clicked, this, [this]() { emit rotate90Requested(true); });
    connect(btnFlipH, &QPushButton::clicked, this, [this]() { emit flipRequested(true, false); });
    connect(btnFlipV, &QPushButton::clicked, this, [this]() { emit flipRequested(false, true); });

    auto* angleRow = new QHBoxLayout();
    m_angleSlider = new QSlider(Qt::Horizontal, rotGroup);
    m_angleSlider->setRange(-450, 450); // 0.1 degree step
    m_angleSlider->setValue(0);
    m_angleSpin = new QDoubleSpinBox(rotGroup);
    m_angleSpin->setRange(-180.0, 180.0);
    m_angleSpin->setSingleStep(0.5);
    m_angleSpin->setDecimals(1);
    m_angleSpin->setSuffix(QStringLiteral("°"));
    m_angleSpin->setFixedWidth(74);
    angleRow->addWidget(new QLabel(QStringLiteral("角度:"), rotGroup));
    angleRow->addWidget(m_angleSlider, 1);
    angleRow->addWidget(m_angleSpin);
    rotLay->addLayout(angleRow);

    auto* angleActRow = new QHBoxLayout();
    angleActRow->setSpacing(6);
    auto* btnResetAngle = new QPushButton(QStringLiteral("归零"), rotGroup);
    auto* btnApplyAngle = new QPushButton(QStringLiteral("应用任意角度旋转"), rotGroup);
    btnApplyAngle->setProperty("accent", true);
    angleActRow->addWidget(btnResetAngle);
    angleActRow->addWidget(btnApplyAngle, 1);
    rotLay->addLayout(angleActRow);

    connect(m_angleSlider, &QSlider::valueChanged, this, [this](int val) {
        if (m_suppressAngleSignal) return;
        const double deg = val / 10.0;
        m_suppressAngleSignal = true;
        m_angleSpin->setValue(deg);
        m_suppressAngleSignal = false;
        emit rotationPreviewChanged(deg);
    });
    connect(m_angleSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double val) {
        if (m_suppressAngleSignal) return;
        m_suppressAngleSignal = true;
        m_angleSlider->setValue(std::clamp(static_cast<int>(std::lround(val * 10.0)), -450, 450));
        m_suppressAngleSignal = false;
        emit rotationPreviewChanged(val);
    });
    connect(btnResetAngle, &QPushButton::clicked, this, [this]() {
        resetRotationPreview();
    });
    connect(btnApplyAngle, &QPushButton::clicked, this, [this]() {
        const double deg = m_angleSpin->value();
        if (std::fabs(deg) >= 0.05) {
            resetRotationPreview();
            emit rotateArbitraryRequested(deg);
        }
    });

    // 3. Resize group
    auto* resizeGroup = new QGroupBox(QStringLiteral("修改分辨率"), page);
    auto* resizeLay = new QVBoxLayout(resizeGroup);
    resizeLay->setSpacing(6);

    auto* dimRow = new QHBoxLayout();
    m_widthSpin = new QSpinBox(resizeGroup);
    m_widthSpin->setRange(16, 16384);
    m_widthSpin->setSuffix(QStringLiteral(" px"));
    m_heightSpin = new QSpinBox(resizeGroup);
    m_heightSpin->setRange(16, 16384);
    m_heightSpin->setSuffix(QStringLiteral(" px"));
    dimRow->addWidget(new QLabel(QStringLiteral("宽:"), resizeGroup));
    dimRow->addWidget(m_widthSpin, 1);
    dimRow->addWidget(new QLabel(QStringLiteral("高:"), resizeGroup));
    dimRow->addWidget(m_heightSpin, 1);
    resizeLay->addLayout(dimRow);

    m_lockAspectCheck = new QCheckBox(QStringLiteral("锁定原始宽高比"), resizeGroup);
    m_lockAspectCheck->setChecked(true);
    resizeLay->addWidget(m_lockAspectCheck);

    auto* btnApplyResize = new QPushButton(QStringLiteral("应用尺寸缩放"), resizeGroup);
    resizeLay->addWidget(btnApplyResize);

    connect(m_widthSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int w) {
        if (!m_updatingSize && m_lockAspectCheck->isChecked() && m_aspectRatio > 0.0) {
            m_updatingSize = true;
            m_heightSpin->setValue(std::clamp(static_cast<int>(std::lround(w / m_aspectRatio)), 16, 16384));
            m_updatingSize = false;
        }
    });
    connect(m_heightSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int h) {
        if (!m_updatingSize && m_lockAspectCheck->isChecked() && m_aspectRatio > 0.0) {
            m_updatingSize = true;
            m_widthSpin->setValue(std::clamp(static_cast<int>(std::lround(h * m_aspectRatio)), 16, 16384));
            m_updatingSize = false;
        }
    });
    connect(btnApplyResize, &QPushButton::clicked, this, [this]() {
        emit resizeRequested(QSize(m_widthSpin->value(), m_heightSpin->value()));
    });

    lay->addWidget(cropGroup);
    lay->addWidget(rotGroup);
    lay->addWidget(resizeGroup);
    lay->addStretch(1);

    scroll->setWidget(page);
    return scroll;
}

QWidget* EditToolbar::buildColorTab() {
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);

    auto* page = new QWidget(scroll);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(6, 8, 6, 8);
    lay->setSpacing(10);

    auto makeSliderRow = [&](const QString& title, QSlider*& sliderOut, QLabel*& valOut) {
        auto* box = new QVBoxLayout();
        box->setSpacing(3);
        auto* top = new QHBoxLayout();
        auto* lbl = new QLabel(title, page);
        valOut = new QLabel(QStringLiteral("0"), page);
        valOut->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        valOut->setStyleSheet(QStringLiteral("font-family: Consolas, monospace;"));
        top->addWidget(lbl);
        top->addWidget(valOut);
        sliderOut = new QSlider(Qt::Horizontal, page);
        sliderOut->setRange(-100, 100);
        sliderOut->setValue(0);
        box->addLayout(top);
        box->addWidget(sliderOut);
        connect(sliderOut, &QSlider::valueChanged, this, [this, valOut](int v) {
            valOut->setText(QString::number(v));
            emitColorState();
        });
        return box;
    };

    auto* tuneGroup = new QGroupBox(QStringLiteral("基础调色（实时预览）"), page);
    auto* tuneLay = new QVBoxLayout(tuneGroup);
    tuneLay->setSpacing(8);
    tuneLay->addLayout(makeSliderRow(QStringLiteral("亮度"), m_brightSlider, m_brightVal));
    tuneLay->addLayout(makeSliderRow(QStringLiteral("对比度"), m_contrastSlider, m_contrastVal));
    tuneLay->addLayout(makeSliderRow(QStringLiteral("饱和度"), m_satSlider, m_satVal));
    tuneLay->addLayout(makeSliderRow(QStringLiteral("色温 (冷 ↔ 暖)"), m_tempSlider, m_tempVal));

    auto* filterGroup = new QGroupBox(QStringLiteral("快捷滤镜"), page);
    auto* filterLay = new QHBoxLayout(filterGroup);
    m_grayCheck = new QCheckBox(QStringLiteral("黑白灰度"), filterGroup);
    m_invertCheck = new QCheckBox(QStringLiteral("反色"), filterGroup);
    filterLay->addWidget(m_grayCheck);
    filterLay->addWidget(m_invertCheck);
    connect(m_grayCheck, &QCheckBox::toggled, this, [this]() { emitColorState(); });
    connect(m_invertCheck, &QCheckBox::toggled, this, [this]() { emitColorState(); });

    auto* actRow = new QHBoxLayout();
    auto* btnReset = new QPushButton(QStringLiteral("重置滑块"), page);
    auto* btnCommit = new QPushButton(QStringLiteral("应用到历史栈"), page);
    btnCommit->setProperty("accent", true);
    actRow->addWidget(btnReset);
    actRow->addWidget(btnCommit);

    connect(btnReset, &QPushButton::clicked, this, &EditToolbar::resetLiveColorRequested);
    connect(btnCommit, &QPushButton::clicked, this, &EditToolbar::commitLiveColorRequested);

    auto* tip = new QLabel(QStringLiteral("提示：在 GPU 硬件加速模式下调色通过 GLSL 着色器实时渲染，0 卡顿；保存时将自动应用当前调色效果。"), page);
    tip->setWordWrap(true);
    tip->setProperty("muted", true);
    tip->setStyleSheet(QStringLiteral("font-size: 11px;"));

    lay->addWidget(tuneGroup);
    lay->addWidget(filterGroup);
    lay->addLayout(actRow);
    lay->addWidget(tip);
    lay->addStretch(1);

    scroll->setWidget(page);
    return scroll;
}

QWidget* EditToolbar::buildAnnotateTab() {
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);

    auto* page = new QWidget(scroll);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(6, 8, 6, 8);
    lay->setSpacing(10);

    auto* toolGroup = new QGroupBox(QStringLiteral("标注工具"), page);
    auto* grid = new QGridLayout(toolGroup);
    grid->setSpacing(6);

    m_annotToolGroup = new QButtonGroup(this);
    m_annotToolGroup->setExclusive(true);

    struct ToolSpec {
        QString label;
        CanvasTool tool;
    };
    const ToolSpec specs[] = {
        {QStringLiteral("拖拽浏览"), CanvasTool::Pan},
        {QStringLiteral("矩形框"),   CanvasTool::AnnotateRect},
        {QStringLiteral("椭圆框"),   CanvasTool::AnnotateEllipse},
        {QStringLiteral("箭头"),     CanvasTool::AnnotateArrow},
        {QStringLiteral("画笔"),     CanvasTool::AnnotateBrush},
        {QStringLiteral("马赛克"),   CanvasTool::AnnotateMosaic},
        {QStringLiteral("文字"),     CanvasTool::AnnotateText}
    };

    int idx = 0;
    for (const auto& s : specs) {
        auto* btn = new QPushButton(s.label, toolGroup);
        btn->setCheckable(true);
        if (s.tool == CanvasTool::Pan) {
            m_btnAnnotPan = btn;
            btn->setChecked(true);
        }
        m_annotToolGroup->addButton(btn, static_cast<int>(s.tool));
        grid->addWidget(btn, idx / 2, idx % 2);
        ++idx;
    }

    connect(m_annotToolGroup, &QButtonGroup::idClicked, this, [this](int id) {
        if (m_btnCropToggle && m_btnCropToggle->isChecked()) {
            m_btnCropToggle->blockSignals(true);
            m_btnCropToggle->setChecked(false);
            m_btnCropToggle->blockSignals(false);
            m_btnCropApply->setEnabled(false);
            m_btnCropCancel->setEnabled(false);
        }
        emit toolSelected(static_cast<CanvasTool>(id));
    });

    // Color palette
    auto* styleGroup = new QGroupBox(QStringLiteral("颜色与笔触"), page);
    auto* styleLay = new QVBoxLayout(styleGroup);
    styleLay->setSpacing(8);

    auto* colorRow = new QHBoxLayout();
    colorRow->setSpacing(6);
    const QColor presets[] = {
        QColor(239, 68, 68),
        QColor(245, 158, 11),
        QColor(34, 197, 94),
        QColor(59, 130, 246),
        QColor(255, 255, 255),
        QColor(17, 24, 39)
    };
    for (const QColor& c : presets) {
        auto* sw = new QPushButton(styleGroup);
        sw->setFixedSize(24, 24);
        sw->setStyleSheet(QStringLiteral("background-color: %1; border: 1px solid #94A3B8; border-radius: 12px;")
                              .arg(c.name()));
        connect(sw, &QPushButton::clicked, this, [this, c]() {
            m_annotColor = c;
            updateColorSwatchButton();
            emitAnnotStyle();
        });
        colorRow->addWidget(sw);
    }
    m_btnColorCustom = new QPushButton(QStringLiteral("选色"), styleGroup);
    connect(m_btnColorCustom, &QPushButton::clicked, this, [this]() {
        const QColor chosen = QColorDialog::getColor(m_annotColor, this, QStringLiteral("选择标注颜色"));
        if (chosen.isValid()) {
            m_annotColor = chosen;
            updateColorSwatchButton();
            emitAnnotStyle();
        }
    });
    colorRow->addWidget(m_btnColorCustom, 1);
    styleLay->addLayout(colorRow);

    auto* paramGrid = new QGridLayout();
    paramGrid->setSpacing(6);

    m_strokeSpin = new QSpinBox(styleGroup);
    m_strokeSpin->setRange(1, 64);
    m_strokeSpin->setValue(5);
    m_strokeSpin->setSuffix(QStringLiteral(" px"));

    m_mosaicSpin = new QSpinBox(styleGroup);
    m_mosaicSpin->setRange(6, 64);
    m_mosaicSpin->setValue(16);
    m_mosaicSpin->setSuffix(QStringLiteral(" px"));

    m_fontSpin = new QSpinBox(styleGroup);
    m_fontSpin->setRange(12, 144);
    m_fontSpin->setValue(28);
    m_fontSpin->setSuffix(QStringLiteral(" pt"));

    paramGrid->addWidget(new QLabel(QStringLiteral("线条粗细:"), styleGroup), 0, 0);
    paramGrid->addWidget(m_strokeSpin, 0, 1);
    paramGrid->addWidget(new QLabel(QStringLiteral("马赛克粒度:"), styleGroup), 1, 0);
    paramGrid->addWidget(m_mosaicSpin, 1, 1);
    paramGrid->addWidget(new QLabel(QStringLiteral("文字大小:"), styleGroup), 2, 0);
    paramGrid->addWidget(m_fontSpin, 2, 1);
    styleLay->addLayout(paramGrid);

    connect(m_strokeSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this]() { emitAnnotStyle(); });
    connect(m_mosaicSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this]() { emitAnnotStyle(); });
    connect(m_fontSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this]() { emitAnnotStyle(); });
    updateColorSwatchButton();

    lay->addWidget(toolGroup);
    lay->addWidget(styleGroup);
    lay->addStretch(1);

    scroll->setWidget(page);
    return scroll;
}

void EditToolbar::updateColorSwatchButton() {
    if (!m_btnColorCustom) return;
    m_btnColorCustom->setStyleSheet(
        QStringLiteral("border-left: 10px solid %1;").arg(m_annotColor.name()));
}

void EditToolbar::syncImageSize(const QSize& size) {
    if (!size.isValid() || size.isEmpty()) {
        return;
    }
    m_updatingSize = true;
    m_aspectRatio = static_cast<double>(size.width()) / static_cast<double>(size.height());
    m_widthSpin->setValue(size.width());
    m_heightSpin->setValue(size.height());
    m_updatingSize = false;
}

void EditToolbar::syncColorAdjustments(const ColorAdjustments& adj) {
    m_suppressColorSignal = true;
    const int br = static_cast<int>(std::lround(adj.brightness * 100.0f));
    const int ct = static_cast<int>(std::lround(adj.contrast * 100.0f));
    const int sa = static_cast<int>(std::lround(adj.saturation * 100.0f));
    const int tp = static_cast<int>(std::lround(adj.temperature * 100.0f));

    m_brightSlider->setValue(br);
    m_brightVal->setText(QString::number(br));
    m_contrastSlider->setValue(ct);
    m_contrastVal->setText(QString::number(ct));
    m_satSlider->setValue(sa);
    m_satVal->setText(QString::number(sa));
    m_tempSlider->setValue(tp);
    m_tempVal->setText(QString::number(tp));
    m_grayCheck->setChecked(adj.grayscale);
    m_invertCheck->setChecked(adj.invert);
    m_suppressColorSignal = false;
}

void EditToolbar::syncUndoRedoState(bool canUndo, bool canRedo, bool isDirty, bool canOverwrite) {
    m_btnUndo->setEnabled(canUndo);
    m_btnRedo->setEnabled(canRedo);
    m_btnOverwrite->setEnabled(isDirty && canOverwrite);
}

void EditToolbar::resetToolToPan() {
    if (m_btnCropToggle) {
        m_btnCropToggle->blockSignals(true);
        m_btnCropToggle->setChecked(false);
        m_btnCropToggle->blockSignals(false);
        m_btnCropApply->setEnabled(false);
        m_btnCropCancel->setEnabled(false);
    }
    if (m_btnAnnotPan) {
        m_btnAnnotPan->setChecked(true);
    }
}

void EditToolbar::resetRotationPreview() {
    m_suppressAngleSignal = true;
    if (m_angleSlider) m_angleSlider->setValue(0);
    if (m_angleSpin) m_angleSpin->setValue(0.0);
    m_suppressAngleSignal = false;
    emit rotationPreviewChanged(0.0);
}

int EditToolbar::currentStrokeWidth() const { return m_strokeSpin ? m_strokeSpin->value() : 5; }
int EditToolbar::currentMosaicBlockSize() const { return m_mosaicSpin ? m_mosaicSpin->value() : 16; }
int EditToolbar::currentFontSize() const { return m_fontSpin ? m_fontSpin->value() : 28; }

void EditToolbar::emitColorState() {
    if (m_suppressColorSignal) {
        return;
    }
    ColorAdjustments adj;
    adj.brightness = m_brightSlider->value() / 100.0f;
    adj.contrast = m_contrastSlider->value() / 100.0f;
    adj.saturation = m_satSlider->value() / 100.0f;
    adj.temperature = m_tempSlider->value() / 100.0f;
    adj.grayscale = m_grayCheck->isChecked();
    adj.invert = m_invertCheck->isChecked();
    emit liveColorChanged(adj);
}

void EditToolbar::emitAnnotStyle() {
    emit annotationStyleChanged(m_annotColor, currentStrokeWidth(), currentMosaicBlockSize(), currentFontSize());
}

} // namespace iris
