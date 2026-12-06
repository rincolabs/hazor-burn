#pragma once

#include "TextTypes.hpp"
#include "core/ShapeTypes.hpp"

#include <QSize>
#include <QSizeF>
#include <QStringList>
#include <cstdint>

// Glyph-outline extraction for text layers: the ONE place a TextLayerData
// becomes vector geometry (feat-font-to-cam.md §3). Everything downstream —
// the CAM resolve, the CAM-mode sprite, Convert to Path — reads this, so
// there is a single answer to "where is this text, as geometry".
//
// ── Why QGlyphRun and not QPainterPath::addText ───────────────────────────
// addText() re-shapes the string with its own QFont, which is a SECOND
// typesetting of text the editor has already laid out: it knows nothing about
// the layer's character runs, its per-paragraph alignment and leading, its
// wrapping, or the font Qt actually resolved. What is extracted here is the
// glyphs TextLayoutEngine itself positioned — kerning, ligatures, shaping and
// font fallback included — by walking the same QTextLayout that paints the
// canvas (TextLayoutEngine::forEachParagraph) and asking QRawFont for each
// positioned glyph's outline.
//
// ── Coordinate space ──────────────────────────────────────────────────────
// Outlines come out in the LAYER IMAGE's own pixel grid: the same space
// TextLayoutEngine::drawText paints into and the same grid
// TextRenderer::imageSizeFor sizes, which is what makes the geometry land
// exactly where the text is drawn. Mapping that grid onto the document is the
// node's business and lives in text/TextGeometry.hpp.
//
// Qt6::Gui only — no Widgets, no OpenGL, no Document.
namespace textvec {

struct Outlines {
    // Glyph contours with their Béziers intact (no flattening, no tracing),
    // in layer-image pixels. `fillRule` is Qt::WindingFill: that is the rule
    // TrueType and CFF outlines are authored under — an outer contour and the
    // counter inside it run in OPPOSITE directions, which is what makes the
    // bowl of an 'O' a ring and not a disc. Carried on the path rather than
    // assumed, so geometry::deriveContourRoles and the CAM-mode fill read the
    // region the font actually describes.
    VectorPath path;
    // The image grid `path` is expressed in — TextRenderer::imageSizeFor's own
    // answer for this data, never a second derivation of it.
    QSize imagePx;
    QSizeF contentPx;
    // Families the document asks for that are NOT installed, so Qt laid the
    // text out with a substitute and these outlines are not the ones the file
    // was authored with (§9). Reported, never silently accepted: the geometry
    // is still the geometry that will be cut, and the user has to know before
    // it reaches the laser.
    QStringList substitutedFamilies;
    bool valid = false;

    bool fontSubstituted() const { return !substitutedFamilies.isEmpty(); }
};

Outlines extract(const TextLayerData& data);

// Hash of everything that changes the OUTLINES: content, character runs
// (family, size, weight, style, spacing), paragraph styles, flow mode and
// box. Deliberately NOT a function of power, speed, operation membership or
// operation order — those must never rebuild a glyph (§8).
std::uint64_t geometryKey(const TextLayerData& data);

} // namespace textvec
