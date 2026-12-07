#pragma once

// Per-machine calibration (CAM-ARCHITECTURE.md §C.2). Only the Cartesian
// fields are populated before phase 4: a galvo correction table has a
// format this analysis cannot validate without a galvo machine to test
// against (§H.3), so it is deliberately not modeled yet rather than
// modeled wrong.
struct CalibrationData {
    // True once the operator has completed Machine Calibration (or explicitly
    // marked a physical machine as already verified). Physical machines cannot
    // burn or test-fire until this is true; VirtualMachine sets it true.
    bool verified = false;
    double scaleTrimX = 1.0;
    double scaleTrimY = 1.0;
    double backlashXMm = 0.0;
    double backlashYMm = 0.0;
};
