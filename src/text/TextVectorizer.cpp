#include "TextVectorizer.hpp"

#include "TextLayoutEngine.hpp"
#include "TextRenderer.hpp"
#include "shape/PathOps.hpp"

#include <QFontDatabase>
#include <QGlyphRun>
#include <QPainterPath>
#include <QRawFont>
#include <QTextLayout>
#include <QTextLine>

#include <algorithm>
#include <cmath>

namespace textvec {

namespace {

// Closure tolerance for the glyph -> VectorPath conversion, in layer-image
// pixels. QRawFont closes every contour it emits, so this only has to absorb
// the rounding of translating a contour by its glyph position — it must stay
// far below any real glyph feature, or two genuinely distinct points would be
// welded into a ClosePath.
constexpr double kClosureTolPx = 1.0e-6;

// Appends one positioned glyph run's outlines to `out`, in layer-image pixels.
//
// `origin` is where the paragraph's layout (0,0) sits in the image, and the
// run's own positions already carry the line's y and the glyph's advance
// (QTextLine::glyphRuns reports them relative to the layout, at the baseline),
// so the two added together are the glyph's baseline origin. Nothing here
// re-derives an advance, a kern or a line height.
void appendRun(QPainterPath& out, const QGlyphRun& run, QPointF origin)
{
    const QRawFont font = run.rawFont();
    if (!font.isValid())
        return;

    const QList<quint32> indexes = run.glyphIndexes();
    const QList<QPointF> positions = run.positions();
    const int count = static_cast<int>(std::min(indexes.size(), positions.size()));

    for (int i = 0; i < count; ++i) {
        QPainterPath glyph = font.pathForGlyph(indexes[i]);
        if (glyph.isEmpty())
            continue;   // a space has no outline, and that is not an error
        glyph.translate(origin + positions[i]);
        out.addPath(glyph);
    }

    if (count == 0 || (!run.underline() && !run.strikeOut() && !run.overline()))
        return;

    // Decorations are not glyphs: the renderer draws them from the run font's
    // metrics, so they are reproduced from the same metrics rather than left
    // out — a user who underlines text and assigns Cut expects the rule to be
    // cut too. The span is the run's advance extent, not its ink extent, which
    // is why the advances are asked for here.
    const QList<QPointF> advances = font.advancesForGlyphIndexes(indexes);
    double left = positions[0].x();
    double right = positions[0].x();
    for (int i = 0; i < count; ++i) {
        const double advance = i < advances.size() ? advances[i].x() : 0.0;
        left = std::min(left, positions[i].x());
        right = std::max(right, positions[i].x() + advance);
    }
    if (right <= left)
        return;

    const double baseline = origin.y() + positions[0].y();
    const double thickness = std::max(1.0, static_cast<double>(font.lineThickness()));
    const double x = origin.x() + left;
    const double width = right - left;

    const auto addRule = [&](double top) {
        out.addRect(QRectF(x, top, width, thickness));
    };
    if (run.underline())
        addRule(baseline + font.underlinePosition());
    if (run.strikeOut())
        addRule(baseline - font.ascent() / 3.0 - thickness * 0.5);
    if (run.overline())
        addRule(baseline - font.ascent() - thickness);
}

void mixKey(std::uint64_t& key, std::uint64_t value)
{
    key = (key ^ value) * 1099511628211ull;
}

void mixDouble(std::uint64_t& key, double value)
{
    // Quantized rather than bit-hashed: a float that round-trips through the
    // project file must not come back as a different key and rebuild every
    // glyph in the document on load.
    mixKey(key, static_cast<std::uint64_t>(std::llround(value * 10000.0)));
}

} // namespace

Outlines extract(const TextLayerData& data)
{
    Outlines result;
    if (data.text.isEmpty())
        return result;   // nothing to cut; the caller reports it as unresolved

    TextLayoutEngine engine;
    engine.setData(&data);

    // `editing` is false throughout: the caret and the empty-paragraph
    // placeholder space are editor affordances, and neither is geometry.
    result.contentPx = engine.contentSize(false);
    result.imagePx = TextRenderer::imageSizeForContent(data, result.contentPx);
    if (result.imagePx.isEmpty())
        return result;

    QPainterPath painter;
    painter.setFillRule(Qt::WindingFill);
    engine.forEachParagraph(data, false,
        [&](const TextLayoutEngine::ParagraphRun& run) {
            if (!run.layout)
                return;
            // Per LINE rather than the whole layout: QTextLayout::glyphRuns()
            // merges runs across lines by font, and a merged run gives a
            // decoration no single extent to span.
            for (int i = 0; i < run.layout->lineCount(); ++i) {
                const QList<QGlyphRun> glyphRuns = run.layout->lineAt(i).glyphRuns();
                for (const QGlyphRun& glyphRun : glyphRuns)
                    appendRun(painter, glyphRun, run.origin);
            }
        });

    if (painter.isEmpty())
        return result;   // text made only of spaces

    result.path = pathops::fromPainterPath(painter, pathops::Tolerance{0.0, kClosureTolPx});
    result.path.fillRule = Qt::WindingFill;
    pathops::refreshClosedFlag(result.path);
    result.path.localBounds = painter.boundingRect();

    // What the document asks for versus what is installed. The DATABASE is the
    // question, not QFontInfo::exactMatch(), which also reports false for the
    // generic aliases ("Sans Serif") the editor itself defaults to — warning
    // on those would make the warning worthless.
    const QStringList installed = QFontDatabase::families();
    for (const TextSpan& span : data.spans) {
        if (span.start >= span.end || span.fontFamily.isEmpty())
            continue;
        if (installed.contains(span.fontFamily, Qt::CaseInsensitive))
            continue;
        if (!result.substitutedFamilies.contains(span.fontFamily))
            result.substitutedFamilies.push_back(span.fontFamily);
    }

    result.valid = !result.path.commands.empty();
    return result;
}

std::uint64_t geometryKey(const TextLayerData& data)
{
    std::uint64_t key = 1469598103934665603ull;
    mixKey(key, qHash(data.text));
    mixKey(key, static_cast<std::uint64_t>(data.align));
    mixKey(key, static_cast<std::uint64_t>(data.flowMode));
    mixDouble(key, data.lineSpacing);
    mixDouble(key, data.box.width);
    mixDouble(key, data.box.height);

    for (const TextSpan& span : data.spans) {
        mixKey(key, static_cast<std::uint64_t>(span.start));
        mixKey(key, static_cast<std::uint64_t>(span.end));
        mixKey(key, qHash(span.fontFamily));
        mixDouble(key, span.fontSize);
        mixKey(key, (span.bold ? 1u : 0u) | (span.italic ? 2u : 0u)
                  | (span.underline ? 4u : 0u) | (span.strikethrough ? 8u : 0u)
                  | (span.smallCaps ? 16u : 0u) | (span.superscript ? 32u : 0u)
                  | (span.subscript ? 64u : 0u));
        mixDouble(key, span.letterSpacing);
        mixDouble(key, span.kerning);
        mixDouble(key, span.baselineShift);
        mixKey(key, qHash(span.openTypeFeatures));
        // span.color is deliberately absent: it changes how the text is
        // PAINTED, never where its outlines are.
    }

    for (const ParagraphStyle& para : data.paragraphs) {
        mixKey(key, static_cast<std::uint64_t>(para.alignment));
        mixDouble(key, para.lineHeight);
        mixDouble(key, para.spaceBefore);
        mixDouble(key, para.spaceAfter);
        mixDouble(key, para.firstLineIndent);
        mixDouble(key, para.leftIndent);
        mixDouble(key, para.rightIndent);
        mixKey(key, para.hyphenation ? 1u : 0u);
    }

    return key ? key : 1ull;   // 0 means "nothing cached"
}

} // namespace textvec
