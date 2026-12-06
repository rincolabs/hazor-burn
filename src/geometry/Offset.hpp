#pragma once

#include "ContourRole.hpp"
#include "Path.hpp"

#include <vector>

// Kerf compensation (CAM-ARCHITECTURE.md §B.7/§C.1/§F phase 2), backed by
// Clipper2 (Boost Software License 1.0, vendored at
// 3rdparty-src/clipper2/ -- see its own PROVENANCE.md and
// licenses/Clipper2-BSL-1.0.txt). `geometry::PointUm`'s int64 micron
// coordinates map onto Clipper2's native Point64 with zero scaling -- the
// same reasoning §C.4 gives for choosing an integer work-space unit
// applies here too.
namespace geometry {

enum class OffsetDirection { Outward, Inward };

// Offsets every CLOSED subpath of `path` by `offsetUm` in ONE `direction`;
// every OPEN subpath passes through unchanged (CAM-ARCHITECTURE.md §G.5's
// kerf_offset_closed_open: an open path has no inside/outside, so kerf
// compensation does not apply to it). `offsetUm` is the actual distance to
// move the edge -- callers pass `kerfMm`/2 already converted to work-space
// µm, not the full kerf width.
//
// `Outward` GROWS each closed subpath and `Inward` SHRINKS it, whatever way
// the subpath was wound: each one is handed to Clipper2 as a group of its
// own, and for EndType::Polygon Clipper2 normalises a group against its
// lowest path's orientation, so a positive delta always expands. Winding
// therefore does not enter into it -- which also means this is NOT offsetting
// a compound region as one body: an outline and its holes all move the same
// way, so a ring offset `Inward` closes up from both sides.
//
// That uniformity is exactly what kerf cannot have: the correct compensation
// is OPPOSITE for an outline and a hole. Use offsetContours() there.
Path offsetPath(const Path& path, units::Micron offsetUm, OffsetDirection direction);

// Kerf compensation, per CONTOUR (P-19 of the 2026-11 layer/group/path
// study): every closed subpath is moved by `offsetUm` so the FINISHED edge
// lands on the drawn line -- an `Outer` contour GROWS, a `Hole` SHRINKS.
//
// The defect this exists to fix: ToolpathBuilder asked offsetPath() for
// `Outward` on EVERY closed contour of a Cut, and offsetPath grows them all,
// so a hole was moved half a kerf in the WRONG direction. The finished hole
// then came out a whole kerf oversize in radius -- two kerfs in diameter.
// Unconditionally, in every file: the study suspected the error was
// winding-dependent and so present only half the time, and the
// characterisation in tests/unit/test_contour.cpp showed it is worse than
// that, because Clipper2's own orientation normalisation (see offsetPath
// above) makes `Outward` mean "grow" for a reversed hole too.
//
// `roles[i]` applies to `path.subpaths()[i]`; subpaths past the end of
// `roles` (and every subpath when it is empty) use `fallback`, which keeps a
// plain single-contour object behaving exactly as it did. OPEN subpaths pass
// through unchanged whatever their role.
Path offsetContours(const Path& path, units::Micron offsetUm,
                    const std::vector<ContourRole>& roles,
                    ContourRole fallback = ContourRole::Outer);

} // namespace geometry
