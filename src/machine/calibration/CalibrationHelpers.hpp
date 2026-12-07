#pragma once

#include "geometry/PointUm.hpp"
#include "machine/profile/MachineHardware.hpp"
#include "machine/profile/MachineProfile.hpp"
#include "machine/profile/MachineView.hpp"
#include "machine/profile/UserMachineConfig.hpp"

#include <QString>

// Pure, headless orientation and homing helpers for Machine Calibration.
// Kept in machine_lib (no Widgets, no RmlUi) so every coordinate/mask rule
// can be pinned directly by Boost.Test.
namespace machine::calibration {

enum class Axis { X, Y };

// Maps a GRBL `$23` homing-direction invert mask (bit 0 = X-, bit 1 = Y-) to
// the bed corner the gantry travels toward during `$H`.
//   bit 0 = 0 -> X+ (right), bit 0 = 1 -> X- (left)
//   bit 1 = 0 -> Y+ (back/top), bit 1 = 1 -> Y- (front/bottom)
OriginCorner cornerFromHomingMask(int mask);

// Replaces bits 0..1 of `existingMask` with the X/Y homing-direction bits for
// `corner`, leaving higher bits (such as Z homing, bit 2) untouched.
int homingMaskForCorner(OriginCorner corner, int existingMask = 0);

// Human-readable physical corner name matching the calibration top-down bed
// diagram ("front-left", "front-right", "back-left", "back-right").
QString cornerDisplayName(OriginCorner corner);

// Translates a desired work-space relative jog delta evaluated under
// `draftHardware` into the work-space delta that a live session running
// `sessionHardware` must be handed so the controller executes the exact
// device-native delta `draftHardware` would emit. This lets Step 2 and Step 3
// test candidate invert/swap settings live without tearing down the serial
// connection mid-calibration.
geometry::PointUm mapWorkDeltaToSessionWorkDelta(
    geometry::PointUm workDelta,
    const MachineHardware& draftHardware,
    const MachineHardware& sessionHardware,
    const UserMachineConfig& user);

// Inverts the hardware direction flag backing work-space `axis`, accounting
// for `hardware.swapXY` (when swapped, work X is backed by device Y and work
// Y by device X).
void invertVerifiedWorkAxis(MachineHardware& hardware, Axis axis);

// Toggles `hardware.swapXY` when the operator reports X moved front/back or Y
// moved left/right.
void swapVerifiedWorkAxes(MachineHardware& hardware);

// Sets `hardware.origin` to `newOrigin` while preserving the physical device
// axis flips (`flipsDeviceX()` / `flipsDeviceY()`) already confirmed in Step 2,
// so picking the home corner never silently flips a verified axis back.
void setOriginPreservingAxisDirections(MachineHardware& hardware, OriginCorner newOrigin);

// True when any orientation field cached by the live session differs between
// `before` and `after`.
bool hardwareOrientationChanged(const MachineHardware& before, const MachineHardware& after);

// Recovers the controller's device-space coordinates (WPos) from a reported
// work-space position using the session's active MachineView.
geometry::PointUm workToDevicePosition(
    geometry::PointUm workPos,
    const MachineHardware& hardware,
    const UserMachineConfig& user);

// True when `workPos` maps into the machine's non-negative device bed
// envelope [0, bedX] x [0, bedY] (with 1 um tolerance, matching CommandGuard).
// Returns true when bed dimensions are not configured (> 0 check).
bool isPositionWithinBed(
    geometry::PointUm workPos,
    const MachineHardware& hardware,
    const UserMachineConfig& user);

// True when `profile` is a physical machine that has not yet completed
// Machine Calibration (or been explicitly marked verified). Virtual machines
// and invalid/placeholder profiles return false.
bool requiresCalibration(const MachineProfile& profile);

} // namespace machine::calibration
