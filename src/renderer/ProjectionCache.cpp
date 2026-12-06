#include "ProjectionCache.hpp"
#include "AsyncProjectionBuilder.hpp"
#include "DocumentCompositor.hpp"
#include "RenderContext.hpp"
#include "renderer/VectorPassDebug.hpp"
#include "core/Document.hpp"
#include "core/LayerTreeNode.hpp"

#include <QColor>
#include <QOpenGLContext>
#include <QOpenGLFunctions>

#include <algorithm>

ProjectionCache::ProjectionCache() = default;
ProjectionCache::~ProjectionCache() = default;

void ProjectionCache::ensureBuilder()
{
    if (m_builder)
        return;
    m_builder = std::make_unique<AsyncProjectionBuilder>();
    // Wake the host (repaint) when an off-thread projection is ready so the
    // next update() — running with a current GL context — uploads + displays it.
    QObject::connect(m_builder.get(), &AsyncProjectionBuilder::ready,
                     m_builder.get(), [this]() { if (m_onReady) m_onReady(); });
}

std::shared_ptr<Document> ProjectionCache::makeSnapshot(const Document* doc) const
{
    auto snap = std::make_shared<Document>();
    snap->size = doc->size;
    // backgroundColor is deliberately NOT copied: the live canvas shows the
    // backdrop as a GPUViewport decoration (behind the reference grid), never
    // baked into the composited pixels — only export/flatten/Merge Visible
    // (DocumentCompositor::composite() on the real, non-snapshot document) do
    // that. Baking it in here too would paint over the grid.
    snap->compositionGeneration = doc->compositionGeneration;
    // The CAM re-style is a CANVAS intent, so it is carried by the snapshot
    // rather than read off the live document: export, flatten, merge and clone
    // sampling all composite the live one, where it stays false. The style
    // itself is already baked into the shape sprites this snapshot shares, so
    // the worker needs neither Document::operations nor the theme.
    snap->composeCamStyle = doc->displayMode == CanvasDisplayMode::Cam;
    // The canvas' vector pass draws the vector content on top of whatever
    // this projection produces, so the projection leaves it out entirely
    // rather than drawing a blurrier copy of it underneath.
    snap->canvasProjection = true;
    snap->roots.reserve(doc->roots.size());
    for (const auto& root : doc->roots)
        snap->roots.push_back(root->shallowClone());
    return snap;
}

unsigned int ProjectionCache::update(Document* doc)
{
    if (!doc || doc->size.isEmpty())
        return 0;

    const uint64_t gen = doc->compositionGeneration;
    if (m_texture != 0 && m_doc == doc && m_generation == gen
        && m_size == doc->size) {
        VECDBG() << "projection REUSE tex=" << m_texture << " gen=" << gen;
        return m_texture;
    }

    // A single full-canvas texture can't hold documents larger than the GL
    // texture limit — signal "unavailable" so the caller keeps the per-layer
    // compositor for these. Checked before any (expensive) composite.
    if (exceedsMaxTextureSize(doc->size))
        return 0;

    // An empty document (all layers removed, or a brand-new one with none yet)
    // composites to nothing, so there is nothing to display: report
    // "unavailable" and let the caller fall through to the per-layer path,
    // which draws nothing for an empty tree (LayerCompositor::composite takes
    // its no-isolation branch). What the user sees is GPUViewport's canvas
    // decorations — backdrop/checkerboard, grid, shadow — and those are
    // procedural shader passes over one quad, not pixels.
    //
    // Materialising the transparent canvas here instead is what made a
    // brand-new document cost its full pixel area before a single stroke: a
    // doc-sized RGBA8888 QImage, a second one for the premultiply in
    // uploadTexture(), and a doc-sized texture plus mip pyramid in VRAM — at
    // 300 DPI a 300 × 300 mm work area paid ~124 MB for an image that is
    // transparent everywhere. Discarding instead of keeping is what makes this
    // safe: the reason the eager build existed was that a stale texture from
    // before the last layer was removed would keep showing the deleted layer,
    // and dropping the texture removes that staleness at the source.
    // Document::backgroundColor was never painted in here — see makeSnapshot().
    if (doc->flatCount() == 0) {
        VECDBG() << "projection DISCARD (empty document)";
        discard();
        return 0;
    }

    ensureBuilder();

    // 1) Pick up a finished off-thread composite. Only upload it when it still
    //    matches the live document + generation (revision discard — a result
    //    built from a now-superseded state is dropped, never shown).
    const void* resultDoc = nullptr;
    uint64_t    resultGen = 0;
    QImage      resultImg;
    if (m_builder->takeResult(resultDoc, resultGen, resultImg)) {
        m_inFlightDoc = nullptr;
        m_inFlightGen = kInvalidGen;
        VECDBG() << "projection RESULT arrived null=" << resultImg.isNull()
                 << " size=" << resultImg.size()
                 << " forThisDoc=" << (resultDoc == doc)
                 << " gen=" << resultGen << " want=" << gen;
        if (!resultImg.isNull() && resultDoc == doc && resultGen == gen) {
            m_image      = resultImg.convertToFormat(QImage::Format_RGBA8888);
            m_doc        = doc;
            m_generation = gen;
            m_size       = doc->size;
            uploadTexture();
            return m_texture;
        }
        // Stale result — fall through to dispatch a fresh build for `gen`.
    }

    // 2) Dispatch a build for the current state if one isn't already in flight
    //    for it. The snapshot is a cheap COW copy (no pixel memcpy), safe to
    //    read off-thread while the UI keeps mutating the live document.
    const bool inFlightForThis = m_builder->isBuilding()
                              && m_inFlightDoc == doc
                              && m_inFlightGen == gen;
    if (!inFlightForThis && !m_builder->isBuilding()) {
        m_inFlightDoc = doc;
        m_inFlightGen = gen;
        m_builder->request(makeSnapshot(doc), doc, gen);
        VECDBG() << "projection DISPATCH gen=" << gen
                 << " (canvas falls back to the live path this frame)";
    } else {
        VECDBG() << "projection IN FLIGHT gen=" << m_inFlightGen << " want=" << gen
                 << " (canvas falls back to the live path this frame)";
    }

    // 3) Not ready yet → tell the caller to use the GPU per-layer compositor for
    //    this frame (current state, interactive speed). No UI-thread CPU block.
    return 0;
}

void ProjectionCache::uploadTexture()
{
    auto* ctx = QOpenGLContext::currentContext();
    auto* f   = ctx ? ctx->functions() : nullptr;
    if (!f || m_image.isNull())
        return;

    if (m_texture == 0)
        f->glGenTextures(1, &m_texture);

    // Uploaded premultiplied so the mip pyramid below is correct: averaging
    // straight-alpha texels folds the (meaningless) colour of fully
    // transparent pixels into every level, which shows up as a dark halo
    // around soft edges once the canvas is zoomed out. drawProjection pairs
    // this with uSourcePremultiplied = 1.
    const QImage premul = m_image.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    if (premul.isNull())
        return;

    f->glBindTexture(GL_TEXTURE_2D, m_texture);
    f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    f->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8,
                    premul.width(), premul.height(),
                    0, GL_RGBA, GL_UNSIGNED_BYTE, premul.constBits());
    // The pyramid is what keeps minification an exact area filter instead of
    // a fixed tap grid spread ever thinner as the zoom drops: the sampler
    // picks the level whose residual footprint is in [1,2) and boxes that
    // (renderer/SamplingShaderLib.hpp). GEGL/GIMP use the same idea
    // (gimpprojection.c, memsize x 1.33) — the pyramid costs a third of the
    // texture.
    f->glGenerateMipmap(GL_TEXTURE_2D);
    m_mipLevels = maxMipLevel(premul.size());
    f->glBindTexture(GL_TEXTURE_2D, 0);
}

int ProjectionCache::maxMipLevel(const QSize& s)
{
    int level = 0;
    for (int n = std::max(s.width(), s.height()); n > 1; n /= 2)
        ++level;
    return level;
}

bool ProjectionCache::exceedsMaxTextureSize(const QSize& s)
{
    if (m_maxTextureSize == 0) {
        auto* ctx = QOpenGLContext::currentContext();
        auto* f   = ctx ? ctx->functions() : nullptr;
        if (f)
            f->glGetIntegerv(GL_MAX_TEXTURE_SIZE, &m_maxTextureSize);
        if (m_maxTextureSize <= 0)
            m_maxTextureSize = 2048; // conservative floor if the query failed
    }
    return s.width() > m_maxTextureSize || s.height() > m_maxTextureSize;
}

void ProjectionCache::discard()
{
    // Same teardown as releaseGL(), plus the CPU buffers: this runs when there
    // is nothing to project (an empty layer tree), so holding a doc-sized image
    // or texture would be exactly the waste the caller is avoiding. Called from
    // update(), i.e. always with a current context — but the null check stands
    // because losing a texture name is cheaper than crashing on a stray call.
    auto* ctx = QOpenGLContext::currentContext();
    auto* f   = ctx ? ctx->functions() : nullptr;
    if (f && m_texture)
        f->glDeleteTextures(1, &m_texture);
    m_texture = 0;
    m_mipLevels = 0;
    m_image     = QImage();
    invalidate();
}

void ProjectionCache::releaseGL()
{
    auto* ctx = QOpenGLContext::currentContext();
    auto* f   = ctx ? ctx->functions() : nullptr;
    if (f && m_texture)
        f->glDeleteTextures(1, &m_texture);
    m_texture = 0;
    m_mipLevels = 0;
    invalidate();
}
