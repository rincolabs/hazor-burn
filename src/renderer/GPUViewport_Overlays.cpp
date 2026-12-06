#include "GPUViewport.hpp"
#include "core/Document.hpp"
#include "core/Layer.hpp"
#include "core/LayerTreeNode.hpp"
#include "core/SelectionMask.hpp"
#include "core/LayerEffect.hpp"
#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"
#include "transform/TransformController.hpp"
#include "transform/HandleGlyphs.hpp"
#include "text/TextRenderer.hpp"
#include "text/TextLayoutEngine.hpp"
#include "text/TextEditorController.hpp"
#include "LayerCompositor.hpp"
#include "engine/ShapeVectorRenderer.hpp"
#include "cam/JobSnapshot.hpp"
#include "cam/ToolpathBuilder.hpp"
#include "cam/raster/DitheredRaster.hpp" // RasterSeg only forward-declares it
#include "geometry/Units.hpp"
#include "core/ObjectOperationIndex.hpp"

#include <QPainter>
#include <algorithm>
#include <vector>
#include <cstring>

#include <QOpenGLExtraFunctions>
#include <QOpenGLContext>
#include <QDebug>
#include <QMatrix4x4>
#include <cmath>
#include <array>
#include <functional>
#include <optional>
#include <unordered_map>
#include <variant>

// Box size of a rotate/shear handle glyph, in screen pixels. Bigger than the
// 10 px scale squares because the arrowheads carry the meaning.
static constexpr double kHandleGlyphSizePx = 21.6;

static QMatrix4x4 layerRectSubMatrix(const QRect& bounds, const QSize& baseSize)
{
    const float baseW = static_cast<float>(baseSize.width());
    const float baseH = static_cast<float>(baseSize.height());
    const float left = static_cast<float>(bounds.x()) / baseW * 2.0f - 1.0f;
    const float right = static_cast<float>(bounds.x() + bounds.width()) / baseW * 2.0f - 1.0f;
    const float top = 1.0f - static_cast<float>(bounds.y()) / baseH * 2.0f;
    const float bottom = 1.0f - static_cast<float>(bounds.y() + bounds.height()) / baseH * 2.0f;

    QMatrix4x4 m;
    m.translate((left + right) * 0.5f, (top + bottom) * 0.5f);
    m.scale((right - left) * 0.5f, (top - bottom) * 0.5f);
    return m;
}

// ── Selection overlay (marching ants) ──────────────────────────

void GPUViewport::renderSelectionOverlay(const RenderParams& p,
                                          const QMatrix4x4& vm)
{
    if (!p.doc->selection.active() ||
        p.doc->selection.isEmpty() ||
        !m_selectProg || !m_selectProg->isLinked())
        return;

    if (m_selectNeedsUpload || !m_selectMaskTexture)
        uploadSelectionTexture(p);

    if (!m_selectMaskTexture) return;

    float hx = p.canvasHalfExtents.x();
    float hy = p.canvasHalfExtents.y();
    QMatrix4x4 mvp = vm;
    mvp.scale(hx, hy);

    glDisable(GL_BLEND);

    m_selectProg->bind();
    m_vao.bind();

    float zoom     = static_cast<float>(p.doc->zoom > 0.01 ? p.doc->zoom : 1.0);
    QVector2D texel(1.0f / std::max(1, p.doc->selection.width()),
                    1.0f / std::max(1, p.doc->selection.height()));

    m_selectProg->setUniformValue(m_selU.transform, mvp);
    m_selectProg->setUniformValue(m_selU.mask, 0);
    m_selectProg->setUniformValue(m_selU.time,
        p.antTimer ? static_cast<float>(p.antTimer->elapsed()) / 1000.0f : 0.0f);
    m_selectProg->setUniformValue(m_selU.opacity, 0.3f);
    m_selectProg->setUniformValue(m_selU.texel, texel);
    m_selectProg->setUniformValue(m_selU.zoom, zoom);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_selectMaskTexture);

    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    m_vao.release();
    m_selectProg->release();
    glEnable(GL_BLEND);
}

void GPUViewport::uploadSelectionTexture(const RenderParams& p)
{
    // hasBuffer(), not image().isNull(): the non-const image() allocates on
    // demand (SelectionMask.hpp) and this runs on the render path, where an
    // accidental full-canvas allocation would be paid every frame.
    if (!p.doc->selection.hasBuffer() ||
        p.doc->selection.width() <= 0 ||
        p.doc->selection.height() <= 0) {
        m_selectNeedsUpload = false;
        return;
    }

    auto& sel = p.doc->selection;
    GLint prevUnpackAlignment = 4;
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &prevUnpackAlignment);

    const QSize selSize(sel.width(), sel.height());
    const int bpl = sel.image().bytesPerLine();

    // Subregion upload when only part of the mask changed (quick-select dabs)
    // and the texture is already allocated with the right dimensions.
    if (m_selectMaskTexture && !m_selectUploadRect.isNull()
        && m_selectMaskTexSize == selSize) {
        const QRect r = m_selectUploadRect.intersected(
            QRect(0, 0, selSize.width(), selSize.height()));
        if (!r.isEmpty()) {
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, bpl);  // 1 byte/px → stride in px
            glBindTexture(GL_TEXTURE_2D, m_selectMaskTexture);
            glTexSubImage2D(GL_TEXTURE_2D, 0, r.x(), r.y(),
                            r.width(), r.height(),
                            GL_RED, GL_UNSIGNED_BYTE,
                            sel.constBits() + r.y() * bpl + r.x());
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        }
    } else {
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        if (!m_selectMaskTexture) {
            glGenTextures(1, &m_selectMaskTexture);
            glBindTexture(GL_TEXTURE_2D, m_selectMaskTexture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        } else {
            glBindTexture(GL_TEXTURE_2D, m_selectMaskTexture);
        }
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8,
                     selSize.width(), selSize.height(), 0,
                     GL_RED, GL_UNSIGNED_BYTE,
                     sel.constBits());
        m_selectMaskTexSize = selSize;
    }

    glPixelStorei(GL_UNPACK_ALIGNMENT, prevUnpackAlignment);
    m_selectNeedsUpload = false;
    m_selectUploadRect = QRect();
}

// ── Rubber band (selection rect / lasso) ───────────────────────

void GPUViewport::renderRubberBand(const RenderParams& p,
                                    const QMatrix4x4& vm)
{
    if (!p.selectDragging && !p.lassoDrawing) return;
    if (!m_solidProg || !m_solidProg->isLinked()) return;
    if (!p.doc || p.doc->size.width() <= 0 || p.doc->size.height() <= 0) return;

    float hx = p.canvasHalfExtents.x();
    float hy = p.canvasHalfExtents.y();
    QMatrix4x4 mvp = vm;
    mvp.scale(hx, hy);

    float docW = static_cast<float>(p.doc->size.width());
    float docH = static_cast<float>(p.doc->size.height());
    auto docToCanvas = [&](const QPointF& pt) {
        return QPointF(static_cast<float>(pt.x()) / docW * 2.0f - 1.0f,
                        1.0f - static_cast<float>(pt.y()) / docH * 2.0f);
    };

    m_solidProg->bind();
    m_fboVao.bind();
    m_solidProg->setUniformValue(m_solidU.transform, mvp);

    if (p.selectDragging) {
        QPointF start = docToCanvas(p.selectStart);
        QPointF current = docToCanvas(p.selectCurrent);
        if (p.selectType == 0) { // Rectangular
            float x1 = static_cast<float>(start.x());
            float y1 = static_cast<float>(start.y());
            float x2 = static_cast<float>(current.x());
            float y2 = static_cast<float>(current.y());
            float l = std::min(x1, x2), r = std::max(x1, x2);
            float t = std::max(y1, y2), b = std::min(y1, y2);
            QMatrix4x4 rectMvp = mvp;
            float mw = (r - l) * 0.5f, mh = (t - b) * 0.5f;
            float mx = (l + r) * 0.5f, my = (t + b) * 0.5f;
            rectMvp.translate(mx, my);
            rectMvp.scale(mw, mh);
            m_solidProg->setUniformValue(m_solidU.transform, rectMvp);
            m_solidProg->setUniformValue(m_solidU.color, 1.0f, 1.0f, 1.0f, 0.8f);
            glBufferData(GL_ARRAY_BUFFER, sizeof(outlineVertices), outlineVertices, GL_STATIC_DRAW);
            glDrawArrays(GL_LINE_LOOP, 0, 4);
            glBufferData(GL_ARRAY_BUFFER, sizeof(quadVertices), quadVertices, GL_STATIC_DRAW);
        } else {
            int segments = 64;
            float cx = (static_cast<float>(start.x()) +
                        static_cast<float>(current.x())) * 0.5f;
            float cy = (static_cast<float>(start.y()) +
                        static_cast<float>(current.y())) * 0.5f;
            float rx = std::abs(static_cast<float>(current.x()) -
                                static_cast<float>(start.x())) * 0.5f;
            float ry = std::abs(static_cast<float>(current.y()) -
                                static_cast<float>(start.y())) * 0.5f;
            std::vector<QuadVertex> circle;
            circle.reserve(segments + 1);
            for (int i = 0; i <= segments; ++i) {
                float a = 6.283185f * i / segments;
                circle.push_back({cx + rx * std::cos(a), cy + ry * std::sin(a), 0, 0});
            }
            QMatrix4x4 ident;
            ident.scale(1.0f / hx, 1.0f / hy);
            m_solidProg->setUniformValue(m_solidU.transform, vm * ident);
            glBufferData(GL_ARRAY_BUFFER,
                         static_cast<GLsizeiptr>(circle.size() * sizeof(QuadVertex)),
                         circle.data(), GL_DYNAMIC_DRAW);
            m_solidProg->setUniformValue(m_solidU.color, 1.0f, 1.0f, 1.0f, 0.8f);
            glDrawArrays(GL_LINE_STRIP, 0, static_cast<GLsizei>(circle.size()));
            glBufferData(GL_ARRAY_BUFFER, sizeof(quadVertices), quadVertices, GL_STATIC_DRAW);
        }
    }

    if (p.lassoDrawing && p.lassoPoints && p.lassoPoints->size() > 1) {
        const auto& pts = *p.lassoPoints;
        std::vector<QuadVertex> lassoVerts;
        lassoVerts.reserve(pts.size() + 1);
        for (const auto& pt : pts) {
            QPointF canvasPt = docToCanvas(pt);
            lassoVerts.push_back({static_cast<float>(canvasPt.x()),
                                  static_cast<float>(canvasPt.y()), 0, 0});
        }
        m_solidProg->setUniformValue(m_solidU.transform, mvp);
        m_solidProg->setUniformValue(m_solidU.color, 0.8f, 0.8f, 1.0f, 0.8f);
        glBufferData(GL_ARRAY_BUFFER,
                     static_cast<GLsizeiptr>(lassoVerts.size() * sizeof(QuadVertex)),
                     lassoVerts.data(), GL_DYNAMIC_DRAW);
        glDrawArrays(GL_LINE_STRIP, 0, static_cast<GLsizei>(lassoVerts.size()));
        if (p.lassoCanClose && pts.size() > 2) {
            QPointF last = docToCanvas(pts.back());
            float cx = static_cast<float>(last.x());
            float cy = static_cast<float>(last.y());
            int segs = 24;
            float safeZoom = p.doc->zoom > 0.01f ? p.doc->zoom : 1.0f;
            float rad = 12.0f / (std::max(1, p.viewportW) * safeZoom * std::max(0.001f, hx));
            std::vector<QuadVertex> dot;
            dot.reserve(segs + 1);
            for (int i = 0; i <= segs; ++i) {
                float a = 6.283185f * i / segs;
                dot.push_back({cx + rad * std::cos(a), cy + rad * std::sin(a), 0, 0});
            }
            glBufferData(GL_ARRAY_BUFFER,
                         static_cast<GLsizeiptr>(dot.size() * sizeof(QuadVertex)),
                         dot.data(), GL_DYNAMIC_DRAW);
            glDrawArrays(GL_LINE_STRIP, 0, static_cast<GLsizei>(dot.size()));
        }
        glBufferData(GL_ARRAY_BUFFER, sizeof(quadVertices), quadVertices, GL_STATIC_DRAW);
    }

    m_fboVao.release();
    m_solidProg->release();
}

// ── Toolpath overlay ─────────────────────────────────────────────

// Neither generation counter moves while a layer is being DRAGGED: the
// interactive transform writes node->transform directly on every mouse
// move and only reaches a Command (which bumps compositionGeneration) on
// release. Without a key of its own the overlay would sit at the shape's
// old position for the whole drag and jump at the end. Hashing each node's
// own local transform is enough — a parent group's transform is its own
// entry in the same list, so a group drag is caught too.
static std::size_t toolpathPlacementKey(const Document* doc)
{
    std::size_t key = 0;
    auto mix = [&key](double v) {
        key ^= std::hash<double>{}(v) + 0x9e3779b97f4a7c15ULL + (key << 6) + (key >> 2);
    };
    for (const LayerTreeNode* node : doc->flatten()) {
        const QTransform& t = node->transform;
        mix(t.m11()); mix(t.m12()); mix(t.m21()); mix(t.m22()); mix(t.dx()); mix(t.dy());
    }
    return key;
}

void GPUViewport::ensureToolpathCache(const Document* doc)
{
    if (!doc) return;
    const std::size_t placementKey = toolpathPlacementKey(doc);
    if (m_toolpathCache && m_toolpathCacheDoc == doc &&
        m_toolpathCacheCompositionGen == doc->compositionGeneration &&
        m_toolpathCacheCamGen == doc->camGeneration &&
        m_toolpathCachePlacementKey == placementKey)
        return;

    m_toolpathCache = std::make_unique<cam::Toolpath>(
        cam::buildToolpath(cam::resolveJobSnapshot(*doc, 50, cam::documentWorkAreaUm(*doc))));
    m_toolpathCacheDoc = doc;
    m_toolpathCacheCompositionGen = doc->compositionGeneration;
    m_toolpathCacheCamGen = doc->camGeneration;
    m_toolpathCachePlacementKey = placementKey;
    m_toolpathBatchesValid = false; // the vertices below are derived from it
}

// Builds the GL batches from m_toolpathCache: one per colour, so a draw call
// per operation colour rather than per segment.
//
// Three things the overlay used to leave out, each of which made the preview
// disagree with the job it previews:
//
//  - RASTER. Only LineSeg was drawn, so a Raster/Image operation was
//    completely invisible: the canvas showed an empty bed for a job that
//    would spend an hour engraving. Drawn here as one line per run of lit
//    pixels, straight off the dithered buffer rather than through
//    scanRaster() -- a preview answers "what burns", not "in which order",
//    and walking the buffer makes the row stride below possible.
//  - TRAVELS. ToolpathBuilder emits no explicit TravelSeg; travel is implied
//    by a gap between one segment's end and the next one's start, exactly as
//    GrblCompiler infers it. Walking the segments in order and drawing those
//    gaps is what makes a bad cut ORDER visible before it is run.
//  - The whole thing was Prepare-only; see RenderParams::showToolpaths.
void GPUViewport::rebuildToolpathBatches(const RenderParams& p)
{
    m_toolpathBatches.clear();
    m_toolpathBatchesValid = true;
    if (!m_toolpathCache || !p.doc) return;

    const cam::Toolpath& toolpath = *m_toolpathCache;
    const double dpi = p.doc->resolutionDpi;
    const float docW = static_cast<float>(p.doc->size.width());
    const float docH = static_cast<float>(p.doc->size.height());
    const auto workToCanvas = [&](const geometry::PointUm& pt) {
        const float px = static_cast<float>(units::umToPx(pt.x, dpi));
        const float py = static_cast<float>(units::umToPx(pt.y, dpi));
        return QuadVertex{px / docW * 2.0f - 1.0f, 1.0f - py / docH * 2.0f, 0.0f, 0.0f};
    };

    auto* theme = ThemeManager::instance()->current();
    // Keyed by (operation colour, intensity bucket): a Grayscale raster burns
    // most pixels at SOME power, so drawing every run opaque would paint a
    // photo as one solid block and hide exactly the density the preview is
    // for. Four buckets, so the batch count stays bounded.
    const auto batchKey = [](QRgb rgba, std::uint8_t bucket) {
        return (static_cast<std::uint64_t>(rgba) << 8) | bucket;
    };
    const auto intensityBucket = [](std::uint8_t intensity) -> std::uint8_t {
        if (intensity >= 192) return 255;
        if (intensity >= 128) return 192;
        if (intensity >= 64) return 128;
        return 64;
    };
    std::unordered_map<std::uint64_t, std::vector<QuadVertex>> cutByColor;
    std::vector<QuadVertex> travelVerts;

    const auto operationColor = [&](std::uint32_t groupIndex) {
        // Fallback for a stale group index: an operation colour should
        // always exist, but the overlay must never crash over one.
        QColor color = theme ? theme->colorAccent : QColor(0, 150, 255);
        if (groupIndex < toolpath.groups.size()) {
            const OperationId opId = toolpath.groups[groupIndex].sourceOperation;
            for (const auto& op : p.doc->operations) {
                if (op.id == opId && op.color.isValid()) { color = op.color; break; }
            }
        }
        return color;
    };

    std::optional<geometry::PointUm> head;
    const auto travelTo = [&](geometry::PointUm to) {
        if (head && *head != to) {
            travelVerts.push_back(workToCanvas(*head));
            travelVerts.push_back(workToCanvas(to));
        }
        head = to;
    };

    for (const cam::SegmentRecord& rec : toolpath.segments) {
        if (const auto* line = std::get_if<cam::LineSeg>(&rec.geom)) {
            const geometry::PointUm a = rec.reversed ? line->b : line->a;
            const geometry::PointUm b = rec.reversed ? line->a : line->b;
            travelTo(a);
            auto& verts = cutByColor[batchKey(operationColor(rec.groupIndex).rgba(), 255)];
            verts.push_back(workToCanvas(a));
            verts.push_back(workToCanvas(b));
            head = b;
            continue;
        }
        if (const auto* travel = std::get_if<cam::TravelSeg>(&rec.geom)) {
            const geometry::PointUm a = rec.reversed ? travel->b : travel->a;
            const geometry::PointUm b = rec.reversed ? travel->a : travel->b;
            travelTo(a);
            travelTo(b);
            continue;
        }
        if (const auto* raster = std::get_if<cam::RasterSeg>(&rec.geom)) {
            if (!raster->source || raster->source->width <= 0 || raster->source->height <= 0) continue;
            const cam::DitheredRaster& img = *raster->source;
            // Fidelity cap, not a correctness one: a photo at 254 dpi is
            // thousands of rows, and the screen has nowhere to put them. Row
            // stride keeps the FULL extent and density of the image visible
            // (never a cropped corner, which would understate where the job
            // reaches) at a cost that stays flat as the image grows.
            constexpr int kMaxPreviewRows = 400;
            const int stride = std::max(1, (img.height + kMaxPreviewRows - 1) / kMaxPreviewRows);
            const QRgb rgba = operationColor(rec.groupIndex).rgba();
            for (int y = 0; y < img.height; y += stride) {
                int runStart = -1;
                std::uint8_t runBucket = 0;
                for (int x = 0; x <= img.width; ++x) {
                    const std::uint8_t v = x < img.width ? img.at(x, y) : std::uint8_t{0};
                    const std::uint8_t bucket = v != 0 ? intensityBucket(v) : std::uint8_t{0};
                    // A run ends where the BUCKET changes, not merely where the
                    // burn stops, so the drawn alpha follows the modulation.
                    if (runStart >= 0 && bucket != runBucket) {
                        const geometry::PointUm a{raster->origin.x + raster->stepX * runStart,
                                                  raster->origin.y + raster->stepY * y};
                        const geometry::PointUm b{raster->origin.x + raster->stepX * x,
                                                  raster->origin.y + raster->stepY * y};
                        auto& verts = cutByColor[batchKey(rgba, runBucket)];
                        verts.push_back(workToCanvas(a));
                        verts.push_back(workToCanvas(b));
                        runStart = -1;
                    }
                    if (bucket != 0 && runStart < 0) {
                        runStart = x;
                        runBucket = bucket;
                    }
                }
            }
            // A raster's own traversal is not previewed (see above), so the
            // head is left where the next segment's travel can still be
            // drawn from the image's far corner rather than from nowhere.
            head = geometry::PointUm{raster->origin.x + raster->stepX * img.width,
                                     raster->origin.y + raster->stepY * img.height};
            continue;
        }
        if (const auto* dwell = std::get_if<cam::DwellSeg>(&rec.geom)) {
            travelTo(dwell->at);
            continue;
        }
        if (const auto* control = std::get_if<cam::ControlOp>(&rec.geom)) {
            if (control->kind == cam::ControlOp::Goto) travelTo(control->at);
            else head.reset(); // $H / a wait: position is no longer known here
            continue;
        }
    }

    if (!travelVerts.empty())
        m_toolpathBatches.push_back({QRgb{}, 0.45f, /*travel=*/true, std::move(travelVerts)});
    for (auto& [key, verts] : cutByColor) {
        const auto bucket = static_cast<std::uint8_t>(key & 0xFF);
        m_toolpathBatches.push_back({static_cast<QRgb>(key >> 8),
                                     0.95f * static_cast<float>(bucket) / 255.0f,
                                     /*travel=*/false, std::move(verts)});
    }
}

// A view decoration, never a layer (§A.5.2) — this never touches
// DocumentCompositor/LayerCompositor, so invariant 1's pixel-parity
// contract is untouched. Points are work-space microns (§C.4); px is the
// shared boundary with docToCanvas's document-pixel convention, same
// formula geometry::PathConvert uses in the other direction.
void GPUViewport::renderToolpathOverlay(const RenderParams& p, const QMatrix4x4& vm)
{
    if (!p.showToolpaths) return;
    if (!m_solidProg || !m_solidProg->isLinked()) return;
    if (!p.doc || p.doc->size.width() <= 0 || p.doc->size.height() <= 0) return;

    ensureToolpathCache(p.doc);
    if (!m_toolpathBatchesValid) rebuildToolpathBatches(p);
    const bool haveWorkArea = p.workArea.visible && p.workArea.bedWidthUm > 0 && p.workArea.bedHeightUm > 0;
    if (m_toolpathBatches.empty() && !haveWorkArea) return;

    const float hx = p.canvasHalfExtents.x();
    const float hy = p.canvasHalfExtents.y();
    QMatrix4x4 mvp = vm;
    mvp.scale(hx, hy);

    m_solidProg->bind();
    m_fboVao.bind();
    // m_fboVbo is shared scratch (GPUViewport.cpp's group-blend replay says
    // the same) and the GL_ARRAY_BUFFER binding is NOT part of VAO state --
    // only the per-attribute buffer reference is. Without this bind the
    // glBufferData() below lands in whatever buffer the previous draw left
    // bound, while the draw itself still reads m_fboVbo -- i.e. its stale
    // default quad, which as GL_LINES is exactly two lines along the canvas's
    // bottom and top edges.
    m_fboVbo.bind();
    m_solidProg->setUniformValue(m_solidU.transform, mvp);

    const auto drawLines = [&](const std::vector<QuadVertex>& verts, const QColor& c, float alpha) {
        if (verts.empty()) return;
        m_solidProg->setUniformValue(m_solidU.color, static_cast<float>(c.redF()),
                                     static_cast<float>(c.greenF()),
                                     static_cast<float>(c.blueF()), alpha);
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(verts.size() * sizeof(QuadVertex)),
                     verts.data(), GL_DYNAMIC_DRAW);
        glDrawArrays(GL_LINES, 0, static_cast<GLsizei>(verts.size()));
    };

    // The machine's bed, drawn FIRST so the job sits on top of it. This is
    // the only thing on the canvas that shows what the configured machine
    // does with the drawing: MachineView::deviceCorners() had no consumer at
    // all, so an inverted axis or a non-default origin corner looked exactly
    // like a correct setup until the material came out mirrored.
    if (haveWorkArea) {
        const double dpi = p.doc->resolutionDpi;
        const float docW = static_cast<float>(p.doc->size.width());
        const float docH = static_cast<float>(p.doc->size.height());
        const auto workToCanvas = [&](units::Micron x, units::Micron y) {
            const float px = static_cast<float>(units::umToPx(x, dpi));
            const float py = static_cast<float>(units::umToPx(y, dpi));
            return QuadVertex{px / docW * 2.0f - 1.0f, 1.0f - py / docH * 2.0f, 0.0f, 0.0f};
        };
        const auto rectLines = [&](const geometry::RectUm& r) {
            const QuadVertex tl = workToCanvas(r.left, r.top), tr = workToCanvas(r.right, r.top);
            const QuadVertex br = workToCanvas(r.right, r.bottom), bl = workToCanvas(r.left, r.bottom);
            return std::vector<QuadVertex>{tl, tr, tr, br, br, bl, bl, tl};
        };
        auto* theme = ThemeManager::instance()->current();
        const QColor bedColor = theme ? theme->colorBorder : QColor(120, 120, 120);

        const geometry::RectUm bed{0, 0, p.workArea.bedWidthUm, p.workArea.bedHeightUm};
        drawLines(rectLines(bed), bedColor, 0.55f);
        // Only when a margin actually insets something -- otherwise this is
        // the bed rectangle drawn twice. Which EDGES it insets comes from the
        // machine's own transform, so the drawn line is the one the validator
        // enforces even when an axis is mirrored.
        const geometry::RectUm& usable = p.workArea.usableUm;
        if (!usable.isEmpty() && (usable.left != bed.left || usable.top != bed.top
                                   || usable.right != bed.right || usable.bottom != bed.bottom)) {
            drawLines(rectLines(usable), bedColor, 0.35f);
        }
        // The user origin, as a crosshair pinned to the bed: a User Origin
        // job's anchor lands exactly here, so the operator can see the spot
        // they captured against the artwork before framing or burning. Sized
        // from the bed rather than the screen so it stays a point ON the bed
        // at any zoom, the way the usable-area line does.
        if (p.workArea.hasUserOrigin) {
            const units::Micron arm = std::max<units::Micron>(
                1, std::min(p.workArea.bedWidthUm, p.workArea.bedHeightUm) / 40);
            const geometry::PointUm o = p.workArea.userOriginUm;
            const std::vector<QuadVertex> cross{
                workToCanvas(o.x - arm, o.y), workToCanvas(o.x + arm, o.y),
                workToCanvas(o.x, o.y - arm), workToCanvas(o.x, o.y + arm)};
            drawLines(cross, theme ? theme->colorWarning : QColor(220, 160, 40), 0.9f);
        }
    }

    for (const ToolpathBatch& batch : m_toolpathBatches) {
        // Travel is deliberately NOT an operation colour: it is the one
        // thing on screen that is not cutting, and it has to read as
        // subordinate to every cut line it crosses.
        auto* theme = ThemeManager::instance()->current();
        const QColor color = batch.travel
            ? (theme ? theme->colorTextSecondary : QColor(150, 150, 150))
            : QColor::fromRgba(batch.color);
        drawLines(batch.verts, color, batch.alpha);
    }

    glBufferData(GL_ARRAY_BUFFER, sizeof(quadVertices), quadVertices, GL_STATIC_DRAW);
    m_fboVao.release();
    m_solidProg->release();
}

// The origin marker is screen-space geometry anchored to a work-space point.
// This is deliberately separate from renderToolpathOverlay(): the selected
// machine's coordinate system is useful in Design too, and must not disappear
// merely because CAM paths are hidden. Only the anchor and the two axis
// directions pass through the canvas MVP; the glyph keeps a fixed pixel size at
// every zoom instead of becoming microscopic at fit-to-view or enormous at a
// close zoom. Like every renderer overlay it is neither pickable nor part of
// the Document, projection, toolpath or G-code.
//
// It is RASTERISED WITH QPainter into a cached sprite rather than emitted as
// triangles through m_solidProg, which is what the rest of the overlays do. The
// marker is the one overlay made almost entirely of diagonals and curves —
// arrowheads, the anchor ring, the X/Y labels — and the app runs with
// multisampling off (QSurfaceFormat::setSamples(0), main.cpp), so flat-shaded
// triangles gave it hard stair-stepped edges at any size. QPainter antialiases
// them, and lets the labels be real text instead of two strokes pretending to
// be letters. The sprite depends only on the axis DIRECTIONS, the device-pixel
// ratio and the theme, so it survives pan and zoom untouched and is rebuilt
// roughly once per machine-profile change.
namespace {

// Logical-pixel metrics of the marker. kMarkerHalfPx has to cover the arrow
// plus its label in any direction, because the sprite is a square centred on
// the origin: the axes point along whichever corner the machine homes to, so a
// direction-fitted rect would have to be rebuilt per orientation for nothing.
constexpr qreal kArrowLengthPx   = 34.0;
constexpr qreal kShaftWidthPx    = 2.0;
constexpr qreal kHeadLengthPx    = 9.0;
constexpr qreal kHeadHalfWidthPx = 4.5;
constexpr qreal kLabelGapPx      = 11.0;
constexpr qreal kLabelSizePx     = 11.0;
constexpr qreal kRingRadiusPx    = 4.0;
constexpr qreal kRingWidthPx     = 2.0;
constexpr qreal kHaloWidthPx     = 1.6;
constexpr qreal kMarkerHalfPx    = 58.0;

// Keeps the theme's semantic hue (danger reads as X, success as Y) but pulls it
// off full chroma: this is an orientation cue sitting on top of the artwork, so
// it must stay identifiable without competing with the operation colours. Not
// so desaturated that it reads as grey on a white page.
QColor axisColor(QColor themeColor)
{
    QColor hsv = themeColor.toHsv();
    hsv.setHsvF(hsv.hsvHueF(), 0.65f, 0.80f, 1.0f);
    return hsv.toRgb();
}

// The arrow as ONE closed outline — shaft and head together — so the halo is a
// single stroke around the whole silhouette instead of a seam where the two
// would meet. `dir` is a screen-space unit vector (y down, like QPainter).
QPainterPath arrowPath(QPointF dir)
{
    const QPointF n(-dir.y(), dir.x());
    const qreal hw = kShaftWidthPx * 0.5;
    const qreal neck = kArrowLengthPx - kHeadLengthPx;
    const auto at = [&](qreal along, qreal across) {
        return QPointF(dir.x() * along + n.x() * across,
                       dir.y() * along + n.y() * across);
    };
    QPolygonF poly;
    poly << at(0.0, -hw) << at(neck, -hw) << at(neck, -kHeadHalfWidthPx)
         << at(kArrowLengthPx, 0.0)
         << at(neck, kHeadHalfWidthPx) << at(neck, hw) << at(0.0, hw);
    QPainterPath path;
    path.addPolygon(poly);
    path.closeSubpath();
    return path;
}

} // namespace

void GPUViewport::rebuildOriginMarker(QPointF xDir, QPointF yDir, float dpr)
{
    const Theme* theme = ThemeManager::instance()->current();
    if (!theme) return;

    const int side = std::max(1, static_cast<int>(
        std::ceil(2.0 * kMarkerHalfPx * dpr)));
    QImage image(side, side, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);

    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);
    // Work in logical pixels with the origin at the sprite centre, so every
    // metric above is the number that lands on screen.
    painter.scale(dpr, dpr);
    painter.translate(kMarkerHalfPx, kMarkerHalfPx);

    // A translucent dark halo under everything, so the marker survives being
    // drawn over dark artwork as well as over the white desk.
    const QColor halo(0, 0, 0, 90);

    const auto drawAxis = [&](QPointF dir, const QColor& color, const QString& label) {
        const QPainterPath arrow = arrowPath(dir);
        painter.setPen(QPen(halo, kHaloWidthPx, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(color);
        painter.drawPath(arrow);

        QFont font = painter.font();
        font.setPixelSize(static_cast<int>(kLabelSizePx));
        font.setBold(true);
        // As a PATH, not drawText: the label needs the same halo-under-fill
        // treatment as the arrow, and only a path can be stroked and filled.
        QPainterPath text;
        text.addText(0.0, 0.0, font, label);
        const QRectF textBounds = text.boundingRect();
        const QPointF anchor = dir * (kArrowLengthPx + kLabelGapPx);
        text.translate(anchor.x() - textBounds.center().x(),
                       anchor.y() - textBounds.center().y());
        painter.setPen(QPen(halo, kHaloWidthPx * 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(color);
        painter.drawPath(text);
    };

    drawAxis(xDir, axisColor(theme->colorDanger), QStringLiteral("X"));
    drawAxis(yDir, axisColor(theme->colorSuccess), QStringLiteral("Y"));

    // The anchor itself: a ring, so the exact origin pixel stays visible
    // through it rather than being covered by a filled dot.
    painter.setPen(QPen(halo, kRingWidthPx + kHaloWidthPx));
    painter.setBrush(Qt::NoBrush);
    painter.drawEllipse(QPointF(0.0, 0.0), kRingRadiusPx, kRingRadiusPx);
    painter.setPen(QPen(theme->colorTextBright, kRingWidthPx));
    painter.drawEllipse(QPointF(0.0, 0.0), kRingRadiusPx, kRingRadiusPx);
    painter.end();

    const QImage rgba = image.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    if (m_originMarker.texture == 0)
        glGenTextures(1, &m_originMarker.texture);
    glBindTexture(GL_TEXTURE_2D, m_originMarker.texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, rgba.width(), rgba.height(),
                 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.constBits());
    glBindTexture(GL_TEXTURE_2D, 0);

    m_originMarker.xDir = xDir;
    m_originMarker.yDir = yDir;
    m_originMarker.dpr = dpr;
    m_originMarker.theme = theme;
}

void GPUViewport::renderMachineOriginOverlay(const RenderParams& p,
                                              const QMatrix4x4& vm)
{
    if (!p.workArea.visible || p.workArea.bedWidthUm <= 0 || p.workArea.bedHeightUm <= 0)
        return;
    if (!p.doc || p.doc->size.width() <= 0 || p.doc->size.height() <= 0)
        return;
    if (!m_mainProg || !m_mainProg->isLinked() || p.viewportW <= 0 || p.viewportH <= 0)
        return;

    const double dpi = p.doc->resolutionDpi;
    const float docW = static_cast<float>(p.doc->size.width());
    const float docH = static_cast<float>(p.doc->size.height());
    const auto workToCanvas = [&](geometry::PointUm point) {
        const float px = static_cast<float>(units::umToPx(point.x, dpi));
        const float py = static_cast<float>(units::umToPx(point.y, dpi));
        return QVector4D(px / docW * 2.0f - 1.0f,
                         1.0f - py / docH * 2.0f, 0.0f, 1.0f);
    };

    QMatrix4x4 canvasMvp = vm;
    canvasMvp.scale(p.canvasHalfExtents.x(), p.canvasHalfExtents.y());
    const auto workToScreen = [&](geometry::PointUm point) {
        const QVector4D clip = canvasMvp * workToCanvas(point);
        if (std::abs(clip.w()) < 1e-6f) return QPointF();
        const float ndcX = clip.x() / clip.w();
        const float ndcY = clip.y() / clip.w();
        return QPointF((ndcX + 1.0f) * 0.5f * p.viewportW,
                       (1.0f - ndcY) * 0.5f * p.viewportH);
    };

    const QPointF home = workToScreen(p.workArea.homeUm);
    const auto unitDirection = [](QPointF from, QPointF to) {
        const QPointF delta = to - from;
        const qreal length = std::hypot(delta.x(), delta.y());
        return length > 0.01 ? delta / length : QPointF();
    };
    const QPointF xDir = unitDirection(home, workToScreen(p.workArea.xAxisTipUm));
    const QPointF yDir = unitDirection(home, workToScreen(p.workArea.yAxisTipUm));
    if (xDir.isNull() || yDir.isNull()) return;

    GLint vp[4];
    glGetIntegerv(GL_VIEWPORT, vp);
    const float dpr = p.viewportW > 0
        ? static_cast<float>(vp[2]) / static_cast<float>(p.viewportW) : 1.0f;

    // Direction comparison is fuzzy because the two tips come back through the
    // canvas MVP: a float wobble of 1e-7 while panning must not re-rasterise.
    const auto sameDir = [](QPointF a, QPointF b) {
        return std::abs(a.x() - b.x()) < 1e-4 && std::abs(a.y() - b.y()) < 1e-4;
    };
    if (m_originMarker.texture == 0
        || !sameDir(m_originMarker.xDir, xDir)
        || !sameDir(m_originMarker.yDir, yDir)
        || std::abs(m_originMarker.dpr - dpr) > 1e-3f
        || m_originMarker.theme != ThemeManager::instance()->current()) {
        rebuildOriginMarker(xDir, yDir, dpr);
    }
    if (m_originMarker.texture == 0) return;

    // The sprite is a square of 2 × kMarkerHalfPx logical pixels centred on the
    // origin; place it in screen NDC so it keeps that size at every zoom.
    const double halfNdcX = kMarkerHalfPx / p.viewportW * 2.0;
    const double halfNdcY = kMarkerHalfPx / p.viewportH * 2.0;
    QMatrix4x4 mvp;
    mvp.translate(static_cast<float>(home.x() / p.viewportW * 2.0 - 1.0),
                  static_cast<float>(1.0 - home.y() / p.viewportH * 2.0));
    mvp.scale(static_cast<float>(halfNdcX), static_cast<float>(halfNdcY));

    setClipAlphaEnabled(false);
    applyFixedBlend(static_cast<int>(BlendMode::Normal));
    m_mainProg->bind();
    bindMainVao();
    m_mainProg->setUniformValue(m_mainU.instanced, 0);
    setMainUniforms(mvp, 1.0f, /*hasMask*/false, 1.0f);
    setUVUniforms(QVector2D(1.0f, 1.0f), QVector2D(0.0f, 0.0f));
    setMaskUVUniforms(QVector2D(1.0f, 1.0f), QVector2D(0.0f, 0.0f));
    setMainSourcePremultiplied(true);
    setMainTexture(GL_TEXTURE0, m_originMarker.texture);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    setMainSourcePremultiplied(false);
}

// ── Box selection overlay ────────────────────────────────────────

void GPUViewport::renderBoxSelectionOverlay(const RenderParams& p,
                                             const QMatrix4x4& vm)
{
    if (!p.boxSelecting) return;
    if (!m_solidProg || !m_solidProg->isLinked()) return;

    float hx = p.canvasHalfExtents.x();
    float hy = p.canvasHalfExtents.y();
    QMatrix4x4 mvp = vm;
    mvp.scale(hx, hy);

    float x1 = std::min(p.boxSelectStart.x(), p.boxSelectCurrent.x());
    float x2 = std::max(p.boxSelectStart.x(), p.boxSelectCurrent.x());
    float y1 = std::min(p.boxSelectStart.y(), p.boxSelectCurrent.y());
    float y2 = std::max(p.boxSelectStart.y(), p.boxSelectCurrent.y());

    float mw = (x2 - x1) * 0.5f;
    float mh = (y2 - y1) * 0.5f;
    float mx = (x1 + x2) * 0.5f;
    float my = (y1 + y2) * 0.5f;

    QMatrix4x4 rectMvp = mvp;
    rectMvp.translate(mx, my);
    rectMvp.scale(mw, mh);

    m_solidProg->bind();
    m_fboVao.bind();

    // Filled semi-transparent blue rect
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    m_solidProg->setUniformValue(m_solidU.transform, rectMvp);
    m_solidProg->setUniformValue(m_solidU.color, 0.0f, 0.47f, 1.0f, 0.12f);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    // Blue outline
    glDisable(GL_BLEND);
    glBufferData(GL_ARRAY_BUFFER, sizeof(outlineVertices), outlineVertices, GL_STATIC_DRAW);
    m_solidProg->setUniformValue(m_solidU.color, 0.0f, 0.47f, 1.0f, 0.85f);
    glDrawArrays(GL_LINE_LOOP, 0, 4);

    glBufferData(GL_ARRAY_BUFFER, sizeof(quadVertices), quadVertices, GL_STATIC_DRAW);

    m_fboVao.release();
    m_solidProg->release();
    glEnable(GL_BLEND);
}

// ── Bounding box ────────────────────────────────────────────────

void GPUViewport::renderShapeSelectionOutlines(const RenderParams& p,
                                                const QMatrix4x4& vm)
{
    if (!p.doc || p.doc->selectedFlatIndices.empty()
        || !m_solidProg || !m_solidProg->isLinked()
        || p.viewportW <= 0 || p.viewportH <= 0)
        return;

    QMatrix4x4 canvasMvp = vm;
    canvasMvp.scale(p.canvasHalfExtents.x(), p.canvasHalfExtents.y());

    auto canvasToPixel = [&](const QPointF& point) {
        const QVector4D clip = canvasMvp * QVector4D(
            static_cast<float>(point.x()), static_cast<float>(point.y()), 0.0f, 1.0f);
        return QPointF((clip.x() + 1.0f) * p.viewportW * 0.5f,
                       (1.0f - clip.y()) * p.viewportH * 0.5f);
    };
    const QPointF origin = canvasToPixel(QPointF(0.0, 0.0));
    const QPointF xAxis = canvasToPixel(QPointF(1.0, 0.0));
    const QPointF yAxis = canvasToPixel(QPointF(0.0, 1.0));
    const QTransform canvasToScreen(
        xAxis.x() - origin.x(), xAxis.y() - origin.y(),
        yAxis.x() - origin.x(), yAxis.y() - origin.y(),
        origin.x(), origin.y());

    std::array<std::vector<QuadVertex>, 2> ants;
    constexpr double kDashPx = 4.0;
    constexpr double kPeriodPx = kDashPx * 2.0;
    const double elapsed = p.antTimer && p.antTimer->isValid()
        ? static_cast<double>(p.antTimer->elapsed()) / 1000.0 : 0.0;
    const double phase = std::fmod(elapsed * 20.0, kPeriodPx);

    auto toScreenNdc = [&](const QPointF& point) {
        return QPointF(point.x() * 2.0 / p.viewportW - 1.0,
                       1.0 - point.y() * 2.0 / p.viewportH);
    };
    auto appendSegment = [&](int color, const QPointF& from, const QPointF& to) {
        const QPointF a = toScreenNdc(from);
        const QPointF b = toScreenNdc(to);
        ants[color].push_back({static_cast<float>(a.x()), static_cast<float>(a.y()), 0, 0});
        ants[color].push_back({static_cast<float>(b.x()), static_cast<float>(b.y()), 0, 0});
    };

    auto appendShapeOutline = [&](const LayerTreeNode* shape) {
        const QPainterPath screenPath = canvasToScreen.map(
            ShapeVectorRenderer::visualPath(
                *shape, *shape->layer->shapeData, p.doc->size));
        for (const QPolygonF& polygon : screenPath.toSubpathPolygons()) {
            double pathDistance = 0.0;
            for (int i = 1; i < polygon.size(); ++i) {
                const QPointF start = polygon[i - 1];
                const QPointF delta = polygon[i] - start;
                const double length = std::hypot(delta.x(), delta.y());
                if (length <= 1e-6)
                    continue;

                double along = 0.0;
                while (along < length - 1e-6) {
                    const double pattern = std::fmod(
                        pathDistance + along + phase, kPeriodPx);
                    const int color = pattern < kDashPx ? 0 : 1;
                    const double boundary = color == 0 ? kDashPx : kPeriodPx;
                    const double take = std::min(length - along, boundary - pattern);
                    const QPointF from = start + delta * (along / length);
                    along += take;
                    const QPointF to = start + delta * (along / length);
                    appendSegment(color, from, to);
                }
                pathDistance += length;
            }
        }
    };

    std::function<void(const LayerTreeNode*)> appendGroupOutlines;
    appendGroupOutlines = [&](const LayerTreeNode* node) {
        if (!node || !node->visible)
            return;
        if (node->layer && node->layer->shapeData)
            appendShapeOutline(node);
        for (const auto& child : node->children)
            appendGroupOutlines(child.get());
    };

    // One walk for the whole selection: this runs on every animated frame and
    // a vector import can leave thousands of objects selected.
    for (const auto* selected : p.doc->nodesAt(p.doc->selectedFlatIndices)) {
        if (!selected)
            continue;
        if (selected->type == LayerTreeNode::Type::Group) {
            appendGroupOutlines(selected);
        } else if (selected->layer && selected->layer->shapeData) {
            appendShapeOutline(selected);
        }
    }

    if (ants[0].empty() && ants[1].empty())
        return;

    m_solidProg->bind();
    m_fboVao.bind();
    m_fboVbo.bind();
    QMatrix4x4 identity;
    m_solidProg->setUniformValue(m_solidU.transform, identity);
    glLineWidth(1.0f);

    const auto* theme = ThemeManager::instance()->current();
    const std::array<QColor, 2> colors = {
        theme->colorTextInverted,
        theme->colorTextBright
    };
    for (int color = 0; color < 2; ++color) {
        if (ants[color].empty())
            continue;
        glBufferData(GL_ARRAY_BUFFER,
                     static_cast<GLsizeiptr>(ants[color].size() * sizeof(QuadVertex)),
                     ants[color].data(), GL_DYNAMIC_DRAW);
        const QColor& antColor = colors[color];
        m_solidProg->setUniformValue(
            m_solidU.color,
            static_cast<float>(antColor.redF()),
            static_cast<float>(antColor.greenF()),
            static_cast<float>(antColor.blueF()),
            static_cast<float>(antColor.alphaF()));
        glDrawArrays(GL_LINES, 0, static_cast<GLsizei>(ants[color].size()));
    }

    glBufferData(GL_ARRAY_BUFFER, sizeof(quadVertices), quadVertices, GL_STATIC_DRAW);
    m_fboVao.release();
    m_solidProg->release();
}

void GPUViewport::renderBoundingBox(const RenderParams& p,
                                     const QMatrix4x4& vm)
{
    if (!m_solidProg || !m_solidProg->isLinked()) return;

    float hx = p.canvasHalfExtents.x();
    float hy = p.canvasHalfExtents.y();

    if (p.transformingSelection && p.doc->selection.active()) {
        QRectF sb = p.doc->selection.bounds();
        if (sb.isEmpty()) return;
        QMatrix4x4 bbMvp = vm;
        bbMvp.scale(hx, hy);
        int dw = p.doc->size.width(), dh = p.doc->size.height();
        if (dw <= 0 || dh <= 0) return;
        float l = static_cast<float>(sb.left())   / dw * 2.0f - 1.0f;
        float r = static_cast<float>(sb.right())  / dw * 2.0f - 1.0f;
        float t_ = 1.0f - static_cast<float>(sb.top())    / dh * 2.0f;
        float b_ = 1.0f - static_cast<float>(sb.bottom()) / dh * 2.0f;
        float mw = (r - l) * 0.5f, mh = (t_ - b_) * 0.5f;
        float mx = (l + r) * 0.5f, my = (t_ + b_) * 0.5f;
        QMatrix4x4 sm = bbMvp;
        sm.translate(mx, my);
        sm.scale(mw, mh);

        m_solidProg->bind();
        m_fboVao.bind();
        m_solidProg->setUniformValue(m_solidU.transform, sm);
        m_solidProg->setUniformValue(m_solidU.color, 1.0f, 1.0f, 1.0f, 0.8f);
        glBufferData(GL_ARRAY_BUFFER, sizeof(outlineVertices), outlineVertices, GL_STATIC_DRAW);
        glLineWidth(1.0f);
        glDrawArrays(GL_LINE_LOOP, 0, 4);
        glBufferData(GL_ARRAY_BUFFER, sizeof(quadVertices), quadVertices, GL_STATIC_DRAW);
        float hs = (10.0f / p.viewportW) * 2.0f;
        QPointF corners[4] = {{l, t_}, {r, t_}, {r, b_}, {l, b_}};
        for (auto& cp : corners) {
            QMatrix4x4 hm = bbMvp;
            hm.translate(static_cast<float>(cp.x()), static_cast<float>(cp.y()));
            hm.scale(hs / hx, hs / hy);
            m_solidProg->setUniformValue(m_solidU.transform, hm);
            m_solidProg->setUniformValue(m_solidU.color, 0.8f, 0.8f, 1.0f, 1.0f);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        }
        m_fboVao.release();
        m_solidProg->release();
        return;
    }

    auto* node = p.doc->activeNode();
    // A group has no layer of its own; its box is driven by the multi-bbox slots
    // (p.activeMultiTransform) just like a multi-selection.
    if (!node
        || (!node->layer && node->type != LayerTreeNode::Type::Group))
        return;
    // Adjustment layers are non-spatial — never draw a transform box for them.
    if (node->type == LayerTreeNode::Type::Adjustment)
        return;

    float bboxCenterX = 0.0f, bboxCenterY = 0.0f;
    float bboxHw = 1.0f, bboxHh = 1.0f;

    QPolygonF corners;
    if (p.doc->selectedFlatIndices.size() > 1 || p.activeMultiTransform) {
        if (p.activeMultiTransform) {
            bboxCenterX = p.multiBboxCenterX;
            bboxCenterY = p.multiBboxCenterY;
            bboxHw = p.multiBboxHw;
            bboxHh = p.multiBboxHh;

            float groupRot = p.multiBboxRotation;

            QPointF metric(
                std::max(1e-6, p.canvasHalfExtents.x() * std::max(1, p.viewportW)),
                std::max(1e-6, p.canvasHalfExtents.y() * std::max(1, p.viewportH)));
            QTransform rotatedXf = TransformController::composeVisual(
                bboxHw * metric.x(),
                bboxHh * metric.y(),
                QPointF(bboxCenterX * metric.x(), bboxCenterY * metric.y()),
                groupRot,
                p.canvasHalfExtents,
                QSize(p.viewportW, p.viewportH),
                p.multiBboxShear);
            corners = TransformController::cornersFromTransform(rotatedXf);
        } else {
            // Fallback only — CanvasView::paintGL normally provides the
            // multi-bbox via activeMultiTransform (groups included). Reaching
            // here means the selection has no valid frame; draw nothing rather
            // than a degenerate box.
            float cMinX = 1e9f, cMaxX = -1e9f, cMinY = 1e9f, cMaxY = -1e9f;
            bool any = false;
            for (auto* sn : p.doc->nodesAt(p.doc->selectedFlatIndices)) {
                if (!sn || !sn->layer) continue;
                QPolygonF sc = TransformController::cornersFromNode(sn, p.doc->size);
                for (auto& cp : sc) {
                    const float px = static_cast<float>(cp.x());
                    const float py = static_cast<float>(cp.y());
                    if (px < cMinX) cMinX = px;
                    if (px > cMaxX) cMaxX = px;
                    if (py < cMinY) cMinY = py;
                    if (py > cMaxY) cMaxY = py;
                    any = true;
                }
            }
            if (!any)
                return;
            bboxCenterX = (cMinX + cMaxX) * 0.5f;
            bboxCenterY = (cMinY + cMaxY) * 0.5f;
            bboxHw = (cMaxX - cMinX) * 0.5f;
            bboxHh = (cMaxY - cMinY) * 0.5f;

            corners << QPointF(cMinX, cMinY) << QPointF(cMaxX, cMinY)
                    << QPointF(cMaxX, cMaxY) << QPointF(cMinX, cMaxY);
        }
    } else {
        corners = TransformController::cornersFromNode(node, p.doc->size);
    }

    renderShapeSelectionOutlines(p, vm);

    QMatrix4x4 bbMvp = vm;
    bbMvp.scale(hx, hy);
    m_solidProg->bind();
    m_fboVao.bind();
    m_fboVbo.bind();

    // Map canvas-NDC position → clip-space NDC (zoom-independent screen position).
    auto mapToScreenNdc = [&](const QPointF& cp) -> QPointF {
        QVector4D v = bbMvp * QVector4D(static_cast<float>(cp.x()),
                                        static_cast<float>(cp.y()), 0.0f, 1.0f);
        return QPointF(v.x(), v.y());
    };
    QPolygonF controlCorners;
    for (const QPointF& corner : corners)
        controlCorners << mapToScreenNdc(corner);
    controlCorners = TransformController::paddedScreenCorners(
        controlCorners, QSize(p.viewportW, p.viewportH));

    const QColor handleColor = ThemeManager::instance()->current()->colorTransformHandle;
    auto drawSquareHandle = [&](QPointF sc, float halfX, float halfY) {
        const float cx = static_cast<float>(sc.x());
        const float cy = static_cast<float>(sc.y());
        const QuadVertex fill[4] = {
            {cx - halfX, cy - halfY, 0, 0},
            {cx + halfX, cy - halfY, 0, 0},
            {cx - halfX, cy + halfY, 0, 0},
            {cx + halfX, cy + halfY, 0, 0}
        };
        const QuadVertex border[4] = {
            {cx - halfX, cy - halfY, 0, 0},
            {cx + halfX, cy - halfY, 0, 0},
            {cx + halfX, cy + halfY, 0, 0},
            {cx - halfX, cy + halfY, 0, 0}
        };

        m_solidProg->setUniformValue(
            m_solidU.color,
            static_cast<float>(handleColor.redF()),
            static_cast<float>(handleColor.greenF()),
            static_cast<float>(handleColor.blueF()),
            static_cast<float>(handleColor.alphaF()));
        glBufferData(GL_ARRAY_BUFFER, sizeof(fill), fill, GL_DYNAMIC_DRAW);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glBufferData(GL_ARRAY_BUFFER, sizeof(border), border, GL_DYNAMIC_DRAW);
        glLineWidth(1.0f);
        glDrawArrays(GL_LINE_LOOP, 0, 4);
    };

    // Screen NDC is anisotropic, while a glyph must stay round: build it in
    // PIXELS around the handle and convert each vertex on the way out.
    const float pxX = 2.0f / std::max(1, p.viewportW);
    const float pxY = 2.0f / std::max(1, p.viewportH);
    auto drawGlyphHandle = [&](QPointF sc, handleglyphs::Kind kind, double angle) {
        const handleglyphs::Glyph glyph =
            handleglyphs::build(kind, kHandleGlyphSizePx, angle);

        // The glyph is built y-DOWN (screen convention); NDC is y-up.
        auto toNdc = [&](const QPointF& local) {
            return QuadVertex{static_cast<float>(sc.x() + local.x() * pxX),
                              static_cast<float>(sc.y() - local.y() * pxY), 0, 0};
        };

        std::vector<QuadVertex> verts;
        verts.reserve(glyph.fill.size());
        for (const QPointF& v : glyph.fill)
            verts.push_back(toNdc(v));
        m_solidProg->setUniformValue(
            m_solidU.color,
            static_cast<float>(handleColor.redF()),
            static_cast<float>(handleColor.greenF()),
            static_cast<float>(handleColor.blueF()),
            static_cast<float>(handleColor.alphaF()));
        glBufferData(GL_ARRAY_BUFFER,
                     static_cast<GLsizeiptr>(verts.size() * sizeof(QuadVertex)),
                     verts.data(), GL_DYNAMIC_DRAW);
        glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(verts.size()));
    };

    // The eight handle points. Both modes share them, which is what lets one
    // hit-test (TransformController::handleAt) serve scale and rotate alike —
    // only the glyph and the gesture differ.
    const std::array<QPointF, 8> handles = {
        controlCorners[0],
        (controlCorners[0] + controlCorners[1]) * 0.5,
        controlCorners[1],
        (controlCorners[1] + controlCorners[2]) * 0.5,
        controlCorners[2],
        (controlCorners[2] + controlCorners[3]) * 0.5,
        controlCorners[3],
        (controlCorners[3] + controlCorners[0]) * 0.5
    };

    // Corner and edge handles — drawn in screen-NDC so size is zoom-independent.
    {
        QMatrix4x4 identity;
        m_solidProg->setUniformValue(m_solidU.transform, identity);

        if (p.handleMode == HandleMode::Rotate) {
            const QPointF frameCentre = (controlCorners[0] + controlCorners[1]
                                         + controlCorners[2] + controlCorners[3]) * 0.25;
            // Angles come from the drawn geometry, not from a per-corner table,
            // so the glyphs follow a rotated, sheared or flipped frame with no
            // case of their own. NDC y is up, so the y of every direction is
            // negated on the way into the glyphs' screen convention.
            auto toScreenDir = [&](const QPointF& ndcDir) {
                return QPointF(ndcDir.x() / pxX, -ndcDir.y() / pxY);
            };
            for (int i = 0; i < 8; ++i) {
                if (i % 2 == 0) {
                    drawGlyphHandle(handles[i], handleglyphs::Kind::Rotate,
                                    handleglyphs::rotateAngleFor(
                                        toScreenDir(frameCentre - handles[i])));
                } else {
                    // Edge midpoints sit between the two corners that bracket
                    // them, so the edge they slide along is that chord.
                    const QPointF a = handles[(i + 7) % 8];
                    const QPointF b = handles[(i + 1) % 8];
                    drawGlyphHandle(handles[i], handleglyphs::Kind::Shear,
                                    handleglyphs::shearAngleFor(toScreenDir(b - a)));
                }
            }
        } else {
            const float halfX = (2.0f * 5.0f) / std::max(1, p.viewportW);
            const float halfY = (2.0f * 5.0f) / std::max(1, p.viewportH);
            for (const QPointF& handle : handles)
                drawSquareHandle(handle, halfX, halfY);
        }
    }

    // Operation chips — the operations this selection is assigned to, as a
    // legend under the frame. Screen-NDC and outside the padded frame, so they
    // never land on a handle and never scale with zoom. A multi-selection
    // shares one frame, so the chips are the UNION over it; the per-object
    // breakdown is the Layers panel's.
    //
    // A selected GROUP answers for what it holds (operationsCovering): a
    // grouper carries no operation of its own any more, and a frame around one
    // whose paths are all assigned must not read as unassigned.
    {
        m_objectOperations.sync(p.doc->operations, p.doc->camGeneration);
        std::vector<int> positions;
        const auto collect = [&](const LayerTreeNode* n) {
            if (!n) return;
            const std::vector<int>& own = m_objectOperations.operationsCovering(*n);
            positions.insert(positions.end(), own.begin(), own.end());
        };
        if (p.doc->selectedFlatIndices.size() > 1) {
            for (const LayerTreeNode* sn : p.doc->nodesAt(p.doc->selectedFlatIndices))
                collect(sn);
            std::sort(positions.begin(), positions.end());
            positions.erase(std::unique(positions.begin(), positions.end()),
                            positions.end());
        } else {
            collect(node);
        }

        const std::vector<QColor> colors =
            objops::indicatorColors(p.doc->operations, positions);
        if (!colors.empty()) {
            float minX = controlCorners[0].x();
            float minY = controlCorners[0].y();
            for (const QPointF& corner : controlCorners) {
                minX = std::min(minX, static_cast<float>(corner.x()));
                minY = std::min(minY, static_cast<float>(corner.y()));
            }
            // Screen NDC is y-up, so "below the frame" is the smaller y.
            const float px = 2.0f / std::max(1, p.viewportW);
            const float py = 2.0f / std::max(1, p.viewportH);
            const float sizeX = objops::kIndicatorSizePx * px;
            const float sizeY = objops::kIndicatorSizePx * py;
            const float stepX = (objops::kIndicatorSizePx + objops::kIndicatorGapPx) * px;
            const float topY = minY - objops::kIndicatorFrameGapPx * py;

            QMatrix4x4 identity;
            m_solidProg->setUniformValue(m_solidU.transform, identity);
            for (std::size_t i = 0; i < colors.size(); ++i) {
                const float x0 = minX + static_cast<float>(i) * stepX;
                const QuadVertex chip[4] = {
                    {x0,         topY - sizeY, 0, 0},
                    {x0 + sizeX, topY - sizeY, 0, 0},
                    {x0,         topY,         0, 0},
                    {x0 + sizeX, topY,         0, 0}
                };
                const QColor& c = colors[i];
                m_solidProg->setUniformValue(m_solidU.color,
                                             static_cast<float>(c.redF()),
                                             static_cast<float>(c.greenF()),
                                             static_cast<float>(c.blueF()),
                                             1.0f);
                glBufferData(GL_ARRAY_BUFFER, sizeof(chip), chip, GL_DYNAMIC_DRAW);
                glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            }
        }
    }

    // Center cross — also screen-NDC.
    {
        QRectF bounds = corners.boundingRect();
        QPointF center = (p.doc->selectedFlatIndices.size() > 1)
            ? QPointF(bboxCenterX, bboxCenterY)
            : bounds.center();
        QPointF sc = mapToScreenNdc(center);
        float ch = (2.0f * 6.0f) / std::max(1, p.viewportW);
        float cv = (2.0f * 6.0f) / std::max(1, p.viewportH);
        std::vector<QuadVertex> cross = {
            {static_cast<float>(sc.x()) - ch, static_cast<float>(sc.y()), 0, 0},
            {static_cast<float>(sc.x()) + ch, static_cast<float>(sc.y()), 0, 0},
            {static_cast<float>(sc.x()), static_cast<float>(sc.y()) - cv, 0, 0},
            {static_cast<float>(sc.x()), static_cast<float>(sc.y()) + cv, 0, 0}
        };
        QMatrix4x4 identity;
        m_solidProg->setUniformValue(m_solidU.transform, identity);
        glBufferData(GL_ARRAY_BUFFER,
                     static_cast<GLsizeiptr>(cross.size() * sizeof(QuadVertex)),
                     cross.data(), GL_DYNAMIC_DRAW);
        m_solidProg->setUniformValue(m_solidU.color, 0.0f, 0.47f, 1.0f, 0.6f);
        glDrawArrays(GL_LINES, 0, 4);
    }

    glBufferData(GL_ARRAY_BUFFER, sizeof(quadVertices), quadVertices, GL_STATIC_DRAW);

    m_fboVao.release();
    m_solidProg->release();
    m_vao.bind();
    m_mainProg->bind();
}

// ── Text cursor ─────────────────────────────────────────────────

void GPUViewport::renderTextCursor(const RenderParams& p,
                                    const QMatrix4x4& vm)
{
    if (p.textLayerIndex < 0 || !p.textEditor ||
        !p.textEditor->caretVisible() || !m_solidProg || !m_solidProg->isLinked())
        return;

    auto* node = p.doc->nodeAt(p.textLayerIndex);
    if (!node || !node->layer || !node->layer->textData) return;

    auto& td = *node->layer->textData;

    TextLayoutEngine eng;
    eng.setData(&td);
    QRectF cr = eng.cursorRect(p.textEditor->cursorPos());
    if (cr.isEmpty()) return;

    QImage& img = node->layer->cpuImage;
    if (img.isNull()) return;
    float imgW = static_cast<float>(img.width());
    float imgH = static_cast<float>(img.height());

    float cx   = static_cast<float>(cr.x()) + static_cast<float>(cr.width()) * 0.5f;
    float topY = static_cast<float>(cr.y());
    float botY = static_cast<float>(cr.y()) + static_cast<float>(cr.height());

    float ndcX   = cx    / imgW * 2.0f - 1.0f;
    float ndcTop = 1.0f - topY  / imgH * 2.0f;
    float ndcBot = 1.0f - botY  / imgH * 2.0f;

    QMatrix4x4 mat = vm;
    mat.scale(p.canvasHalfExtents.x(), p.canvasHalfExtents.y());
    mat = mat * qTransformToMatrix4x4(node->accumulatedTransform());

    QVector4D topV = mat * QVector4D(ndcX, ndcTop, 0, 1);
    QVector4D botV = mat * QVector4D(ndcX, ndcBot, 0, 1);
    if (topV.w() != 0) topV /= topV.w();
    if (botV.w() != 0) botV /= botV.w();

    float cursorW = 2.0f / p.viewportW * 2.0f;

    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    m_solidProg->bind();
    m_fboVao.bind();
    m_fboVbo.bind();

    QMatrix4x4 identity;
    m_solidProg->setUniformValue(m_solidU.transform, identity);
    m_solidProg->setUniformValue(m_solidU.color, 0.0f, 0.0f, 0.0f, 0.85f);

    QuadVertex verts[4] = {
        { topV.x() - cursorW, topV.y(), 0, 0 },
        { topV.x() + cursorW, topV.y(), 0, 0 },
        { botV.x() - cursorW, botV.y(), 0, 0 },
        { botV.x() + cursorW, botV.y(), 0, 0 },
    };
    glBufferData(GL_ARRAY_BUFFER, sizeof(verts), verts, GL_DYNAMIC_DRAW);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    m_fboVao.release();
    m_solidProg->release();
    glDisable(GL_BLEND);

    updateFboQuad(p.viewportW, p.viewportH);
}

// ── Quick select circle indicator ───────────────────────────────

// ── Rubylith overlay (mask editing) ─────────────────────────────

void GPUViewport::renderRubylithOverlay(GLuint maskTex, int maskUnit,
                                         const QMatrix4x4& mvp,
                                         float opacity,
                                         QVector2D maskUvOffset,
                                         QVector2D maskUvScale)
{
    if (!m_rubylithProg || !m_rubylithProg->isLinked()) return;
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    // Bind the mask explicitly so the overlay is correct regardless of prior
    // texture-unit state (callers may invoke this per-tile in a loop).
    glActiveTexture(GL_TEXTURE0 + maskUnit);
    glBindTexture(GL_TEXTURE_2D, maskTex);
    glActiveTexture(GL_TEXTURE0);
    m_rubylithProg->bind();
    // Bind the standard quad VAO explicitly. The caller's last draw may have left
    // a different VAO bound — notably the *instanced* tile VAO after a tiled
    // layer's instanced draw — and the rubylith shader reads pos@0/uv@1 from
    // whatever VAO is active. Without this the overlay drew nothing for tiled
    // layers (it only appeared once the layer became rasterStorage-backed, whose
    // path happens to leave m_vao bound).
    m_vao.bind();
    m_rubylithProg->setUniformValue(m_rubyU.transform, mvp);
    m_rubylithProg->setUniformValue(m_rubyU.mask, maskUnit);
    m_rubylithProg->setUniformValue(m_rubyU.opacity, opacity);
    m_rubylithProg->setUniformValue(m_rubyU.maskUvOffset, maskUvOffset);
    m_rubylithProg->setUniformValue(m_rubyU.maskUvScale,  maskUvScale);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    m_rubylithProg->release();
    // Leave the standard quad VAO bound (the neutral state the compositor's other
    // draw paths expect on return).
}

// ── Grayscale mask view ────────────────────────────────────────

void GPUViewport::renderGrayscaleMaskView(const RenderParams& p,
                                           const QMatrix4x4& vm)
{
    if (!m_grayProg || !m_grayProg->isLinked()) return;

    auto* node = p.doc->activeNode();
    if (!node || !node->layer || node->layer->maskTextureId == 0) return;
    auto* layer = node->layer.get();

    float hx = p.canvasHalfExtents.x();
    float hy = p.canvasHalfExtents.y();
    QMatrix4x4 layerMvp = vm;
    layerMvp.scale(hx, hy);
    const bool shapeSpriteActive = layer->shapeSpriteRenderable();
    const QTransform layerTransform = shapeSpriteActive
        ? layer->shapeCache.spriteTransform
        : node->accumulatedTransform();
    layerMvp = layerMvp * qTransformToMatrix4x4(layerTransform);

    m_grayProg->bind();
    m_vao.bind();
    m_grayProg->setUniformValue(m_grayU.texture, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, layer->maskTextureId);

    const int mW = layer->maskImage.width();
    const int mH = layer->maskImage.height();
    if (shapeSpriteActive && mW > 0 && mH > 0) {
        m_grayProg->setUniformValue(m_grayU.transform, layerMvp);
        m_grayProg->setUniformValue(m_grayU.maskUvOffset, QVector2D(0.0f, 0.0f));
        m_grayProg->setUniformValue(m_grayU.maskUvScale,  QVector2D(1.0f, 1.0f));
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

        m_vao.release();
        m_grayProg->release();
        return;
    }

    const QSize base = layer->rasterBaseSize();
    const QRect target = layer->maskTargetBounds();
    if (base.width() > 0 && base.height() > 0 && mW > 0 && mH > 0 && !target.isEmpty()) {
        const QVector2D maskOffset(static_cast<float>(target.left() - layer->maskOrigin.x()) / mW,
                                   static_cast<float>(target.top() - layer->maskOrigin.y()) / mH);
        const QVector2D maskScale(static_cast<float>(target.width()) / mW,
                                  static_cast<float>(target.height()) / mH);
        m_grayProg->setUniformValue(m_grayU.transform, layerMvp * layerRectSubMatrix(target, base));
        m_grayProg->setUniformValue(m_grayU.maskUvOffset, maskOffset);
        m_grayProg->setUniformValue(m_grayU.maskUvScale,  maskScale);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }

    m_vao.release();
    m_grayProg->release();
}
