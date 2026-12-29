#include "image/GpuImageCanvas.h"

#include <QKeyEvent>
#include <QMetaObject>
#include <QOpenGLContext>
#include <QPainter>
#include <QVector2D>
#include <algorithm>
#include <cmath>

namespace iris {

namespace {

constexpr double kPi = 3.14159265358979323846;

// Portable GLSL 1.20 / OpenGL 2.1+ shader with aspect-correct pixel-space live rotation
const char* kVertexShaderSrc = R"(
attribute vec2 aPos;
attribute vec2 aTexCoord;
varying vec2 vTexCoord;
uniform vec2 uHalfSizePx;
uniform vec2 uCenterPx;
uniform vec2 uViewportPx;
uniform vec2 uRotCosSin;

void main() {
    vec2 localPx = vec2(aPos.x * uHalfSizePx.x, -aPos.y * uHalfSizePx.y);
    vec2 rotPx = vec2(
        localPx.x * uRotCosSin.x - localPx.y * uRotCosSin.y,
        localPx.x * uRotCosSin.y + localPx.y * uRotCosSin.x
    );
    vec2 screenPx = uCenterPx + rotPx;
    vec2 ndc = vec2(
        (screenPx.x / uViewportPx.x) * 2.0 - 1.0,
        1.0 - (screenPx.y / uViewportPx.y) * 2.0
    );
    gl_Position = vec4(ndc, 0.0, 1.0);
    vTexCoord = aTexCoord;
}
)";

const char* kFragmentShaderSrc = R"(
uniform sampler2D uTexture;
uniform float uBrightness;
uniform float uContrast;
uniform float uSaturation;
uniform float uTemperature;
uniform int uGrayscale;
uniform int uInvert;
varying vec2 vTexCoord;

void main() {
    vec4 tex = texture2D(uTexture, vTexCoord);
    float a = tex.a;
    if (a <= 0.0001) {
        gl_FragColor = vec4(0.0);
        return;
    }

    // Un-premultiply before color adjustments so math matches CPU ImageProcessor identically
    vec3 rgb = tex.rgb / a;

    // 1. Brightness
    rgb += vec3(uBrightness * 0.5);

    // 2. Contrast
    float contrastFactor = (uContrast >= 0.0)
        ? (1.0 / max(0.05, 1.0 - uContrast * 0.85))
        : (1.0 + uContrast * 0.85);
    rgb = (rgb - 0.5) * contrastFactor + 0.5;

    // 3. Temperature
    rgb.r += uTemperature * 0.14;
    rgb.g += uTemperature * 0.02;
    rgb.b -= uTemperature * 0.14;

    // 4. Saturation
    float luma = dot(rgb, vec3(0.2126, 0.7152, 0.0722));
    rgb = mix(vec3(luma), rgb, 1.0 + uSaturation);

    // 5. Grayscale
    if (uGrayscale != 0) {
        float gLuma = dot(rgb, vec3(0.2126, 0.7152, 0.0722));
        rgb = vec3(gLuma);
    }

    // 6. Invert
    if (uInvert != 0) {
        rgb = vec3(1.0) - rgb;
    }

    rgb = clamp(rgb, 0.0, 1.0);
    gl_FragColor = vec4(rgb * a, a);
}
)";

} // namespace

GpuImageCanvas::GpuImageCanvas(CanvasInteraction* interaction, QWidget* parent)
    : QOpenGLWidget(parent)
    , m_interaction(interaction) {
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setUpdateBehavior(QOpenGLWidget::NoPartialUpdate);
    connect(this, &QOpenGLWidget::frameSwapped, this, [this] {
        if (m_pendingSwap) {
            m_pendingSwap = false;
            emit imagePainted();
        }
    });
}

GpuImageCanvas::~GpuImageCanvas() {
    if (m_connectedContext) {
        disconnect(m_connectedContext, &QOpenGLContext::aboutToBeDestroyed,
                   this, &GpuImageCanvas::onContextAboutToBeDestroyed);
        m_connectedContext.clear();
    }
    if (context() && context()->isValid()) {
        makeCurrent();
        cleanupGL();
        doneCurrent();
    }
}

void GpuImageCanvas::onContextAboutToBeDestroyed() {
    if (context() && context()->isValid()) {
        makeCurrent();
        cleanupGL();
        doneCurrent();
    }
    m_connectedContext.clear();
}

void GpuImageCanvas::cleanupGL() {
    if (m_textureId != 0 && m_glReady) {
        glDeleteTextures(1, &m_textureId);
    }
    m_textureId = 0;
    m_textureSize = {};
    m_mipsValid = false;
    if (m_vbo.isCreated()) {
        m_vbo.destroy();
    }
    m_program.removeAllShaders();
    m_glReady = false;
    m_hasTexture = false;
    m_textureDirty = true;
}

void GpuImageCanvas::initializeGL() {
    if (!context() || !context()->isValid()) {
        QMetaObject::invokeMethod(this, [this]() {
            emit hardwareInitFailed(QStringLiteral("无法创建有效的 OpenGL 上下文"));
        }, Qt::QueuedConnection);
        return;
    }

    if (m_connectedContext != context()) {
        if (m_connectedContext) {
            disconnect(m_connectedContext, &QOpenGLContext::aboutToBeDestroyed,
                       this, &GpuImageCanvas::onContextAboutToBeDestroyed);
        }
        m_connectedContext = context();
        connect(m_connectedContext, &QOpenGLContext::aboutToBeDestroyed,
                this, &GpuImageCanvas::onContextAboutToBeDestroyed, Qt::DirectConnection);
    }

    initializeOpenGLFunctions();

    const char* rendererStr = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    const QString rendererName = rendererStr ? QString::fromLatin1(rendererStr) : QString();
    if (rendererName.contains(QStringLiteral("GDI Generic"), Qt::CaseInsensitive)) {
        QMetaObject::invokeMethod(this, [this]() {
            emit hardwareInitFailed(QStringLiteral("检测到纯软件 GDI OpenGL 1.1，自动切换为 CPU 优化渲染"));
        }, Qt::QueuedConnection);
        return;
    }

    GLint maxTex = 4096;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTex);
    m_maxTextureSize = std::max(2048, static_cast<int>(maxTex));

    if (!rendererName.isEmpty()) {
        m_rendererInfo = QStringLiteral("GPU 硬件加速 (%1)").arg(rendererName);
        QMetaObject::invokeMethod(this, [this, info = m_rendererInfo]() {
            emit rendererInfoReady(info);
        }, Qt::QueuedConnection);
    }

    m_program.removeAllShaders();
    if (!m_program.addShaderFromSourceCode(QOpenGLShader::Vertex, kVertexShaderSrc) ||
        !m_program.addShaderFromSourceCode(QOpenGLShader::Fragment, kFragmentShaderSrc) ||
        !m_program.link()) {
        const QString log = m_program.log();
        QMetaObject::invokeMethod(this, [this, log]() {
            emit hardwareInitFailed(QStringLiteral("GLSL 着色器编译失败：%1").arg(log));
        }, Qt::QueuedConnection);
        return;
    }

    m_locPos = m_program.attributeLocation("aPos");
    m_locUv = m_program.attributeLocation("aTexCoord");
    m_locHalfSizePx = m_program.uniformLocation("uHalfSizePx");
    m_locCenterPx = m_program.uniformLocation("uCenterPx");
    m_locViewportPx = m_program.uniformLocation("uViewportPx");
    m_locRotCosSin = m_program.uniformLocation("uRotCosSin");
    m_locBrightness = m_program.uniformLocation("uBrightness");
    m_locContrast = m_program.uniformLocation("uContrast");
    m_locSaturation = m_program.uniformLocation("uSaturation");
    m_locTemperature = m_program.uniformLocation("uTemperature");
    m_locGrayscale = m_program.uniformLocation("uGrayscale");
    m_locInvert = m_program.uniformLocation("uInvert");
    m_locTexture = m_program.uniformLocation("uTexture");

    // Unit quad [-1, 1] x [-1, 1] with standard top-left image UV coordinates
    static const float kQuadVertices[] = {
        // pos.x, pos.y,  u,    v
        -1.0f,  1.0f,  0.0f, 0.0f,
         1.0f,  1.0f,  1.0f, 0.0f,
        -1.0f, -1.0f,  0.0f, 1.0f,
         1.0f, -1.0f,  1.0f, 1.0f
    };

    if (m_vbo.isCreated()) {
        m_vbo.destroy();
    }
    m_vbo.create();
    m_vbo.bind();
    m_vbo.allocate(kQuadVertices, sizeof(kQuadVertices));
    m_vbo.release();

    if (m_textureId != 0) {
        glDeleteTextures(1, &m_textureId);
        m_textureId = 0;
        m_textureSize = {};
        m_mipsValid = false;
    }
    glGenTextures(1, &m_textureId);
    m_glReady = true;
    m_textureDirty = true;
}

void GpuImageCanvas::uploadTextureIfNeeded() {
    if (!m_glReady || !m_textureDirty) {
        return;
    }
    m_textureDirty = false;
    m_hasTexture = false;

    const QImage& src = m_interaction->state().image;
    if (!src.isNull() && !m_textureId) glGenTextures(1, &m_textureId);
    if (src.isNull() || m_textureId == 0) {
        return;
    }

    QImage upload = src;
    if (upload.width() > m_maxTextureSize || upload.height() > m_maxTextureSize) {
        upload = upload.scaled(m_maxTextureSize, m_maxTextureSize,
                               Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    GLenum layout = GL_RGBA;
#if Q_BYTE_ORDER == Q_LITTLE_ENDIAN
    // Desktop GL can read Qt's native BGRA bytes without a full-image swizzle.
    if (!context()->isOpenGLES() && (upload.format() == QImage::Format_RGB32 ||
            upload.format() == QImage::Format_ARGB32_Premultiplied)) {
        layout = 0x80E1; // GL_BGRA, absent from some OpenGL ES headers
    } else
#endif
    if (upload.format() != QImage::Format_RGBA8888_Premultiplied) {
        upload = upload.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    }
    if (upload.isNull()) return;
    if (upload.bytesPerLine() != upload.width() * 4) upload = upload.copy();
    if (upload.isNull()) return;

    glBindTexture(GL_TEXTURE_2D, m_textureId);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    if (m_textureSize == upload.size()) {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, upload.width(), upload.height(),
                        layout, GL_UNSIGNED_BYTE, upload.constBits());
    } else {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, upload.width(), upload.height(), 0,
                     layout, GL_UNSIGNED_BYTE, upload.constBits());
        m_textureSize = upload.size();
    }
    m_mipsValid = false;
    glBindTexture(GL_TEXTURE_2D, 0);
    m_hasTexture = true;
}

void GpuImageCanvas::onImageUpdated() {
    m_pendingSwap = false;
    m_textureDirty = true;
    if (m_interaction->state().image.isNull() && m_textureId && m_glReady && isValid()) {
        makeCurrent();
        glDeleteTextures(1, &m_textureId);
        m_textureId = 0;
        m_textureSize = {};
        m_mipsValid = false;
        m_hasTexture = false;
        doneCurrent();
    }
    update();
}

void GpuImageCanvas::onColorAdjustmentsUpdated() {
    // Zero-cost real-time GPU uniform update!
    update();
}

void GpuImageCanvas::paintGL() {
    const auto& st = m_interaction->state();
    const QColor bg = st.darkTheme ? QColor(17, 19, 23) : QColor(238, 241, 246);

    QPainter painter(this);
    painter.fillRect(rect(), bg);

    if (st.image.isNull()) {
        return;
    }

    const QRectF dstRect = m_interaction->imageRectOnWidget(size());
    const bool hasRot = std::fabs(st.previewRotationDeg) >= 0.05;
    if (hasRot) {
        painter.save();
        painter.translate(dstRect.center());
        painter.rotate(st.previewRotationDeg);
        m_interaction->paintCheckerboard(
            painter, QRectF(-dstRect.width() * 0.5, -dstRect.height() * 0.5, dstRect.width(), dstRect.height()));
        painter.restore();
    } else {
        m_interaction->paintCheckerboard(painter, dstRect);
    }

    if (m_glReady) {
        painter.beginNativePainting();
        uploadTextureIfNeeded();

        if (m_hasTexture && width() > 0 && height() > 0) {
            const qreal dpr = std::max<qreal>(1.0, devicePixelRatioF());
            glViewport(0, 0,
                       static_cast<GLsizei>(std::lround(width() * dpr)),
                       static_cast<GLsizei>(std::lround(height() * dpr)));

            glDisable(GL_DEPTH_TEST);
            glEnable(GL_BLEND);
            glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA); // Premultiplied alpha blending

            m_program.bind();
            m_vbo.bind();

            const double rad = st.previewRotationDeg * (kPi / 180.0);
            m_program.setUniformValue(m_locHalfSizePx,
                                      QVector2D(static_cast<float>(dstRect.width() * 0.5),
                                                static_cast<float>(dstRect.height() * 0.5)));
            m_program.setUniformValue(m_locCenterPx,
                                      QVector2D(static_cast<float>(dstRect.center().x()),
                                                static_cast<float>(dstRect.center().y())));
            m_program.setUniformValue(m_locViewportPx,
                                      QVector2D(static_cast<float>(width()),
                                                static_cast<float>(height())));
            m_program.setUniformValue(m_locRotCosSin,
                                      QVector2D(static_cast<float>(std::cos(rad)),
                                                static_cast<float>(std::sin(rad))));
            m_program.setUniformValue(m_locBrightness, st.colorAdj.brightness);
            m_program.setUniformValue(m_locContrast, st.colorAdj.contrast);
            m_program.setUniformValue(m_locSaturation, st.colorAdj.saturation);
            m_program.setUniformValue(m_locTemperature, st.colorAdj.temperature);
            m_program.setUniformValue(m_locGrayscale, st.colorAdj.grayscale ? 1 : 0);
            m_program.setUniformValue(m_locInvert, st.colorAdj.invert ? 1 : 0);
            m_program.setUniformValue(m_locTexture, 0);

            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, m_textureId);
            const bool downscale = dstRect.width() * dpr < m_textureSize.width() ||
                                   dstRect.height() * dpr < m_textureSize.height();
            if (downscale && !m_mipsValid) {
                glGenerateMipmap(GL_TEXTURE_2D);
                m_mipsValid = true;
            }
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                            downscale ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER,
                            (st.zoom >= 4.0 && !hasRot) ? GL_NEAREST : GL_LINEAR);

            m_program.enableAttributeArray(m_locPos);
            m_program.enableAttributeArray(m_locUv);
            m_program.setAttributeBuffer(m_locPos, GL_FLOAT, 0, 2, 4 * sizeof(float));
            m_program.setAttributeBuffer(m_locUv, GL_FLOAT, 2 * sizeof(float), 2, 4 * sizeof(float));

            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            m_pendingSwap = dstRect.intersects(QRectF(rect()));

            m_program.disableAttributeArray(m_locPos);
            m_program.disableAttributeArray(m_locUv);
            glBindTexture(GL_TEXTURE_2D, 0);
            m_vbo.release();
            m_program.release();
            glDisable(GL_BLEND);
        }
        painter.endNativePainting();
    } else {
        // Emergency software draw while fallback switches over
        painter.save();
        if (hasRot) {
            painter.translate(dstRect.center());
            painter.rotate(st.previewRotationDeg);
            painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
            painter.drawImage(QRectF(-dstRect.width() * 0.5, -dstRect.height() * 0.5,
                                     dstRect.width(), dstRect.height()), st.image);
        } else {
            painter.setRenderHint(QPainter::SmoothPixmapTransform, st.zoom < 4.0);
            painter.drawImage(dstRect, st.image);
        }
        painter.restore();
    }

    m_interaction->paintOverlays(painter, size());
    if (!m_glReady) m_pendingSwap = dstRect.intersects(QRectF(rect()));
}

void GpuImageCanvas::resizeGL(int w, int h) {
    Q_UNUSED(w);
    Q_UNUSED(h);
    if (m_interaction && m_interaction->state().fitMode == FitMode::FitToWindow) {
        m_interaction->fitToWindow(size());
    }
}

void GpuImageCanvas::mousePressEvent(QMouseEvent* event) {
    if (m_interaction) m_interaction->handleMousePress(event, this);
}

void GpuImageCanvas::mouseMoveEvent(QMouseEvent* event) {
    if (m_interaction) m_interaction->handleMouseMove(event, this);
}

void GpuImageCanvas::mouseReleaseEvent(QMouseEvent* event) {
    if (m_interaction) m_interaction->handleMouseRelease(event, this);
}

void GpuImageCanvas::mouseDoubleClickEvent(QMouseEvent* event) {
    if (m_interaction) m_interaction->handleMouseDoubleClick(event, this);
}

void GpuImageCanvas::wheelEvent(QWheelEvent* event) {
    if (m_interaction) m_interaction->handleWheel(event, this);
}

void GpuImageCanvas::leaveEvent(QEvent* event) {
    QOpenGLWidget::leaveEvent(event);
    if (m_interaction) m_interaction->handleLeave(this);
}

void GpuImageCanvas::keyPressEvent(QKeyEvent* event) {
    if (m_interaction && m_interaction->handleKeyPress(event)) {
        event->accept();
        return;
    }
    QOpenGLWidget::keyPressEvent(event);
}

} // namespace iris
