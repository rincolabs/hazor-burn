#pragma once

#include "cam/JobSnapshot.hpp"
#include "cam/Toolpath.hpp"
#include "cam/planning/OverlapRemove.hpp"
#include "cam/planning/Placement.hpp"
#include "geometry/PointUm.hpp"
#include "machine/profile/MachineProfile.hpp"

#include <atomic>

namespace machine {

// WHERE THE JOB GOES, resolved from session facts (feat-audid-origin.md
// §1-3). MachineController is the only thing that knows the user origin and
// the head's last reported position, so it resolves one of these and hands it
// to every consumer of the plan -- the burn, the preview, framing -- rather
// than each of them asking the session again and getting a different answer.
//
// Everything is WORK space: the frame the canvas, the toolpath and
// MachineView::toDevice() share. The origin corner, flips, swap and margin
// are applied later, once, by the compiler and inverted once by whatever
// reads the machine back -- a placement never has to know about them.
struct JobPlacement {
    StartFrom startFrom = StartFrom::AbsoluteCoords;
    cam::JobOrigin jobOrigin = cam::JobOrigin::TopLeft;
    // Where cam::jobOriginPoint(bounds, jobOrigin) is put. Ignored for
    // AbsoluteCoords, where the design is cut where it is drawn.
    geometry::PointUm reference;
    // Where the head is before the first move: what travel sequencing
    // starts from and where a simulated run begins. The last reported
    // position when there is one, else the best assumption the mode allows.
    geometry::PointUm headStart;
    // `reference` is a fallback rather than a fact -- User Origin with no
    // origin set, or Current Position with no position reported -- so the
    // job is placed somewhere plausible and the validator/preview say so.
    bool referenceAssumed = false;
    // True when `headStart` came from a live position reported by the
    // controller (MachineController::lastPosition()), false when it fell back
    // to the origin corner or user origin.
    bool headPositionKnown = false;
};

// The shift placing `bounds` according to `placement`: zero for
// AbsoluteCoords, reference - anchor otherwise.
geometry::PointUm placementDelta(const geometry::RectUm& bounds, const JobPlacement& placement);

// Stages 3-4 for one resolved snapshot, in the one order every consumer must
// share: generate, PLACE, inner-first, remove shared edges, sequence from
// `placement.headStart`, estimate. MachineController::plan() and
// SimulationBuilder both call this -- it used to be two copies of the same
// three calls, and the placement step would have been a third place for them
// to drift.
//
// `overlapRemoval` is a user setting rather than a machine property, so it
// arrives as an argument like the placement does: both are facts about THIS
// run that neither the snapshot nor the profile can answer. It defaults to a
// default-constructed one, which is DISABLED -- a caller that does not know
// about the cut planner's options gets the job exactly as generated, every
// line burned as many times as the document asks.
//
// `cancel`, when given, is polled between stages AND inside generation
// (cam::buildToolpath, per operation and per object); a cancelled call returns
// whatever it had, which the caller must not use. `appliedDelta`, when
// given, receives the shift the placement step applied, which is what lets
// a caller move the plan to a new reference later without rebuilding it.
cam::Toolpath planJob(const cam::JobSnapshot& snapshot, const MachineProfile& profile,
                      const JobPlacement& placement,
                      const cam::OverlapRemovalSettings& overlapRemoval = {},
                      const std::atomic<bool>* cancel = nullptr,
                      geometry::PointUm* appliedDelta = nullptr);

} // namespace machine
