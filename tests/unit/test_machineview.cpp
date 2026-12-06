#define BOOST_TEST_MODULE machine_view
#include <boost/test/included/unit_test.hpp>

#include "machine/profile/MachineHardware.hpp" // machineOriginMarker()
#include "machine/profile/MachineView.hpp"
#include <array>
#include <set>

using machine::MachineView;
using machine::OriginCorner;
using geometry::PointUm;
using geometry::RectUm;

namespace {

// Non-square on purpose: a square bed can hide a swapXY bug that silently
// transposes axes but still produces a visually plausible square result.
constexpr units::Micron kBedW = 300000; // 300 mm
constexpr units::Micron kBedH = 200000; // 200 mm

MachineView makeView(OriginCorner origin, bool flipX, bool flipY, bool swapXY)
{
    MachineView view;
    view.setDims(kBedW, kBedH);
    view.configure(origin, flipX, flipY, swapXY);
    return view;
}

const std::array<bool, 2> kBool = {false, true};

const std::array<OriginCorner, 4> kCorners = {
    OriginCorner::TopLeft, OriginCorner::TopRight,
    OriginCorner::BottomLeft, OriginCorner::BottomRight,
};

MachineHardware makeHardware(OriginCorner origin, bool flipX, bool flipY, bool swapXY)
{
    MachineHardware hardware;
    hardware.bed.widthUm = kBedW;
    hardware.bed.heightUm = kBedH;
    hardware.origin = origin;
    hardware.invertX = flipX;
    hardware.invertY = flipY;
    hardware.swapXY = swapXY;
    return hardware;
}

UserMachineConfig makeUser(double marginXMm, double marginYMm)
{
    UserMachineConfig user;
    user.marginXMm = marginXMm;
    user.marginYMm = marginYMm;
    return user;
}

} // namespace

// All 8 flipX/flipY/swapXY combinations (origin fixed at TopLeft, the
// doc's exit criterion wording) must be exact inverses of each other for
// every sample point — the property an "it looks right in the corner" test
// would miss but a travel-optimizer relying on toWork(toDevice(p)) == p
// cannot tolerate being wrong on.
BOOST_AUTO_TEST_CASE(roundtrip_all_eight_combinations)
{
    const std::array<PointUm, 5> samples = {
        PointUm{0, 0}, PointUm{kBedW, 0}, PointUm{kBedW, kBedH}, PointUm{0, kBedH},
        PointUm{kBedW / 3, 2 * kBedH / 5},
    };
    for (bool fx : kBool) {
        for (bool fy : kBool) {
            for (bool sw : kBool) {
                MachineView view = makeView(OriginCorner::TopLeft, fx, fy, sw);
                for (PointUm p : samples) {
                    const PointUm device = view.toDevice(p);
                    const PointUm back = view.toWork(device);
                    BOOST_TEST(back == p);
                }
            }
        }
    }
}

// The bed must come out as an axis-aligned rectangle of the SAME area in
// device space, with winding preserved, for every combination — this is
// what "maps bed corners correctly" means operationally (a framing job
// draws these corners directly, §B.1).
BOOST_AUTO_TEST_CASE(device_corners_form_exact_bed_rectangle)
{
    for (bool fx : kBool) {
        for (bool fy : kBool) {
            for (bool sw : kBool) {
                MachineView view = makeView(OriginCorner::TopLeft, fx, fy, sw);
                const auto corners = view.deviceCorners();

                std::set<std::pair<units::Micron, units::Micron>> unique;
                for (auto& c : corners) unique.insert({c.x, c.y});
                BOOST_TEST(unique.size() == 4);

                // corners[0]->[1] and [2]->[3] are one bed extent, purely
                // along one device axis; [1]->[2] and [3]->[0] are the other.
                const auto dx01 = corners[1].x - corners[0].x;
                const auto dy01 = corners[1].y - corners[0].y;
                const auto dx12 = corners[2].x - corners[1].x;
                const auto dy12 = corners[2].y - corners[1].y;
                BOOST_TEST((dx01 == 0) != (dy01 == 0)); // exactly one axis moves
                BOOST_TEST((dx12 == 0) != (dy12 == 0));
                BOOST_TEST((dx01 == 0) != (dx12 == 0)); // the two edges are perpendicular

                const auto edge1 = std::abs(dx01) + std::abs(dy01);
                const auto edge2 = std::abs(dx12) + std::abs(dy12);
                BOOST_TEST(edge1 * edge2 == kBedW * kBedH);
            }
        }
    }
}

// A corner-based origin is documented (MachineView.hpp) to be equivalent to
// TopLeft plus the implied explicit flips, XORed with the real flipX/flipY
// knobs. Verify that equivalence directly, independent of absolute
// coordinates: it is the part of the implementation most likely to have a
// sign error.
BOOST_AUTO_TEST_CASE(origin_corner_equals_explicit_flip_combo)
{
    const PointUm p{kBedW / 4, 3 * kBedH / 7}; // asymmetric, no accidental symmetry

    struct Case { OriginCorner origin; bool fx; bool fy; };
    const std::array<Case, 3> cases = {
        Case{OriginCorner::TopRight, true, false},
        Case{OriginCorner::BottomLeft, false, true},
        Case{OriginCorner::BottomRight, true, true},
    };
    for (const auto& c : cases) {
        MachineView byOrigin = makeView(c.origin, false, false, false);
        MachineView byFlip = makeView(OriginCorner::TopLeft, c.fx, c.fy, false);
        BOOST_TEST(byOrigin.toDevice(p) == byFlip.toDevice(p));

        // And the origin's implicit flip XORs with an explicit one rather
        // than overriding it: doubling it up should cancel back to identity.
        MachineView cancelled = makeView(c.origin, c.fx, c.fy, false);
        MachineView identity = makeView(OriginCorner::TopLeft, false, false, false);
        BOOST_TEST(cancelled.toDevice(p) == identity.toDevice(p));
    }
}

// Margins are a device-axis keep-out from the home corner, applied after
// every flip/swap/origin step — so they must shift toDevice's result by
// exactly (marginX, marginY) regardless of orientation.
BOOST_AUTO_TEST_CASE(margin_applies_in_device_axes)
{
    constexpr units::Micron mx = 5000, my = 3000;
    for (bool fx : kBool) {
        for (bool fy : kBool) {
            for (bool sw : kBool) {
                MachineView plain = makeView(OriginCorner::TopLeft, fx, fy, sw);
                MachineView margined = makeView(OriginCorner::TopLeft, fx, fy, sw);
                margined.setMargins(mx, my);

                const PointUm p{kBedW / 2, kBedH / 2};
                const PointUm a = plain.toDevice(p);
                const PointUm b = margined.toDevice(p);
                BOOST_TEST(b.x - a.x == mx);
                BOOST_TEST(b.y - a.y == my);
            }
        }
    }
}

// THE guarantee the canvas origin marker rests on: the work-space point the
// marker is drawn at is exactly the point the compiled job sends the head to
// when it commands device (0,0), for every origin/invert/swap/margin
// combination there is. machineOriginMarker() and makeMachineView() are the
// two halves of that claim -- the canvas uses the first, GrblCompiler/
// GrblSession the second -- so they are checked against each other here
// rather than trusted to stay in step in a UI file.
BOOST_AUTO_TEST_CASE(origin_marker_is_the_inverse_of_the_compiled_transform)
{
    const std::array<UserMachineConfig, 3> users = {
        makeUser(0.0, 0.0), makeUser(5.0, 3.0), makeUser(12.5, 0.0),
    };
    for (OriginCorner origin : kCorners) {
        for (bool fx : kBool) {
            for (bool fy : kBool) {
                for (bool sw : kBool) {
                    const MachineHardware hardware = makeHardware(origin, fx, fy, sw);
                    for (const UserMachineConfig& user : users) {
                        const MachineOriginMarker marker = machineOriginMarker(hardware, user);
                        const MachineView view = makeMachineView(hardware, user);

                        const PointUm home = view.toDevice(marker.home);
                        BOOST_TEST(home.x == 0);
                        BOOST_TEST(home.y == 0);

                        // The two tips are device +X and +Y from there: one
                        // axis moves, the other does not, and forward.
                        const PointUm xTip = view.toDevice(marker.xAxisTip);
                        BOOST_TEST(xTip.x > 0);
                        BOOST_TEST(xTip.y == 0);
                        const PointUm yTip = view.toDevice(marker.yAxisTip);
                        BOOST_TEST(yTip.x == 0);
                        BOOST_TEST(yTip.y > 0);
                    }
                }
            }
        }
    }
}

// A margin is a keep-out at the DEVICE's home corner, so the work-space edge
// it eats depends on the orientation. The bug this pins: subtracting the
// margin from the bed in work space (what JobValidator and the canvas
// overlay both used to do) always insets the right/bottom edges, which on a
// mirrored axis is the FAR end of the bed -- it both forbade usable material
// at the home end and allowed a job to compile `margin` past the machine's
// travel at the other.
BOOST_AUTO_TEST_CASE(usable_work_area_insets_the_edge_nearest_home)
{
    constexpr units::Micron mx = 5000, my = 3000;
    for (OriginCorner origin : kCorners) {
        for (bool fx : kBool) {
            for (bool fy : kBool) {
                for (bool sw : kBool) {
                    MachineView view = makeView(origin, fx, fy, sw);
                    view.setMargins(mx, my);
                    const RectUm usable = view.usableWorkArea();

                    // Whichever DEVICE axis backs work X carries its margin
                    // and its flip -- swapXY decides which one that is.
                    const units::Micron nearX = sw ? my : mx;
                    const units::Micron nearY = sw ? mx : my;
                    const bool flippedX = sw ? view.flipsDeviceY() : view.flipsDeviceX();
                    const bool flippedY = sw ? view.flipsDeviceX() : view.flipsDeviceY();

                    BOOST_TEST(usable.width() == kBedW - nearX);
                    BOOST_TEST(usable.height() == kBedH - nearY);
                    BOOST_TEST(usable.left == (flippedX ? nearX : 0));
                    BOOST_TEST(usable.right == (flippedX ? kBedW : kBedW - nearX));
                    BOOST_TEST(usable.top == (flippedY ? nearY : 0));
                    BOOST_TEST(usable.bottom == (flippedY ? kBedH : kBedH - nearY));

                    // And the point of all of it: every corner of that rect
                    // compiles to a coordinate the machine can actually
                    // reach, i.e. inside [0, axis extent] on both axes.
                    const units::Micron axisLenX = sw ? kBedH : kBedW;
                    const units::Micron axisLenY = sw ? kBedW : kBedH;
                    const std::array<PointUm, 4> rectCorners = {
                        PointUm{usable.left, usable.top}, PointUm{usable.right, usable.top},
                        PointUm{usable.right, usable.bottom}, PointUm{usable.left, usable.bottom},
                    };
                    for (PointUm corner : rectCorners) {
                        const PointUm device = view.toDevice(corner);
                        BOOST_TEST(device.x >= 0);
                        BOOST_TEST(device.y >= 0);
                        BOOST_TEST(device.x <= axisLenX);
                        BOOST_TEST(device.y <= axisLenY);
                    }
                }
            }
        }
    }
}

// With no margin the usable area is the whole bed, unchanged by orientation
// -- the common case must not acquire an off-by-one from the rect above.
BOOST_AUTO_TEST_CASE(usable_work_area_without_a_margin_is_the_whole_bed)
{
    for (OriginCorner origin : kCorners) {
        for (bool sw : kBool) {
            const RectUm usable = makeView(origin, false, false, sw).usableWorkArea();
            BOOST_TEST(usable.left == 0);
            BOOST_TEST(usable.top == 0);
            BOOST_TEST(usable.right == kBedW);
            BOOST_TEST(usable.bottom == kBedH);
        }
    }
}

// A margin wider than the bed leaves nothing usable, rather than an
// inverted rect that every job would pass by being "smaller" than it.
BOOST_AUTO_TEST_CASE(a_margin_wider_than_the_bed_leaves_nothing_usable)
{
    MachineView view = makeView(OriginCorner::TopLeft, false, false, false);
    view.setMargins(kBedW * 2, kBedH * 2);
    const RectUm usable = view.usableWorkArea();
    BOOST_TEST(usable.width() == 0);
    BOOST_TEST(usable.height() == 0);
}

// flipsDeviceX/Y are the composition toDevice() applies -- the origin
// corner's implicit flip XORed with the explicit invert flag -- exposed so it
// can be asserted on directly rather than inferred from mapped points. (They
// are NOT the controller's $23 mask; JobValidator used to cross-check one
// against the other, see checkOrientationAgainstController().) Pin the
// composition.
BOOST_AUTO_TEST_CASE(effective_flips_are_the_origin_corner_xor_the_invert_flags)
{
    for (bool fx : kBool) {
        for (bool fy : kBool) {
            BOOST_TEST(makeView(OriginCorner::TopLeft, fx, fy, false).flipsDeviceX() == fx);
            BOOST_TEST(makeView(OriginCorner::TopLeft, fx, fy, false).flipsDeviceY() == fy);
            BOOST_TEST(makeView(OriginCorner::BottomRight, fx, fy, false).flipsDeviceX() == !fx);
            BOOST_TEST(makeView(OriginCorner::BottomRight, fx, fy, false).flipsDeviceY() == !fy);
        }
    }
}

// The default profile is the physically common GRBL diode laser: home at the
// corner nearest the operator, which the canvas draws at the BOTTOM left.
// Artwork therefore comes out the same way up as it looks on screen, instead
// of mirrored top-to-bottom the way a TopLeft (identity) default cut it.
BOOST_AUTO_TEST_CASE(the_default_origin_is_the_canvas_bottom_left)
{
    const MachineHardware defaults;
    BOOST_TEST((defaults.origin == OriginCorner::BottomLeft));

    MachineHardware hardware = defaults;
    hardware.bed.widthUm = kBedW;
    hardware.bed.heightUm = kBedH;
    const MachineOriginMarker marker = machineOriginMarker(hardware, UserMachineConfig{});
    BOOST_TEST(marker.home.x == 0);
    BOOST_TEST(marker.home.y == kBedH);
    // Device +Y runs UP the canvas from there, i.e. toward decreasing work Y.
    BOOST_TEST(marker.yAxisTip.y < marker.home.y);
    BOOST_TEST(marker.xAxisTip.x > marker.home.x);
}
