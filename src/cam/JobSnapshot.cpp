#include "JobSnapshot.hpp"

#include "core/Document.hpp"
#include "core/LayerTreeNode.hpp"
#include "geometry/Contour.hpp"
#include "geometry/Flatten.hpp"
#include "geometry/PathConvert.hpp"
#include "shape/ShapeNodeGeometry.hpp"
#include "text/TextGeometry.hpp"
#include <QPainter>
#include <QTransform>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <memory>

namespace cam {

namespace {

// Centre of a work-space µm rect back in canvas NDC — the inverse of
// PathConvert's ndcToWork, in double throughout (no Micron midpoint, which
// would truncate and could overflow on the sentinel-empty rect).
QPointF umRectCentreToNdc(const geometry::RectUm& r, QSize docPx, double dpi)
{
    const double cxPx = 0.5 * (units::umToPx(r.left, dpi) + units::umToPx(r.right, dpi));
    const double cyPx = 0.5 * (units::umToPx(r.top, dpi) + units::umToPx(r.bottom, dpi));
    return QPointF(cxPx / docPx.width() * 2.0 - 1.0,
                   1.0 - cyPx / docPx.height() * 2.0);
}

geometry::Path convertAndFlatten(const ShapeData& shapeData, const QTransform& localToNdc,
                                 const Document& doc, units::Micron flattenToleranceUm)
{
    return geometry::flattenCurves(
        geometry::convertVectorPath(shapeData.path, localToNdc, doc.size, doc.resolutionDpi),
        flattenToleranceUm);
}

// The four corners of `imageRect` (in the layer's own pixel space) placed in
// work space by the node, plus their bounding box -- ONE mapping, so the
// raster's placement and the warp that fills it cannot disagree.
//
// `baseRect` is the layer's unpadded render rect -- the one its local NDC quad
// [-1,1]² maps to (Layer.hpp) -- so it is what turns pixels into NDC before
// the node's placement is applied. Passing the EFFECTED rect as `imageRect` is
// what keeps a padded effected image placed where its pixels actually are,
// rather than stretched over the unpadded frame.
struct PlacedImageQuad {
    // TopLeft, TopRight, BottomRight, BottomLeft of `imageRect`.
    std::array<geometry::PointUm, 4> corners{};
    geometry::RectUm bounds;
    // False when the node's placement is projective (a quad, not a
    // parallelogram), which the two-basis-vector warp below cannot express.
    bool affine = true;
};

PlacedImageQuad placeImageQuad(const QRectF& imageRect, const QRectF& baseRect,
                               const LayerTreeNode& node, QSize docPx, double docDpi)
{
    const QTransform toCanvasNdc = node.accumulatedTransform();
    const double bw = baseRect.width() > 0.0 ? baseRect.width() : 1.0;
    const double bh = baseRect.height() > 0.0 ? baseRect.height() : 1.0;
    const auto toNdc = [&](double px, double py) {
        return QPointF((px - baseRect.left()) / bw * 2.0 - 1.0,
                       1.0 - (py - baseRect.top()) / bh * 2.0);
    };

    const std::array<QPointF, 4> ndc = {
        toNdc(imageRect.left(), imageRect.top()),
        toNdc(imageRect.right(), imageRect.top()),
        toNdc(imageRect.right(), imageRect.bottom()),
        toNdc(imageRect.left(), imageRect.bottom())};
    PlacedImageQuad placed;
    placed.affine = toCanvasNdc.isAffine();
    for (std::size_t i = 0; i < ndc.size(); ++i) {
        const geometry::PointUm work =
            geometry::ndcToWork(toCanvasNdc.map(ndc[i]), docPx, docDpi);
        placed.corners[i] = work;
        placed.bounds = placed.bounds.united(geometry::RectUm::fromPoints(work, work));
    }
    return placed;
}

// `sourcePx` -> raster-grid pixel for an image the node ROTATES, SHEARS or
// MIRRORS.
//
// The grid is axis-aligned in work space by construction (RasterSeg scans
// rows and columns, and JobObjectRaster has no field for an angle), so a
// rotation or a shear cannot live in the PLACEMENT. It lives in the PIXELS
// instead: the source is warped into the grid and whatever the placed quad
// does not cover is left white, the one luminance that does not burn. Before
// this the image was merely stretched over the quad's bounding box, so every
// transform but a scale or a translate was silently dropped -- the canvas
// drew a skewed photo and the laser burned an upright, over-sized one.
//
// Derived from three of the placed corners rather than by re-composing the
// matrices: the quad is the same one `bounds` was min/max'd from, which is
// what makes an UPRIGHT image land on [0,width]x[0,height] exactly (its
// corners ARE the bounding box) and the warp a no-op.
QTransform sourceToGrid(const PlacedImageQuad& placed, QSize sourcePx,
                        int width, int height)
{
    const double sw = std::max(1, sourcePx.width());
    const double sh = std::max(1, sourcePx.height());
    const units::Micron widthUm = std::max<units::Micron>(
        1, placed.bounds.right - placed.bounds.left);
    const units::Micron heightUm = std::max<units::Micron>(
        1, placed.bounds.bottom - placed.bounds.top);
    // Work µm -> grid pixel. Scaled by the grid's PIXEL COUNT over the
    // bounding box rather than by 1/step, so the quad maps onto the whole
    // grid: step is the box rounded to whole µm (see below), and dividing by
    // it would leave the half-step of that rounding as a white sliver.
    const auto toGrid = [&](const geometry::PointUm& p) {
        return QPointF(static_cast<double>(p.x - placed.bounds.left) * width / widthUm,
                       static_cast<double>(p.y - placed.bounds.top) * height / heightUm);
    };
    const QPointF topLeft = toGrid(placed.corners[0]);
    const QPointF xAxis = toGrid(placed.corners[1]) - topLeft;
    const QPointF yAxis = toGrid(placed.corners[3]) - topLeft;

    QTransform t;
    t.setMatrix(xAxis.x() / sw, xAxis.y() / sw, 0.0,
                yAxis.x() / sh, yAxis.y() / sh, 0.0,
                topLeft.x(), topLeft.y(), 1.0);
    return t;
}

// Close enough to the identity that mapping through it could only blur an
// image that is already the size of its destination. An upright placement
// lands there, but only to within double rounding, and QTransform's own type
// test is exact -- without the snap QPainter would take its bilinear scaling
// path for a 1:1 blit.
bool isNearIdentity(const QTransform& t)
{
    constexpr double kEps = 1e-9;
    return std::abs(t.m11() - 1.0) < kEps && std::abs(t.m22() - 1.0) < kEps
        && std::abs(t.m12()) < kEps && std::abs(t.m21()) < kEps
        && std::abs(t.dx()) < kEps && std::abs(t.dy()) < kEps;
}

// `source` mapped through `toGrid` into a width x height buffer over WHITE.
//
// Alpha is composited over white HERE rather than on the source, for the same
// reason the padding outside the quad is white: Qt converts a transparent
// pixel to Grayscale8 as 0 -- black, i.e. FULL power -- so without it the
// background of a logo PNG, the hole left by an erased region, the padding an
// effect adds and now every grid pixel a rotated quad misses would all burn
// solid. White is the only honest flattening colour in the burn domain: it is
// the one luminance the conversion reads as "leave the material alone". It
// happens AFTER the resample, while the premultiplied alpha is still there to
// make a partially covered edge pixel scale correctly; doing it first would be
// equivalent for solid edges and wrong for soft ones.
//
// Minification is handed to QImage::scaled() first and only the residue
// (rotation, shear, any magnification) to the painter: the painter's smooth
// transform is a bilinear sample, which aliases badly when a photo's pixel
// grid is many times finer than the engraving's, while the scaler box-filters
// it. For an upright image the pre-scale lands exactly on the grid and the
// painter does a plain blit.
QImage warpOntoWhite(const QImage& source, const QTransform& toGrid,
                     int width, int height)
{
    QImage out(width, height, QImage::Format_RGB32);
    if (out.isNull())
        return out;
    out.fill(Qt::white);
    if (source.isNull())
        return out;

    QImage src = source;
    QTransform map = toGrid;
    const double scaleX = std::hypot(map.m11(), map.m12());
    const double scaleY = std::hypot(map.m21(), map.m22());
    if (scaleX < 1.0 || scaleY < 1.0) {
        const int preW = std::max(1, static_cast<int>(
            std::lround(src.width() * std::min(1.0, scaleX))));
        const int preH = std::max(1, static_cast<int>(
            std::lround(src.height() * std::min(1.0, scaleY))));
        if (preW != src.width() || preH != src.height()) {
            src = src.scaled(preW, preH, Qt::IgnoreAspectRatio,
                             Qt::SmoothTransformation);
            QTransform pre;
            pre.scale(static_cast<double>(source.width()) / preW,
                      static_cast<double>(source.height()) / preH);
            map = pre * map;
        }
    }
    if (isNearIdentity(map))
        map = QTransform();

    QPainter painter(&out);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter.setTransform(map);
    painter.drawImage(0, 0, src.convertToFormat(QImage::Format_ARGB32_Premultiplied));
    painter.end();
    return out;
}

} // namespace

// The placement half of resolveRasterObject(), on its own: see the header for
// who else asks and why. The EFFECTED rect is what gets placed (B1) -- an
// effect can pad the image, and placing padded pixels by unpadded bounds puts
// the picture off by the padding.
geometry::RectUm rasterObjectWorkBounds(const LayerTreeNode& node, QSize docPx,
                                        double docDpi)
{
    const QRectF effectedRect = node.effectedImageBounds();
    const QRectF baseRect = node.baseRenderImageBounds();
    return placeImageQuad(effectedRect.isEmpty() ? baseRect : effectedRect,
                          baseRect, node, docPx, docDpi).bounds;
}

// See JobObjectRaster's own comment for the scope notes (axis-aligned GRID,
// effected pixels, operation DPI). `dpi` is the OPERATION's raster DPI, not
// the document's and not the source file's: one output pixel per scan step is
// what makes the Line Interval on the card the spacing the head really runs.
JobObjectRaster resolveRasterObject(const LayerTreeNode& node, QSize docPx,
                                    double docDpi, double dpi,
                                    RasterPlacement placement)
{
    JobObjectRaster payload;
    // B1: the effected image -- the layer's pixels WITH its clipped adjustment
    // layers and effects baked in, the same bake the canvas and the export
    // show. Reading cpuImage here meant the laser ignored every adjustment the
    // user had made, i.e. the preparation edited something that never burned.
    const QImage effected = node.computeEffectedImage();
    if (effected.isNull())
        return payload;

    const QRectF effectedRect = node.effectedImageBounds();
    const QRectF baseRect = node.baseRenderImageBounds();
    const PlacedImageQuad placed =
        placeImageQuad(effectedRect.isEmpty() ? baseRect : effectedRect,
                       baseRect, node, docPx, docDpi);
    const geometry::RectUm bounds = placed.bounds;

    // The step is rounded to whole µm ONCE and the pixel count derived from
    // it, so width*stepXUm stays within half a step of the physical size. The
    // other order (exact step, integer-divided afterwards) accumulates the
    // rounding into a visible scale error.
    const units::Micron stepUm = std::max<units::Micron>(
        1, units::mmToUm(units::kMmPerInch / std::max(1.0, dpi)));
    const units::Micron widthUm = bounds.right - bounds.left;
    const units::Micron heightUm = bounds.bottom - bounds.top;
    const int width = static_cast<int>(std::max<units::Micron>(
        1, (widthUm + stepUm / 2) / stepUm));
    const int height = static_cast<int>(std::max<units::Micron>(
        1, (heightUm + stepUm / 2) / stepUm));

    // Warped: the node's rotation, shear and mirroring go into the PIXELS,
    // because `bounds` + `stepUm` -- all the payload has -- cannot carry them.
    // StretchedToBounds: the caller places the result through the node's own
    // transform (the canvas' CAM bake does), so the image is only resampled
    // onto the grid and warping it here would apply that placement twice.
    const QTransform toGrid =
        (placement == RasterPlacement::Warped && placed.affine)
            ? sourceToGrid(placed, effected.size(), width, height)
            : QTransform::fromScale(
                  static_cast<double>(width) / std::max(1, effected.width()),
                  static_cast<double>(height) / std::max(1, effected.height()));

    const QImage gray = warpOntoWhite(effected, toGrid, width, height)
                            .convertToFormat(QImage::Format_Grayscale8);
    if (gray.isNull())
        return payload;

    payload.width = gray.width();
    payload.height = gray.height();
    payload.gray.resize(static_cast<std::size_t>(payload.width) * static_cast<std::size_t>(payload.height));
    for (int y = 0; y < payload.height; ++y) {
        const uchar* row = gray.constScanLine(y);
        std::copy(row, row + payload.width,
                  payload.gray.begin() + static_cast<std::ptrdiff_t>(y) * payload.width);
    }

    payload.originUm = geometry::PointUm{bounds.left, bounds.top};
    payload.stepXUm = stepUm;
    payload.stepYUm = stepUm;
    return payload;
}

namespace {

// One shape layer's geometry, flattened and placed in work-space micron --
// the whole of what a Cut/Score/Fill/Offset Fill operation reads from a node.
//
// Pulled out of appendResolvedObjects so a CompoundPath group can call it per
// child and merge the results. There is exactly one derivation of a shape's
// placement and this is it; see shapegeom::visualDelta.
struct ShapeGeometry {
    geometry::Path path;
    bool closed = false;
    // The source geometry's OWN fill rule, which decides how contour roles are
    // read (geometry::deriveContourRoles). It travels with the geometry rather
    // than being re-asked of the node, because a text object's rule is the
    // font's (nonzero) and has no shapeData to read it from.
    bool evenOdd = false;
    // Some character run asks for a font family that is not installed, so
    // these outlines are a SUBSTITUTE for what the document was authored with
    // (feat-font-to-cam.md §9).
    bool fontSubstituted = false;
    bool valid = false;
};

// A TEXT object's geometry: the glyph outlines derived from its own layout,
// placed by the node's accumulated transform. The text model is untouched —
// it stays editable, keeps its operations, and is never converted to paths
// just because something cuts it (§2).
ShapeGeometry textGeometryOf(const LayerTreeNode& node, const Document& doc,
                             units::Micron flattenToleranceUm)
{
    ShapeGeometry out;
    const Layer::TextVectorCache* derived = textgeom::derivedOf(node);
    if (!derived || !derived->shape) return out;

    const ShapeData& shape = *derived->shape;
    out.path = geometry::flattenCurves(
        geometry::convertVectorPath(shape.path, textgeom::localToNdc(node),
                                    doc.size, doc.resolutionDpi),
        flattenToleranceUm);
    out.closed = shape.path.closed;
    out.evenOdd = shape.path.fillRule == Qt::OddEvenFill;
    out.fontSubstituted = derived->fontSubstituted();
    out.valid = !out.path.isEmpty();
    return out;
}

ShapeGeometry shapeGeometryOf(const LayerTreeNode& node, const Document& doc,
                              units::Micron flattenToleranceUm)
{
    ShapeGeometry out;
    if (!node.layer) return out;
    if (!node.layer->shapeData)
        return textGeometryOf(node, doc, flattenToleranceUm);

    const ShapeData& shapeData = *node.layer->shapeData;
    const QTransform& localToCanvas = shapeData.transform.localToCanvas;

    // `localToCanvas` places the shape where it was last BAKED. What the user
    // actually sees is that geometry displaced by however far they have
    // moved/scaled/rotated the layer since, and CAM has to agree with it or the
    // laser cuts somewhere other than where the shape is drawn.
    // ShapeVectorRenderer::renderSprite() — the code that draws the shape on
    // screen — uses exactly `localToCanvas * (naturalBase^-1 *
    // accumulatedTransform())`, so that is the formula reproduced here, not an
    // independent one.
    //
    // Neither half of that delta may be dropped:
    //   * a pure MOVE never touches localToCanvas — CanvasView's transform
    //     commit keeps the raster and only writes node.transform
    //     (ImageController::setLayerTransform) — so ignoring node.transform
    //     freezes the toolpath at the old position while the shape walks away
    //     from it;
    //   * a resize/rotate IS folded into localToCanvas
    //     (placement::writeNodePlacement with Mode::Bake), which also resets
    //     node.transform to the new natural base, so composing the raw
    //     accumulated transform on top would apply that placement a second
    //     time.
    // naturalBase^-1 cancels precisely the part of accumulatedTransform() that
    // localToCanvas already carries, which is what makes a single formula
    // correct in both cases.
    geometry::Path restPath =
        convertAndFlatten(shapeData, localToCanvas, doc, flattenToleranceUm);

    // shapegeom::visualDelta() owns the formula (and the fallback for a shape
    // layer with no raster yet, which has no natural base to cancel against);
    // `restPath` is already flattened, so its bounds are the ON-CURVE bounds
    // the natural base is defined against.
    const geometry::RectUm restBounds = restPath.bounds();
    // The sprite's FOOTPRINT, never the raster's own size: a sprite past the
    // caps is rasterized downscaled, and cutting at that factor is exactly the
    // class of "drawn here, cut there" bug this whole formula exists to avoid.
    const QSize footprintPx = node.layer->spriteFootprintPx();
    const QTransform delta =
        (footprintPx.isEmpty() || doc.size.isEmpty() || restBounds.isEmpty())
            ? node.parentAccumulatedTransform()
            : shapegeom::visualDelta(
                  node,
                  umRectCentreToNdc(restBounds, doc.size, doc.resolutionDpi),
                  footprintPx, doc.size);

    // Re-converted rather than transformed in place: flattening has to happen
    // at the FINAL scale, or a shape scaled up after its last bake gets
    // visibly coarse curves.
    out.path = delta.isIdentity()
        ? std::move(restPath)
        : convertAndFlatten(shapeData, localToCanvas * delta, doc, flattenToleranceUm);
    out.closed = shapeData.path.closed;
    out.evenOdd = shapeData.path.fillRule == Qt::OddEvenFill;
    out.valid = true;
    return out;
}

// Appends `source`'s commands to `dest`, preserving subpath boundaries (every
// subpath still begins with its own MoveTo, which is what Path::subpaths()
// reads), so the merged path's subpath ORDER is the concatenation of the
// inputs' -- the property a parallel role vector depends on.
void appendCommands(geometry::Path& dest, const geometry::Path& source)
{
    for (const geometry::PathElement& command : source.commands()) {
        switch (command.type) {
        case geometry::PathElementType::MoveTo:  dest.moveTo(command.point); break;
        case geometry::PathElementType::LineTo:  dest.lineTo(command.point); break;
        case geometry::PathElementType::QuadTo:  dest.quadTo(command.control1, command.point); break;
        case geometry::PathElementType::CubicTo:
            dest.cubicTo(command.control1, command.control2, command.point);
            break;
        case geometry::PathElementType::ClosePath: dest.close(); break;
        }
    }
}

void collectSubtreeIds(const LayerTreeNode& node, std::vector<ObjectId>& out)
{
    if (node.id != kInvalidObjectId) out.push_back(node.id);
    for (const std::unique_ptr<LayerTreeNode>& child : node.children) {
        if (child) collectSubtreeIds(*child, out);
    }
}

// Edge tolerance when deciding whether a resolved object sits inside the
// work area: 50 um (0.05 mm, matching the default curve flatten tolerance) so
// an object flush against the canvas edge is never rejected by curve
// flattening or NDC/pixel rounding, while anything genuinely outside is.
constexpr units::Micron kWorkAreaEdgeToleranceUm = 50;

enum class ResolveOutcome {
    Unresolved,
    Contributed,
    ExcludedOutOfWorkArea,
};

bool isInsideWorkArea(const geometry::RectUm& bounds, const geometry::RectUm& workArea)
{
    if (bounds.isEmpty() || workArea.isEmpty())
        return true;
    return bounds.left >= workArea.left - kWorkAreaEdgeToleranceUm
        && bounds.top >= workArea.top - kWorkAreaEdgeToleranceUm
        && bounds.right <= workArea.right + kWorkAreaEdgeToleranceUm
        && bounds.bottom <= workArea.bottom + kWorkAreaEdgeToleranceUm;
}

void recordOutOfWorkArea(ObjectId id, std::vector<ObjectId>& outOfWorkArea)
{
    if (id == kInvalidObjectId)
        return;
    if (std::find(outOfWorkArea.begin(), outOfWorkArea.end(), id) == outOfWorkArea.end())
        outOfWorkArea.push_back(id);
}

// Merges a CompoundPath group's contour children into ONE object.
//
// This is what keeps a part a part. cam_lib's even-odd unit is the
// JobObjectSnapshot -- generateHatch's own comment says so ("every CLOSED
// subpath of the object contributes its edges to ONE shared even-odd test, so
// a donut-shaped object hatches its ring correctly"), and generateOffsetFill
// and offsetContours are likewise called per object. Emitting one snapshot
// per contour instead would hatch each hole as its own disc and kerf each
// contour with no idea which side the material is on.
//
// The invariant it buys, and the reason a part may exist in two states at all
// (one compound object, or a CompoundPath group -- see
// kCompoundSplitLimit in ImageController_Vector.cpp): separating a part's
// contours and regrouping them does not change a single Toolpath segment,
// because the merged geometry here reproduces exactly the geometry::Path the
// single object produced.
ResolveOutcome appendCompoundPath(const LayerTreeNode& group, const Document& doc,
                                  units::Micron flattenToleranceUm,
                                  const std::optional<geometry::RectUm>& workAreaUm,
                                  std::vector<ObjectId>& seen,
                                  std::vector<JobObjectSnapshot>& out,
                                  std::vector<ObjectId>& outOfWorkArea)
{
    if (group.id != kInvalidObjectId
        && std::find(seen.begin(), seen.end(), group.id) != seen.end()) {
        return std::find(outOfWorkArea.begin(), outOfWorkArea.end(), group.id) != outOfWorkArea.end()
            ? ResolveOutcome::ExcludedOutOfWorkArea
            : ResolveOutcome::Unresolved;
    }

    geometry::Path merged;
    std::vector<geometry::ContourRole> roles;
    bool anyClosed = false;
    bool anySubstituted = false;
    bool contributed = false;

    // Depth-first in child order, so the merged subpath order follows the
    // layer panel. A nested container inside a compound part is not something
    // the editor creates, but walking it costs nothing and dropping it
    // silently would lose geometry.
    const std::function<void(const LayerTreeNode&)> collect =
        [&](const LayerTreeNode& node) {
            for (const std::unique_ptr<LayerTreeNode>& child : node.children) {
                if (!child) continue;
                if (child->type == LayerTreeNode::Type::Group) {
                    collect(*child);
                    continue;
                }
                const ShapeGeometry geometry = shapeGeometryOf(*child, doc,
                                                               flattenToleranceUm);
                if (!geometry.valid || geometry.path.isEmpty()) continue;

                // The child's STORED role, once per subpath it contributes,
                // which is what keeps `roles` indexable against
                // merged.subpaths().
                const std::size_t subpaths = geometry.path.subpaths().size();
                roles.insert(roles.end(), subpaths, child->contourRole);
                appendCommands(merged, geometry.path);
                anyClosed = anyClosed || geometry.closed;
                anySubstituted = anySubstituted || geometry.fontSubstituted;
                contributed = true;
            }
        };
    collect(group);

    if (!contributed) return ResolveOutcome::Unresolved;

    // The group AND every descendant are marked, so a contour that is also
    // referenced by this operation in its own right is not burned twice.
    //
    // The reverse order is not symmetrical and cannot be: if a contour was
    // already emitted on its own EARLIER in this operation, the part is still
    // emitted whole here, because a part's geometry is not decomposable --
    // dropping that contour from the merge would cut a part with one hole
    // missing. Assigning both a part and one of its own contours to the SAME
    // operation has no sensible reading, and is what the Operation Flow is
    // there to make visible.
    collectSubtreeIds(group, seen);

    if (workAreaUm && !workAreaUm->isEmpty() && !isInsideWorkArea(merged.bounds(), *workAreaUm)) {
        recordOutOfWorkArea(group.id, outOfWorkArea);
        return ResolveOutcome::ExcludedOutOfWorkArea;
    }

    JobObjectSnapshot objSnapshot;
    objSnapshot.sourceObject = group.id;
    objSnapshot.path = std::move(merged);
    // The aggregate flag the single compound object would have carried:
    // VectorPath::closed is refreshed from the commands as
    // hasClosedSubpath(), i.e. an OR -- so the OR of the children reproduces
    // it, which the equivalence invariant needs.
    objSnapshot.closed = anyClosed;
    objSnapshot.fontSubstituted = anySubstituted;
    objSnapshot.contourRoles = std::move(roles);
    out.push_back(std::move(objSnapshot));
    return ResolveOutcome::Contributed;
}

// Appends everything `node` contributes to the operation `op`,
// recursing into Group children, and reports whether anything was appended,
// excluded for sitting outside `workAreaUm`, or resolved to nothing at all.
//
// The recursion is the whole point. A Group node carries no `layer` of its
// own, so the old `if (!node || !node->layer) continue;` dropped it and its
// children were never visited -- while the Operations panel went on showing
// "(1 objects)". Assigned next to a loose shape, a group produced a
// NON-EMPTY job that was simply missing the grouped artwork, and validation
// had nothing to complain about. `Unresolved` here is what becomes
// JobSnapshot::unresolvedObjects, i.e. the warning that used to be silence.
//
// Assignment no longer stores a grouper's id at all -- it writes the paths
// inside it (objops::isOperationTarget in core/ObjectOperationIndex.hpp), so
// the toolpath and the Layers panel cannot disagree about who is a member.
// This stays the resolution of a CompoundPath part, and of a container named
// by a file written before that rule.
//
// `seen` de-duplicates within one operation: recursion makes "a group AND
// one of its children are both selected" an easy accident in the layer
// panel, and that must not burn the child twice.
ResolveOutcome appendResolvedObjects(const LayerTreeNode& node, const Operation& op,
                                     const Document& doc, units::Micron flattenToleranceUm,
                                     const std::optional<geometry::RectUm>& workAreaUm,
                                     std::vector<ObjectId>& seen,
                                     std::vector<JobObjectSnapshot>& out,
                                     std::vector<ObjectId>& outOfWorkArea)
{
    if (node.type == LayerTreeNode::Type::Group) {
        // A compound part resolves to ONE object, not one per contour --
        // except for an Image Raster operation, which reads pixels and has no
        // use for merged vector geometry, so there it stays a plain
        // container.
        if (node.isCompoundPath() && op.mode != OperationMode::ImageRaster) {
            return appendCompoundPath(node, doc, flattenToleranceUm, workAreaUm,
                                      seen, out, outOfWorkArea);
        }

        bool anyContributed = false;
        bool anyExcluded = false;
        for (const std::unique_ptr<LayerTreeNode>& child : node.children) {
            if (!child) continue;
            const ResolveOutcome childOutcome = appendResolvedObjects(
                *child, op, doc, flattenToleranceUm, workAreaUm, seen, out, outOfWorkArea);
            if (childOutcome == ResolveOutcome::Contributed)
                anyContributed = true;
            else if (childOutcome == ResolveOutcome::ExcludedOutOfWorkArea)
                anyExcluded = true;
        }
        if (anyContributed) return ResolveOutcome::Contributed;
        if (anyExcluded) return ResolveOutcome::ExcludedOutOfWorkArea;
        return ResolveOutcome::Unresolved;
    }
    // Adjustment/Effect nodes have no geometry of any kind to read.
    if (!node.layer) return ResolveOutcome::Unresolved;
    if (node.id != kInvalidObjectId) {
        if (std::find(seen.begin(), seen.end(), node.id) != seen.end()) {
            return std::find(outOfWorkArea.begin(), outOfWorkArea.end(), node.id) != outOfWorkArea.end()
                ? ResolveOutcome::ExcludedOutOfWorkArea
                : ResolveOutcome::Unresolved;
        }
        seen.push_back(node.id);
    }

    // Image Raster operations (§F phase 2) read the layer's own pixels
    // directly -- no shapeData/VectorPath involved at all, so this branches
    // before the vector-only path below rather than falling into its
    // shapeData check.
    if (op.mode == OperationMode::ImageRaster) {
        if (node.layer->cpuImage.isNull()) return ResolveOutcome::Unresolved;
        // Check bounds before resolveRasterObject() so an off-canvas image
        // pays for neither computeEffectedImage() nor DPI resampling.
        if (workAreaUm && !workAreaUm->isEmpty()) {
            const geometry::RectUm bounds =
                rasterObjectWorkBounds(node, doc.size, doc.resolutionDpi);
            if (!isInsideWorkArea(bounds, *workAreaUm)) {
                recordOutOfWorkArea(node.id, outOfWorkArea);
                return ResolveOutcome::ExcludedOutOfWorkArea;
            }
        }
        JobObjectSnapshot objSnapshot;
        objSnapshot.sourceObject = node.id;
        objSnapshot.raster = resolveRasterObject(node, doc.size, doc.resolutionDpi,
                                                 op.params.dpi);
        if (!objSnapshot.raster->gray.empty() && node.rasterProcess)
            objSnapshot.rasterProcess = *node.rasterProcess;
        if (objSnapshot.raster->gray.empty()) return ResolveOutcome::Unresolved;
        out.push_back(std::move(objSnapshot));
        return ResolveOutcome::Contributed;
    }

    // Vector generation: a shape layer reads its own VectorPath, a text layer
    // the glyph outlines derived from its layout (§3). A layer with neither
    // has nothing for a Cut/Score/Fill/Offset Fill operation to read.
    if (!node.layer->shapeData && !node.layer->textData) return ResolveOutcome::Unresolved;

    const ShapeGeometry geometry = shapeGeometryOf(node, doc, flattenToleranceUm);
    if (!geometry.valid) return ResolveOutcome::Unresolved;

    if (workAreaUm && !workAreaUm->isEmpty() && !geometry.path.isEmpty()
        && !isInsideWorkArea(geometry.path.bounds(), *workAreaUm)) {
        recordOutOfWorkArea(node.id, outOfWorkArea);
        return ResolveOutcome::ExcludedOutOfWorkArea;
    }

    JobObjectSnapshot objSnapshot;
    objSnapshot.sourceObject = node.id;
    objSnapshot.path = geometry.path;
    objSnapshot.closed = geometry.closed;
    objSnapshot.fontSubstituted = geometry.fontSubstituted;

    // Where this object's contour roles come from, and why the two cases
    // cannot be collapsed:
    //
    //   * a CONTOUR of a compound part, referenced on its own, takes the
    //     STORED role. This is the case the whole contour feature exists for
    //     -- the holes in one operation, the outline in another -- and it is
    //     precisely when the role is no longer derivable: there is no outline
    //     in this operation for the hole to be inside of.
    //   * anything else derives from its own geometry. A single compound
    //     object (a part whose contours were never separated, or one over
    //     kCompoundSplitLimit) gets exactly the roles its CompoundPath group
    //     form would have carried, which is what makes the two forms cut
    //     identically.
    if (node.isCompoundContour()) {
        objSnapshot.contourRoles.assign(objSnapshot.path.subpaths().size(),
                                        node.contourRole);
    } else {
        objSnapshot.contourRoles = geometry::deriveContourRoles(
            objSnapshot.path, geometry.evenOdd);
    }

    out.push_back(std::move(objSnapshot));
    return ResolveOutcome::Contributed;
}

} // namespace

geometry::RectUm documentWorkAreaUm(const Document& doc)
{
    units::Micron widthUm = 0;
    units::Micron heightUm = 0;
    if (!doc.size.isEmpty() && doc.resolutionDpi > 0.0) {
        widthUm = units::pxToUm(doc.size.width(), doc.resolutionDpi);
        heightUm = units::pxToUm(doc.size.height(), doc.resolutionDpi);
    }
    if (!doc.physicalSizeMm.isEmpty()) {
        widthUm = std::max(widthUm, units::mmToUm(doc.physicalSizeMm.width()));
        heightUm = std::max(heightUm, units::mmToUm(doc.physicalSizeMm.height()));
    }
    if (widthUm <= 0 || heightUm <= 0)
        return {};
    return geometry::RectUm{0, 0, widthUm, heightUm};
}

JobSnapshot resolveJobSnapshot(const Document& doc, units::Micron flattenToleranceUm,
                               std::optional<geometry::RectUm> workAreaUm)
{
    JobSnapshot snapshot;
    snapshot.operations.reserve(doc.operations.size());

    for (const Operation& op : doc.operations) {
        if (!op.enabled)
            continue;

        JobOperationSnapshot opSnapshot;
        opSnapshot.sourceOperation = op.id;
        opSnapshot.process = op.process;
        opSnapshot.mode = op.mode;
        opSnapshot.params = op.params;

        // De-duplicated per operation, not per job: the same object may
        // legitimately belong to more than one operation (§C.5).
        std::vector<ObjectId> seen;
        for (const ObjectRef& ref : op.objects) {
            const LayerTreeNode* node = doc.nodeById(ref.id);
            const ResolveOutcome outcome = node
                ? appendResolvedObjects(*node, op, doc, flattenToleranceUm, workAreaUm,
                                        seen, opSnapshot.objects, snapshot.outOfWorkAreaObjects)
                : ResolveOutcome::Unresolved;
            if (outcome == ResolveOutcome::Unresolved)
                snapshot.unresolvedObjects.push_back(ref.id);
        }

        snapshot.operations.push_back(std::move(opSnapshot));
    }

    return snapshot;
}

} // namespace cam
