#pragma once

#include "geometry/PointUm.hpp"

// WHERE THE HEAD WAS AT ONE INSTANT, and what the beam was doing there.
// Positions are work-space micrometres, the frame everything a view draws over
// them is in (the planned path, the material, the origin marker).
//
// The unit of MachineController::motion(), which is the ONE feed every live
// view of a running machine draws from. Deliberately says nothing about where
// it came from: a firmware's own stepper trace and a controller's status word
// produce the same record at different resolutions, and no view should be able
// to tell which kind of machine it is watching -- that is the whole point of
// presenting the virtual machine through the same profile, session and
// controller as a physical one.
//
// `seconds` is a monotonic clock, not a wall clock, and is only ever
// meaningful as a DIFFERENCE between two samples of the same feed (deriving a
// feed rate is what it exists for). `power` is the commanded spindle value on
// the controller's own scale -- GRBL's S -- which is what both feeds carry.
struct MotionSample {
    double seconds = 0.0;
    geometry::PointUm pos;
    double power = 0.0;
    bool laserOn = false;
};
