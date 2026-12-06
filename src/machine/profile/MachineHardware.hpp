#pragma once

#include "MachineView.hpp"
#include "UserMachineConfig.hpp"
#include "geometry/Units.hpp"
#include <QString>
#include <algorithm>

// PHYSICAL FACTS about a machine (CAM-ARCHITECTURE.md §C.2) — not opinions,
// not user preferences, not controller capabilities. What changes when the
// bed changes size or the laser tube is swapped.

struct WorkArea {
    units::Micron widthUm = 0;
    units::Micron heightUm = 0;
};

struct LaserSource {
    enum class Type { Diode, CO2, Fiber };
    Type type = Type::Diode;
    double watts = 0.0;
    units::Micron spotDiameterUm = 0;
    double freqMinKHz = 0.0; // 0 for sources with no PWM frequency range (most diode/CO2)
    double freqMaxKHz = 0.0;
};

struct MachineHardware {
    QString model;
    WorkArea bed;
    // BottomLeft, not TopLeft: on the common GRBL diode laser the home
    // corner is the one nearest the operator with +Y running away from
    // them, and the canvas draws that corner at the BOTTOM. A TopLeft
    // default (the identity transform, which is what this field used to
    // carry) silently cut every job mirrored top-to-bottom on such a
    // machine -- the mistake is invisible on screen and only shows up in
    // the material, so the default has to be the physically common case
    // rather than the mathematically simplest one.
    machine::OriginCorner origin = machine::OriginCorner::BottomLeft;
    bool invertX = false;
    bool invertY = false;
    bool swapXY = false;
    double maxSpeedMmPerSec = 0.0;
    double maxTravelMmPerSec = 0.0;
    double accelerationMmPerSec2 = 0.0;
    LaserSource source;
    int axisCount = 2;
};

// Builds the work-space -> device-native transform for this hardware plus
// the user's margin choice (CAM-ARCHITECTURE.md §C.4) -- the one place
// every backend (GrblCompiler, GrblSession) and the UI get a MachineView
// from, so origin/flip/swap/margin wiring exists exactly once.
inline machine::MachineView makeMachineView(const MachineHardware& hardware, const UserMachineConfig& user)
{
    machine::MachineView view;
    view.setDims(hardware.bed.widthUm, hardware.bed.heightUm);
    view.setMargins(units::mmToUm(user.marginXMm), units::mmToUm(user.marginYMm));
    view.configure(hardware.origin, hardware.invertX, hardware.invertY, hardware.swapXY);
    return view;
}

// Where the machine's own origin lands IN WORK SPACE, plus a short step
// along each device axis. This is what the canvas origin marker
// (GPUViewport::renderMachineOriginOverlay, fed by
// MainWindow::syncCanvasWorkArea) and the Workspace panel's origin preview
// (machineui::WorkspaceModel::rebuild) both draw, derived HERE rather than
// in either of them so the point the
// operator aims by and the coordinates GrblCompiler/GrblSession emit cannot
// drift apart: `home` is BY CONSTRUCTION the work-space point
// makeMachineView(hardware, user).toDevice() maps to device (0,0), and the
// two tips are device +X and +Y seen in work space. Pinned over every
// origin/invert/swap/margin combination by the machine_view test suite
// (origin_marker_is_the_inverse_of_the_compiled_transform).
struct MachineOriginMarker {
    geometry::PointUm home;
    geometry::PointUm xAxisTip;
    geometry::PointUm yAxisTip;
};

inline MachineOriginMarker machineOriginMarker(const MachineHardware& hardware,
                                              const UserMachineConfig& user)
{
    const machine::MachineView view = makeMachineView(hardware, user);
    // A stub 1/8 of the shorter bed extent long -- enough to read as a
    // direction at any zoom, short enough not to be mistaken for the bed
    // outline. min() of the two extents, so swapXY cannot change its length.
    const units::Micron stub = std::max<units::Micron>(
        1, std::min(hardware.bed.widthUm, hardware.bed.heightUm) / 8);
    return MachineOriginMarker{
        view.toWork({0, 0}),
        view.toWork({stub, 0}),
        view.toWork({0, stub}),
    };
}
