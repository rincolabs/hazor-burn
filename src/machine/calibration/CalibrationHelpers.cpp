#include "machine/calibration/CalibrationHelpers.hpp"
#include "machine/profile/VirtualMachine.hpp"

namespace machine::calibration {

namespace {

bool originFlipsX(OriginCorner origin)
{
    return origin == OriginCorner::TopRight || origin == OriginCorner::BottomRight;
}

bool originFlipsY(OriginCorner origin)
{
    return origin == OriginCorner::BottomLeft || origin == OriginCorner::BottomRight;
}

} // namespace

OriginCorner cornerFromHomingMask(int mask)
{
    const bool left = (mask & 1) != 0;
    const bool bottom = (mask & 2) != 0;
    if (bottom)
        return left ? OriginCorner::BottomLeft : OriginCorner::BottomRight;
    return left ? OriginCorner::TopLeft : OriginCorner::TopRight;
}

int homingMaskForCorner(OriginCorner corner, int existingMask)
{
    int xy = 0;
    if (corner == OriginCorner::TopLeft || corner == OriginCorner::BottomLeft)
        xy |= 1;
    if (corner == OriginCorner::BottomLeft || corner == OriginCorner::BottomRight)
        xy |= 2;
    return (existingMask & ~3) | xy;
}

QString cornerDisplayName(OriginCorner corner)
{
    switch (corner) {
        case OriginCorner::TopLeft: return QStringLiteral("back-left");
        case OriginCorner::TopRight: return QStringLiteral("back-right");
        case OriginCorner::BottomLeft: return QStringLiteral("front-left");
        case OriginCorner::BottomRight: return QStringLiteral("front-right");
    }
    return QStringLiteral("front-left");
}

geometry::PointUm mapWorkDeltaToSessionWorkDelta(
    geometry::PointUm workDelta,
    const MachineHardware& draftHardware,
    const MachineHardware& sessionHardware,
    const UserMachineConfig& user)
{
    const MachineView draftView = makeMachineView(draftHardware, user);
    const geometry::PointUm draftOrigin = draftView.toDevice({0, 0});
    const geometry::PointUm draftTarget = draftView.toDevice(workDelta);
    const geometry::PointUm deviceDelta{
        draftTarget.x - draftOrigin.x,
        draftTarget.y - draftOrigin.y,
    };

    const MachineView sessionView = makeMachineView(sessionHardware, user);
    const geometry::PointUm sessionOrigin = sessionView.toWork({0, 0});
    const geometry::PointUm sessionTarget = sessionView.toWork(deviceDelta);
    return geometry::PointUm{
        sessionTarget.x - sessionOrigin.x,
        sessionTarget.y - sessionOrigin.y,
    };
}

void invertVerifiedWorkAxis(MachineHardware& hardware, Axis axis)
{
    const bool affectsDeviceX = (axis == Axis::X) != hardware.swapXY;
    if (affectsDeviceX)
        hardware.invertX = !hardware.invertX;
    else
        hardware.invertY = !hardware.invertY;
}

void swapVerifiedWorkAxes(MachineHardware& hardware)
{
    hardware.swapXY = !hardware.swapXY;
}

void setOriginPreservingAxisDirections(MachineHardware& hardware, OriginCorner newOrigin)
{
    const MachineView previous = makeMachineView(hardware, UserMachineConfig{});
    const bool wantFlipDeviceX = previous.flipsDeviceX();
    const bool wantFlipDeviceY = previous.flipsDeviceY();

    hardware.origin = newOrigin;
    hardware.invertX = (originFlipsX(newOrigin) != wantFlipDeviceX);
    hardware.invertY = (originFlipsY(newOrigin) != wantFlipDeviceY);
}

bool hardwareOrientationChanged(const MachineHardware& before, const MachineHardware& after)
{
    return before.origin != after.origin
        || before.invertX != after.invertX
        || before.invertY != after.invertY
        || before.swapXY != after.swapXY;
}

geometry::PointUm workToDevicePosition(
    geometry::PointUm workPos,
    const MachineHardware& hardware,
    const UserMachineConfig& user)
{
    return makeMachineView(hardware, user).toDevice(workPos);
}

bool isPositionWithinBed(
    geometry::PointUm workPos,
    const MachineHardware& hardware,
    const UserMachineConfig& user)
{
    if (hardware.bed.widthUm <= 0 || hardware.bed.heightUm <= 0)
        return true;
    const geometry::PointUm dev = workToDevicePosition(workPos, hardware, user);
    const units::Micron bedDevX = hardware.swapXY ? hardware.bed.heightUm : hardware.bed.widthUm;
    const units::Micron bedDevY = hardware.swapXY ? hardware.bed.widthUm : hardware.bed.heightUm;
    constexpr units::Micron kTol = 1; // 1 um, matching SafetyPolicy::positionToleranceMm
    return dev.x >= -kTol && dev.y >= -kTol
        && dev.x <= bedDevX + kTol && dev.y <= bedDevY + kTol;
}

bool requiresCalibration(const MachineProfile& profile)
{
    return profile.id != kInvalidMachineId
        && !machine::isVirtualMachine(profile.id)
        && !profile.calibration.verified;
}

} // namespace machine::calibration
