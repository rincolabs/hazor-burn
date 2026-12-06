#pragma once

#include "core/ShapeTypes.hpp"

#include <QPointF>
#include <QRectF>
#include <QTransform>

#include <vector>

// Duplicate detection for vector geometry: which of a set of objects are
// redundant copies of another object, at the same place, in the same space.
//
// Pure geometry — no Document, no LayerTreeNode, no undo, no deletion. This
// module ANSWERS the question; ImageController::removeDuplicatePaths owns the
// tree surgery, the CAM re-target and the history step. That split is what
// lets the same answer drive three different gestures (the post-import prompt,
// the context-bar button and the Path menu) without any of them re-deriving
// what a duplicate is.
//
// ── Why this is not a boolean operation ─────────────────────────────────────
// Two coincident contours have an Intersection equal to either of them, so it
// is tempting to answer this with pathops::boolean. That would be wrong twice
// over: a boolean resolves AREAS, so it cannot see that two open paths are the
// same path, and it destroys the objects rather than reporting on them. The
// question here is object IDENTITY, which is a question about outlines.
//
// ── What counts as a duplicate ──────────────────────────────────────────────
// Two candidates are duplicates when their flattened outlines COINCIDE in the
// target space within `Tolerance::matchMm`. Deliberately, that is invariant
// under the two ways a well-behaved exporter writes the same contour twice:
//
//   * a different START VERTEX on a closed contour, and
//   * the opposite WINDING DIRECTION.
//
// Both are everyday DXF output (the same loop emitted by two entities), and a
// comparison that missed them would leave most real duplicate geometry on the
// table. Nothing else is normalized away: a copy offset by more than the
// tolerance is a different object, which is the whole point — position is part
// of the identity, so a grid of identical parts is not a pile of duplicates.
//
// What is explicitly NOT detected: an outline and a hand-traced POLYLINE
// APPROXIMATION of it. Those have different vertex counts and are different
// geometry; conflating them would mean choosing which one to keep, and that is
// a simplification decision, not a duplicate one.
namespace pathdedup {

// Precision budget, in document millimetres — the units the material is cut
// in, so the numbers mean something independent of zoom or document DPI.
struct Tolerance {
    // Max deviation of a flattened polyline from the curve it replaces. Same
    // default as pathops::Tolerance for the same reason: well inside the kerf
    // and the positioning accuracy of the machine.
    double flattenMm = 0.005;
    // Points closer than this are the same point. An order of magnitude above
    // flattenMm so that the flattening itself can never be the thing that
    // makes two copies of one curve differ: comparing two independently
    // flattened outlines has to absorb the error budget of BOTH.
    double matchMm = 0.01;
};

// One object that might be a duplicate of another.
//
// `key` is the caller's own handle (typically an index into its node list) and
// carries the KEEPER POLICY with it: within a group of duplicates the LOWEST
// key is the one kept. This module has no opinion on which copy deserves to
// survive — "the visible one", "the topmost one", "the one already assigned to
// an operation" are all document-level questions — so the caller expresses its
// preference by the order it builds this list in.
struct Candidate {
    int key = -1;
    VectorPath path;          // geometry in its own local space
    QTransform localToMm;     // ...and the full transform placing it in mm
};

// One geometry that exists more than once: the copy that stays, and the keys
// of the copies that are redundant.
struct DuplicateGroup {
    int keeper = -1;
    std::vector<int> duplicates;   // never empty; ascending
};

struct Report {
    std::vector<DuplicateGroup> groups;

    // Objects that would be removed — the number the user needs to see before
    // agreeing to anything, which is NOT groups.size().
    int duplicateCount() const
    {
        int n = 0;
        for (const DuplicateGroup& group : groups)
            n += static_cast<int>(group.duplicates.size());
        return n;
    }
    bool isEmpty() const { return groups.empty(); }
};

// Candidates with fewer than this many distinct vertices carry no outline to
// compare and are ignored rather than reported as copies of each other: an
// empty path and a stray single point are import debris, and "delete the
// duplicates" is not the gesture that should clean them up.
constexpr int kMinVertices = 2;

// Groups `candidates` by coinciding geometry. O(n log n) in the candidate
// count for the usual case: candidates are sorted on tolerance-free invariants
// (contour count, vertex count, bounding box) and only ones that agree on all
// of them are compared outline against outline.
Report findDuplicates(const std::vector<Candidate>& candidates,
                      const Tolerance& tol = Tolerance());

} // namespace pathdedup
