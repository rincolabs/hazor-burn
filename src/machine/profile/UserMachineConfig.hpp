#pragma once

#include "cam/planning/Placement.hpp"

#include <QString>

// Where a job's reference point comes from (feat-audid-origin.md §1) --
// "Start From" placement, as commonly implemented in industry-standard software,
// with the same three answers and the same meaning for each:
//
//   AbsoluteCoords   the job is cut where it is drawn: work space IS the
//                    bed, zero at the machine's origin corner. The job
//                    origin selector is ignored. Needs a machine that knows
//                    where it is (homed, or parked at the corner at power-on).
//   UserOrigin       the job origin point of the design lands at the user
//                    origin -- the spot the operator jogged to and captured
//                    with Set origin. Stored by the application, never
//                    written to the controller.
//   CurrentPosition  the job origin point lands wherever the head is when
//                    the job starts, as the controller last reported it.
//
// Persisted as an int by MachineStore; the order is part of the file format.
enum class StartFrom { AbsoluteCoords, UserOrigin, CurrentPosition };

// The user's own choices for a registered machine (CAM-ARCHITECTURE.md
// §C.2) — distinct from MachineHardware (physical facts) and
// ControllerCapabilities (protocol/firmware facts): margins, workflow
// preferences, nothing the hardware or firmware dictates.
struct UserMachineConfig {
    double marginXMm = 0.0;
    double marginYMm = 0.0;
    bool homeOnConnect = false;
    QString lineEnding = QStringLiteral("\n");
    // Job placement, per machine as is common in popular laser software: the
    // same artwork is placed absolutely on a homing machine and from the
    // head's position on one without switches. AbsoluteCoords is the
    // default because it is what every job was before these existed.
    StartFrom startFrom = StartFrom::AbsoluteCoords;
    cam::JobOrigin jobOrigin = cam::JobOrigin::TopLeft;
};
