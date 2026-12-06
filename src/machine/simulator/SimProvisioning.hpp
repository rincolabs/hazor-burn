#pragma once

#include "machine/profile/MachineProfile.hpp"

#include <QByteArray>
#include <QList>

namespace machine {

// What $100/$101 are provisioned to, and therefore the factor that turns the
// firmware's step positions back into millimetres. 80 steps/mm is how a GRBL
// laser is geared -- not the firmware's own 250, which at 30000 mm/min is
// 125 kHz of simulated stepping.
inline constexpr double kSimStepsPerMm = 80.0;

// Effective grblHAL motion/envelope parameters resolved for one profile.
// Exposed so callers (SimulationBuilder, tests) can inspect the exact
// machine parameters the simulator was provisioned with without duplicating
// the precedence rules.
struct SimParameters {
    double maxRateXMmPerMin = 0.0;      // $110
    double maxRateYMmPerMin = 0.0;      // $111
    double accelXMmPerSec2 = 0.0;       // $120
    double accelYMmPerSec2 = 0.0;       // $121
    double travelXMm = 0.0;             // $130 (device X axis, after swapXY)
    double travelYMm = 0.0;             // $131 (device Y axis, after swapXY)
    double maxSpindleSpeed = 1000.0;    // $30
    double minSpindleSpeed = 0.0;       // $31
    double junctionDeviationMm = 0.010; // $11
    double arcToleranceMm = 0.002;      // $12
    // True when at least one motion rate or acceleration came from the
    // selected machine rather than falling back to the virtual machine's
    // defaults. Always true for the virtual machine itself.
    bool usesMachineMotionParams = false;
};

SimParameters resolveSimParameters(const MachineProfile& profile);

// The `$n` writes that turn the stock firmware into the machine `profile`
// describes. grblHAL boots with 200 mm of travel, 500 mm/min and laser mode
// off; a job compiled for a laser would be clamped to a twelfth of its feed
// rate and run with the wrong power mode.
//
// Shared by the operational virtual machine and the offline Preview run, so a
// simulated job obeys one envelope rather than two that can drift apart.
QList<QByteArray> simProvisioningLines(const MachineProfile& profile);

} // namespace machine
