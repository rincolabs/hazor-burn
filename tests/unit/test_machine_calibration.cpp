#define BOOST_TEST_MODULE machine_calibration
#include <boost/test/included/unit_test.hpp>

#include "machine/calibration/CalibrationHelpers.hpp"
#include "machine/profile/VirtualMachine.hpp"

#include <array>

using geometry::PointUm;
using machine::MachineView;
using machine::OriginCorner;
using machine::calibration::Axis;
using machine::calibration::cornerDisplayName;
using machine::calibration::cornerFromHomingMask;
using machine::calibration::hardwareOrientationChanged;
using machine::calibration::homingMaskForCorner;
using machine::calibration::invertVerifiedWorkAxis;
using machine::calibration::mapWorkDeltaToSessionWorkDelta;
using machine::calibration::setOriginPreservingAxisDirections;
using machine::calibration::swapVerifiedWorkAxes;

namespace {

constexpr units::Micron kBedW = 400000; // 400 mm (non-square with kBedH)
constexpr units::Micron kBedH = 300000; // 300 mm
constexpr units::Micron kStep = 10000;  // 10 mm

const std::array<OriginCorner, 4> kCorners = {
    OriginCorner::TopLeft,
    OriginCorner::TopRight,
    OriginCorner::BottomLeft,
    OriginCorner::BottomRight,
};

const std::array<bool, 2> kBool = {false, true};

MachineHardware makeHw(OriginCorner origin, bool invX, bool invY, bool swapXY)
{
    MachineHardware hw;
    hw.bed.widthUm = kBedW;
    hw.bed.heightUm = kBedH;
    hw.origin = origin;
    hw.invertX = invX;
    hw.invertY = invY;
    hw.swapXY = swapXY;
    return hw;
}

PointUm deviceDeltaForWorkDelta(const MachineHardware& hw, const UserMachineConfig& user, PointUm workDelta)
{
    const MachineView view = makeMachineView(hw, user);
    const PointUm o = view.toDevice({0, 0});
    const PointUm t = view.toDevice(workDelta);
    return PointUm{t.x - o.x, t.y - o.y};
}

} // namespace

BOOST_AUTO_TEST_CASE(homing_mask_roundtrip_and_upper_bits_preserved)
{
    BOOST_CHECK(cornerFromHomingMask(0) == OriginCorner::TopRight);
    BOOST_CHECK(cornerFromHomingMask(1) == OriginCorner::TopLeft);
    BOOST_CHECK(cornerFromHomingMask(2) == OriginCorner::BottomRight);
    BOOST_CHECK(cornerFromHomingMask(3) == OriginCorner::BottomLeft);

    for (OriginCorner c : kCorners) {
        const int mask = homingMaskForCorner(c, 0);
        BOOST_CHECK(cornerFromHomingMask(mask) == c);
        BOOST_CHECK(!cornerDisplayName(c).isEmpty());

        // Z-axis homing bit (bit 2 = 4) and higher bits must survive untouched.
        const int withZ = homingMaskForCorner(c, 4 | 8);
        BOOST_CHECK_EQUAL(withZ & ~3, 4 | 8);
        BOOST_CHECK(cornerFromHomingMask(withZ) == c);
    }
}

BOOST_AUTO_TEST_CASE(live_draft_jog_mapping_exact_over_all_orientations)
{
    UserMachineConfig user;
    user.marginXMm = 5.0;
    user.marginYMm = 7.5;

    const std::array<PointUm, 3> deltas = {
        PointUm{kStep, 0},
        PointUm{0, -kStep},
        PointUm{kStep, -2 * kStep},
    };

    for (OriginCorner so : kCorners)
    for (bool sx : kBool)
    for (bool sy : kBool)
    for (bool ssw : kBool) {
        const MachineHardware sessionHw = makeHw(so, sx, sy, ssw);
        for (OriginCorner do_ : kCorners)
        for (bool dx : kBool)
        for (bool dy : kBool)
        for (bool dsw : kBool) {
            const MachineHardware draftHw = makeHw(do_, dx, dy, dsw);
            for (const PointUm& workDelta : deltas) {
                const PointUm expectedDeviceDelta = deviceDeltaForWorkDelta(draftHw, user, workDelta);
                const PointUm sessionWorkDelta =
                    mapWorkDeltaToSessionWorkDelta(workDelta, draftHw, sessionHw, user);
                const PointUm actualDeviceDelta =
                    deviceDeltaForWorkDelta(sessionHw, user, sessionWorkDelta);

                BOOST_CHECK_EQUAL(actualDeviceDelta.x, expectedDeviceDelta.x);
                BOOST_CHECK_EQUAL(actualDeviceDelta.y, expectedDeviceDelta.y);
            }
        }
    }
}

BOOST_AUTO_TEST_CASE(invert_verified_work_axis_negates_only_tested_axis)
{
    const UserMachineConfig user;
    const PointUm testX{kStep, 0};
    const PointUm testY{0, -kStep};

    for (OriginCorner origin : kCorners)
    for (bool invX : kBool)
    for (bool invY : kBool)
    for (bool swapXY : kBool) {
        {
            MachineHardware hw = makeHw(origin, invX, invY, swapXY);
            const PointUm beforeX = deviceDeltaForWorkDelta(hw, user, testX);
            const PointUm beforeY = deviceDeltaForWorkDelta(hw, user, testY);
            invertVerifiedWorkAxis(hw, Axis::X);
            const PointUm afterX = deviceDeltaForWorkDelta(hw, user, testX);
            const PointUm afterY = deviceDeltaForWorkDelta(hw, user, testY);

            BOOST_CHECK_EQUAL(afterX.x, -beforeX.x);
            BOOST_CHECK_EQUAL(afterX.y, -beforeX.y);
            BOOST_CHECK_EQUAL(afterY.x, beforeY.x);
            BOOST_CHECK_EQUAL(afterY.y, beforeY.y);
        }
        {
            MachineHardware hw = makeHw(origin, invX, invY, swapXY);
            const PointUm beforeX = deviceDeltaForWorkDelta(hw, user, testX);
            const PointUm beforeY = deviceDeltaForWorkDelta(hw, user, testY);
            invertVerifiedWorkAxis(hw, Axis::Y);
            const PointUm afterX = deviceDeltaForWorkDelta(hw, user, testX);
            const PointUm afterY = deviceDeltaForWorkDelta(hw, user, testY);

            BOOST_CHECK_EQUAL(afterX.x, beforeX.x);
            BOOST_CHECK_EQUAL(afterX.y, beforeX.y);
            BOOST_CHECK_EQUAL(afterY.x, -beforeY.x);
            BOOST_CHECK_EQUAL(afterY.y, -beforeY.y);
        }
    }
}

BOOST_AUTO_TEST_CASE(swap_verified_axes_transposes_device_motion)
{
    const UserMachineConfig user;
    MachineHardware hw = makeHw(OriginCorner::BottomLeft, false, false, false);
    const PointUm beforeX = deviceDeltaForWorkDelta(hw, user, {kStep, 0});
    BOOST_CHECK(beforeX.x != 0 && beforeX.y == 0);

    swapVerifiedWorkAxes(hw);
    BOOST_CHECK(hw.swapXY);
    const PointUm afterX = deviceDeltaForWorkDelta(hw, user, {kStep, 0});
    BOOST_CHECK(afterX.x == 0 && afterX.y != 0);
}

BOOST_AUTO_TEST_CASE(set_origin_preserves_verified_axis_directions)
{
    const UserMachineConfig user;
    const PointUm testX{kStep, 0};
    const PointUm testY{0, -kStep};

    for (OriginCorner origin : kCorners)
    for (bool invX : kBool)
    for (bool invY : kBool)
    for (bool swapXY : kBool) {
        for (OriginCorner nextOrigin : kCorners) {
            MachineHardware hw = makeHw(origin, invX, invY, swapXY);
            const PointUm beforeX = deviceDeltaForWorkDelta(hw, user, testX);
            const PointUm beforeY = deviceDeltaForWorkDelta(hw, user, testY);

            setOriginPreservingAxisDirections(hw, nextOrigin);

            BOOST_CHECK(hw.origin == nextOrigin);
            const PointUm afterX = deviceDeltaForWorkDelta(hw, user, testX);
            const PointUm afterY = deviceDeltaForWorkDelta(hw, user, testY);
            BOOST_CHECK_EQUAL(afterX.x, beforeX.x);
            BOOST_CHECK_EQUAL(afterX.y, beforeX.y);
            BOOST_CHECK_EQUAL(afterY.x, beforeY.x);
            BOOST_CHECK_EQUAL(afterY.y, beforeY.y);
        }
    }

    // Canonical TopLeft gantry starting from default BottomLeft profile:
    // Step 2 flips Y (head moved toward front instead of back), then Step 3
    // confirms Home at TopLeft -> simplifies cleanly to TopLeft with no invert flags.
    MachineHardware k40 = makeHw(OriginCorner::BottomLeft, false, false, false);
    invertVerifiedWorkAxis(k40, Axis::Y);
    BOOST_CHECK(k40.invertY);
    setOriginPreservingAxisDirections(k40, OriginCorner::TopLeft);
    BOOST_CHECK(k40.origin == OriginCorner::TopLeft);
    BOOST_CHECK(!k40.invertX);
    BOOST_CHECK(!k40.invertY);
}

BOOST_AUTO_TEST_CASE(hardware_orientation_change_detection)
{
    const MachineHardware base = makeHw(OriginCorner::BottomLeft, false, false, false);
    MachineHardware same = base;
    same.model = QStringLiteral("Renamed Laser");
    same.source.watts = 20.0;
    BOOST_CHECK(!hardwareOrientationChanged(base, same));

    MachineHardware flippedX = base;
    flippedX.invertX = true;
    BOOST_CHECK(hardwareOrientationChanged(base, flippedX));

    MachineHardware movedOrigin = base;
    movedOrigin.origin = OriginCorner::TopLeft;
    BOOST_CHECK(hardwareOrientationChanged(base, movedOrigin));

    MachineHardware swapped = base;
    swapped.swapXY = true;
    BOOST_CHECK(hardwareOrientationChanged(base, swapped));
}

BOOST_AUTO_TEST_CASE(position_within_bed_rejects_negative_device_coordinates)
{
    using machine::calibration::isPositionWithinBed;
    using machine::calibration::workToDevicePosition;

    const UserMachineConfig user;
    const MachineHardware bl = makeHw(OriginCorner::BottomLeft, false, false, false);
    const MachineView view = makeMachineView(bl, user);

    // Device (0, 0) at BottomLeft -> work (0, kBedH): inside bed.
    const PointUm atZero = view.toWork({0, 0});
    BOOST_CHECK_EQUAL(workToDevicePosition(atZero, bl, user).x, 0);
    BOOST_CHECK_EQUAL(workToDevicePosition(atZero, bl, user).y, 0);
    BOOST_CHECK(isPositionWithinBed(atZero, bl, user));

    // Device inside bed: valid.
    BOOST_CHECK(isPositionWithinBed(view.toWork({120000, 80000}), bl, user));
    BOOST_CHECK(isPositionWithinBed(view.toWork({kBedW, kBedH}), bl, user));

    // Negative device coordinates (e.g. jogging past power-on 0,0): rejected!
    BOOST_CHECK(!isPositionWithinBed(view.toWork({-50000, 0}), bl, user));
    BOOST_CHECK(!isPositionWithinBed(view.toWork({0, -10000}), bl, user));
    BOOST_CHECK(!isPositionWithinBed(view.toWork({-50000, -50000}), bl, user));

    // Past far edge of bed: rejected!
    BOOST_CHECK(!isPositionWithinBed(view.toWork({kBedW + 5000, 0}), bl, user));
    BOOST_CHECK(!isPositionWithinBed(view.toWork({0, kBedH + 5000}), bl, user));

    // Swapped X/Y: device X extent is kBedH, device Y extent is kBedW.
    const MachineHardware sw = makeHw(OriginCorner::BottomLeft, false, false, true);
    const MachineView swView = makeMachineView(sw, user);
    BOOST_CHECK(isPositionWithinBed(swView.toWork({kBedH, kBedW}), sw, user));
    BOOST_CHECK(!isPositionWithinBed(swView.toWork({kBedH + 5000, 0}), sw, user));
    BOOST_CHECK(!isPositionWithinBed(swView.toWork({-1000, 10000}), sw, user));
}

BOOST_AUTO_TEST_CASE(requires_calibration_gates_unverified_physical_machines_only)
{
    using machine::calibration::requiresCalibration;

    MachineProfile invalid;
    BOOST_CHECK(!requiresCalibration(invalid));

    MachineProfile physical;
    physical.id = 42;
    physical.calibration.verified = false;
    BOOST_CHECK(requiresCalibration(physical));

    physical.calibration.verified = true;
    BOOST_CHECK(!requiresCalibration(physical));

    MachineProfile virt;
    virt.id = machine::kVirtualMachineId;
    virt.calibration.verified = false;
    BOOST_CHECK(!requiresCalibration(virt));
}
