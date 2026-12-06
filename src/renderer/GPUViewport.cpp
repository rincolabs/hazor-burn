#include "GPUViewport.hpp"
#include "core/CrashHandler.hpp"
#include "core/Document.hpp"
#include "core/Layer.hpp"
#include "core/LayerTreeNode.hpp"
#include "core/SelectionMask.hpp"
#include "core/LayerEffect.hpp"
#include "engine/ShapeVectorRenderer.hpp"
#include "shape/CompoundFill.hpp"
#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"
#include "transform/ObjectBounds.hpp"
#include "transform/TransformController.hpp"
#include "text/TextGeometry.hpp"
#include "text/TextRenderer.hpp"
#include "text/TextVectorizer.hpp"
#include "text/TextLayoutEngine.hpp"
#include "text/TextEditorController.hpp"
#include "LayerCompositor.hpp"
#include "renderer/VectorPassDebug.hpp"
#include "color/ColorManagementService.hpp"
#include "color/DisplayProfileService.hpp"
// Complete type needed here: ~GPUViewport() (below) destroys
// std::unique_ptr<cam::Toolpath> m_toolpathCache, which is only
// forward-declared in GPUViewport.hpp.
#include "cam/Toolpath.hpp"

#include <QPainter>
#include <QDebug>
#include <algorithm>
#include <cstring>

#include <QOpenGLExtraFunctions>
#include <QOpenGLContext>
#include <QMatrix4x4>
#include <cmath>
#include <array>

// ── Static helpers ─────────────────────────────────────────────

namespace {
void uploadR8TextureFromImage(const QImage& image)
{
    GLint prevUnpackAlignment = 4;
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &prevUnpackAlignment);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8,
                 image.width(), image.height(),
                 0, GL_RED, GL_UNSIGNED_BYTE,
                 image.constBits());
    glPixelStorei(GL_UNPACK_ALIGNMENT, prevUnpackAlignment);
}

// Uploads a full-resolution RGBA8 bake (effected image / styled base) into
// `texture`, creating it on first use. Shared by the cache-backed uploads in
// syncLayersToGpu and their interim-preview variants, so both place the same
// filtering/wrap state on the texture (see StyleBakePool::InterimBake).
void uploadRgba8Texture(unsigned int& texture, const QImage& image)
{
    if (texture == 0)
        glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8,
                 image.width(), image.height(),
                 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 image.constBits());
}

void readR8TextureToImage(QImage& image)
{
    GLint prevPackAlignment = 4;
    glGetIntegerv(GL_PACK_ALIGNMENT, &prevPackAlignment);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RED, GL_UNSIGNED_BYTE,
                  image.bits());
    glPixelStorei(GL_PACK_ALIGNMENT, prevPackAlignment);
}
} // namespace

bool GPUViewport::needsShaderBlend(int blendMode)
{
    return blend::needsShaderBlend(static_cast<BlendMode>(blendMode));
}

void GPUViewport::applyFixedBlend(int blendMode)
{
    // Straight-alpha "over". RGB uses (SRC_ALPHA, ONE_MINUS_SRC_ALPHA); the alpha
    // channel must accumulate as (ONE, ONE_MINUS_SRC_ALPHA), NOT the same factors
    // as RGB. With a single glBlendFunc, alpha would compute as
    // src.a*src.a + dst.a*(1-src.a), so a 50% dab edge over an opaque layer yields
    // 0.75 instead of 1.0. That deficit is invisible on the (opaque) screen, but
    // when a blend mode forces the live stack into a transparent isolation FBO
    // (see LayerCompositor::composite), the reduced FBO alpha lets the checkerboard
    // bleed through semi-transparent dab/effect edges, diverging from the CPU
    // projection. glBlendFuncSeparate keeps dst.a = src.a + dst.a*(1-src.a).
    switch (static_cast<BlendMode>(blendMode)) {
    case BlendMode::Normal:
    default:
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
                            GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glBlendEquation(GL_FUNC_ADD);
        break;
    }
}

// ── Constructor / Destructor ───────────────────────────────────

GPUViewport::GPUViewport() = default;
GPUViewport::~GPUViewport()
{
    CrashHandler::breadcrumb("~GPUViewport: enter");
    m_projection.releaseGL();
    CrashHandler::breadcrumb("~GPUViewport: projection released");
    if (m_mainProg)     delete m_mainProg;
    if (m_solidProg)    delete m_solidProg;
    if (m_blendProg)    delete m_blendProg;
    if (m_selectProg)   delete m_selectProg;
    if (m_rubylithProg) delete m_rubylithProg;
    if (m_grayProg)     delete m_grayProg;
    if (m_adjustProg)   delete m_adjustProg;
    if (m_displayProg)  delete m_displayProg;
    if (m_gridProg)     delete m_gridProg;
    if (m_curveLutTex)      glDeleteTextures(1, &m_curveLutTex);
    if (m_displayLutTex)    glDeleteTextures(1, &m_displayLutTex);
    if (m_sceneTex)         glDeleteTextures(1, &m_sceneTex);
    if (m_sceneFbo)         glDeleteFramebuffers(1, &m_sceneFbo);
    if (m_clipTex)          glDeleteTextures(1, &m_clipTex);
    if (m_clipFbo)          glDeleteFramebuffers(1, &m_clipFbo);
    // Viewport- and document-sized attachments that outlived every earlier
    // version of this destructor: the selection mask is GL_R8 at document
    // size and the blend target GL_RGBA8 at viewport size, so a closed tab
    // used to strand both for the lifetime of the GL context.
    if (m_selectMaskTexture) glDeleteTextures(1, &m_selectMaskTexture);
    if (m_checkerTexture)    glDeleteTextures(1, &m_checkerTexture);
    if (m_vectorTexture)     glDeleteTextures(1, &m_vectorTexture);
    if (m_originMarker.texture) glDeleteTextures(1, &m_originMarker.texture);
    if (m_blendTex)          glDeleteTextures(1, &m_blendTex);
    if (m_blendFbo)          glDeleteFramebuffers(1, &m_blendFbo);
    // m_compositeBaseFbo is deliberately NOT freed here: it is never generated,
    // only aliased to m_sceneFbo by beginManagedComposite(). Deleting it would
    // hand the driver a name this viewport does not own and that the m_sceneFbo
    // line above has already released.
    CrashHandler::breadcrumb("~GPUViewport: done");
}

// ── Initialize ─────────────────────────────────────────────────

void GPUViewport::initialize()
{
    initializeOpenGLFunctions();
    initShaders();
    initQuad();
    initInstancedQuad();
    initFboQuad();
    initCheckerTexture();
    m_tileRenderer.initGL();
}

void GPUViewport::initQuad()
{
    m_vao.create();
    m_vao.bind();
    m_vbo.create();
    m_vbo.bind();
    m_vbo.allocate(quadVertices, sizeof(quadVertices));
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(QuadVertex), nullptr);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(QuadVertex),
                          reinterpret_cast<const void*>(offsetof(QuadVertex, u)));
    glEnableVertexAttribArray(1);
    m_vao.release();
}

// ── Instanced rendering VAO ─────────────────────────────────────

// Per-instance data layout (aligned to 4 bytes):
// [0..15]  mvp — mat4 (column-major, 16 floats)
// [16..17] uvOffset — vec2 (2 floats)
// [18..19] uvScale — vec2 (2 floats)
// total: 20 floats = 80 bytes
struct alignas(16) InstanceData {
    float mvp[16]{};
    float uvOffset[2]{};
    float uvScale[2]{};
};

void GPUViewport::initInstancedQuad()
{
    auto* ctx = QOpenGLContext::currentContext();
    auto* glx = ctx ? ctx->extraFunctions() : nullptr;
    if (!glx) return;

    m_instancedVao.create();
    m_instancedVao.bind();

    // Reuse the same vertex buffer (pos + uv)
    m_vbo.bind();

    // Location 0: pos (vec2) — per-vertex, divisor=0
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(QuadVertex), nullptr);
    glEnableVertexAttribArray(0);

    // Location 1: uv (vec2) — per-vertex, divisor=0
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(QuadVertex),
                          reinterpret_cast<const void*>(offsetof(QuadVertex, u)));
    glEnableVertexAttribArray(1);

    // Set up instance data buffer
    m_instancedVbo.create();
    m_instancedVbo.bind();

    // Location 2: aMvp0 (vec4) — per-instance, divisor=1
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(InstanceData),
                          reinterpret_cast<const void*>(0));
    glEnableVertexAttribArray(2);
    glx->glVertexAttribDivisor(2, 1);

    // Location 3: aMvp1 (vec4)
    glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, sizeof(InstanceData),
                          reinterpret_cast<const void*>(16));
    glEnableVertexAttribArray(3);
    glx->glVertexAttribDivisor(3, 1);

    // Location 4: aMvp2 (vec4)
    glVertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, sizeof(InstanceData),
                          reinterpret_cast<const void*>(32));
    glEnableVertexAttribArray(4);
    glx->glVertexAttribDivisor(4, 1);

    // Location 5: aMvp3 (vec4)
    glVertexAttribPointer(5, 4, GL_FLOAT, GL_FALSE, sizeof(InstanceData),
                          reinterpret_cast<const void*>(48));
    glEnableVertexAttribArray(5);
    glx->glVertexAttribDivisor(5, 1);

    // Location 6: aUvOffset (vec2)
    glVertexAttribPointer(6, 2, GL_FLOAT, GL_FALSE, sizeof(InstanceData),
                          reinterpret_cast<const void*>(64));
    glEnableVertexAttribArray(6);
    glx->glVertexAttribDivisor(6, 1);

    // Location 7: aUvScale (vec2)
    glVertexAttribPointer(7, 2, GL_FLOAT, GL_FALSE, sizeof(InstanceData),
                          reinterpret_cast<const void*>(72));
    glEnableVertexAttribArray(7);
    glx->glVertexAttribDivisor(7, 1);

    m_instancedVao.release();
}

void GPUViewport::uploadInstanceData(const std::vector<TileDraw>& tiles)
{
    if (tiles.empty()) return;

    std::vector<InstanceData> data(tiles.size());
    for (size_t i = 0; i < tiles.size(); ++i) {
        const auto& td = tiles[i];
        // Store mvp as float array (column-major, already computed in td.mvp)
        std::memcpy(data[i].mvp, td.mvp.constData(), 16 * sizeof(float));
        data[i].uvOffset[0] = td.uvOffset.x();
        data[i].uvOffset[1] = td.uvOffset.y();
        data[i].uvScale[0]  = td.uvScale.x();
        data[i].uvScale[1]  = td.uvScale.y();
    }

    m_instancedVbo.bind();
    m_instancedVbo.allocate(data.data(),
                            static_cast<int>(data.size() * sizeof(InstanceData)));
}

void GPUViewport::drawInstanced(int tileCount)
{
    if (tileCount <= 0) return;
    auto* ctx = QOpenGLContext::currentContext();
    auto* glx = ctx ? ctx->extraFunctions() : nullptr;
    if (!glx) return;

    m_instancedVao.bind();
    m_mainProg->setUniformValue(m_mainU.instanced, 1);
    glx->glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, tileCount);
    m_instancedVao.release();
    m_mainProg->setUniformValue(m_mainU.instanced, 0);
}

void GPUViewport::initFboQuad()
{
    m_fboVao.create();
    m_fboVao.bind();
    m_fboVbo.create();
    m_fboVbo.bind();
    m_fboVbo.allocate(quadVertices, sizeof(quadVertices));
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(QuadVertex), nullptr);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(QuadVertex),
                          reinterpret_cast<const void*>(offsetof(QuadVertex, u)));
    glEnableVertexAttribArray(1);
    m_fboVao.release();
}

void GPUViewport::updateFboQuad(int vpW, int vpH)
{
    float hx = static_cast<float>(vpW) / vpH;
    QuadVertex fboQuad[4];
    for (int i = 0; i < 4; ++i) {
        fboQuad[i].x = quadVertices[i].x;
        fboQuad[i].y = quadVertices[i].y * hx;
        fboQuad[i].u = (quadVertices[i].x * 0.5f + 0.5f) * vpW;
        fboQuad[i].v = (quadVertices[i].y * 0.5f + 0.5f) * vpH;
    }
    m_fboVao.bind();
    m_fboVbo.bind();
    m_fboVbo.write(0, fboQuad, sizeof(fboQuad));
    m_fboVao.release();
}

void GPUViewport::initCheckerTexture()
{
    static const unsigned char checkerData[] = {
        255,255,255,255,  192,192,192,255,
        192,192,192,255,  255,255,255,255,
    };
    glGenTextures(1, &m_checkerTexture);
    glBindTexture(GL_TEXTURE_2D, m_checkerTexture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, checkerData);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
}

bool GPUViewport::ensureBlendTarget(int viewportW, int viewportH)
{
    if (viewportW <= 0 || viewportH <= 0) return false;

    GLint prevDrawFbo = 0;
    GLint prevReadFbo = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevDrawFbo);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevReadFbo);

    if (m_blendFbo == 0)
        glGenFramebuffers(1, &m_blendFbo);
    if (m_blendTex == 0)
        glGenTextures(1, &m_blendTex);

    if (m_blendFbo == 0 || m_blendTex == 0) {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, prevDrawFbo);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, prevReadFbo);
        return false;
    }

    if (viewportW != m_blendTexW || viewportH != m_blendTexH) {
        glBindTexture(GL_TEXTURE_2D, m_blendTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, viewportW, viewportH, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        glBindFramebuffer(GL_FRAMEBUFFER, m_blendFbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, m_blendTex, 0);

        GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        if (status != GL_FRAMEBUFFER_COMPLETE) {
            qWarning("Blend FBO incomplete: %x", status);
            m_blendTexW = 0;
            m_blendTexH = 0;
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, prevDrawFbo);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, prevReadFbo);
            return false;
        }

        m_blendTexW = viewportW;
        m_blendTexH = viewportH;
    }

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, prevDrawFbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, prevReadFbo);
    m_liveTargetsAllocated = true;
    return true;
}

// Canvas-sized RGBA8 target for the clipping-mask alpha. Same shape as
// ensureBlendTarget, with one deliberate difference: GL_LINEAR filtering. The
// clip is sampled at gl_FragCoord.xy, i.e. exactly on texel centres, so linear
// is bit-exact here — and it is what keeps the sample correct if a future caller
// ever reads the buffer at a different resolution.
bool GPUViewport::ensureClipTarget(int viewportW, int viewportH)
{
    if (viewportW <= 0 || viewportH <= 0) return false;

    GLint prevDrawFbo = 0;
    GLint prevReadFbo = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevDrawFbo);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevReadFbo);

    if (m_clipFbo == 0) glGenFramebuffers(1, &m_clipFbo);
    if (m_clipTex == 0) glGenTextures(1, &m_clipTex);
    if (m_clipFbo == 0 || m_clipTex == 0) {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, prevDrawFbo);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, prevReadFbo);
        return false;
    }

    if (viewportW != m_clipTexW || viewportH != m_clipTexH) {
        glBindTexture(GL_TEXTURE_2D, m_clipTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, viewportW, viewportH, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        glBindFramebuffer(GL_FRAMEBUFFER, m_clipFbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, m_clipTex, 0);
        GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        if (status != GL_FRAMEBUFFER_COMPLETE) {
            qWarning("Clip FBO incomplete: %x", status);
            m_clipTexW = 0;
            m_clipTexH = 0;
            m_clipOwner = nullptr;
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, prevDrawFbo);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, prevReadFbo);
            return false;
        }
        m_clipTexW = viewportW;
        m_clipTexH = viewportH;
        // The buffer was reallocated: whatever it held is gone.
        m_clipOwner = nullptr;
    }

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, prevDrawFbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, prevReadFbo);
    m_liveTargetsAllocated = true;
    return true;
}

// ── VAO binding helpers ───────────────────────────────────────

void GPUViewport::bindMainVao()
{
    m_vao.bind();
}

void GPUViewport::unbindMainVao()
{
    m_vao.release();
}

// All zeros: not a transform any draw can ask for. See the declaration.
const QMatrix4x4 GPUViewport::kNoMvp(0.0f, 0.0f, 0.0f, 0.0f,
                                     0.0f, 0.0f, 0.0f, 0.0f,
                                     0.0f, 0.0f, 0.0f, 0.0f,
                                     0.0f, 0.0f, 0.0f, 0.0f);

void GPUViewport::resetUniformCache()
{
    m_uc = UniformCache{};
}

void GPUViewport::setClipAlphaEnabled(bool enabled)
{
    const bool want = enabled && m_clipTex != 0 && m_clipTexW > 0 && m_clipTexH > 0;
    if (want == m_clipEnabled) return;
    m_clipEnabled = want;
    // Unit 3 is the clip's alone (main uses 0/1, blend 0/1/2), so the binding can
    // be made once per arm instead of per tile draw. Leave unit 0 active: every
    // draw path assumes it.
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, m_clipEnabled ? m_clipTex : 0);
    glActiveTexture(GL_TEXTURE0);
}

void GPUViewport::resetClipAlpha()
{
    setClipAlphaEnabled(false);
    m_clipOwner = nullptr;
}

void GPUViewport::applyMainClipUniforms()
{
    const float hc = m_clipEnabled ? 1.0f : 0.0f;
    const QVector2D size(static_cast<float>(m_clipTexW),
                         static_cast<float>(m_clipTexH));
    // The size is part of the cache key, not just the flag: a document resize
    // reallocates the buffer while the flag may well stay 1, and a stale
    // uClipSize would offset every clip lookup.
    if (qFuzzyCompare(1.0f + m_uc.mainHasClip, 1.0f + hc)
        && (hc <= 0.0f || m_uc.mainClipSize == size))
        return;
    m_mainProg->setUniformValue(m_mainU.hasClip, hc);
    // Pinned even while disarmed: left at its default the sampler would share
    // unit 0 with uTexture, which is legal but reads as a mistake.
    m_mainProg->setUniformValue(m_mainU.clipTexture, 3);
    m_uc.mainHasClip = hc;
    if (hc > 0.0f) {
        m_mainProg->setUniformValue(m_mainU.clipSize, size);
        m_uc.mainClipSize = size;
    }
}

void GPUViewport::applyBlendClipUniforms()
{
    const float hc = m_clipEnabled ? 1.0f : 0.0f;
    m_blendProg->setUniformValue(m_blendU.hasClip, hc);
    m_blendProg->setUniformValue(m_blendU.clipTexture, 3);
    if (hc > 0.0f) {
        m_blendProg->setUniformValue(m_blendU.clipSize,
                                     QVector2D(static_cast<float>(m_clipTexW),
                                               static_cast<float>(m_clipTexH)));
    }
}

void GPUViewport::setMainUniforms(const QMatrix4x4& mvp, float opacity,
                                   bool hasMask, float maskDensity,
                                   float fillOpacity)
{
    // Fill rides in the opacity uniform — see the declaration for why. One
    // factor, so the uniform cache below keeps working unchanged.
    opacity *= std::clamp(fillOpacity, 0.0f, 1.0f);
    m_mainProg->setUniformValue(m_mainU.texture, 0);
    m_mainProg->setUniformValue(m_mainU.maskTexture, 1);
    // Follows the arm state, which is off for everything but a clipped layer's
    // own merge — so no other main-shader draw can pick a clip up.
    applyMainClipUniforms();
    setMainSourcePremultiplied(false);
    setMainAlphaWeightedSampling(true);
    // Off by default for every main-shader draw: only the doc→screen view steps
    // opt in (drawProjection, top-level popGroupFbo), so a layer drawn by the
    // live compositor can never pick them up and drift from the CPU truth.
    setMainSharpMagnification(false);
    // Likewise: only the projection texture carries a mip pyramid, so every
    // other draw must sample level 0.
    setMainMipLevels(0);

    float hm = hasMask ? 1.0f : 0.0f;
    if (m_uc.mainTransform != mvp) {
        m_mainProg->setUniformValue(m_mainU.transform, mvp);
        m_uc.mainTransform = mvp;
    }
    if (qFuzzyCompare(m_uc.mainOpacity, opacity)) {
        // skip
    } else {
        m_mainProg->setUniformValue(m_mainU.opacity, opacity);
        m_uc.mainOpacity = opacity;
    }
    if (qFuzzyCompare(1.0f + m_uc.mainHasMask, 1.0f + hm)) {
        // skip
    } else {
        m_mainProg->setUniformValue(m_mainU.hasMask, hm);
        m_uc.mainHasMask = hm;
    }
    if (m_uc.mainMaskDensity != maskDensity) {
        m_mainProg->setUniformValue(m_mainU.maskDensity, maskDensity);
        m_uc.mainMaskDensity = maskDensity;
    }
}

// ── Display colour-management (final 3D-LUT stage) ─────────────

bool GPUViewport::ensureSceneTarget(int viewportW, int viewportH)
{
    if (viewportW <= 0 || viewportH <= 0) return false;

    GLint prevDrawFbo = 0, prevReadFbo = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevDrawFbo);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevReadFbo);

    if (m_sceneFbo == 0) glGenFramebuffers(1, &m_sceneFbo);
    if (m_sceneTex == 0) glGenTextures(1, &m_sceneTex);
    if (m_sceneFbo == 0 || m_sceneTex == 0) {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, prevDrawFbo);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, prevReadFbo);
        return false;
    }

    if (viewportW != m_sceneTexW || viewportH != m_sceneTexH) {
        glBindTexture(GL_TEXTURE_2D, m_sceneTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, viewportW, viewportH, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        glBindFramebuffer(GL_FRAMEBUFFER, m_sceneFbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, m_sceneTex, 0);
        GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        if (status != GL_FRAMEBUFFER_COMPLETE) {
            qWarning("Scene FBO incomplete: %x", status);
            m_sceneTexW = 0;
            m_sceneTexH = 0;
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, prevDrawFbo);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, prevReadFbo);
            return false;
        }
        m_sceneTexW = viewportW;
        m_sceneTexH = viewportH;
    }

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, prevDrawFbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, prevReadFbo);
    return true;
}

bool GPUViewport::ensureDisplayLut(const RenderParams& p)
{
    if (!p.doc) return false;

    auto& cms = ColorManagementService::instance();
    const ColorProfile docProfile = p.doc->colorProfile();
    const SoftProofSettings proof = p.doc->softProofSettings();

    // The monitor profile is still a fallback (sRGB) until the platform
    // detection of Etapa 6 lands; the service handles the wiring regardless.
    static DisplayProfileService s_displayService;
    const DisplayColorContext display =
        s_displayService.currentDisplayContextForWindow(0);

    const quint64 token = colorDisplayToken(
        docProfile, proof, display, cms.settings().enableDisplayColorManagement);

    if (m_displayLutInitialized && token == m_displayLutToken)
        return !m_displayLutIdentity;

    // Display state changed (profile assigned/converted, soft proof, monitor
    // profile, or color settings). The cached final frame (RenderCache) is keyed
    // on the composition + per-doc displayGeneration; a monitor/settings change
    // doesn't bump that, so drop the cached frame here too. Skipped on first init.
    if (m_displayLutInitialized)
        m_renderCache.markInvalid();
    m_displayLutToken = token;
    m_displayLutInitialized = true;

    const DisplayLut lut = cms.buildDisplayLut(docProfile, proof, display);
    m_displayLutIdentity = lut.identity;
    if (lut.identity)
        return false;

    const int n = lut.size;
    if (n < 2 || lut.rgb.size() != static_cast<size_t>(n) * n * n * 3) {
        m_displayLutIdentity = true; // malformed → identity, never crash
        return false;
    }

    if (m_displayLutTex == 0)
        glGenTextures(1, &m_displayLutTex);
    auto* gl3 = QOpenGLContext::currentContext()
                    ? QOpenGLContext::currentContext()->extraFunctions() : nullptr;
    if (!gl3 || m_displayLutTex == 0) {
        m_displayLutIdentity = true;
        return false;
    }
    glBindTexture(GL_TEXTURE_3D, m_displayLutTex);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gl3->glTexImage3D(GL_TEXTURE_3D, 0, GL_RGB8, n, n, n, 0,
                      GL_RGB, GL_UNSIGNED_BYTE, lut.rgb.data());
    glBindTexture(GL_TEXTURE_3D, 0);
    return true;
}

bool GPUViewport::beginManagedComposite(const RenderParams& p)
{
    Q_UNUSED(p);
    GLint vp[4] = {0, 0, 0, 0};
    glGetIntegerv(GL_VIEWPORT, vp);
    if (vp[2] <= 0 || vp[3] <= 0) return false;
    if (!ensureSceneTarget(vp[2], vp[3])) return false;

    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &m_managedPrevFbo);
    for (int i = 0; i < 4; ++i) m_managedVp[i] = vp[i];

    glBindFramebuffer(GL_FRAMEBUFFER, m_sceneFbo);
    m_compositeBaseFbo = m_sceneFbo; // grouped layers composite back into the scene
    glViewport(0, 0, vp[2], vp[3]);

    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    return true;
}

void GPUViewport::endManagedComposite(const RenderParams& p)
{
    Q_UNUSED(p);
    m_compositeBaseFbo = 0; // base target back to screen for subsequent frames
    // Back to the screen (the QOpenGLWidget's own FBO) and its viewport.
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(m_managedPrevFbo));
    glViewport(m_managedVp[0], m_managedVp[1], m_managedVp[2], m_managedVp[3]);

    // Straight-alpha source-over (same as every other layer): transparent areas
    // of the scene reveal the checkerboard drawn in renderCanvasDecorations.
    applyFixedBlend(static_cast<int>(BlendMode::Normal));

    m_displayProg->bind();
    m_displayProg->setUniformValue(m_displayU.scene, 0);
    m_displayProg->setUniformValue(m_displayU.lut, 1);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_sceneTex);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_3D, m_displayLutTex);

    m_fboVao.bind();
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    m_fboVao.release();

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_3D, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, 0);

    m_displayProg->release();
    // Restore the state the overlay/cache code expects after the composite.
    m_mainProg->bind();
    m_vao.bind();
}

void GPUViewport::setMainSourcePremultiplied(bool premultiplied)
{
    const float value = premultiplied ? 1.0f : 0.0f;
    if (qFuzzyCompare(1.0f + m_uc.mainSourcePremultiplied, 1.0f + value))
        return;
    m_mainProg->setUniformValue(m_mainU.sourcePremultiplied, value);
    m_uc.mainSourcePremultiplied = value;
}

void GPUViewport::setMainAlphaWeightedSampling(bool enabled)
{
    const float value = enabled ? 1.0f : 0.0f;
    if (qFuzzyCompare(1.0f + m_uc.mainAlphaWeightedSampling, 1.0f + value))
        return;
    m_mainProg->setUniformValue(m_mainU.alphaWeightedSampling, value);
    m_uc.mainAlphaWeightedSampling = value;
}

void GPUViewport::setMainSharpMagnification(bool enabled)
{
    const float value = enabled ? 1.0f : 0.0f;
    if (qFuzzyCompare(1.0f + m_uc.mainSharpMagnify, 1.0f + value))
        return;
    m_mainProg->setUniformValue(m_mainU.sharpMagnify, value);
    m_uc.mainSharpMagnify = value;
}

void GPUViewport::setMainMipLevels(int levels)
{
    if (m_uc.mainMipLevels == levels)
        return;
    m_mainProg->setUniformValue(m_mainU.mipLevels, levels);
    m_uc.mainMipLevels = levels;
}

void GPUViewport::setMainTexture(GLenum unit, GLuint tex)
{
    glActiveTexture(unit);
    glBindTexture(GL_TEXTURE_2D, tex);
}

void GPUViewport::setUVUniforms(const QVector2D& scale, const QVector2D& offset)
{
    if (m_uc.mainUvScale != scale) {
        m_mainProg->setUniformValue(m_mainU.uvScale, scale);
        m_uc.mainUvScale = scale;
    }
    if (m_uc.mainUvOffset != offset) {
        m_mainProg->setUniformValue(m_mainU.uvOffset, offset);
        m_uc.mainUvOffset = offset;
    }
    setMaskUVUniforms(scale, offset);
}

void GPUViewport::setMaskUVUniforms(const QVector2D& scale, const QVector2D& offset)
{
    if (m_uc.mainMaskUvScale != scale) {
        m_mainProg->setUniformValue(m_mainU.maskUvScale, scale);
        m_uc.mainMaskUvScale = scale;
    }
    if (m_uc.mainMaskUvOffset != offset) {
        m_mainProg->setUniformValue(m_mainU.maskUvOffset, offset);
        m_uc.mainMaskUvOffset = offset;
    }
}

void GPUViewport::drawShaderBlend(GLuint srcTexture,
                                  GLuint maskTexture,
                                  const QMatrix4x4& mvp,
                                  int blendMode,
                                  float opacity,
                                  float fillOpacity,
                                  bool hasMask,
                                  float maskDensity,
                                  int viewportW,
                                  int viewportH,
                                  const QVector2D& maskUvScale,
                                  const QVector2D& maskUvOffset)
{
    auto drawNormalFallback = [&]() {
        applyFixedBlend(static_cast<int>(BlendMode::Normal));
        m_mainProg->bind();
        m_vao.bind();
        // The mode is already being approximated as Normal here, so Fill folds
        // into the coverage like Normal's does.
        setMainUniforms(mvp, opacity, hasMask, maskDensity, fillOpacity);
        setMainTexture(GL_TEXTURE0, srcTexture);
        setUVUniforms(QVector2D(1.0f, 1.0f), QVector2D(0.0f, 0.0f));
        setMaskUVUniforms(maskUvScale, maskUvOffset);
        if (hasMask) {
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, maskTexture);
        }
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    };

    if (!m_blendProg || !m_blendProg->isLinked()) {
        drawNormalFallback();
        return;
    }

    auto* blendGl = QOpenGLContext::currentContext()
                        ? QOpenGLContext::currentContext()->extraFunctions()
                        : nullptr;
    if (!blendGl || !ensureBlendTarget(viewportW, viewportH)) {
        drawNormalFallback();
        return;
    }

    GLint curDrawFbo = 0;
    GLint curReadFbo = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &curDrawFbo);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &curReadFbo);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, curDrawFbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_blendFbo);
    blendGl->glBlitFramebuffer(0, 0, viewportW, viewportH,
                                0, 0, viewportW, viewportH,
                                GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, curDrawFbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, curReadFbo);

    glDisable(GL_BLEND);
    m_blendProg->bind();
    m_vao.bind();

    m_blendProg->setUniformValue(m_blendU.transform, mvp);
    m_blendProg->setUniformValue(m_blendU.srcTexture, 0);
    m_blendProg->setUniformValue(m_blendU.dstTexture, 1);
    m_blendProg->setUniformValue(m_blendU.maskTexture, 2);
    m_blendProg->setUniformValue(m_blendU.viewportSize,
                                 static_cast<float>(viewportW),
                                 static_cast<float>(viewportH));
    m_blendProg->setUniformValue(m_blendU.blendMode, blendModeMap(blendMode));
    m_blendProg->setUniformValue(m_blendU.opacity, opacity);
    m_blendProg->setUniformValue(m_blendU.fillOpacity, fillOpacity);
    m_blendProg->setUniformValue(m_blendU.hasMask, hasMask ? 1.0f : 0.0f);
    m_blendProg->setUniformValue(m_blendU.maskDensity, maskDensity);
    m_blendProg->setUniformValue(m_blendU.maskUvScale, maskUvScale);
    m_blendProg->setUniformValue(m_blendU.maskUvOffset, maskUvOffset);
    m_blendProg->setUniformValue(m_blendU.srcPremultiplied, 0.0f);
    m_blendProg->setUniformValue(m_blendU.dstPremultiplied, 1.0f);
    // A layer draw, never the view step (see setMainSharpMagnification): the
    // layer's own scaling is baked into the document by the CPU compositor with
    // a smooth filter, so the GPU must magnify it the same way.
    m_blendProg->setUniformValue(m_blendU.sharpMagnify, 0.0f);
    m_blendProg->setUniformValue(m_blendU.mipLevels, 0);
    applyBlendClipUniforms();

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, srcTexture);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, m_blendTex);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, hasMask ? maskTexture : 0);

    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    m_vao.release();
    m_blendProg->release();
    glEnable(GL_BLEND);
    m_mainProg->bind();
    m_vao.bind();
}

void GPUViewport::drawAdjustmentPass(int adjustmentType,
                                     float opacity,
                                     float fillOpacity,
                                     GLuint maskTexture,
                                     bool hasMask,
                                     float maskDensity,
                                     const QVector2D& maskUvScale,
                                     const QVector2D& maskUvOffset,
                                     const QMatrix4x4& mvp,
                                     int viewportW,
                                     int viewportH,
                                     bool preserveLuminosity,
                                     const unsigned char* curveLutRgba,
                                     const float* hsHue,
                                     const float* hsSat,
                                     const float* hsLight,
                                     bool colorize,
                                     const float* hsBandRange,
                                     const QColor& solidColor,
                                     int solidBlendMode)
{
    const float fill = std::clamp(fillOpacity, 0.0f, 1.0f);
    // Fill 0 is the adjustment contributing nothing, for every blend mode: the
    // bare coverage goes to 0 and B(Cb, neutral) == Cb, so the regrouped
    // composite below collapses to the untouched backdrop. Skipping the pass
    // outright is that result without the full-target blit and draw.
    if (adjustmentType < 0 || opacity <= 0.0f || fill <= 0.0f)
        return;
    if (!m_adjustProg || !m_adjustProg->isLinked())
        return;

    auto* extraGl = QOpenGLContext::currentContext()
                        ? QOpenGLContext::currentContext()->extraFunctions()
                        : nullptr;
    if (!extraGl || viewportW <= 0 || viewportH <= 0
        || !ensureBlendTarget(viewportW, viewportH))
        return;

    GLint curDrawFbo = 0;
    GLint curReadFbo = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &curDrawFbo);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &curReadFbo);

    // Snapshot the current target into the blend scratch texture so the quad
    // below can sample the backdrop it is replacing.
    glBindFramebuffer(GL_READ_FRAMEBUFFER, curDrawFbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_blendFbo);
    extraGl->glBlitFramebuffer(0, 0, viewportW, viewportH,
                               0, 0, viewportW, viewportH,
                               GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, curDrawFbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, curReadFbo);

    // Replace-pass: the shader outputs the final mix, no GL blending.
    glDisable(GL_BLEND);
    m_adjustProg->bind();
    m_vao.bind();

    m_adjustProg->setUniformValue(m_adjustU.transform, mvp);
    m_adjustProg->setUniformValue(m_adjustU.dstTexture, 0);
    m_adjustProg->setUniformValue(m_adjustU.maskTexture, 1);
    m_adjustProg->setUniformValue(m_adjustU.curveLut, 2);
    m_adjustProg->setUniformValue(m_adjustU.viewportSize,
                                  static_cast<float>(viewportW),
                                  static_cast<float>(viewportH));
    m_adjustProg->setUniformValue(m_adjustU.opacity, opacity);
    m_adjustProg->setUniformValue(m_adjustU.fillOpacity, fill);
    m_adjustProg->setUniformValue(m_adjustU.hasMask, hasMask ? 1.0f : 0.0f);
    m_adjustProg->setUniformValue(m_adjustU.maskDensity, maskDensity);
    m_adjustProg->setUniformValue(m_adjustU.adjustmentType, adjustmentType);
    m_adjustProg->setUniformValue(m_adjustU.preserveLuminosity,
                                  preserveLuminosity ? 1.0f : 0.0f);
    m_adjustProg->setUniformValue(m_adjustU.maskUvScale, maskUvScale);
    m_adjustProg->setUniformValue(m_adjustU.maskUvOffset, maskUvOffset);

    // Solid Color fill colour (straight rgb + alpha in 0..1). Only read by the
    // uAdjustmentType == 4 branch; harmless for the others.
    {
        const QColor sc = solidColor.isValid() ? solidColor : QColor(Qt::white);
        m_adjustProg->setUniformValue(m_adjustU.solidColor,
                                      sc.redF(), sc.greenF(), sc.blueF(), sc.alphaF());
        m_adjustProg->setUniformValue(m_adjustU.solidBlendMode, solidBlendMode);
    }

    // Hue/Saturation per-range sliders (7 floats each) + global Colorize flag.
    m_adjustProg->setUniformValue(m_adjustU.colorize, colorize ? 1.0f : 0.0f);
    if (hsHue && hsSat && hsLight) {
        if (m_adjustU.hsHue >= 0)
            m_adjustProg->setUniformValueArray(m_adjustU.hsHue, hsHue, 7, 1);
        if (m_adjustU.hsSat >= 0)
            m_adjustProg->setUniformValueArray(m_adjustU.hsSat, hsSat, 7, 1);
        if (m_adjustU.hsLight >= 0)
            m_adjustProg->setUniformValueArray(m_adjustU.hsLight, hsLight, 7, 1);
    }
    // Editable per-band hue geometry: 6 × vec4 (outerStart, innerStart,
    // innerEnd, outerEnd). Mirrors HueRange::weight() in the shader.
    if (hsBandRange && m_adjustU.hsBandRange >= 0)
        m_adjustProg->setUniformValueArray(m_adjustU.hsBandRange, hsBandRange, 6, 4);

    // Upload the per-channel curve LUT (256×1 RGBA8) for the curves adjustment.
    if (curveLutRgba) {
        if (m_curveLutTex == 0) {
            glGenTextures(1, &m_curveLutTex);
            glBindTexture(GL_TEXTURE_2D, m_curveLutTex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        glBindTexture(GL_TEXTURE_2D, m_curveLutTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 256, 1, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, curveLutRgba);
    }

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_blendTex);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, hasMask ? maskTexture : 0);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, m_curveLutTex);
    glActiveTexture(GL_TEXTURE0);

    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    m_vao.release();
    m_adjustProg->release();
    glEnable(GL_BLEND);
    m_mainProg->bind();
    m_vao.bind();
}

// ── Desk extent ────────────────────────────────────────────────

namespace {
// The page, in canvas NDC.
const QRectF kPageNdc(-1.0, -1.0, 2.0, 2.0);

// Desk buffer sizes are quantised to this many document pixels per axis. The
// group FBO pool is keyed on size, so a desk whose size drifted by a pixel per
// panned frame would purge and reallocate the whole live set every frame; with
// the size snapped, panning only moves the rect and reuses the same buffers.
constexpr double kDeskSizeQuantumPx = 256.0;
} // namespace

QRectF GPUViewport::computeDeskNdc(const RenderParams& p)
{
    if (!p.doc || p.doc->size.isEmpty())
        return kPageNdc;

    QRectF content;
    for (const auto& root : p.doc->roots) {
        // Visual, not Geometric: this decides what gets PAINTED, so it has to
        // cover the ink (half a stroke included), not the fabrication box.
        const QRectF r = objbounds::ndcBounds(*p.doc, root.get(),
                                               objbounds::BBoxType::Visual);
        if (!r.isEmpty())
            content = content.isNull() ? r : content.united(r);
    }

    const QRectF needed = content.isNull() ? kPageNdc : kPageNdc.united(content);

    // What the viewport can see, in canvas NDC: undo pan/zoom, then the canvas
    // footprint (canvasHalfExtents) the page quad is drawn with.
    const double hx = std::max(1e-6, std::abs(p.canvasHalfExtents.x()));
    const double hy = std::max(1e-6, std::abs(p.canvasHalfExtents.y()));
    const double invZoom = 1.0 / std::max(1e-6f, p.doc->zoom);
    QRectF visible = QRectF(
        QPointF((-1.0 - p.doc->panOffset.x()) * invZoom / hx,
                (-1.0 - p.doc->panOffset.y()) * invZoom / hy),
        QPointF(( 1.0 - p.doc->panOffset.x()) * invZoom / hx,
                ( 1.0 - p.doc->panOffset.y()) * invZoom / hy)).normalized();

    m_projectionCoversView = needed == kPageNdc || kPageNdc.contains(visible);
    if (needed == kPageNdc)
        return kPageNdc;

    // A margin so rounding at the buffer's own edge never leaves an unpainted
    // seam along the viewport border.
    visible.adjust(-0.02 * visible.width(), -0.02 * visible.height(),
                    0.02 * visible.width(),  0.02 * visible.height());

    const QRectF desk = needed.intersected(visible);
    if (desk.isEmpty())
        return kPageNdc; // the view sits on empty desk; nothing to composite

    const double qx = 2.0 * kDeskSizeQuantumPx / p.doc->size.width();
    const double qy = 2.0 * kDeskSizeQuantumPx / p.doc->size.height();
    QRectF out(0.0, 0.0,
               std::min(needed.width(),  std::ceil(desk.width()  / qx) * qx),
               std::min(needed.height(), std::ceil(desk.height() / qy) * qy));
    out.moveCenter(desk.center());
    // Snapping grew the rect; keep that size but slide it back inside what
    // actually exists, so no buffer area is spent on empty desk.
    if (out.left()   < needed.left())   out.moveLeft(needed.left());
    if (out.right()  > needed.right())  out.moveRight(needed.right());
    if (out.top()    < needed.top())    out.moveTop(needed.top());
    if (out.bottom() > needed.bottom()) out.moveBottom(needed.bottom());
    return out;
}

void GPUViewport::releaseLiveTargets()
{
    if (!m_liveTargetsAllocated) return;
    // An open capture means a live composite is mid flight; freeing its target
    // under it would be a use-after-free in GL.
    if (m_clipCapturing) return;

    // Disarm BEFORE the delete so unit 3 is unbound through the normal path
    // rather than left holding a name the driver has reclaimed.
    setClipAlphaEnabled(false);
    if (m_clipTex) glDeleteTextures(1, &m_clipTex);
    if (m_clipFbo) glDeleteFramebuffers(1, &m_clipFbo);
    m_clipTex = 0;
    m_clipFbo = 0;
    m_clipTexW = 0;
    m_clipTexH = 0;
    // The owner describes a buffer that no longer exists.
    m_clipOwner = nullptr;

    // The blend scratch is viewport-sized for a screen-space draw but
    // canvas-sized for every draw inside the live stack, which is the size it
    // is left at after an interaction. ensureBlendTarget regenerates both the
    // name and the storage, so dropping it costs one allocation on the next
    // non-Normal blend and nothing otherwise.
    if (m_blendTex) glDeleteTextures(1, &m_blendTex);
    if (m_blendFbo) glDeleteFramebuffers(1, &m_blendFbo);
    m_blendTex = 0;
    m_blendFbo = 0;
    m_blendTexW = 0;
    m_blendTexH = 0;

    m_liveTargetsAllocated = false;
}

// ── Clipping-mask alpha ────────────────────────────────────────

bool GPUViewport::beginClipAlphaCapture(int vpW, int vpH, const void* owner)
{
    if (m_clipCapturing) return false;
    if (!ensureClipTarget(vpW, vpH)) return false;

    // The viewport in force when rendering was redirected into the capture
    // buffer, restored on end. A capture cannot nest (the guard above), so one
    // saved rect is the whole of the bookkeeping.
    glGetIntegerv(GL_VIEWPORT, m_clipSavedVp);

    glBindFramebuffer(GL_FRAMEBUFFER, m_clipFbo);
    glViewport(0, 0, vpW, vpH);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);

    // The base is captured UNCLIPPED: a base is by definition not itself part of
    // the run, and leaving the previous arm set would multiply the old alpha in.
    setClipAlphaEnabled(false);
    m_clipCapturing = true;
    m_clipOwner = owner;
    return true;
}

void GPUViewport::endClipAlphaCapture()
{
    if (!m_clipCapturing) return;
    m_clipCapturing = false;

    // Back to the target the capture interrupted, drawing nothing: the texture
    // IS the result. m_compositeBaseFbo is 0 (screen) normally, or the scene
    // buffer while a colour-managed composite is active.
    glBindFramebuffer(GL_FRAMEBUFFER, m_compositeBaseFbo);
    glViewport(m_clipSavedVp[0], m_clipSavedVp[1],
               m_clipSavedVp[2], m_clipSavedVp[3]);
}

// ── Canvas decorations ─────────────────────────────────────────

namespace {
// Page border weight, in LOGICAL pixels (scaled by the device-pixel ratio at
// draw time).
constexpr float kPageBorderPx = 1.0f;
} // namespace

void GPUViewport::renderCanvasDecorations(const RenderParams& p,
                                           const QMatrix4x4& vm)
{
    if (!m_solidProg || !m_mainProg || !m_checkerTexture) return;
    if (!p.doc || p.doc->size.isNull() || p.doc->size.isEmpty()) return;

    float hx = p.canvasHalfExtents.x();
    float hy = p.canvasHalfExtents.y();
    QMatrix4x4 sm = vm;
    sm.scale(hx, hy);

    // The page's rect in device pixels, matching GL_VIEWPORT rather than
    // RenderParams::viewportW/H (logical pixels) — the two differ under a HiDPI
    // device-pixel ratio. The page border below is laid out against it.
    QVector4D corners[4] = {
        vm * QVector4D(-hx, -hy, 0, 1),
        vm * QVector4D( hx, -hy, 0, 1),
        vm * QVector4D(-hx,  hy, 0, 1),
        vm * QVector4D( hx,  hy, 0, 1),
    };
    float leftNdc = 1e9f, rightNdc = -1e9f;
    float bottomNdc = 1e9f, topNdc = -1e9f;
    for (auto& c : corners) {
        float nx = c.x() / c.w();
        float ny = c.y() / c.w();
        leftNdc   = std::min(leftNdc, nx);
        rightNdc  = std::max(rightNdc, nx);
        bottomNdc = std::min(bottomNdc, ny);
        topNdc    = std::max(topNdc, ny);
    }
    GLint vp[4];
    glGetIntegerv(GL_VIEWPORT, vp);
    const float leftPx   = (leftNdc   + 1.0f) * 0.5f * vp[2] + vp[0];
    const float rightPx  = (rightNdc  + 1.0f) * 0.5f * vp[2] + vp[0];
    const float bottomPx = (bottomNdc + 1.0f) * 0.5f * vp[3] + vp[1];
    const float topPx    = (topNdc    + 1.0f) * 0.5f * vp[3] + vp[1];
    const float dpr = p.viewportW > 0
        ? static_cast<float>(vp[2]) / static_cast<float>(p.viewportW) : 1.0f;

    // Canvas backdrop (Document::backgroundColor): a virtual Background, not
    // a layer, so it is painted here — in place of the checkerboard, at the
    // same point in the stack — rather than baked into any layer texture.
    // Still drawn before the reference grid below, so the grid stays visible
    // over an otherwise-blank white/custom-colour canvas exactly as it would
    // over a transparent one.
    const QColor bgColor = p.doc->backgroundColor;
    const bool opaqueBackground = bgColor.isValid() && bgColor.alpha() != 0;
    if (opaqueBackground && m_solidProg && m_solidProg->isLinked()) {
        m_solidProg->bind();
        m_solidProg->setUniformValue(m_solidU.transform, sm);
        m_solidProg->setUniformValue(m_solidU.color,
            static_cast<float>(bgColor.redF()), static_cast<float>(bgColor.greenF()),
            static_cast<float>(bgColor.blueF()), 1.0f);
        m_vao.bind();
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        m_solidProg->release();
    }

    // Checkerboard: compact, screen-space squares like professional editors.
    // Skipped once the backdrop above is opaque — there is nothing underneath
    // left for it to reveal.
    if (!opaqueBackground && m_checkerTexture) {
        float checkerPx = 8.0f;
        float zoom = p.doc ? std::max(0.01f, p.doc->zoom) : 1.0f;
        float sx = hx * zoom * p.viewportW / (2.0f * checkerPx);
        float sy = hy * zoom * p.viewportH / (2.0f * checkerPx);
        m_mainProg->bind();
        m_mainProg->setUniformValue(m_mainU.transform, sm);
        // Keep the uniform cache coherent with this direct uTransform write:
        // the cache is what the next setMainUniforms() compares against, and a
        // write that bypasses it leaves the two disagreeing. (The cache's own
        // "never written" value is kNoMvp rather than the identity for the
        // mirror-image reason — see its declaration.)
        m_uc.mainTransform = sm;
        m_mainProg->setUniformValue(m_mainU.texture, 0);
        m_mainProg->setUniformValue(m_mainU.opacity, 1.0f);
        m_mainProg->setUniformValue(m_mainU.hasMask, 0.0f);
        setMainSourcePremultiplied(false);
        setMainAlphaWeightedSampling(false);
        m_mainProg->setUniformValue(m_mainU.uvScale, sx, sy);
        m_mainProg->setUniformValue(m_mainU.uvOffset, 0.0f, 0.0f);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, m_checkerTexture);
        m_vao.bind();
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        m_mainProg->release();
    }

    // Reference grid (Properties panel ▸ Document ▸ Grid): drawn over the
    // backdrop above (checkerboard or solid colour) but still here, in
    // renderCanvasDecorations — i.e. before any layer — so opaque pixels
    // paint over it and only transparent/backdrop areas reveal it.
    if (m_gridProg && m_gridProg->isLinked() && p.grid.showGrid) {
        m_gridProg->bind();
        m_gridProg->setUniformValue(m_gridU.transform, sm);
        m_gridProg->setUniformValue(m_gridU.docSize,
            static_cast<float>(p.doc->size.width()), static_cast<float>(p.doc->size.height()));
        // The grid's spacing/origin are MILLIMETRES (GridSettings); the one
        // conversion to the document pixels this shader works in happens here.
        const QSizeF spacingPx = p.grid.spacingPx(p.doc->resolutionDpi);
        const QPointF originPx = p.grid.originPx(p.doc->resolutionDpi);
        m_gridProg->setUniformValue(m_gridU.spacing,
            static_cast<float>(spacingPx.width()), static_cast<float>(spacingPx.height()));
        m_gridProg->setUniformValue(m_gridU.origin,
            static_cast<float>(originPx.x()), static_cast<float>(originPx.y()));
        m_gridProg->setUniformValue(m_gridU.subdiv, static_cast<float>(p.grid.subdivisions));
        const QColor& lc = p.grid.lineColor;
        m_gridProg->setUniformValue(m_gridU.lineColor,
            static_cast<float>(lc.redF()), static_cast<float>(lc.greenF()),
            static_cast<float>(lc.blueF()), static_cast<float>(lc.alphaF()));
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glBlendEquation(GL_FUNC_ADD);
        m_vao.bind();
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        m_gridProg->release();
    }

    // Page border — four bars laid on the OUTSIDE of the page rect, so they
    // mark where the page ends without covering a document pixel. With the desk
    // and an unpainted page both white, this is the only thing separating them.
    // Inkscape draws its page border the same way (CanvasPage, a rect stroke
    // with RectLineAlignment::Outside); this is that, in screen space, so the
    // bar keeps its weight through zoom instead of scaling with the document.
    const QColor pageBorder = ThemeManager::instance()->current()->canvasPageBorder;
    if (m_solidProg->isLinked() && pageBorder.alpha() != 0) {
        const float bw = std::max(1.0f, std::round(kPageBorderPx * dpr));
        // Device-pixel rect → the unit quad's clip-space transform.
        const auto edge = [&](float x0, float y0, float x1, float y1) {
            const float nx0 = 2.0f * (x0 - vp[0]) / vp[2] - 1.0f;
            const float nx1 = 2.0f * (x1 - vp[0]) / vp[2] - 1.0f;
            const float ny0 = 2.0f * (y0 - vp[1]) / vp[3] - 1.0f;
            const float ny1 = 2.0f * (y1 - vp[1]) / vp[3] - 1.0f;
            QMatrix4x4 m;
            m.translate((nx0 + nx1) * 0.5f, (ny0 + ny1) * 0.5f);
            m.scale((nx1 - nx0) * 0.5f, (ny1 - ny0) * 0.5f);
            m_solidProg->setUniformValue(m_solidU.transform, m);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        };

        m_solidProg->bind();
        m_solidProg->setUniformValue(m_solidU.color,
            static_cast<float>(pageBorder.redF()), static_cast<float>(pageBorder.greenF()),
            static_cast<float>(pageBorder.blueF()), static_cast<float>(pageBorder.alphaF()));
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glBlendEquation(GL_FUNC_ADD);
        m_vao.bind();
        // Verticals span the corners so the four lines meet without a notch.
        edge(leftPx - bw,  bottomPx - bw, leftPx,       topPx + bw);
        edge(rightPx,      bottomPx - bw, rightPx + bw, topPx + bw);
        edge(leftPx,       bottomPx - bw, rightPx,      bottomPx);
        edge(leftPx,       topPx,         rightPx,      topPx + bw);
        m_solidProg->release();
    }

    m_vao.bind();
    m_mainProg->bind();
}

// ── Texture / FBO management ───────────────────────────────────

void GPUViewport::setupLayerFBO(Layer* layer)
{
    if (layer->fbo != 0) {
        glDeleteFramebuffers(1, &layer->fbo);
        layer->fbo = 0;
    }
    glGenFramebuffers(1, &layer->fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, layer->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, layer->textureId, 0);
    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        qWarning("FBO incomplete: %x", status);
        glDeleteFramebuffers(1, &layer->fbo);
        layer->fbo = 0;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void GPUViewport::setupMaskFBO(Layer* layer)
{
    if (!layer || layer->maskTextureId == 0) return;
    // This may run mid-render — e.g. a mask re-upload (maskTextureOutdated)
    // happens inside renderNodes while a group FBO is bound (blend-mode path).
    // Restore whatever framebuffer was bound on entry instead of forcing the
    // default (0): unbinding to the screen here let the remaining layer draws
    // land outside the group FBO at the wrong canvas footprint, which showed up
    // as a one-frame offset after a mask brush stroke on a blend-mode document.
    GLint prevFbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    if (layer->maskFbo != 0) {
        glDeleteFramebuffers(1, &layer->maskFbo);
        layer->maskFbo = 0;
    }
    glGenFramebuffers(1, &layer->maskFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, layer->maskFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, layer->maskTextureId, 0);
    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        qWarning("Mask FBO incomplete: %x", status);
        glDeleteFramebuffers(1, &layer->maskFbo);
        layer->maskFbo = 0;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));

    // Query actual GPU texture dimensions for the log
    GLint tw = 0, th = 0;
    glBindTexture(GL_TEXTURE_2D, layer->maskTextureId);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH,  &tw);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &th);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void GPUViewport::uploadMaskTexture(Layer* layer)
{
    if (!layer || layer->maskImage.isNull()) return;
    if (layer->maskTextureId == 0) {
        glGenTextures(1, &layer->maskTextureId);
    }
    glBindTexture(GL_TEXTURE_2D, layer->maskTextureId);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    uploadR8TextureFromImage(layer->maskImage);
    glBindTexture(GL_TEXTURE_2D, 0);
    layer->maskTextureOutdated = false;
    setupMaskFBO(layer);
}

void GPUViewport::syncLayerFromGpu(Layer* layer)
{
    if (!layer || layer->textureId == 0) return;
    auto* ctx = QOpenGLContext::currentContext();
    if (!ctx) return;
    glBindTexture(GL_TEXTURE_2D, layer->textureId);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                  layer->cpuImage.bits());
    // In-place readback keeps the QImage cacheKey — invalidate the cached alpha
    // content bounds explicitly so the transform outline re-measures.
    layer->invalidateContentBounds();
}

void GPUViewport::syncLayerMaskFromGpu(Layer* layer)
{
    if (!layer || layer->maskTextureId == 0) return;
    auto* ctx = QOpenGLContext::currentContext();
    if (!ctx) return;
    glBindTexture(GL_TEXTURE_2D, layer->maskTextureId);
    readR8TextureToImage(layer->maskImage);
}

void GPUViewport::uploadLayerTextureCpu(Layer* layer)
{
    if (!layer || layer->cpuImage.isNull()) return;
    if (layer->fbo != 0) {
        glDeleteFramebuffers(1, &layer->fbo);
        layer->fbo = 0;
    }
    if (layer->textureId != 0) {
        glDeleteTextures(1, &layer->textureId);
        layer->textureId = 0;
    }
    const QImage rgba = layer->cpuImage.convertToFormat(QImage::Format_RGBA8888);
    glGenTextures(1, &layer->textureId);
    glBindTexture(GL_TEXTURE_2D, layer->textureId);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8,
                 rgba.width(), rgba.height(),
                 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 rgba.constBits());
    layer->textureOutdated = false;
}

void GPUViewport::syncLayersToGpu(Document* doc, Layer* editingMaskLayer)
{
    initializeOpenGLFunctions();
    if (!doc) return;

    // A full layer sync means the layer stack / pixels were replaced wholesale
    // (project load, tab switch, undo/redo). The cached CPU projection and the
    // captured render frame are keyed on (doc, compositionGeneration, size), and
    // loading a project does NOT bump compositionGeneration — so an earlier
    // projection built while the document was still empty (flatCount == 0, e.g.
    // the first paintGL that runs before roots are populated) would otherwise be
    // considered up-to-date and replayed transparent, hiding every freshly loaded
    // layer until something bumps the generation (toggling a layer's visibility).
    // Drop both caches here so the next frame recomposites from the real layers.
    invalidateProjection();
    m_renderCache.markInvalid();

    auto flat = doc->flatten();
    // Deleting a layer doesn't run cleanupDocumentLayers (tab close only), so
    // drop the style bakers of nodes that are gone before reusing the pool.
    m_styleBakes.retain(flat);

    // Reap layers removed since the last sync. They were parked by the
    // controller precisely because this is the first point after the removal
    // with a current GL context; freeing here and then letting the nodes die
    // keeps their textures from outliving the document.
    if (!doc->retiredNodes.empty()) {
        std::vector<unsigned int> textures;
        std::vector<unsigned int> framebuffers;
        for (auto& retired : doc->retiredNodes)
            collectNodeGlNames(retired.get(), textures, framebuffers);
        deleteGlNames(textures, framebuffers);
        doc->retiredNodes.clear();
    }
    for (auto* node : flat) {
        if (!node->layer) continue;
        auto* layer = node->layer.get();

        if (node->type == LayerTreeNode::Type::Adjustment) {
            // Adjustment layers have no drawable pixels — only the mask
            // (handled below) is synced; uploading the doc-sized transparent
            // cpuImage would just waste VRAM.
        } else if (layer->rasterStorage.isEnabled()) {
            // Don't upload stale cpuImage; tiles are uploaded by LayerCompositor.
            // Only invalidate every tile when the CPU pixels were replaced
            // wholesale (textureOutdated): incremental edits (brush dabs,
            // undo/redo, color conversion) mark their own tiles dirty, and
            // unconditionally re-flagging the whole layer here forced a full
            // re-upload of every tile on the next live frame — the main reason
            // dab-heavy layers were slow to paint on and move.
            if (layer->textureOutdated) {
                layer->rasterStorage.markAllGpuDirty();
                layer->pendingGpuUpload = true;
                layer->textureOutdated = false;
            }
        } else {
            const bool hasShapeSprite = layer->shapeSpriteRenderable();
            const QImage& uploadImage = hasShapeSprite
                ? layer->shapeCache.image
                : layer->cpuImage;
            if (!uploadImage.isNull()) {
                if (layer->textureId == 0) {
                    glGenTextures(1, &layer->textureId);
                    glBindTexture(GL_TEXTURE_2D, layer->textureId);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8,
                                 uploadImage.width(), uploadImage.height(),
                                 0, GL_RGBA, GL_UNSIGNED_BYTE,
                                 uploadImage.constBits());
                    setupLayerFBO(layer);
                    layer->textureOutdated = false;
                } else if (layer->textureOutdated) {
                    glBindTexture(GL_TEXTURE_2D, layer->textureId);
                    if (layer->tiledSystem) {
                        if (uploadImage.width() > 0 && uploadImage.height() > 0) {
                            QImage rgba = uploadImage.convertToFormat(QImage::Format_RGBA8888);
                            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8,
                                         rgba.width(), rgba.height(),
                                         0, GL_RGBA, GL_UNSIGNED_BYTE,
                                         rgba.constBits());
                            layer->tileManager.init(rgba.width(), rgba.height(),
                                                    layer->tileManager.tileSize());
                        }
                    } else {
                        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8,
                                     uploadImage.width(), uploadImage.height(),
                                     0, GL_RGBA, GL_UNSIGNED_BYTE,
                                     uploadImage.constBits());
                    }
                    setupLayerFBO(layer);
                    // Force mask FBO recreation: the mask was also resized by the same
                    // undo that set textureOutdated. Deleting maskFbo here ensures the
                    // subsequent setupMaskFBO call below rebuilds it at the correct size.
                    if (layer->maskFbo != 0) {
                        glDeleteFramebuffers(1, &layer->maskFbo);
                        layer->maskFbo = 0;
                    }
                    layer->textureOutdated = false;
                }
            }
        }

        // Effects texture (layer effects and/or Single-Layer-Mode adjustments).
        // Every node on the effected pipeline bakes here: the live compositor
        // draws this texture and nothing else for them, since it no longer has
        // a per-layer buffer to run the adjustments into on the GPU.
        //
        // The styled base underneath computeEffectedImage() is the costly part
        // (full-res tile composite + mask pass + the OpenCV blur for
        // shadows/glows) — ensureFresh() keeps it off this (UI) thread by
        // baking it on a worker when a style/pixel/mask change actually
        // requires a rebuild. While that bake is in flight it returns false:
        // this node's cache-backed upload is skipped for the frame and the
        // canvas draws the interim bake (a result the next edit superseded, see
        // StyleBakePool::InterimBake) or else keeps the previous texture.
        if (node->usesEffectedPipeline()) {
            // The interim bake is the styled base alone, which equals the
            // effected image only when no Single-Layer-Mode adjustment is baked
            // on top — the ordinary styles-only layer. With adjustment children
            // (text / masked shape hosts) uploading it would drop them, so
            // don't ask for one and keep showing the last complete bake.
            StyleBakePool::InterimBake interim;
            const bool wantInterim = !node->hasVisibleAdjustmentChildren();
            if (m_styleBakes.ensureFresh(node, node->effectedTexture != 0,
                                         wantInterim ? &interim : nullptr)) {
                QImage effected = node->computeEffectedImage();
                if (!effected.isNull()) {
                    uploadRgba8Texture(node->effectedTexture, effected);
                    node->uploadedEffectedBounds = node->effectedBakeBounds();
                    node->effectedTextureOutdated = false;
                }
            } else if (!interim.isNull()) {
                // Preview only: effectedTextureOutdated deliberately stays set,
                // so the fresh bake still replaces this the moment it lands.
                uploadRgba8Texture(node->effectedTexture, interim.image);
                node->uploadedEffectedBounds = interim.bounds;
            }
        }

        // CAM view's image bake (renderer/CamRasterBake.hpp). A second
        // texture beside the layer's own pixels rather than a replacement for
        // them: Original mode, export and the brush all keep reading the
        // layer, and the quad this one is drawn on comes from the bake's
        // bounds (its DPI grid has a pixel count of its own).
        if (node->camRasterBake.key != 0 && !node->camRasterBake.image.isNull()
            && (node->camRasterBake.textureOutdated
                || node->camRasterBake.texture == 0)) {
            uploadRgba8Texture(node->camRasterBake.texture, node->camRasterBake.image);
            node->camRasterBake.uploadedBounds = node->camRasterBake.bounds;
            node->camRasterBake.textureOutdated = false;
        }

        // Mask texture — skip CPU→GPU re-upload while actively editing:
        // the GPU FBO is the source of truth during brush strokes.
        if (layer->maskTextureId != 0 && !layer->maskImage.isNull()
            && layer != editingMaskLayer) {
            glBindTexture(GL_TEXTURE_2D, layer->maskTextureId);
            uploadR8TextureFromImage(layer->maskImage);
            layer->maskTextureOutdated = false;
        } else if (!layer->maskImage.isNull() && layer->maskTextureId == 0) {
            glGenTextures(1, &layer->maskTextureId);
            glBindTexture(GL_TEXTURE_2D, layer->maskTextureId);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            uploadR8TextureFromImage(layer->maskImage);
            layer->maskTextureOutdated = false;
        } else if (layer->maskImage.isNull() && layer->maskFbo != 0) {
            glDeleteFramebuffers(1, &layer->maskFbo);
            layer->maskFbo = 0;
        }
        if (!layer->maskImage.isNull() && layer->maskFbo == 0)
            setupMaskFBO(layer);
    }
}

void GPUViewport::collectNodeGlNames(LayerTreeNode* node,
                                     std::vector<unsigned int>& textures,
                                     std::vector<unsigned int>& framebuffers)
{
    if (!node) return;

    auto take = [](std::vector<unsigned int>& sink, unsigned int& name) {
        if (name) {
            sink.push_back(name);
            name = 0;
        }
    };

    take(textures, node->effectedTexture);
    take(textures, node->styledBaseTexture);
    take(textures, node->compoundFill.textureId);
    node->compoundFill.textureOutdated = true;
    take(textures, node->camRasterBake.texture);
    node->camRasterBake.textureOutdated = true;
    m_styleBakes.release(node);

    if (auto* layer = node->layer.get()) {
        take(textures, layer->textureId);
        take(textures, layer->maskTextureId);
        take(framebuffers, layer->fbo);
        take(framebuffers, layer->maskFbo);
        for (int i = 1; i <= 3; ++i)
            take(textures, layer->lodTextures[i]);
        // The per-tile textures are the bulk of a layer's VRAM (256x256 RGBA8
        // each) and nothing else frees them: RasterLayerStorage::clear() only
        // drops the tile map, and neither RasterTile nor Layer has a
        // destructor. Letting the map die first loses the names for good --
        // they would stay resident until the GL context itself goes away.
        bool hadTiles = false;
        layer->rasterStorage.forEachTile([&](core::RasterTile& tile) {
            take(textures, tile.textureId);
            take(framebuffers, tile.fbo);
            // cleanupDocumentLayers() runs on a LIVE tree, and a document can
            // outlive the tab that showed it (DocumentContainer holds it by
            // shared_ptr). Unlike a layer's base texture -- which syncLayersToGpu
            // regenerates on sight of textureId == 0 -- a zeroed tile is only
            // re-uploaded when the layer is flagged, so leaving the flags clear
            // would render the layer blank. Mirror shallowClone()'s reset.
            tile.texW = 0;
            tile.texH = 0;
            tile.dirtyGpu = true;
            hadTiles = true;
        });
        if (hadTiles)
            layer->pendingGpuUpload = true;
    }

    for (auto& child : node->children)
        collectNodeGlNames(child.get(), textures, framebuffers);
}

void GPUViewport::deleteGlNames(std::vector<unsigned int>& textures,
                                std::vector<unsigned int>& framebuffers)
{
    if (!textures.empty())
        glDeleteTextures(static_cast<GLsizei>(textures.size()), textures.data());
    if (!framebuffers.empty())
        glDeleteFramebuffers(static_cast<GLsizei>(framebuffers.size()),
                             framebuffers.data());
    textures.clear();
    framebuffers.clear();
}

void GPUViewport::cleanupDocumentLayers(Document* doc)
{
    initializeOpenGLFunctions();
    if (!doc) return;

    std::vector<unsigned int> textures;
    std::vector<unsigned int> framebuffers;
    // collectNodeGlNames() recurses, so walk the roots rather than flatten():
    // the flat list already contains every descendant and would visit each
    // subtree twice.
    for (auto& root : doc->roots)
        collectNodeGlNames(root.get(), textures, framebuffers);
    // A layer removed after the last sync is still parked; closing the tab is
    // its final chance to be freed.
    for (auto& retired : doc->retiredNodes)
        collectNodeGlNames(retired.get(), textures, framebuffers);
    doc->retiredNodes.clear();
    deleteGlNames(textures, framebuffers);
}

// ── Tiling (delegated to TileRenderer) ─────────────────────────

void GPUViewport::uploadDirtyTiles(Layer* layer)
{
    m_tileRenderer.uploadDirtyTiles(layer);
}

void GPUViewport::uploadDirtyRasterTiles(Layer* layer)
{
    m_tileRenderer.uploadDirtyRasterTiles(layer);
}

std::vector<TileDraw> GPUViewport::computeTilesForLayer(
    Layer* layer, int docW, int docH,
    const QRectF& viewportPixelDocRect,
    const QMatrix4x4& fullMvp,
    core::RenderScheduler::LOD lod)
{
    return m_tileRenderer.computeTilesForLayer(layer, docW, docH,
                                                viewportPixelDocRect, fullMvp, lod);
}

std::vector<TileDraw> GPUViewport::computeRasterTilesForLayer(
    Layer* layer, int docW, int docH,
    const QRectF& viewportPixelDocRect,
    const QMatrix4x4& layerMvp)
{
    return m_tileRenderer.computeRasterTilesForLayer(layer, docW, docH,
                                                     viewportPixelDocRect,
                                                     layerMvp);
}

unsigned int GPUViewport::lodTextureId(Layer* layer,
                                        core::RenderScheduler::LOD lod)
{
    if (!layer) return 0;
    if (lod == core::RenderScheduler::LOD::Full)
        return layer->textureId;
    return m_mipmapCache.uploadLevel(layer, lod);
}

void GPUViewport::refreshShapeLayerSprites(Document* doc, const RenderParams& p)
{
    if (!doc) return;

    m_camStyles.sync(*doc);

    auto flat = doc->flatten();
    for (auto* node : flat) {
        if (!node->layer || !node->layer->isShapeLayer())
            continue;

        auto* layer = node->layer.get();
        auto& cache = layer->shapeCache;

        QTransform accum = node->accumulatedTransform();
        float curSx = std::hypot(static_cast<float>(accum.m11()),
                                  static_cast<float>(accum.m12()));
        float curSy = std::hypot(static_cast<float>(accum.m21()),
                                  static_cast<float>(accum.m22()));

        bool shapeChanged = cache.dirty
            || !cache.shapeSnapshot
            || !ShapeVectorRenderer::sameShapeData(*cache.shapeSnapshot, *layer->shapeData);
        // zoomTarget, not zoom: keying on the live zoom would redo this CPU
        // rasterization (plus a texture upload and an effects invalidation) on
        // every frame of an animated zoom. Keying on the destination does it
        // once, at the resolution the glide ends on — and spriteTransform is
        // built from the shape's NDC bounds alone, independent of zoom, so the
        // sprite stays correctly placed while the viewport eases there.
        bool zoomChanged = std::abs(cache.zoom - doc->zoomTarget) > 0.0001f;
        bool docChanged = cache.documentSize != doc->size;
        bool transformChanged = cache.transformSnapshot != accum;
        bool scaleChanged = std::abs(cache.scaleX - curSx) > 0.0001f
                         || std::abs(cache.scaleY - curSy) > 0.0001f;
        // A display-mode switch or an operation edit the CAM view reads lands
        // here as a changed key, so only the objects whose look actually moved
        // are re-rasterized.
        //
        // Not re-styled while the node runs through the effected pipeline: that
        // bake reads this very sprite (LayerTreeNode::baseRenderImage) and is
        // also what export, flatten and clone sampling consume, so a CAM-styled
        // one would leak the view into the document's own output. Such a node
        // keeps its Original look in CAM mode, which both render paths agree on.
        const camstyle::Style camStyle = node->usesEffectedPipeline()
            ? camstyle::Style{} : m_camStyles.styleFor(*node);
        const bool camChanged = cache.camStyleKey != camStyle.key;

        if (!shapeChanged && !zoomChanged && !docChanged && !transformChanged
            && !scaleChanged && !camChanged)
            continue;

        auto sprite = ShapeVectorRenderer::renderSprite(
            *node,
            *layer->shapeData,
            doc->size,
            doc->zoomTarget,
            p.canvasHalfExtents,
            p.viewportW,
            p.viewportH,
            camStyle.key != 0 ? &camStyle : nullptr);

        if (!sprite.image.isNull()) {
            cache.image = sprite.image;
            cache.spriteTransform = sprite.spriteTransform;
            cache.dirty = false;
            cache.zoom = doc->zoomTarget;
            cache.documentSize = doc->size;
            cache.transformSnapshot = accum;
            cache.scaleX = curSx;
            cache.scaleY = curSy;
            cache.camStyleKey = camStyle.key;
            if (!cache.shapeSnapshot)
                cache.shapeSnapshot = std::make_shared<ShapeData>();
            *cache.shapeSnapshot = *layer->shapeData;
            layer->textureOutdated = true;
            if (!node->effects.empty())
                node->invalidateEffects();
            // Geometry or placement moved: the part's fill follows.
            if (node->parent && node->parent->isCompoundPath())
                node->parent->compoundFill.dirty = true;
        }
    }

    for (auto* node : flat) {
        if (!node->isCompoundPath())
            continue;

        auto& cache = node->compoundFill;
        const quint64 key = compoundfill::structureKey(*node);
        const camstyle::Style camStyle = m_camStyles.styleFor(*node);
        const bool stale = cache.dirty
            || cache.structureKey != key
            || cache.camStyleKey != camStyle.key
            || cache.documentSize != doc->size
            || std::abs(cache.zoom - doc->zoomTarget) > 0.0001f;
        if (!stale && (cache.textureId != 0 || cache.image.isNull()))
            continue;

        if (stale) {
            const ShapeSprite sprite = ShapeVectorRenderer::renderCompoundFillSprite(
                *node, doc->size, doc->zoomTarget, p.canvasHalfExtents,
                camStyle.key != 0 ? &camStyle : nullptr);
            cache.image = sprite.image;
            cache.spriteTransform = sprite.spriteTransform;
            cache.dirty = false;
            cache.structureKey = key;
            cache.camStyleKey = camStyle.key;
            cache.documentSize = doc->size;
            cache.zoom = doc->zoomTarget;
            cache.textureOutdated = true;
        }
        if (cache.image.isNull())
            continue;

        if (cache.textureId == 0) {
            glGenTextures(1, &cache.textureId);
            glBindTexture(GL_TEXTURE_2D, cache.textureId);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            cache.textureOutdated = true;
        }
        if (cache.textureOutdated) {
            glBindTexture(GL_TEXTURE_2D, cache.textureId);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8,
                         cache.image.width(), cache.image.height(),
                         0, GL_RGBA, GL_UNSIGNED_BYTE, cache.image.constBits());
            cache.textureOutdated = false;
        }
    }
}

void GPUViewport::refreshTextLayerSprites(Document* doc, const RenderParams& p)
{
    if (!doc) return;

    for (auto* node : doc->flatten()) {
        if (!node->layer || !node->layer->isTextLayer())
            continue;

        auto* layer = node->layer.get();
        auto& cache = layer->shapeCache;

        // Original mode -- and a node that renders through the effected
        // pipeline, whose bake also feeds export/flatten and must stay the
        // document's own pixels -- keeps the text raster and owns no sprite.
        // Clearing it here is what makes "a text sprite exists" mean "CAM mode
        // is styling this object", which is the whole of
        // Layer::shapeSpriteRenderable()'s precondition for text.
        const camstyle::Style camStyle = node->usesEffectedPipeline()
            ? camstyle::Style{} : m_camStyles.styleFor(*node);
        if (camStyle.key == 0) {
            if (!cache.image.isNull()) {
                cache = Layer::ShapeRenderCache{};
                layer->textureOutdated = true;   // re-upload the text's pixels
                if (!node->effects.empty())
                    node->invalidateEffects();
            }
            continue;
        }

        // The glyph key, not the glyphs: a power/speed edit or a drag leaves it
        // alone, so neither rebuilds an outline (§8). The transform and zoom
        // are separate keys because they change where and how finely the SAME
        // cached outlines are drawn, which is a re-rasterization, not a
        // re-extraction.
        const QTransform accum = node->accumulatedTransform();
        const Layer::TextVectorCache* derived = textgeom::derivedOf(*node);
        const quint64 geometryKey = derived ? derived->key : 0;
        const bool stale = cache.dirty
            || cache.camStyleKey != camStyle.key
            || cache.textGeometryKey != geometryKey
            || cache.documentSize != doc->size
            || cache.transformSnapshot != accum
            || std::abs(cache.zoom - doc->zoomTarget) > 0.0001f;
        if (!stale)
            continue;

        const QPainterPath ndcPath = textgeom::visualPath(*node);
        if (ndcPath.isEmpty()) {
            if (!cache.image.isNull()) {
                cache = Layer::ShapeRenderCache{};
                layer->textureOutdated = true;
            }
            continue;
        }

        const ShapeSprite sprite = ShapeVectorRenderer::renderCamOutlineSprite(
            ndcPath, doc->size, doc->zoomTarget, p.canvasHalfExtents, camStyle);
        if (sprite.image.isNull())
            continue;

        cache.image = sprite.image;
        cache.spriteTransform = sprite.spriteTransform;
        cache.dirty = false;
        cache.zoom = doc->zoomTarget;
        cache.documentSize = doc->size;
        cache.transformSnapshot = accum;
        cache.camStyleKey = camStyle.key;
        cache.textGeometryKey = geometryKey;
        layer->textureOutdated = true;
        if (!node->effects.empty())
            node->invalidateEffects();
    }
}

// ── CPU projection display (Fase B) ────────────────────────────

// Draws the CPU-composited projection texture across the canvas rect with the
// viewport's zoom/pan. This replaces the per-layer GPU compositor for
// non-interactive frames: the projection already contains every layer's
// blend/opacity/mask/effect (see DocumentCompositor). Mirrors how a
// full-canvas, identity-transform layer is drawn, so orientation matches the
// per-layer path exactly.
bool GPUViewport::drawProjection(const RenderParams& p, const QMatrix4x4& viewMvp)
{
    const unsigned int tex = m_projection.update(p.doc);
    if (!tex) return false;

    const float hx = p.canvasHalfExtents.x();
    const float hy = p.canvasHalfExtents.y();
    QMatrix4x4 mvp = viewMvp;
    mvp.scale(hx, hy);

    // Normal/source-over blend so transparent areas reveal the checkerboard.
    applyFixedBlend(static_cast<int>(BlendMode::Normal));
    m_mainProg->bind();
    m_vao.bind();
    m_mainProg->setUniformValue(m_mainU.instanced, 0);
    setMainUniforms(mvp, 1.0f, false, 0.0f);
    // doc→screen is a pure view mapping: the projection IS the CPU truth at
    // document resolution, so how it is resampled here changes only the way
    // those finished pixels are presented — never what they are. Hence both
    // view-only sampling modes are enabled: a sub-texel box when magnifying,
    // and the premultiplied mip pyramid ProjectionCache uploads when
    // minifying (the "fit to window" case).
    setMainSharpMagnification(true);
    setMainMipLevels(m_projection.mipLevels());
    // The pyramid is premultiplied — generating it from straight alpha would
    // average the meaningless colour of transparent texels into every level.
    setMainSourcePremultiplied(true);
    setMainTexture(GL_TEXTURE0, tex);
    setUVUniforms(QVector2D(1.0f, 1.0f), QVector2D(0.0f, 0.0f));
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    setMainSourcePremultiplied(false);
    setMainMipLevels(0);
    setMainSharpMagnification(false);
    return true;
}

// ── The vector pass ────────────────────────────────────────────

namespace {

// VEC_DEBUG only: where the store actually has pixels. It is what separates
// "the walk drew nothing" from "the walk drew it and the quad did not show it",
// so it is worth a full scan of the surface on a traced frame.
QRect vecAlphaBounds(const QImage& img)
{
    if (img.isNull())
        return QRect();
    int minX = img.width(), minY = img.height(), maxX = -1, maxY = -1;
    for (int y = 0; y < img.height(); ++y) {
        const QRgb* row = reinterpret_cast<const QRgb*>(img.constScanLine(y));
        for (int x = 0; x < img.width(); ++x) {
            if (qAlpha(row[x]) == 0)
                continue;
            if (x < minX) minX = x;
            if (x > maxX) maxX = x;
            if (y < minY) minY = y;
            if (y > maxY) maxY = y;
        }
    }
    if (maxX < minX)
        return QRect();
    return QRect(QPoint(minX, minY), QPoint(maxX, maxY));
}

}  // namespace

void GPUViewport::renderVectorPass(const RenderParams& p, int viewportW, int viewportH)
{
    if (!p.doc || p.doc->size.isEmpty() || viewportW <= 0 || viewportH <= 0) {
        VECDBG() << "renderVectorPass BAILED doc=" << (p.doc != nullptr)
                 << " docSize=" << (p.doc ? p.doc->size : QSize())
                 << " vp=" << viewportW << "x" << viewportH;
        return;
    }

    /*
     * Canvas NDC → screen pixels, as ONE affine.
     *
     * It is the same chain every quad in the frame takes — pan, zoom and
     * canvasHalfExtents (= docPx / viewportPx) — with the clip→device step
     * folded in, which the GPU does for free and a QPainter has to be told:
     * GL's +y is up and the surface's row 0 is at the top, hence the negated
     * y scale. Everything the pass draws is positioned through this, so the
     * vector content and the image quads cannot drift apart.
     */
    const double sx = p.canvasHalfExtents.x() * p.doc->zoom * 0.5 * viewportW;
    const double sy = p.canvasHalfExtents.y() * p.doc->zoom * 0.5 * viewportH;

    render::Fragment view;
    view.screenRect = QRect(0, 0, viewportW, viewportH);
    view.canvasToScreen = QTransform(sx, 0.0, 0.0, -sy,
                                     (p.doc->panOffset.x() * 0.5 + 0.5) * viewportW,
                                     (0.5 - p.doc->panOffset.y() * 0.5) * viewportH);
    // This IS the canvas, so the CAM re-style applies here and nowhere else.
    // Carried on the fragment rather than tracked beside it: a mode flip then
    // fails ScreenStore's own view comparison and repaints the store, instead
    // of needing a second counter to notice.
    view.composeCamStyle = p.doc->displayMode == CanvasDisplayMode::Cam;

    // Zoom, pan or a resize: the store either keeps its pixels and reports the
    // margin it owes, or starts over on the new affine.
    const render::ScreenStore::Update storeUpdate = m_vectorStore.update(view);

    const Theme* theme = ThemeManager::instance()->current();
    const bool contentMoved = m_vectorDoc != p.doc
        || m_vectorTheme != theme
        || m_vectorCompositionGen != p.doc->compositionGeneration
        || m_vectorCamGen != p.doc->camGeneration;
    VECDBG() << "store update="
             << (storeUpdate == render::ScreenStore::Update::None ? "None"
                 : storeUpdate == render::ScreenStore::Update::Shifted ? "Shifted" : "Recreated")
             << " valid=" << m_vectorStore.isValid()
             << " surface=" << m_vectorStore.surface().size()
             << " | contentMoved=" << contentMoved
             << " (doc=" << (m_vectorDoc != p.doc)
             << " theme=" << (m_vectorTheme != theme)
             << " compGen=" << m_vectorCompositionGen << "->" << p.doc->compositionGeneration
             << " camGen=" << m_vectorCamGen << "->" << p.doc->camGeneration << ")"
             << " liveEdit=" << p.liveEdit;
    if (contentMoved) {
        m_vectorDoc = p.doc;
        m_vectorTheme = theme;
        m_vectorCompositionGen = p.doc->compositionGeneration;
        m_vectorCamGen = p.doc->camGeneration;
    }
    // liveEdit: a drag mutates the node's transform without bumping any
    // counter, so while one is in flight the store is repainted every frame.
    if (contentMoved || p.liveEdit)
        m_vectorStore.markDirtyAll();

    if (m_vectorStore.hasDirty()) {
        // One tile, covering everything owed. Splitting this into real tiles
        // across a worker pool is the next step and changes nothing here —
        // paintTile already takes the rect and treats it as a clip, never as
        // a cut (renderer/VectorRasterPass.hpp).
        const QRect dirty = m_vectorStore.dirty().boundingRect();
        VECDBG() << "repaint dirtyBBox=" << dirty
                 << " regionRects=" << m_vectorStore.dirty().rectCount();
        QPainter painter(&m_vectorStore.surface());
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        painter.fillRect(dirty, Qt::transparent);
        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
        m_vectorPass.paintTile(painter, m_vectorStore.fragment(), dirty, *p.doc);
        painter.end();
        m_vectorStore.markDrawn(dirty);
    } else {
        VECDBG() << "repaint SKIPPED (store clean)";
    }

    const QImage& surface = m_vectorStore.surface();
    if (surface.isNull()) {
        VECDBG() << "surface NULL — nothing to present";
        return;
    }
    if (render::gVecDebug >= 1) {
        VECDBG() << "surface " << surface.size() << " fmt=" << int(surface.format())
                 << " dpr=" << surface.devicePixelRatio()
                 << " alphaBounds=" << vecAlphaBounds(surface)
                 << " version=" << m_vectorStore.contentVersion()
                 << " uploaded=" << m_vectorUploadedVersion;
    }

    if (m_vectorTexture == 0)
        glGenTextures(1, &m_vectorTexture);

    if (m_vectorUploadedVersion != m_vectorStore.contentVersion()
        || m_vectorTexSize != surface.size()) {
        // Premultiplied, like ProjectionCache's upload and for the same
        // reason: the shader is told so (setMainSourcePremultiplied) and
        // straight alpha would fold the colour of transparent texels into
        // every filtered sample. The conversion is the obvious thing to drop
        // later — the surface could be kept in the GL byte order instead.
        const QImage rgba = surface.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
        if (rgba.isNull())
            return;
        glBindTexture(GL_TEXTURE_2D, m_vectorTexture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, rgba.width(), rgba.height(),
                     0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.constBits());
        glBindTexture(GL_TEXTURE_2D, 0);
        m_vectorTexSize = surface.size();
        m_vectorUploadedVersion = m_vectorStore.contentVersion();
    }

    // One quad, the size of the screen. The store is already in screen pixels,
    // so there is no transform left to apply — the identity MVP maps the unit
    // quad onto the whole viewport.
    if (render::gVecDebug >= 1) {
        GLint drawFbo = 0, curVp[4] = {0, 0, 0, 0};
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
        glGetIntegerv(GL_VIEWPORT, curVp);
        VECDBG() << "draw tex=" << m_vectorTexture << " texSize=" << m_vectorTexSize
                 << " fbo=" << drawFbo << " (scene=" << m_sceneFbo << ")"
                 << " glViewport=[" << curVp[0] << "," << curVp[1] << ","
                 << curVp[2] << "," << curVp[3] << "]"
                 << " passVp=" << viewportW << "x" << viewportH
                 << " clipEnabled=" << m_clipEnabled;
    }
    applyFixedBlend(static_cast<int>(BlendMode::Normal));
    m_mainProg->bind();
    m_vao.bind();
    m_mainProg->setUniformValue(m_mainU.instanced, 0);
    setMainUniforms(QMatrix4x4(), 1.0f, /*hasMask*/false, 1.0f);
    setMainSourcePremultiplied(true);
    setMainTexture(GL_TEXTURE0, m_vectorTexture);
    setUVUniforms(QVector2D(1.0f, 1.0f), QVector2D(0.0f, 0.0f));
    setMaskUVUniforms(QVector2D(1.0f, 1.0f), QVector2D(0.0f, 0.0f));
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    setMainSourcePremultiplied(false);
}

// ── Main render entry point ────────────────────────────────────

void GPUViewport::render(const RenderParams& p)
{
    resetUniformCache();
    initializeOpenGLFunctions();

    // The whole viewport is the desk: a working surface the page sits on, not
    // a frame around it. Nothing is clipped to the page rect from here on, so
    // an object dragged past an edge stays visible on the desk instead of
    // being cut at it.
    auto* t = ThemeManager::instance()->current();
    const QColor deskBg = t->viewportBackground;
    glClearColor(deskBg.redF(), deskBg.greenF(), deskBg.blueF(), 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    if (!p.doc || !m_mainProg || !m_mainProg->isLinked()) return;

    // Clean up selection texture if selection cleared
    if (m_selectMaskTexture &&
        (!p.doc->selection.active() || p.doc->selection.isEmpty())) {
        glDeleteTextures(1, &m_selectMaskTexture);
        m_selectMaskTexture = 0;
        m_selectNeedsUpload = false;
        m_selectUploadRect = QRect();
        m_selectMaskTexSize = QSize();
    }

    // Build view MVP
    m_cachedViewMvp = QMatrix4x4{};
    m_cachedViewMvp.translate(
        static_cast<float>(p.doc->panOffset.x()),
        static_cast<float>(p.doc->panOffset.y()));
    m_cachedViewMvp.scale(p.doc->zoom);

    // Decorations (page backdrop, grid, page border)
    renderCanvasDecorations(p, m_cachedViewMvp);

    // Resolve the desk before anything asks for a live buffer: liveTargetSize()
    // and every canvas-space MVP in the frame are derived from it.
    m_deskNdc = computeDeskNdc(p);

    GLint vp[4];
    glGetIntegerv(GL_VIEWPORT, vp);
    glEnable(GL_BLEND);

    m_mainProg->bind();
    m_vao.bind();

    // The sprite refreshes are gone from the frame: a vector object no longer
    // owns a QImage, a texture and an FBO of its own — renderVectorPass draws
    // it from its geometry, at screen resolution, below. The two functions and
    // the machinery behind them are deleted in the next phase.

    // What CAM mode does to an IMAGE object instead: it is drawn as the
    // engraving its preparation produces, and the conversion is resolved HERE,
    // once per change, so the live compositor, the off-thread projection's
    // snapshot and the upload below cannot show three different dithers of the
    // same photo. A no-op in Original mode and on every unchanged frame.
    m_camRasterBakes.refresh(*p.doc);

    bool needsLayerSync = false;
    for (auto* node : p.doc->flatten()) {
        if (!node || !node->layer) continue;
        auto* layer = node->layer.get();
        const bool isAdjustment = node->type == LayerTreeNode::Type::Adjustment;
        // Sparse storage counts as having raster: those layers keep their
        // pixels in per-tile textures and may own no cpuImage at all (see
        // ImageController::newLayer), so gating on the buffer would skip every
        // one of them — including the mask-texture check below, which is what
        // the rubylith overlay and mask editing need.
        const bool hasRaster = !layer->cpuImage.isNull()
                            || layer->rasterStorage.isEnabled();
        const bool hasShapeSprite = layer->shapeSpriteRenderable();
        if (!hasRaster && !hasShapeSprite) continue;

        // Adjustment layers never upload a color texture (see syncLayersToGpu),
        // so only their mask matters here. RasterStorage (dab) layers keep their
        // pixels in per-tile textures and never allocate layer->textureId, so a
        // zero id is their normal steady state — only a genuine CPU-side pixel
        // replacement (textureOutdated) needs a sync. Treating id==0 as
        // "missing" made this loop fire — and run the full syncLayersToGpu
        // (markAllGpuDirty + mask re-uploads + effect re-bakes) — on EVERY
        // frame of any document containing brush dabs.
        if (!isAdjustment && layer->textureOutdated) {
            needsLayerSync = true;
            break;
        }
        if (!isAdjustment && !layer->rasterStorage.isEnabled()
            && layer->textureId == 0) {
            needsLayerSync = true;
            break;
        }
        // A mask created on an already-uploaded layer has CPU data but no GPU
        // texture yet. The projection path doesn't need it, but the per-layer
        // path (mask overlay / mask editing) does — without this, a freshly
        // created mask had maskTextureId == 0 and the rubylith overlay never
        // appeared until some other edit forced an upload.
        if (!layer->maskImage.isNull() && layer->maskTextureId == 0) {
            needsLayerSync = true;
            break;
        }
        // Key the GPU re-upload off effectedTextureOutdated, NOT effectsDirty():
        // a layer-panel thumbnail repaint on the same imageChanged calls
        // computeEffectedImage() and clears effectsDirty() before this runs, so
        // relying on it left the Single-Layer-Mode live preview drawing a stale
        // effectedTexture. effectedTextureOutdated is only cleared by the actual
        // upload above, so the live frame always re-uploads the recomposited bake.
        // While the node's style bake is on a worker the texture stays
        // outdated by design — re-entering the full syncLayersToGpu for it
        // every frame would re-upload every mask and drop the projection
        // cache for nothing. StyleBakePool's ready callback schedules the
        // repaint that performs the upload once the result lands.
        if (node->usesEffectedPipeline()
            && (node->effectedTextureOutdated || node->effectedTexture == 0)
            && !m_styleBakes.isBuilding(node)) {
            needsLayerSync = true;
            break;
        }
        // Same contract for the CAM bake (renderer/CamRasterBake.hpp): the
        // flag is cleared only by the upload itself, so a re-baked engraving
        // always reaches the live frame.
        if (node->camRasterBake.key != 0
            && (node->camRasterBake.textureOutdated
                || node->camRasterBake.texture == 0)) {
            needsLayerSync = true;
            break;
        }
    }
    if (needsLayerSync) {
        Layer* editingMaskLayer = p.editingMask ? p.doc->activeLayer() : nullptr;
        syncLayersToGpu(p.doc, editingMaskLayer);
        m_mainProg->bind();
        m_vao.bind();
    }

    /*
     * Document inventory. The whole point of it in this log is the "image
     * normalises it" report: a document with no raster layer at all never
     * trips the loop above, so syncLayersToGpu never runs and nothing on the
     * image side of the frame has anything to do — which is a different frame
     * from the same document plus one image, and the log has to say which of
     * the two it is looking at.
     */
    if (render::gVecDebug >= 1) {
        int shapes = 0, texts = 0, rasters = 0, adjustments = 0, masked = 0;
        int effected = 0, noTexture = 0, hidden = 0, total = 0;
        for (auto* node : p.doc->flatten()) {
            if (!node) continue;
            ++total;
            if (!node->visible) ++hidden;
            if (node->type == LayerTreeNode::Type::Adjustment) { ++adjustments; continue; }
            auto* layer = node->layer.get();
            if (!layer) continue;
            if (layer->shapeData) ++shapes;
            else if (layer->isTextLayer()) ++texts;
            else if (!layer->cpuImage.isNull() || layer->rasterStorage.isEnabled()) ++rasters;
            if (!layer->maskImage.isNull()) ++masked;
            if (node->usesEffectedPipeline()) ++effected;
            if (!layer->textureId && !layer->rasterStorage.isEnabled()) ++noTexture;
            VECDBG2() << "node \"" << node->name << "\" type=" << int(node->type)
                      << " visible=" << node->visible
                      << " shape=" << bool(layer->shapeData)
                      << " text=" << layer->isTextLayer()
                      << " tex=" << layer->textureId
                      << " cpuImage=" << layer->cpuImage.size()
                      << " rasterStorage=" << layer->rasterStorage.isEnabled()
                      << " mask=" << !layer->maskImage.isNull()
                      << " effected=" << node->usesEffectedPipeline()
                      << " spriteRenderable=" << layer->shapeSpriteRenderable();
        }
        VECDBG() << "inventory flat=" << total << " shapes=" << shapes
                 << " texts=" << texts << " rasters=" << rasters
                 << " adjustments=" << adjustments << " hidden=" << hidden
                 << " masked=" << masked << " effected=" << effected
                 << " noTexture=" << noTexture
                 << " | needsLayerSync=" << needsLayerSync;
    }

    // ── Cache check ─────────────────────────────────────────────
    const bool paintToolActive = p.currentTool == 1   // Brush
                              || p.currentTool == 2   // Eraser
                              || p.currentTool == 11; // Clone Stamp (clone + healing modes)

    bool cacheEligible = !p.liveEdit
                      && !p.editingMask
                      && !p.grayscaleMaskView
                      && !p.hasPreview
                      && !p.showMaskOverlay  // rubylith draws only in the per-layer path
                      && p.currentTool != 0  // Move transform controls mutate independently
                      && p.currentTool != 1  // Brush indicator
                      && p.currentTool != 2  // Eraser indicator
                      && p.currentTool != 3  // Select drag feedback is drawn by CanvasView overlay
                      && p.currentTool != 4  // Zoom mutates camera; avoid caching transitional frames
                      && p.currentTool != 5  // Hand/pan mutates camera
                      && p.currentTool != 6  // Text editing updates the active layer texture live
                      && p.currentTool != 7  // Crop overlay/handles mutate independently of composition
                      && p.currentTool != 8  // Fill bucket has immediate feedback/preview edge cases
                      && p.currentTool != 9  // Eyedropper overlay/sampling path should stay uncached
                      && p.currentTool != 10  // Shape creation preview mutates outside composition cache
                      && p.currentTool != 11; // Clone Stamp (clone + healing) live stroke/overlay mutates like Brush
    bool canReadCache = cacheEligible;
    bool canCaptureCache = cacheEligible
                        && !p.selectDragging
                        && !p.lassoDrawing; // Select may pre-cache while idle, but never during overlay drag.
    bool cacheValid = canReadCache
        && m_renderCache.isValid(p.doc, vp[2], vp[3],
                                 p.doc->zoom, p.doc->panOffset,
                                 p.canvasHalfExtents);

    // Fase B: the CPU compositor (DocumentCompositor) is the single source of
    // truth. For non-interactive frames the GPU just displays its cached
    // projection. Live edits of the active layer (brush stroke, transform/shape
    // drag, text editing) and the mask/preview/grayscale views still use the
    // per-layer GPU compositor below — this is intentional (keeping the active
    // layer on the GPU); the two paths share blend semantics
    // via renderer/BlendRules.hpp. Overlays are always drawn on top afterwards.
    //
    // m_projectionCoversView is the desk's one claim on this decision: the
    // projection is the PAGE composited and nothing else, so a view that can
    // see geometry outside the page has to go to the per-layer compositor —
    // the only path that renders the desk. Nothing overrides that any more:
    // the channel view was the last condition that FORCED the projection, and
    // it is gone (tmp/feat-vector-render-arch.md §1.2).
    const bool useProjection = m_useProjectionDisplay
                            && !p.grayscaleMaskView
                            && !p.hasPreview
                            && m_projectionCoversView
                            && !p.liveEdit
                            && !p.editingMask
                            && !p.showMaskOverlay;

    // Color-managed display (final stage): the document composite — projection
    // OR live per-layer — is rendered into the scene FBO, then resolved to screen
    // through the display LUT, so BOTH paths are color-managed identically (no
    // mid-stroke "pop"). Skipped for the identity case (sRGB on sRGB display,
    // proof off) and for non-document views (mask edit / grayscale / overlay),
    // where it stays the pre-existing direct-to-screen path.
    const bool managedEligible = !p.grayscaleMaskView
                              && !p.showMaskOverlay
                              && !p.editingMask;

    static quint64 gVecFrame = 0;
    ++gVecFrame;
    VECDBG() << "──── frame " << gVecFrame << " ────"
             << " vp=" << vp[2] << "x" << vp[3]
             << " mode=" << (p.doc->displayMode == CanvasDisplayMode::Cam ? "CAM" : "Original")
             << " tool=" << p.currentTool
             << " liveEdit=" << p.liveEdit
             << " editingMask=" << p.editingMask
             << " hasPreview=" << p.hasPreview
             << " grayscale=" << p.grayscaleMaskView
             << " | cacheValid=" << cacheValid
             << " useProjection=" << useProjection
             << " (display=" << m_useProjectionDisplay
             << " covers=" << m_projectionCoversView << ")"
             << " | zoom=" << p.doc->zoom << " pan=" << p.doc->panOffset
             << " halfExtents=" << p.canvasHalfExtents
             << " compGen=" << p.doc->compositionGeneration
             << " camGen=" << p.doc->camGeneration;

    bool projectionShown = false;
    if (cacheValid) {
        // Fast path: draw the cached pre-overlay frame as a full viewport image.
        // The cache stores the already-color-managed frame (captured after the
        // display pass), so it is replayed straight to screen.
        VECDBG() << "path=renderCache (frame replayed; the vector pass does NOT run)";
        glDisable(GL_BLEND);
        m_renderCache.drawCached(this);
        glEnable(GL_BLEND);
    } else {
        const bool managed = managedEligible
                          && ensureDisplayLut(p)
                          && beginManagedComposite(p);

        if (useProjection && drawProjection(p, m_cachedViewMvp)) {
            // Blend stays on so transparent projection pixels reveal the
            // checkerboard drawn underneath.
            projectionShown = true;
        }
        VECDBG() << "path=" << (projectionShown ? "projection" : "live(LayerCompositor)")
                 << " managed=" << managed
                 << " projectionTex=" << m_projection.texture()
                 << " projectionSize=" << m_projection.size();

        if (!projectionShown) {
            // Per-layer composite path: live edits, mask/preview/grayscale views,
            // or a safety fallback when the projection could not be built (e.g.
            // the document exceeds GL_MAX_TEXTURE_SIZE).
            if (!p.grayscaleMaskView) {
                LayerCompositor compositor;
                compositor.composite(p.doc, m_cachedViewMvp, p.canvasHalfExtents,
                                     p.editingMask, p.grayscaleMaskView,
                                     p.hasPreview, p.previewTexture,
                                     p.previewLayerRect,
                                     paintToolActive, p.liveEdit,
                                     p.showMaskOverlay, p.maskOverlayOpacity,
                                     this);
            } else {
                renderGrayscaleMaskView(p, m_cachedViewMvp);
                m_mainProg->bind();
                m_vao.bind();
            }
        }

        // The vector content, over the image pass and under the overlays. It
        // runs on BOTH paths, including the projection one: the projection
        // deliberately leaves vector objects out (Document::canvasProjection)
        // so there is no second, blurrier copy of them underneath.
        if (!p.grayscaleMaskView)
            renderVectorPass(p, vp[2], vp[3]);

        // Resolve scene → screen through the display LUT (covers both paths).
        if (managed)
            endManagedComposite(p);

        // Capture to cache for future frames (per-layer path only; the screen now
        // holds the color-managed result). Projection frames keep their own
        // ProjectionCache.
        if (!projectionShown && canCaptureCache) {
            GLint currentDrawFbo = 0;
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &currentDrawFbo);
            m_renderCache.ensureSize(vp[2], vp[3]);
            m_renderCache.captureCurrentFrame(vp[2], vp[3],
                                              static_cast<unsigned int>(currentDrawFbo));
            m_renderCache.markValid(p.doc, vp[2], vp[3],
                                    p.doc->zoom, p.doc->panOffset,
                                    p.canvasHalfExtents);
        }
    }

    // Overlays (selection, crop, bounding box, text cursor)
    renderSelectionOverlay(p, m_cachedViewMvp);
    renderRubberBand(p, m_cachedViewMvp);
    renderToolpathOverlay(p, m_cachedViewMvp);
    renderMachineOriginOverlay(p, m_cachedViewMvp);

    if (p.boxSelecting)
        renderBoxSelectionOverlay(p, m_cachedViewMvp);

    if (p.currentTool == 7) { // Crop
        if (p.cropActive) {
            renderCropOverlay(p, m_cachedViewMvp);
            renderCropBorder(p, m_cachedViewMvp);
            renderCropGuides(p, m_cachedViewMvp);
            renderCropHandles(p, m_cachedViewMvp);
        }
    }

    // Quick Selection's circular cursor is drawn by the CanvasView
    // BrushPreviewOverlay (same zoom-aware QWidget as the paint brushes), so the
    // GPU circle is no longer used here.

    if ((p.currentTool == 0 || p.currentTool == 6) && p.showTransformControls)
        renderBoundingBox(p, m_cachedViewMvp);

    if (p.textToolState == 2 && p.textEditor && p.textEditor->caretVisible())
        renderTextCursor(p, m_cachedViewMvp);

    // This frame came off the CPU projection (or its replay cache), so the live
    // compositor's canvas-space targets are not in use — hand them back rather
    // than hold a document-sized set of buffers for the rest of the session.
    // The next interaction pays one reallocation; the pool still absorbs the
    // per-frame churn *within* an interaction, which is what it exists for.
    // See releaseLiveTargets / docs/RENDER-PIPELINE.md §2.6.
    if (cacheValid || projectionShown)
        releaseLiveTargets();
}
