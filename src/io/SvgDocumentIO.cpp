#include "SvgDocumentIO.hpp"

#include "core/Document.hpp"
#include "core/LayerTreeNode.hpp"
#include "engine/ShapeRenderer.hpp"
#include "geometry/Units.hpp"
#include "shape/CompoundFill.hpp"
#include "shape/PathOps.hpp"
#include "shape/ShapeNodeGeometry.hpp"
#include "transform/ObjectBounds.hpp"

#include <QSaveFile>
#include <QSet>
#include <QTextStream>
#include <QTransform>

#include <cmath>
#include <functional>

namespace svgio {
namespace {

// Coordinates are millimetres; 4 decimals is 0.1 µm, two orders of magnitude
// finer than any laser's positioning accuracy and short enough to keep the
// file readable.
constexpr int kCoordPrecision = 4;

QString num(double value)
{
    // 'g' drops trailing zeros, so an axis-aligned rectangle exports as
    // "10 20" rather than "10.0000 20.0000".
    QString text = QString::number(value, 'g', kCoordPrecision + 3);
    if (text == QLatin1String("-0"))
        text = QStringLiteral("0");
    return text;
}

QString pointPair(const QPointF& p)
{
    return num(p.x()) + QLatin1Char(' ') + num(p.y());
}

// VectorPath -> SVG path data, curves intact. Quadratics stay quadratics (Q)
// and cubics stay cubics (C): converting one to the other, or flattening
// either, would throw away precision the format is perfectly able to carry.
QString pathData(const VectorPath& path, const QTransform& toMm)
{
    QString data;
    data.reserve(path.commands.size() * 24);
    for (const PathCommand& cmd : path.commands) {
        switch (cmd.type) {
        case PathCommandType::MoveTo:
            data += QLatin1String("M ") + pointPair(toMm.map(cmd.p1)) + QLatin1Char(' ');
            break;
        case PathCommandType::LineTo:
            data += QLatin1String("L ") + pointPair(toMm.map(cmd.p1)) + QLatin1Char(' ');
            break;
        case PathCommandType::QuadTo:
            data += QLatin1String("Q ") + pointPair(toMm.map(cmd.p1))
                  + QLatin1Char(' ') + pointPair(toMm.map(cmd.p2)) + QLatin1Char(' ');
            break;
        case PathCommandType::CubicTo:
            data += QLatin1String("C ") + pointPair(toMm.map(cmd.p1))
                  + QLatin1Char(' ') + pointPair(toMm.map(cmd.p2))
                  + QLatin1Char(' ') + pointPair(toMm.map(cmd.p3)) + QLatin1Char(' ');
            break;
        case PathCommandType::ClosePath:
            data += QLatin1String("Z ");
            break;
        }
    }
    return data.trimmed();
}

QString escapeAttribute(const QString& text)
{
    QString out = text;
    out.replace(QLatin1Char('&'), QLatin1String("&amp;"));
    out.replace(QLatin1Char('<'), QLatin1String("&lt;"));
    out.replace(QLatin1Char('>'), QLatin1String("&gt;"));
    out.replace(QLatin1Char('"'), QLatin1String("&quot;"));
    return out;
}

QString colorAttribute(const QColor& color)
{
    return color.name(QColor::HexRgb);
}

QString indentFor(int depth)
{
    return QString(depth * 2, QLatin1Char(' '));
}

struct ExportContext {
    const Document* doc = nullptr;
    QTransform ndcToMm;
    QString out;
    int emitted = 0;
    QSet<QString> usedIds;
};

// An SVG id is an XML name: no spaces, no leading digit, unique in the file.
// Layer names are free text ("Path 1", "Caixa 20mm"), so emitting one as an id
// produces a document some parsers reject outright. The readable name travels
// in inkscape:label instead — which is the attribute the importer reads back
// first, so a round trip keeps the name verbatim — and the id is a sanitized,
// de-duplicated derivative whose only job is to be valid.
QString uniqueId(ExportContext& ctx, const QString& name)
{
    QString base;
    for (const QChar c : name) {
        base += (c.isLetterOrNumber() || c == QLatin1Char('-') || c == QLatin1Char('_'))
            ? c : QLatin1Char('-');
    }
    base = base.trimmed();
    if (base.isEmpty() || !base.at(0).isLetter())
        base.prepend(QLatin1String("n"));

    QString candidate = base;
    for (int suffix = 2; ctx.usedIds.contains(candidate); ++suffix)
        candidate = base + QLatin1Char('-') + QString::number(suffix);
    ctx.usedIds.insert(candidate);
    return candidate;
}

// The name, when the node has one worth carrying.
QString labelAttribute(const QString& name)
{
    return name.isEmpty()
        ? QString()
        : QStringLiteral(" inkscape:label=\"%1\"").arg(escapeAttribute(name));
}

void writeNode(ExportContext& ctx, const LayerTreeNode* node, int depth);

// One shape node's `d`, in millimetres.
QString shapePathDataMm(ExportContext& ctx, const LayerTreeNode* node)
{
    const ShapeData& data = *node->layer->shapeData;
    const QTransform localToNdc = shapegeom::localToNdc(
        *node, data.transform.localToCanvas,
        objbounds::shapeNdcCentre(data),
        node->layer->spriteFootprintPx(), ctx.doc->size);
    return pathData(data.path, localToNdc * ctx.ndcToMm);
}

// `styleNode` carries the paint, `node` the id/label/visibility: for a compound
// part those differ -- the group is the element, its outline the paint.
void writePathElement(ExportContext& ctx, const LayerTreeNode* node,
                      const LayerTreeNode* styleNode, const QString& d, int depth)
{
    const ShapeData& data = *styleNode->layer->shapeData;

    // A stroke width is a length, so it travels by the transform's uniform
    // scale, which is what the determinant gives. Reading m11 instead would
    // report cos(theta) * scale and thin the outline of every rotated object.
    //
    // ndcToMm, NOT localToMm: ShapeStyle::strokeWidth is a canvas-NDC length,
    // painted AFTER localToCanvas (ShapeVectorRenderer strokes an
    // already-mapped path with the width as the pen's logical width), so the
    // placement's own scale is not part of the conversion. Including it scaled
    // the exported width by the object's size — invisible on an imported shape,
    // whose localToCanvas is identity, and wrong for everything drawn with the
    // shape tool, whose localToCanvas carries the drag. It is also what the
    // importer's inverse does (ImageController::importVectorDocument multiplies by
    // the user->NDC scale alone), so a round trip now keeps its hairlines.
    const double strokeMm = data.style.strokeWidth
        * std::sqrt(std::abs(ctx.ndcToMm.determinant()));

    const bool fills = data.style.fillEnabled && pathops::hasClosedSubpath(data.path);
    const bool strokes = data.style.strokeEnabled && strokeMm > 0.0;

    QString attributes;
    attributes += QStringLiteral(" fill=\"%1\"")
        .arg(fills ? colorAttribute(data.style.fillColor) : QStringLiteral("none"));
    // Qt keeps a paint's transparency in its colour's alpha; SVG keeps it in a
    // separate *-opacity property, and the importer reads it back from there.
    if (fills && data.style.fillColor.alpha() < 255) {
        attributes += QStringLiteral(" fill-opacity=\"%1\"")
            .arg(num(data.style.fillColor.alphaF()));
    }
    if (data.path.fillRule == Qt::OddEvenFill)
        attributes += QStringLiteral(" fill-rule=\"evenodd\"");
    if (strokes) {
        attributes += QStringLiteral(" stroke=\"%1\" stroke-width=\"%2\"")
            .arg(colorAttribute(data.style.strokeColor), num(strokeMm));
        if (data.style.strokeColor.alpha() < 255) {
            attributes += QStringLiteral(" stroke-opacity=\"%1\"")
                .arg(num(data.style.strokeColor.alphaF()));
        }
    }
    if (!node->visible)
        attributes += QStringLiteral(" display=\"none\"");

    ctx.out += indentFor(depth)
        + QStringLiteral("<path id=\"%1\"%2%3 d=\"%4\"/>\n")
              .arg(uniqueId(ctx, node->name), labelAttribute(node->name),
                   attributes, d);
    ++ctx.emitted;
}

void writeShape(ExportContext& ctx, const LayerTreeNode* node, int depth)
{
    const QString d = shapePathDataMm(ctx, node);
    if (!d.isEmpty())
        writePathElement(ctx, node, node, d, depth);
}

// A compound part exports as the single <path> it was imported as: one `d` over
// every contour, with the part's paint, so it re-imports as the same part.
void writeCompoundPath(ExportContext& ctx, const LayerTreeNode* node, int depth)
{
    const LayerTreeNode* owner = compoundfill::paintOwner(*node);
    if (!owner) return;

    QString d;
    const std::function<void(const LayerTreeNode*)> collect =
        [&](const LayerTreeNode* parent) {
            for (const auto& child : parent->children) {
                if (!child || !child->visible) continue;
                if (child->type == LayerTreeNode::Type::Group) {
                    collect(child.get());
                    continue;
                }
                if (!child->layer || !child->layer->shapeData) continue;
                d += shapePathDataMm(ctx, child.get());
            }
        };
    collect(node);
    if (!d.isEmpty())
        writePathElement(ctx, node, owner, d, depth);
}

void writeGroup(ExportContext& ctx, const LayerTreeNode* node, int depth)
{
    // Does this group hold anything exportable? An empty <g> is noise, and a
    // group of raster layers exports as nothing at all.
    const std::function<bool(const LayerTreeNode*)> hasVector =
        [&](const LayerTreeNode* n) -> bool {
            if (!n) return false;
            if (n->type == LayerTreeNode::Type::Layer)
                return n->layer && n->layer->shapeData;
            for (const auto& child : n->children) {
                if (hasVector(child.get())) return true;
            }
            return false;
        };
    if (!hasVector(node))
        return;

    // Children's coordinates are already absolute (writeShape bakes the full
    // accumulated placement), so the <g> carries structure and presentation,
    // never a second copy of the transform — emitting both would apply the
    // group's transform twice on reimport.
    QString attributes;
    // A Layer container is Inkscape's groupmode="layer", so say so: that is
    // what makes the organization survive a round trip through Inkscape
    // instead of coming back as a plain group. Inkscape also wants a layer
    // to be visible-by-default via style, but display="none" below says the
    // same thing and is what this exporter already speaks.
    if (node->isSelectionTransparent())
        attributes += QStringLiteral(" inkscape:groupmode=\"layer\"");
    if (!node->visible)
        attributes += QStringLiteral(" display=\"none\"");

    ctx.out += indentFor(depth)
        + QStringLiteral("<g id=\"%1\"%2%3>\n")
              .arg(uniqueId(ctx, node->name), labelAttribute(node->name),
                   attributes);
    // Reversed for the same reason the roots are (see buildSvg): a Group's
    // children are stored topmost-first and composited last-to-first, so
    // writing them in storage order would invert the stacking inside every
    // group on reimport.
    for (auto it = node->children.rbegin(); it != node->children.rend(); ++it)
        writeNode(ctx, it->get(), depth + 1);
    ctx.out += indentFor(depth) + QStringLiteral("</g>\n");
}

void writeNode(ExportContext& ctx, const LayerTreeNode* node, int depth)
{
    if (!node) return;
    if (node->type == LayerTreeNode::Type::Group) {
        if (node->isCompoundPath())
            writeCompoundPath(ctx, node, depth);
        else
            writeGroup(ctx, node, depth);
        return;
    }
    if (node->type == LayerTreeNode::Type::Layer
        && node->layer && node->layer->shapeData) {
        writeShape(ctx, node, depth);
    }
    // Raster and Adjustment nodes have no vector geometry to carry.
}

} // namespace

QString buildSvg(const Document& doc)
{
    if (doc.size.isEmpty())
        return {};

    const double dpi = doc.resolutionDpi > 0.0 ? doc.resolutionDpi : 96.0;
    const double wMm = units::pxToMm(doc.size.width(), dpi);
    const double hMm = units::pxToMm(doc.size.height(), dpi);
    if (!(wMm > 0.0) || !(hMm > 0.0))
        return {};

    ExportContext ctx;
    ctx.doc = &doc;
    // Canvas NDC (-1..1, Y-up) -> document millimetres (Y-down).
    ctx.ndcToMm = QTransform(wMm * 0.5, 0.0,
                             0.0, -hMm * 0.5,
                             wMm * 0.5, hMm * 0.5);

    // Nodes are stored topmost-first at every level and composited
    // last-to-first; SVG paints in document order, so the LAST element written
    // is on top. Writing each sibling list in reverse is what makes the
    // exported stacking match what the canvas shows.
    for (auto it = doc.roots.rbegin(); it != doc.roots.rend(); ++it)
        writeNode(ctx, it->get(), 1);

    if (ctx.emitted == 0)
        return {};

    QString svg;
    svg += QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
    svg += QStringLiteral(
        "<svg xmlns=\"http://www.w3.org/2000/svg\"\n"
        "     xmlns:inkscape=\"http://www.inkscape.org/namespaces/inkscape\"\n"
        "     version=\"1.1\"\n"
        "     width=\"%1mm\" height=\"%2mm\" viewBox=\"0 0 %1 %2\">\n")
        .arg(num(wMm), num(hMm));
    svg += ctx.out;
    svg += QStringLiteral("</svg>\n");
    return svg;
}

bool exportDocument(const Document& doc, const QString& filePath,
                    QString* errorMessage)
{
    const QString svg = buildSvg(doc);
    if (svg.isEmpty()) {
        if (errorMessage)
            *errorMessage = QObject::tr("This document contains no vector geometry to export.");
        return false;
    }

    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        if (errorMessage)
            *errorMessage = QObject::tr("Could not write \"%1\".").arg(filePath);
        return false;
    }
    {
        QTextStream stream(&file);
        stream.setEncoding(QStringConverter::Utf8);
        stream << svg;
    }
    if (!file.commit()) {
        if (errorMessage)
            *errorMessage = QObject::tr("Could not write \"%1\".").arg(filePath);
        return false;
    }
    return true;
}

} // namespace svgio
