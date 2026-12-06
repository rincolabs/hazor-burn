#define BOOST_TEST_MODULE text_geometry
#include <boost/test/included/unit_test.hpp>

#include "cam/JobSnapshot.hpp"
#include "cam/Toolpath.hpp"
#include "cam/ToolpathBuilder.hpp"
#include "core/Document.hpp"
#include "core/Layer.hpp"
#include "core/LayerTreeNode.hpp"
#include "geometry/Contour.hpp"
#include "geometry/Flatten.hpp"
#include "geometry/PathConvert.hpp"
#include "geometry/Units.hpp"
#include "machine/jobs/JobValidator.hpp"
#include "operations/Operation.hpp"
#include "shape/PathOps.hpp"
#include "text/TextGeometry.hpp"
#include "text/TextLayoutEngine.hpp"
#include "text/TextRenderer.hpp"
#include "text/TextTypes.hpp"
#include "text/TextVectorizer.hpp"

#include <QFontDatabase>
#include <QGuiApplication>
#include <QImage>
#include <QPainterPath>
#include <QTransform>

#include <algorithm>
#include <cmath>
#include <functional>
#include <variant>
#include <vector>

// Text as fabrication geometry (feat-font-to-cam.md §11): the glyph outlines
// derived from a text layer, their fidelity to what the canvas PAINTS, and
// what the CAM pipeline makes of them end to end.
//
// SCOPE, stated up front. ImageController cannot be linked into this project
// (it reaches OpenGL, Widgets and the async job system), so Convert to Path is
// tested at the level the controller composes — the geometry it hands
// replaceVectorNodes, and the claim that converting changes no segment of the
// job — rather than by driving the command. The same boundary
// test_vector_structure.cpp already works within.
//
// These tests need a real installed font, because the whole point of the
// feature is that the geometry is the one the shaper actually produced: a
// fabricated outline would make every assertion here vacuous.

namespace {

struct AppFixture {
    AppFixture() {
        if (!qApp) {
            qputenv("QT_QPA_PLATFORM", "offscreen");
            static int argc = 1;
            static char* argv[] = { const_cast<char*>("test") };
            static QGuiApplication app(argc, argv);
        }
    }
};
BOOST_GLOBAL_FIXTURE(AppFixture);

// A family that is actually installed, so "the font the document asks for" and
// "the font Qt laid out" are the same thing — which is what makes the
// substitution cases below mean what they say.
QString installedFamily()
{
    static const QString family = [] {
        const QStringList all = QFontDatabase::families();
        for (const QString& candidate : {"DejaVu Sans", "Liberation Sans", "Arial",
                                         "Noto Sans", "FreeSans"}) {
            if (all.contains(candidate, Qt::CaseInsensitive))
                return QString(candidate);
        }
        return all.isEmpty() ? QString() : all.front();
    }();
    BOOST_REQUIRE(!family.isEmpty());
    return family;
}

TextLayerData makeTextData(const QString& text, float fontSize, const QString& family)
{
    TextLayerData data;
    data.text = text;
    data.flowMode = TextFlowMode::Point;
    data.align = TextAlign::Left;
    TextSpan span;
    span.start = 0;
    span.end = static_cast<int>(text.size());
    span.fontFamily = family;
    span.fontSize = fontSize;
    span.color = Qt::black;
    data.spans.push_back(span);
    normalizeParagraphs(data);
    return data;
}

TextLayerData sansText(const QString& text, float fontSize)
{
    return makeTextData(text, fontSize, installedFamily());
}

Document makeDocument()
{
    Document doc;
    doc.size = QSize(1000, 800);
    doc.resolutionDpi = 254.0;
    return doc;
}

// A text layer node in the state ImageController::createTextLayer leaves it:
// raster rendered, and node->transform mapping that raster's quad 1:1 onto
// document pixels with its top-left at `canvasNdcTopLeft`. That 1:1 fit is the
// invariant textgeom relies on, so the test reproduces it rather than
// inventing a placement of its own.
std::unique_ptr<LayerTreeNode> makeTextNode(Document& doc, const TextLayerData& data,
                                            QPointF canvasNdcTopLeft = QPointF(-0.5, 0.5))
{
    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Layer;
    node->name = QStringLiteral("Text");
    node->id = doc.allocateObjectId();
    node->layer = std::make_shared<Layer>();
    node->layer->owner = node.get();
    node->layer->textData = std::make_shared<TextLayerData>(data);

    TextRenderer renderer;
    renderer.render(*node->layer->textData, node->layer->cpuImage);
    BOOST_REQUIRE(!node->layer->cpuImage.isNull());

    const double halfW = static_cast<double>(node->layer->cpuImage.width())
        / std::max(1, doc.size.width());
    const double halfH = static_cast<double>(node->layer->cpuImage.height())
        / std::max(1, doc.size.height());
    QTransform t;
    t.setMatrix(halfW, 0.0, 0.0,
                0.0, halfH, 0.0,
                canvasNdcTopLeft.x() + halfW, canvasNdcTopLeft.y() - halfH,
                1.0);
    node->transform = t;
    return node;
}

// Adds the node to `doc` and returns it still usable: raw LayerTreeNode
// pointers stay valid across tree edits, which is what the whole vector
// subsystem relies on.
LayerTreeNode* addToDocument(Document& doc, std::unique_ptr<LayerTreeNode> node)
{
    LayerTreeNode* raw = node.get();
    doc.roots.push_back(std::move(node));
    return raw;
}

OperationId addOperation(Document& doc, OperationProcess process, OperationMode mode,
                         ObjectId object)
{
    Operation op;
    op.id = doc.allocateOperationId();
    op.process = process;
    op.mode = mode;
    op.enabled = true;
    op.objects.push_back(ObjectRef{object});
    doc.operations.push_back(op);
    return op.id;
}

// ── Geometry helpers ──────────────────────────────────────────────────────

std::size_t subpathCount(const VectorPath& path)
{
    return pathops::subpaths(path).size();
}

bool hasCurves(const VectorPath& path)
{
    return std::any_of(path.commands.begin(), path.commands.end(),
                       [](const PathCommand& c) {
                           return c.type == PathCommandType::CubicTo
                               || c.type == PathCommandType::QuadTo;
                       });
}

std::size_t holeCount(const std::vector<geometry::ContourRole>& roles)
{
    return static_cast<std::size_t>(
        std::count(roles.begin(), roles.end(), geometry::ContourRole::Hole));
}

// The roles CAM derives for a canvas-NDC path, in the work space the toolpath
// is built in — the same 50µm role tolerance the rest of the project uses.
std::vector<geometry::ContourRole> rolesOf(const Document& doc, const VectorPath& ndcPath)
{
    const geometry::Path work = geometry::flattenCurves(
        geometry::convertVectorPath(ndcPath, QTransform(), doc.size, doc.resolutionDpi), 50);
    return geometry::deriveContourRoles(work, ndcPath.fillRule == Qt::OddEvenFill);
}

// The tight rect of non-transparent pixels in a rendered text layer: what the
// user actually sees, measured off the very image the canvas displays.
QRectF inkBounds(const QImage& image)
{
    const QImage rgba = image.convertToFormat(QImage::Format_RGBA8888);
    int minX = rgba.width(), minY = rgba.height(), maxX = -1, maxY = -1;
    for (int y = 0; y < rgba.height(); ++y) {
        const uchar* row = rgba.constScanLine(y);
        for (int x = 0; x < rgba.width(); ++x) {
            if (row[x * 4 + 3] == 0) continue;
            minX = std::min(minX, x);
            minY = std::min(minY, y);
            maxX = std::max(maxX, x);
            maxY = std::max(maxY, y);
        }
    }
    if (maxX < 0) return {};
    return QRectF(QPointF(minX, minY), QPointF(maxX + 1, maxY + 1));
}

std::vector<cam::LineSeg> lineSegsOf(const cam::Toolpath& toolpath)
{
    std::vector<cam::LineSeg> out;
    for (const cam::SegmentRecord& rec : toolpath.segments) {
        if (const auto* line = std::get_if<cam::LineSeg>(&rec.geom))
            out.push_back(*line);
    }
    return out;
}

geometry::RectUm boundsOf(const std::vector<cam::LineSeg>& lines)
{
    geometry::RectUm bounds;
    for (const cam::LineSeg& line : lines)
        bounds = bounds.united(geometry::RectUm::fromPoints(line.a, line.b));
    return bounds;
}

// The work-space box of `node`'s glyphs, derived from the path the CANVAS
// strokes — so comparing a toolpath against it compares the cut to the
// picture, not to a second computation of the same thing.
geometry::RectUm visualBoxUm(const Document& doc, const LayerTreeNode& node)
{
    const QRectF ndc = textgeom::visualPath(node).boundingRect();
    return geometry::RectUm::fromPoints(
        geometry::ndcToWork(ndc.topLeft(), doc.size, doc.resolutionDpi),
        geometry::ndcToWork(ndc.bottomRight(), doc.size, doc.resolutionDpi));
}

cam::Toolpath planOf(const Document& doc)
{
    return cam::buildToolpath(cam::resolveJobSnapshot(doc));
}

} // namespace

// ═══════════════════════════════════════════════════════════════════════
// Geometry (§11 "Geometria")
// ═══════════════════════════════════════════════════════════════════════

BOOST_AUTO_TEST_CASE(simple_text_becomes_bezier_outlines)
{
    const textvec::Outlines outlines = textvec::extract(sansText(QStringLiteral("HAZOR"), 64.0f));

    BOOST_REQUIRE(outlines.valid);
    // Five letters, of which A, O and R each carry a counter: never one
    // contour, and never the single rectangle a bounding-box fallback would
    // have produced.
    BOOST_CHECK_GE(subpathCount(outlines.path), 5u);
    BOOST_CHECK(hasCurves(outlines.path));
    BOOST_CHECK(outlines.path.fillRule == Qt::WindingFill);
    BOOST_CHECK(outlines.substitutedFamilies.isEmpty());
    // Every contour closed: an open subpath bounds no area and Fill skips it
    // outright (cam::generateHatch), so an unclosed glyph would silently stop
    // being engraved.
    for (const pathops::Subpath& sp : pathops::subpaths(outlines.path))
        BOOST_CHECK(sp.closed);
}

BOOST_AUTO_TEST_CASE(a_counter_is_a_hole_not_a_disc)
{
    const textvec::Outlines outlines = textvec::extract(sansText(QStringLiteral("O"), 200.0f));
    BOOST_REQUIRE(outlines.valid);
    BOOST_REQUIRE_EQUAL(subpathCount(outlines.path), 2u);

    // The bowl is empty under the path's OWN fill rule. This is the whole of
    // §4: read as a disc, a Fill operation floods the counter and the letter
    // comes out of the machine as a blob.
    const QPainterPath painter = pathops::toPainterPath(outlines.path);
    BOOST_CHECK(painter.fillRule() == Qt::WindingFill);
    BOOST_CHECK(!painter.contains(painter.boundingRect().center()));

    // And the role derivation CAM uses agrees: exactly one Outer, one Hole.
    Document doc = makeDocument();
    auto node = makeTextNode(doc, sansText(QStringLiteral("O"), 200.0f));
    const Layer::TextVectorCache* derived = textgeom::derivedOf(*node);
    BOOST_REQUIRE(derived != nullptr);
    BOOST_REQUIRE(derived->shape != nullptr);

    const VectorPath ndcPath = pathops::transformed(derived->shape->path,
                                                     textgeom::localToNdc(*node));
    const auto roles = rolesOf(doc, ndcPath);
    BOOST_REQUIRE_EQUAL(roles.size(), 2u);
    BOOST_CHECK_EQUAL(holeCount(roles), 1u);
}

BOOST_AUTO_TEST_CASE(a_glyph_may_carry_several_contours)
{
    // '8' is the canonical three-contour glyph: one outline, two counters.
    BOOST_CHECK_EQUAL(subpathCount(textvec::extract(sansText(QStringLiteral("8"), 160.0f)).path), 3u);
    BOOST_CHECK_EQUAL(subpathCount(textvec::extract(sansText(QStringLiteral("l"), 160.0f)).path), 1u);
}

BOOST_AUTO_TEST_CASE(accents_are_composed_as_their_own_contours)
{
    const textvec::Outlines plain = textvec::extract(sansText(QStringLiteral("a"), 160.0f));
    const textvec::Outlines accented = textvec::extract(sansText(QString::fromUtf8("ã"), 160.0f));
    BOOST_REQUIRE(plain.valid && accented.valid);

    // The tilde is a mark of its own, composed by the shaper — not dropped,
    // and not merged into the bowl.
    BOOST_CHECK_EQUAL(subpathCount(accented.path), subpathCount(plain.path) + 1u);
    BOOST_CHECK_LT(accented.path.localBounds.top(), plain.path.localBounds.top());
}

BOOST_AUTO_TEST_CASE(a_word_space_advances_without_adding_geometry)
{
    const textvec::Outlines tight = textvec::extract(sansText(QStringLiteral("AA"), 100.0f));
    const textvec::Outlines spaced = textvec::extract(sansText(QStringLiteral("A A"), 100.0f));
    BOOST_REQUIRE(tight.valid && spaced.valid);

    // A space has no outline at all...
    BOOST_CHECK_EQUAL(subpathCount(spaced.path), subpathCount(tight.path));
    // ...and still moves the second A to the right.
    BOOST_CHECK_GT(spaced.path.localBounds.width(), tight.path.localBounds.width());
}

BOOST_AUTO_TEST_CASE(tracking_comes_from_the_layout_not_a_second_formula)
{
    TextLayerData data = sansText(QStringLiteral("iii"), 100.0f);
    const double natural = textvec::extract(data).path.localBounds.width();

    data.spans[0].letterSpacing = 20.0f;
    const double tracked = textvec::extract(data).path.localBounds.width();

    // Three glyphs, two gaps of 20px, measured where Qt actually put them.
    BOOST_CHECK_CLOSE(tracked - natural, 40.0, 5.0);
}

BOOST_AUTO_TEST_CASE(paragraph_alignment_moves_the_geometry)
{
    TextLayerData left = sansText(QStringLiteral("iii\nWWWWWW"), 80.0f);
    TextLayerData centred = left;
    for (ParagraphStyle& para : centred.paragraphs)
        para.alignment = TextAlign::Center;

    const textvec::Outlines leftOut = textvec::extract(left);
    const textvec::Outlines centredOut = textvec::extract(centred);
    BOOST_REQUIRE(leftOut.valid && centredOut.valid);

    // The wide line fixes the block width either way; the narrow one is what
    // moves, and it moves because the ENGINE aligned it.
    BOOST_CHECK_CLOSE(leftOut.path.localBounds.width(),
                      centredOut.path.localBounds.width(), 2.0);

    TextLayoutEngine leftEngine;
    leftEngine.setData(&left);
    TextLayoutEngine centredEngine;
    centredEngine.setData(&centred);
    BOOST_REQUIRE_GE(leftEngine.layout().lines.size(), 2u);
    BOOST_REQUIRE_GE(centredEngine.layout().lines.size(), 2u);
    BOOST_CHECK_GT(centredEngine.layout().lines.front().bounds.left(),
                   leftEngine.layout().lines.front().bounds.left());
}

BOOST_AUTO_TEST_CASE(multiline_text_stacks_and_follows_line_spacing)
{
    TextLayerData tight = sansText(QStringLiteral("A\nA"), 80.0f);
    for (ParagraphStyle& para : tight.paragraphs)
        para.lineHeight = 1.0f;
    TextLayerData loose = tight;
    for (ParagraphStyle& para : loose.paragraphs)
        para.lineHeight = 2.0f;

    const QRectF tightBox = textvec::extract(tight).path.localBounds;
    const QRectF looseBox = textvec::extract(loose).path.localBounds;

    // Two lines, so the second A is below the first and leading decides by how
    // much. A single line's worth of geometry fails the ratio check.
    BOOST_CHECK_GT(tightBox.height(), 0.0);
    BOOST_CHECK_GT(looseBox.height(), tightBox.height() * 1.5);
    BOOST_CHECK_CLOSE(looseBox.width(), tightBox.width(), 2.0);
}

BOOST_AUTO_TEST_CASE(the_geometry_is_where_the_text_is_painted)
{
    // §11 item 9, and the single most important assertion in this file: the
    // outlines are measured against the INK of the very image the canvas
    // displays. A second positioning or font-size formula anywhere in the
    // extraction fails here.
    TextLayerData data = sansText(QString::fromUtf8("Hazor 8Ã"), 72.0f);

    QImage rendered;
    TextRenderer renderer;
    renderer.render(data, rendered);
    const QRectF ink = inkBounds(rendered);
    BOOST_REQUIRE(!ink.isEmpty());

    const textvec::Outlines outlines = textvec::extract(data);
    BOOST_REQUIRE(outlines.valid);
    BOOST_CHECK(outlines.imagePx == rendered.size());

    const QRectF vector = outlines.path.localBounds;
    // One pixel of antialias fringe on each side, plus rounding.
    constexpr double kTolPx = 2.0;
    BOOST_CHECK_SMALL(vector.left()   - ink.left(),   kTolPx);
    BOOST_CHECK_SMALL(vector.top()    - ink.top(),    kTolPx);
    BOOST_CHECK_SMALL(vector.right()  - ink.right(),  kTolPx);
    BOOST_CHECK_SMALL(vector.bottom() - ink.bottom(), kTolPx);
}

BOOST_AUTO_TEST_CASE(node_transforms_carry_the_geometry_with_them)
{
    Document doc = makeDocument();
    auto node = makeTextNode(doc, sansText(QStringLiteral("HAZOR"), 64.0f));
    const QRectF atRest = textgeom::visualPath(*node).boundingRect();
    BOOST_REQUIRE(!atRest.isEmpty());

    // A pure MOVE writes only node->transform — exactly the case that used to
    // leave a shape's toolpath behind at the old position.
    const QTransform before = node->transform;
    QTransform moved = before;
    moved.setMatrix(before.m11(), before.m12(), before.m13(),
                    before.m21(), before.m22(), before.m23(),
                    before.dx() + 0.25, before.dy() - 0.125, before.m33());
    node->transform = moved;
    const QRectF afterMove = textgeom::visualPath(*node).boundingRect();
    BOOST_CHECK_CLOSE(afterMove.left() - atRest.left(), 0.25, 1.0);
    BOOST_CHECK_CLOSE(afterMove.top() - atRest.top(), -0.125, 1.0);
    BOOST_CHECK_CLOSE(afterMove.width(), atRest.width(), 0.01);

    // A ROTATION tilts the glyphs themselves. "HAZOR" is a wide, short block,
    // so its upright bounding box is WIDER than the rotated one (w·cos + h·sin
    // < w for a shallow box) -- the height is the honest witness, and
    // geometry that failed to rotate would keep both.
    QTransform rotation;
    rotation.rotate(30.0);
    node->transform = before * rotation;
    const QRectF afterRotate = textgeom::visualPath(*node).boundingRect();
    BOOST_CHECK_GT(afterRotate.height(), atRest.height() * 1.5);
    BOOST_CHECK_LT(afterRotate.width(), atRest.width());
}

BOOST_AUTO_TEST_CASE(derived_geometry_is_a_compound_vectorpath_in_the_layer_quad)
{
    Document doc = makeDocument();
    auto node = makeTextNode(doc, sansText(QStringLiteral("O"), 160.0f));

    const Layer::TextVectorCache* derived = textgeom::derivedOf(*node);
    BOOST_REQUIRE(derived != nullptr);
    BOOST_REQUIRE(derived->shape != nullptr);
    const VectorPath& local = derived->shape->path;

    BOOST_CHECK_EQUAL(subpathCount(local), 2u);
    BOOST_CHECK(local.closed);
    BOOST_CHECK(local.fillRule == Qt::WindingFill);
    BOOST_CHECK(hasCurves(local));
    // Expressed in the layer's own [-1,1]² quad, and the identity
    // localToCanvas says so: the placement is the node's, nothing is baked in.
    BOOST_CHECK(derived->shape->transform.localToCanvas.isIdentity());
    BOOST_CHECK_LE(local.localBounds.right(), 1.0001);
    BOOST_CHECK_GE(local.localBounds.left(), -1.0001);
    BOOST_CHECK_LE(local.localBounds.bottom(), 1.0001);
    BOOST_CHECK_GE(local.localBounds.top(), -1.0001);
}

// ═══════════════════════════════════════════════════════════════════════
// Cache and invalidation (§8)
// ═══════════════════════════════════════════════════════════════════════

BOOST_AUTO_TEST_CASE(the_cache_rebuilds_on_a_glyph_edit_and_only_then)
{
    Document doc = makeDocument();
    LayerTreeNode* node = addToDocument(doc,
        makeTextNode(doc, sansText(QStringLiteral("HAZOR"), 64.0f)));

    const Layer::TextVectorCache* first = textgeom::derivedOf(*node);
    BOOST_REQUIRE(first != nullptr);
    BOOST_REQUIRE(first->shape != nullptr);
    const auto firstShape = first->shape;        // kept alive for identity
    const quint64 firstKey = first->key;

    // Asking again changes nothing: same key, SAME geometry object. This is
    // what lets two operations on one text share one extraction.
    const Layer::TextVectorCache* again = textgeom::derivedOf(*node);
    BOOST_REQUIRE(again != nullptr);
    BOOST_CHECK_EQUAL(again->key, firstKey);
    BOOST_CHECK(again->shape == firstShape);

    // An OPERATION edit is not a glyph edit: nothing about power, speed or
    // execution order may reach the outlines (§8).
    addOperation(doc, OperationProcess::Cut, OperationMode::Line, node->id);
    doc.operations.back().params.power01 = 0.55;
    doc.operations.back().params.speedMmPerSec = 20.0;
    doc.operations.back().params.passes = 4;
    doc.bumpCamViewGeneration();
    BOOST_CHECK(textgeom::derivedOf(*node)->shape == firstShape);

    // Content, size, weight, tracking and alignment each DO move a glyph.
    const TextLayerData base = *node->layer->textData;
    const std::vector<std::function<void(TextLayerData&)>> glyphEdits = {
        [](TextLayerData& d) { d.text = QStringLiteral("HAZOR!"); d.spans[0].end = 6; },
        [](TextLayerData& d) { d.spans[0].fontSize = 96.0f; },
        [](TextLayerData& d) { d.spans[0].bold = true; },
        [](TextLayerData& d) { d.spans[0].italic = true; },
        [](TextLayerData& d) { d.spans[0].letterSpacing = 8.0f; },
        [](TextLayerData& d) { d.spans[0].fontFamily = QStringLiteral("Some Other Family"); },
        [](TextLayerData& d) { d.paragraphs[0].alignment = TextAlign::Right; },
        [](TextLayerData& d) { d.paragraphs[0].lineHeight = 2.0f; },
    };
    for (const auto& edit : glyphEdits) {
        TextLayerData edited = base;
        edit(edited);
        BOOST_CHECK_NE(textvec::geometryKey(edited), firstKey);
    }

    // Colour is paint, not geometry.
    TextLayerData recoloured = base;
    recoloured.spans[0].color = Qt::red;
    BOOST_CHECK_EQUAL(textvec::geometryKey(recoloured), firstKey);
}

BOOST_AUTO_TEST_CASE(a_content_edit_leaves_no_stale_geometry)
{
    Document doc = makeDocument();
    auto node = makeTextNode(doc, sansText(QStringLiteral("I"), 120.0f));
    const double narrow = textgeom::visualPath(*node).boundingRect().width();
    BOOST_REQUIRE_GT(narrow, 0.0);

    // The edit path writes THROUGH the shared TextLayerData and re-renders the
    // raster, exactly as ImageController::updateTextLayer does.
    *node->layer->textData = sansText(QStringLiteral("IIIIIIII"), 120.0f);
    TextRenderer renderer;
    renderer.render(*node->layer->textData, node->layer->cpuImage);

    const double wide = textgeom::visualPath(*node).boundingRect().width();
    BOOST_CHECK_GT(wide, narrow * 2.0);
}

// ═══════════════════════════════════════════════════════════════════════
// CAM (§11 "CAM")
// ═══════════════════════════════════════════════════════════════════════

BOOST_AUTO_TEST_CASE(a_cut_operation_burns_the_glyph_contours)
{
    Document doc = makeDocument();
    LayerTreeNode* node = addToDocument(doc,
        makeTextNode(doc, sansText(QStringLiteral("HAZOR"), 64.0f)));
    addOperation(doc, OperationProcess::Cut, OperationMode::Line, node->id);

    const cam::JobSnapshot snapshot = cam::resolveJobSnapshot(doc);
    BOOST_REQUIRE_EQUAL(snapshot.operations.size(), 1u);
    // ONE object, whatever the letter count: the text is one design object and
    // stays one, with its contours as subpaths.
    BOOST_REQUIRE_EQUAL(snapshot.operations[0].objects.size(), 1u);
    const cam::JobObjectSnapshot& obj = snapshot.operations[0].objects[0];
    BOOST_CHECK_EQUAL(obj.sourceObject, node->id);
    BOOST_CHECK(obj.closed);
    BOOST_CHECK(!obj.fontSubstituted);
    BOOST_CHECK(snapshot.unresolvedObjects.empty());
    BOOST_CHECK_GE(obj.path.subpaths().size(), 5u);
    BOOST_CHECK_EQUAL(obj.contourRoles.size(), obj.path.subpaths().size());
    // A, O and R have counters, so the roles are not all Outer.
    BOOST_CHECK_GT(holeCount(obj.contourRoles), 0u);

    const cam::Toolpath toolpath = cam::buildToolpath(snapshot);
    const auto lines = lineSegsOf(toolpath);
    BOOST_REQUIRE(!lines.empty());
    BOOST_CHECK(toolpath.substitutedFontObjects.empty());

    // The segments are the glyphs, in µm, where the glyphs are — checked
    // against the same visual path the canvas strokes. 50µm is the resolve
    // stage's own flattening tolerance; nothing may be out by more than the
    // chord error it allows.
    const geometry::RectUm expected = visualBoxUm(doc, *node);
    const geometry::RectUm actual = boundsOf(lines);
    BOOST_CHECK_LE(std::abs(actual.left - expected.left), 50);
    BOOST_CHECK_LE(std::abs(actual.right - expected.right), 50);
    BOOST_CHECK_LE(std::abs(actual.top - expected.top), 50);
    BOOST_CHECK_LE(std::abs(actual.bottom - expected.bottom), 50);
}

BOOST_AUTO_TEST_CASE(score_reads_the_same_contours_as_cut)
{
    const auto segmentsFor = [](OperationProcess process) {
        Document doc = makeDocument();
        LayerTreeNode* node = addToDocument(doc,
            makeTextNode(doc, sansText(QStringLiteral("HAZOR"), 64.0f)));
        addOperation(doc, process, OperationMode::Line, node->id);
        return lineSegsOf(planOf(doc));
    };

    const auto cut = segmentsFor(OperationProcess::Cut);
    const auto score = segmentsFor(OperationProcess::Score);
    BOOST_REQUIRE(!cut.empty());
    // Score is a different TREATMENT of the same geometry, not a different
    // geometry: segment for segment identical.
    BOOST_REQUIRE_EQUAL(cut.size(), score.size());
    for (std::size_t i = 0; i < cut.size(); ++i) {
        BOOST_CHECK(cut[i].a == score[i].a);
        BOOST_CHECK(cut[i].b == score[i].b);
    }
}

BOOST_AUTO_TEST_CASE(fill_leaves_a_counter_empty)
{
    Document doc = makeDocument();
    LayerTreeNode* node = addToDocument(doc,
        makeTextNode(doc, sansText(QStringLiteral("O"), 300.0f)));
    addOperation(doc, OperationProcess::Engrave, OperationMode::Fill, node->id);
    doc.operations.back().params.dpi = 50.0;   // a coarse, countable hatch

    const auto lines = lineSegsOf(planOf(doc));
    BOOST_REQUIRE(!lines.empty());

    const geometry::RectUm box = visualBoxUm(doc, *node);
    const units::Micron centreX = (box.left + box.right) / 2;
    const units::Micron centreY = (box.top + box.bottom) / 2;

    // Scanlines crossing the middle of the ring must stop at its walls. A
    // single line spanning the centre means the counter was flooded, which is
    // §4's forbidden outcome.
    bool sawMidlines = false;
    for (const cam::LineSeg& line : lines) {
        if (line.a.y != line.b.y || std::abs(line.a.y - centreY) > 400)
            continue;
        sawMidlines = true;
        const units::Micron lo = std::min(line.a.x, line.b.x);
        const units::Micron hi = std::max(line.a.x, line.b.x);
        BOOST_CHECK(!(lo < centreX && hi > centreX));
    }
    BOOST_CHECK(sawMidlines);
}

BOOST_AUTO_TEST_CASE(two_operations_share_one_derived_geometry)
{
    Document doc = makeDocument();
    LayerTreeNode* node = addToDocument(doc,
        makeTextNode(doc, sansText(QStringLiteral("HAZOR"), 64.0f)));

    const OperationId fillId = addOperation(doc, OperationProcess::Engrave, OperationMode::Fill, node->id);
    const OperationId cutId = addOperation(doc, OperationProcess::Cut, OperationMode::Line, node->id);

    const auto shapeBefore = textgeom::derivedOf(*node)->shape;
    const cam::JobSnapshot snapshot = cam::resolveJobSnapshot(doc);

    BOOST_REQUIRE_EQUAL(snapshot.operations.size(), 2u);
    BOOST_CHECK(snapshot.operations[0].mode == OperationMode::Fill);
    BOOST_CHECK(snapshot.operations[1].process == OperationProcess::Cut);
    for (const cam::JobOperationSnapshot& op : snapshot.operations) {
        BOOST_REQUIRE_EQUAL(op.objects.size(), 1u);
        BOOST_CHECK_EQUAL(op.objects[0].sourceObject, node->id);
    }
    // The SAME extraction served both: the object is not duplicated and the
    // glyphs are not walked twice.
    BOOST_CHECK(textgeom::derivedOf(*node)->shape == shapeBefore);

    // Both treatments are in the job, in Operation Flow order. A Cut emits one
    // GROUP per contour (that is the inner-first DAG's node), so the claim is
    // about which operation owns them and in what order -- never a group count.
    const cam::Toolpath toolpath = cam::buildToolpath(snapshot);
    BOOST_REQUIRE_GE(toolpath.groups.size(), 2u);
    BOOST_CHECK_EQUAL(toolpath.groups.front().sourceOperation, fillId);
    BOOST_CHECK_EQUAL(toolpath.groups.back().sourceOperation, cutId);
    std::vector<OperationId> owners;
    for (const cam::ToolpathGroup& group : toolpath.groups) {
        if (owners.empty() || owners.back() != group.sourceOperation)
            owners.push_back(group.sourceOperation);
    }
    // Exactly two runs, Fill's then Cut's: no interleaving, nothing else.
    BOOST_REQUIRE_EQUAL(owners.size(), 2u);
    BOOST_CHECK_EQUAL(owners[0], fillId);
    BOOST_CHECK_EQUAL(owners[1], cutId);
}

BOOST_AUTO_TEST_CASE(multiple_passes_repeat_the_glyph_contours)
{
    Document doc = makeDocument();
    LayerTreeNode* node = addToDocument(doc,
        makeTextNode(doc, sansText(QStringLiteral("O"), 160.0f)));
    addOperation(doc, OperationProcess::Cut, OperationMode::Line, node->id);

    const std::size_t single = lineSegsOf(planOf(doc)).size();
    doc.operations.back().params.passes = 3;
    const std::size_t triple = lineSegsOf(planOf(doc)).size();

    BOOST_REQUIRE_GT(single, 0u);
    BOOST_CHECK_EQUAL(triple, single * 3);
}

BOOST_AUTO_TEST_CASE(a_text_with_no_outlines_is_reported_not_silently_dropped)
{
    Document doc = makeDocument();
    LayerTreeNode* node = addToDocument(doc,
        makeTextNode(doc, sansText(QStringLiteral("   "), 64.0f)));
    addOperation(doc, OperationProcess::Cut, OperationMode::Line, node->id);

    const cam::JobSnapshot snapshot = cam::resolveJobSnapshot(doc);
    BOOST_CHECK(snapshot.operations[0].objects.empty());
    // Spaces have no outlines, so the object contributed nothing — and that
    // reaches validation rather than being swallowed.
    BOOST_REQUIRE_EQUAL(snapshot.unresolvedObjects.size(), 1u);
    BOOST_CHECK_EQUAL(snapshot.unresolvedObjects[0], node->id);
}

// ═══════════════════════════════════════════════════════════════════════
// Missing fonts (§9)
// ═══════════════════════════════════════════════════════════════════════

BOOST_AUTO_TEST_CASE(a_missing_font_is_never_substituted_silently)
{
    Document doc = makeDocument();
    LayerTreeNode* node = addToDocument(doc, makeTextNode(doc,
        makeTextData(QStringLiteral("HAZOR"), 64.0f,
                     QStringLiteral("NoSuchFamily_HazorBurnTest"))));
    addOperation(doc, OperationProcess::Cut, OperationMode::Line, node->id);

    // Qt still lays the text out — with a substitute — so the geometry exists
    // and is cuttable. What must not happen is that it travels to the machine
    // without saying so.
    const cam::JobSnapshot snapshot = cam::resolveJobSnapshot(doc);
    BOOST_REQUIRE_EQUAL(snapshot.operations[0].objects.size(), 1u);
    BOOST_CHECK(snapshot.operations[0].objects[0].fontSubstituted);

    const cam::Toolpath toolpath = cam::buildToolpath(snapshot);
    BOOST_REQUIRE_EQUAL(toolpath.substitutedFontObjects.size(), 1u);
    BOOST_CHECK_EQUAL(toolpath.substitutedFontObjects[0], node->id);

    const ValidationResult result = JobValidator::validate(
        toolpath, MachineProfile{}, ControllerCapabilities{}, ValidationContext{});
    BOOST_CHECK(std::any_of(result.issues.begin(), result.issues.end(),
                            [](const ValidationIssue& issue) {
                                return issue.message.contains(QStringLiteral("not installed"));
                            }));
}

BOOST_AUTO_TEST_CASE(an_installed_font_raises_no_substitution_warning)
{
    Document doc = makeDocument();
    LayerTreeNode* node = addToDocument(doc,
        makeTextNode(doc, sansText(QStringLiteral("HAZOR"), 64.0f)));
    addOperation(doc, OperationProcess::Cut, OperationMode::Line, node->id);

    const cam::Toolpath toolpath = planOf(doc);
    BOOST_CHECK(toolpath.substitutedFontObjects.empty());

    const ValidationResult result = JobValidator::validate(
        toolpath, MachineProfile{}, ControllerCapabilities{}, ValidationContext{});
    BOOST_CHECK(std::none_of(result.issues.begin(), result.issues.end(),
                             [](const ValidationIssue& issue) {
                                 return issue.message.contains(QStringLiteral("not installed"));
                             }));
}

// ═══════════════════════════════════════════════════════════════════════
// Convert to Path (§7) — the geometry half; see the SCOPE note at the top
// ═══════════════════════════════════════════════════════════════════════

BOOST_AUTO_TEST_CASE(convert_to_path_changes_no_segment_of_the_job)
{
    // The claim §7 ends on: converting explicitly must not alter the CAM
    // result. It holds because the conversion emits the SAME derived geometry
    // the resolve reads — so this compares the two work-space paths directly.
    Document doc = makeDocument();
    LayerTreeNode* node = addToDocument(doc,
        makeTextNode(doc, sansText(QStringLiteral("HAZOR"), 64.0f)));
    addOperation(doc, OperationProcess::Cut, OperationMode::Line, node->id);

    const cam::JobSnapshot snapshot = cam::resolveJobSnapshot(doc);
    BOOST_REQUIRE_EQUAL(snapshot.operations[0].objects.size(), 1u);
    const geometry::Path& cutAsText = snapshot.operations[0].objects[0].path;

    // What ImageController::convertTextNodeToPaths hands replaceVectorNodes:
    // the derived outlines mapped into canvas NDC.
    const Layer::TextVectorCache* derived = textgeom::derivedOf(*node);
    BOOST_REQUIRE(derived != nullptr);
    BOOST_REQUIRE(derived->shape != nullptr);
    const VectorPath converted = pathops::transformed(derived->shape->path,
                                                       textgeom::localToNdc(*node));

    // The same path, through the same resolve arithmetic a converted shape
    // node would take: identical command for command, point for point.
    const geometry::Path cutAsPaths = geometry::flattenCurves(
        geometry::convertVectorPath(converted, QTransform(), doc.size, doc.resolutionDpi), 50);
    BOOST_REQUIRE_EQUAL(cutAsPaths.commands().size(), cutAsText.commands().size());
    for (std::size_t i = 0; i < cutAsText.commands().size(); ++i) {
        BOOST_CHECK(cutAsPaths.commands()[i].type == cutAsText.commands()[i].type);
        BOOST_CHECK_EQUAL(cutAsPaths.commands()[i].point.x, cutAsText.commands()[i].point.x);
        BOOST_CHECK_EQUAL(cutAsPaths.commands()[i].point.y, cutAsText.commands()[i].point.y);
    }

    // Holes travel with their letters: the roles derived from the converted
    // part are the roles the text itself resolved with.
    BOOST_CHECK_EQUAL(holeCount(rolesOf(doc, converted)),
                      holeCount(snapshot.operations[0].objects[0].contourRoles));

    // Every contour the conversion emits is closed, single-subpath, editable
    // geometry — not a flattened trace: the curves survive the round trip.
    const auto contours = pathops::breakApart(converted);
    BOOST_CHECK_GE(contours.size(), 5u);
    for (const VectorPath& contour : contours) {
        BOOST_CHECK(pathops::hasClosedSubpath(contour));
        BOOST_CHECK_EQUAL(subpathCount(contour), 1u);
    }
    BOOST_CHECK(std::any_of(contours.begin(), contours.end(), hasCurves));
}
