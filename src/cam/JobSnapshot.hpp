#pragma once

#include "core/RasterProcessData.hpp"
#include "geometry/ContourRole.hpp"
#include "geometry/Path.hpp"
#include "geometry/RectUm.hpp"
#include "operations/Operation.hpp"
#include <cstdint>
#include <optional>
#include <vector>

#include <QSize>

class Document;
class LayerTreeNode;

// Stage 1 — Resolve (CAM-ARCHITECTURE.md §C.6): dereferences ObjectRefs
// against the live Document and copies out exactly what planning needs,
// already in work-space micron (MeerK40t's copy_with_reified_tree, §B.10 —
// the document itself is never mutated and never read again once this
// exists). Stage 2's canvas/px -> work-space µm Normalize is folded in
// here rather than kept as a separate pass: PathConvert needs the live
// node's accumulated transform, which is only available while the
// Document is still reachable, i.e. in this same stage.
//
// Must run on the UI thread (Document access requires it, §C.9); the
// snapshot it produces is then safe to hand to AsyncJobSystem's pool for
// everything downstream.
namespace cam {

// A raster/image operation's object, resolved to a plain grayscale buffer
// placed in work space (§F phase 2) -- the UI/Document boundary-crossing
// payload cam_lib's own raster stages (Dither, RasterScan) never see
// directly (they take cam::GraySource/DitheredRaster instead, §C.1's "CAM
// never sees QImage"). Luminance convention: 0 = black, 255 = white,
// ordinary image bytes -- the burn-intensity inversion happens inside
// Dither.cpp, not here.
//
// The GRID is axis-aligned: `originUm` + `stepXUm`/`stepYUm` describe a
// rectangle -- the bounding box of the node's four corners mapped through
// accumulatedTransform() -- because RasterSeg's own scan is axis-aligned by
// construction and no field here carries an angle. What the node does INSIDE
// that box (rotate, shear, mirror) is carried by the pixels instead: they are
// warped onto the grid, and every grid pixel the placed quad does not cover is
// WHITE, the luminance that does not burn. So a rotated or skewed image burns
// rotated or skewed, at the cost of scanning its bounding box -- and the blank
// runs that costs are exactly what RasterScan already skips.
//
// The buffer is RESAMPLED to the operation's own raster DPI
// (feat-image-raster-flow.md B2): one pixel per scan step, so stepXUm/
// stepYUm are 25.4mm/dpi and the Line Interval the user edits on the card
// is the spacing the head actually runs. It used to be the source file's
// native resolution, which meant a photo's pixel grid -- not the operation
// -- decided the line spacing.
//
// The pixels are the layer's EFFECTED image (B1), so the adjustment layers
// the canvas shows are the ones the laser burns. That is also why the
// placement comes from effectedBounds() rather than the raw NDC quad: an
// effect can pad the image, and placing padded pixels by unpadded bounds
// burns the picture offset and over-sized.
//
// Transparency is composited over WHITE first, because white is the luminance
// that does not burn. Qt turns a transparent pixel into grey 0 -- black, i.e.
// FULL power -- so without that step a logo PNG's background, an erased hole
// and the padding an effect adds all burned solid.
struct JobObjectRaster {
    std::vector<std::uint8_t> gray; // row-major, width*height, 0=black..255=white
    int width = 0;
    int height = 0;
    geometry::PointUm originUm;     // work-space µm position of pixel (0,0)'s top-left corner
    units::Micron stepXUm = 0;      // µm per raster pixel column (one scan step)
    units::Micron stepYUm = 0;      // µm per raster pixel row (one scan line)
};

struct JobObjectSnapshot {
    ObjectId sourceObject = kInvalidObjectId;
    // Already flattened (no QuadTo/CubicTo survive stage 1, §C.6) and in
    // work-space micron. Empty for a raster/image operation's object --
    // see `raster` below instead.
    geometry::Path path;
    // The source shape's WHOLE-path authored closure flag
    // (ShapeTypes::VectorPath::closed). One flag cannot describe a compound
    // path, so ToolpathBuilder uses it only for geometry that carries no
    // ClosePath command anywhere; per-subpath closure comes from
    // geometry::Path::SubpathRange::closed.
    bool closed = false;
    // One role per SUBPATH of `path`, in subpath order, or empty when the
    // object carries no contour-role information (every subpath then reads as
    // Outer, which is what a plain single-contour object means anyway).
    //
    // This is the one thing kerf cannot derive for itself by the time it
    // runs: the correct compensation is opposite for an outline and a hole,
    // and once a hole has been assigned to its own operation there is no
    // outline left in that operation to be inside of. So the answer travels
    // with the object, from whichever source knows it -- a CompoundPath
    // group's children carry it on the node, a single compound object has it
    // derived from its own geometry at resolve time. See
    // geometry/ContourRole.hpp.
    std::vector<geometry::ContourRole> contourRoles;
    // Set only for legacy Raster/Image objects (§F phase 2); `path`
    // is empty in that case, and vice versa -- never both.
    std::optional<JobObjectRaster> raster;
    // The object's OWN Raster Processing (feat-image-raster-flow.md D1),
    // resolved here because stage 1 is the only stage that still sees the
    // node. Defaults for an image that was never prepared, so an untouched
    // import still burns.
    RasterProcessData rasterProcess;
    // This object is TEXT whose font family is not installed, so `path`
    // holds the outlines of a SUBSTITUTE face rather than the ones the
    // document was authored with (feat-font-to-cam.md §9). Carried through
    // to Toolpath::substitutedFontObjects, where JobValidator turns it into
    // the warning that has to arrive before the job does: a file that cuts
    // on Linux and silently cuts different letters on Windows is the one
    // failure mode a portable document format must not have.
    bool fontSubstituted = false;
};

struct JobOperationSnapshot {
    OperationId sourceOperation = kInvalidOperationId;
    // Both axes, because both are read downstream and for different
    // reasons: ToolpathBuilder picks a generator from the MODE, and kerf
    // compensation is a Cut PROCESS concern no mode implies.
    OperationProcess process = OperationProcess::Cut;
    OperationMode mode = OperationMode::Line;
    OperationParams params;
    std::vector<JobObjectSnapshot> objects;
};

struct JobSnapshot {
    std::vector<JobOperationSnapshot> operations;
    // ObjectIds an operation referenced that yielded no geometry at all --
    // an empty/layer-less group, an operation type that does not match the
    // object kind (a Cut on a raster layer), or an id whose object has been
    // deleted. Carried on to Toolpath::unresolvedObjects so validation can
    // warn: dropping these silently meant a job could lose half its artwork
    // and still validate clean.
    std::vector<ObjectId> unresolvedObjects;
    // ObjectIds whose resolved geometry falls outside the clipping work area
    // passed to resolveJobSnapshot(). Excluded from `operations` so downstream
    // CAM stages never generate, compile, simulate or burn them, while letting
    // Preview, Burn and JobValidator alert the user. Deduplicated across
    // operations (one entry per object).
    std::vector<ObjectId> outOfWorkAreaObjects;
};

// The document's canvas/work area in work-space micron: [0, width] x [0, height].
// Takes the larger of the pixel-grid extent and `physicalSizeMm` so an object
// sitting flush against the canvas edge is never falsely excluded by half-pixel
// rounding. Empty when the document has no valid dimensions.
geometry::RectUm documentWorkAreaUm(const Document& doc);

// `flattenToleranceUm` is a backend property in the full design (§C.6 — a
// galvo's `interp`, a GRBL dialect's own default) — phase 1 has exactly one
// backend family and no capability wiring yet, so this takes a plain
// default rather than a MachineProfile/ControllerCapabilities the caller
// does not have to construct.
//
// When `workAreaUm` is provided and non-empty, only objects whose resolved
// bounds sit inside it are kept in `operations`; any assigned object outside
// it is excluded before downstream generation/dithering and recorded in
// `outOfWorkAreaObjects`.
JobSnapshot resolveJobSnapshot(const Document& doc,
                               units::Micron flattenToleranceUm = 50,
                               std::optional<geometry::RectUm> workAreaUm = std::nullopt);

// Who applies the node's rotation/shear/mirror to an image object's pixels.
// Only the canvas' CAM bake wants the second one: it draws the resolved grid
// through the node's own transform, so a warp here would apply that placement
// twice.
enum class RasterPlacement {
    Warped,             // baked into the grid -- what a job burns
    StretchedToBounds,  // left to the caller, grid = the bounding box
};

// One image object resolved exactly as a raster operation of `dpi` will burn
// it: adjustments baked (B1), placed by its effected bounds, warped onto the
// operation's DPI grid (B2).
//
// Public, and taking the document's size/dpi rather than the Document, for the
// Prepare Image dialog: it previews through THIS function on a COW node
// snapshot off the UI thread, so what the dialog shows is what the job
// generates rather than a second approximation of it (D2). `node` must be a
// snapshot the caller owns (LayerTreeNode::shallowClone) when this runs off
// the UI thread.
JobObjectRaster resolveRasterObject(
    const LayerTreeNode& node, QSize docPx, double docDpi, double dpi,
    RasterPlacement placement = RasterPlacement::Warped);

// The work-space rectangle resolveRasterObject() will place that object's
// pixels in -- the axis-aligned bbox of its effected bounds, with the same
// scope notes -- WITHOUT resolving or converting a single pixel.
//
// Public for the canvas' CAM bake (renderer/CamRasterBake.cpp): the number of
// pixels an operation's DPI grid comes to is this rectangle's physical size
// times that DPI, and the bake has to know it before it pays for one.
geometry::RectUm rasterObjectWorkBounds(const LayerTreeNode& node, QSize docPx,
                                        double docDpi);

} // namespace cam
