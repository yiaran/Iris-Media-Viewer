#pragma once

#include "image/CanvasInteraction.h"
#include "image/IImageCanvas.h"

#include <QOpenGLBuffer>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLWidget>
#include <QPointer>

namespace iris {

// GPU hardware-accelerated renderer: OpenGL texture + real-time GLSL color-grading & rotation shader
class GpuImageCanvas : public QOpenGLWidget, protected QOpenGLFunctions, public IImageCanvas {
    Q_OBJECT

public:
    explicit GpuImageCanvas(CanvasInteraction* interaction, QWidget* parent = nullptr);
    ~GpuImageCanvas() override;

    QWidget* widget() override { return this; }
    QString backendName() const override { return m_rendererInfo; }
    bool isHardwareAccelerated() const override { return m_glReady; }
    void onImageUpdated() override;
    void onColorAdjustmentsUpdated() override;
    void requestRepaint() override { update(); }

signals:
    void imagePainted();
    void hardwareInitFailed(const QString& reason);
    void rendererInfoReady(const QString& name);

protected:
    void initializeGL() override;
    void paintGL() override;
    void resizeGL(int w, int h) override;

    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    void uploadTextureIfNeeded();
    void cleanupGL();
    void onContextAboutToBeDestroyed();

    CanvasInteraction* m_interaction = nullptr;
    QPointer<QOpenGLContext> m_connectedContext;
    QOpenGLShaderProgram m_program;
    QOpenGLBuffer m_vbo{QOpenGLBuffer::VertexBuffer};
    GLuint m_textureId = 0;
    QSize m_textureSize;
    bool m_mipsValid = false;
    int m_maxTextureSize = 4096;
    bool m_glReady = false;
    bool m_textureDirty = false;
    bool m_pendingSwap = false;
    bool m_hasTexture = false;
    QString m_rendererInfo = QStringLiteral("GPU 硬件加速 (OpenGL)");

    // Cached GLSL attribute / uniform locations
    int m_locPos = -1;
    int m_locUv = -1;
    int m_locHalfSizePx = -1;
    int m_locCenterPx = -1;
    int m_locViewportPx = -1;
    int m_locRotCosSin = -1;
    int m_locBrightness = -1;
    int m_locContrast = -1;
    int m_locSaturation = -1;
    int m_locTemperature = -1;
    int m_locGrayscale = -1;
    int m_locInvert = -1;
    int m_locTexture = -1;
};

} // namespace iris
