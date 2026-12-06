#pragma once

#include "geometry/PointUm.hpp"
#include "geometry/RectUm.hpp"
#include <array>

// The machine coordinate abstraction (CAM-ARCHITECTURE.md §C.4, ported from
// MeerK40t's View — §B.9). Maps work-space micrometres (isotropic, top-left
// origin, X right / Y down — the same convention Document pixels already
// use) to device-native micrometres (whatever corner the hardware calls
// home, in whatever axis directions it happens to be wired).
//
// Implemented as a corner-quad permutation, never as matrix algebra — the
// doc is explicit about why: a sign bug in a permutation is a wrong corner
// picked (caught instantly by machine_view_orientation); a sign bug in a
// matrix is invisible until something is cut upside down.
namespace machine {

// Which corner of the work area the device considers its origin/home,
// named in the frame the user actually points at: the CANVAS. TopLeft is
// work-space (0,0) — the document's top-left pixel, where the canvas draws
// the origin marker — and BottomRight is (bedWidth, bedHeight). Every
// user-visible label (the Add Machine wizard's picker, the review summary)
// says the same four words, so the name here cannot drift from what was
// clicked.
//
// Deliberately NOT named Front/Back: the enum used to call the Y=0 edge
// "Front", which is the opposite of how both a machinist and this app's own
// top-view drawing read it (the edge nearest the operator is at the BOTTOM
// of the canvas). The persisted integers are unchanged — TopLeft is still 0,
// TopRight 1, BottomLeft 2, BottomRight 3 — so the order below must stay as
// it is (MachineStore writes the raw value).
//
// TopLeft means "the device's home corner coincides with work-space (0,0)
// with no implied axis flip". The other three corners each imply one or both
// axis flips, folded (XORed) with the independent flipX/flipY knobs below
// rather than replacing them, because real firmware exposes both as separate
// settings (GRBL's $23 homing-direction mask is independent of $3's
// step-direction invert mask).
//
// BottomLeft, not TopLeft, is MachineHardware's default: see the comment
// there for the physical reason.
enum class OriginCorner { TopLeft, TopRight, BottomLeft, BottomRight };

class MachineView {
public:
    // Work area size, in work-space micron, BEFORE swapXY/flip/origin are
    // applied — i.e. always "the bed's X extent" and "the bed's Y extent"
    // in work-space's own axis labelling.
    void setDims(units::Micron bedWidth, units::Micron bedHeight);

    // A keep-out inset from the device's home corner, applied in DEVICE axes
    // after every flip/swap/origin step — a margin is a physical clearance
    // at the hardware's home position, not a work-space concept.
    void setMargins(units::Micron marginX, units::Micron marginY);

    // Declarative destination manipulation, composed in one call (mirrors
    // MeerK40t's transform(...), §B.9): swapXY first (it changes which bed
    // extent each device axis has), then the flips, then the origin
    // corner's own implicit flip is XORed in.
    void configure(OriginCorner origin, bool flipX, bool flipY, bool swapXY);

    geometry::PointUm toDevice(geometry::PointUm workUm) const;
    geometry::PointUm toWork(geometry::PointUm deviceUm) const;

    // The origin corner's implicit flip XORed with the explicit invert flag,
    // per DEVICE axis (i.e. after swapXY) — exactly what toDevice() applies.
    // Exposed so the composition can be asserted on directly rather than
    // inferred from mapped points (the machine_view suite does).
    //
    // NOT comparable to the controller's $23 homing mask: this says where
    // work space sits ON the bed, $23 says which END of travel an axis homes
    // to. JobValidator used to cross-check one against the other, which
    // warned on the commonest correct machine there is -- see
    // checkOrientationAgainstController().
    bool flipsDeviceX() const;
    bool flipsDeviceY() const;

    // The slice of WORK space a job may actually use: the device box the
    // machine can reach, [margin, bedExtent] on each of its own axes, mapped
    // back through toWork(). Going through the transform instead of
    // subtracting the margin from the bed in work space is what makes the
    // keep-out land on the edge NEAREST THE HOME CORNER under a flip or a
    // swap — subtraction always insets the work-space right/bottom edges,
    // which on a mirrored axis is the far end of the bed and let a job that
    // validated clean compile past the machine's travel.
    geometry::RectUm usableWorkArea() const;

    // The four bed corners in DEVICE space, in work-space winding order
    // (top-left, top-right, bottom-right, bottom-left) — what a framing job
    // or a bed-boundary overlay draws.
    std::array<geometry::PointUm, 4> deviceCorners() const;

private:
    units::Micron m_bedWidth = 0;
    units::Micron m_bedHeight = 0;
    units::Micron m_marginX = 0;
    units::Micron m_marginY = 0;
    OriginCorner m_origin = OriginCorner::TopLeft;
    bool m_flipX = false;
    bool m_flipY = false;
    bool m_swapXY = false;
};

} // namespace machine
