#pragma once

#include "geometry/Path.hpp"
#include "geometry/PointUm.hpp"
#include "operations/OperationParams.hpp"

#include <vector>

// The treatments a Line-mode pass applies to ONE closed-or-open contour
// before it becomes LineSegs: cut direction, overcut and perforation
// (CAM-ARCHITECTURE.md §B.7's ContourGen, the stage OperationParams.hpp
// named as the home for `cutDirection` when that field was removed for
// having nowhere to be honoured).
//
// Why these three live together rather than inside ToolpathBuilder's walk:
// each one needs the WHOLE polyline before it can decide anything. Cut
// direction needs the signed area, overcut needs to re-walk the start after
// reaching the end, and perforation needs cumulative arc length. The builder
// used to emit a LineSeg per command as it walked the path, which can express
// none of them.
//
// Kerf is NOT here. It runs before this, on the Path, because Clipper2 works
// on closed regions and not on a point list (geometry::offsetContours), and
// the result is just another contour for this stage to treat.
namespace cam {

// One continuous stretch of cutting, as the points to cut through in order.
// An unperforated contour is a single run; a perforated one is one run per
// cut span, and the gaps between them are where no segment is emitted at all.
using ContourRun = std::vector<geometry::PointUm>;

// What to do to a contour, resolved from OperationParams into work-space µm
// so this header does not have to know about millimetres.
struct ContourOptions {
    bool closed = false;
    CutDirection direction = CutDirection::Auto;
    units::Micron overcutUm = 0;
    bool perforation = false;
    units::Micron perforationCutUm = 0;
    units::Micron perforationSkipUm = 0;
};

// Resolves the µm-denominated options from an operation's parameters. The one
// place the mm -> µm conversion for these fields happens, so the builder and
// the tests cannot disagree about it.
ContourOptions contourOptionsFrom(const OperationParams& params, bool closed);

// Does this contour need any treatment at all? False means the caller may
// emit the path's own points directly -- which is what every existing job
// does, since all three fields default to off.
bool contourOptionsAreIdentity(const ContourOptions& options);

// ONE subpath's polyline, in path order, flattened. QuadTo/CubicTo are
// unreachable: resolveJobSnapshot() flattens before a Path reaches the
// generate stage (§C.6).
//
// `closed` appends the closing edge's endpoint -- a source path states
// closure with a ClosePath marker rather than by repeating its first point
// (ShapePresetFactory::createRectangle is MoveTo + 3 LineTo + ClosePath), so
// without it a rectangle comes out as three sides. Skipped when the path
// already ends where it started, so no zero-length duplicate appears.
std::vector<geometry::PointUm> contourPoints(const geometry::Path& path,
                                             const geometry::Path::SubpathRange& range,
                                             bool closed);

// Doubled shoelace area. Positive means CLOCKWISE AS DRAWN ON THE CANVAS:
// work space has y growing DOWNWARD (geometry::RectUm keeps top < bottom),
// which inverts the sign of the usual y-up convention. Stated here because
// every reader of a winding sign has to agree about it, and the answer is
// not the textbook one.
double doubleSignedArea(const std::vector<geometry::PointUm>& pts);

// Applies direction, then overcut, then perforation, and returns what should
// actually be cut. `pts` is taken by value because all three steps rewrite it.
std::vector<ContourRun> buildContourRuns(std::vector<geometry::PointUm> pts,
                                         const ContourOptions& options);

} // namespace cam
