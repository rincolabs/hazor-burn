#pragma once

#include "MachineProfile.hpp"

#include <limits>

// THE HAZOR VIRTUAL MACHINE.
//
// A machine that is always there: the grblHAL firmware compiled into this
// application (src/machine/simulator/), presented through the same
// MachineProfile every physical machine uses so that every control the
// application already has -- jog, home, frame, start, pause, resume, stop, the
// console -- drives it without a single special case.
//
// It is NOT a stored profile. MachineStore always reports it and never
// persists, edits or removes it, so it cannot be deleted by accident, cannot
// drift from the firmware it stands for, and does not depend on the user's
// settings having ever been written.
namespace machine {

// Reserved, and deliberately unreachable by MachineStore::allocateId() (which
// counts up from 1): a persisted profile can never collide with it.
inline constexpr MachineId kVirtualMachineId = std::numeric_limits<MachineId>::max();

inline bool isVirtualMachine(MachineId id)
{
    return id == kVirtualMachineId;
}

// The profile as the application presents it. The firmware is configured to
// match these numbers at connect time rather than the other way round -- the
// stock grblHAL defaults (200 mm of travel, 500 mm/min, laser mode off) would
// make for a virtual machine no laser job could run on.
MachineProfile virtualMachineProfile();

} // namespace machine
