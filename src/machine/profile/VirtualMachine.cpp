#include "VirtualMachine.hpp"

#include "geometry/Units.hpp"

#include <QObject>

namespace machine {

MachineProfile virtualMachineProfile()
{
    MachineProfile profile;
    profile.id = kVirtualMachineId;
    profile.name = QObject::tr("Hazor Virtual Machine");
    profile.backendId = QStringLiteral("grbl");
    // It really is grblHAL, not grbl 1.1 -- the dialect decides the line
    // ending and the planning-buffer size GrblSession paces its flow control
    // with, and guessing the wrong one here would mis-pace the one machine
    // whose firmware version we know for certain.
    profile.backendModel = QStringLiteral("grblhal");

    profile.hardware.model = QStringLiteral("grblHAL Simulator");
    profile.hardware.bed.widthUm = units::mmToUm(300.0);
    profile.hardware.bed.heightUm = units::mmToUm(300.0);
    // Left at the struct's BottomLeft default for the reason documented there:
    // it is where a GRBL diode laser actually homes.
    // The figures of a real 300 mm diode laser ($110/$111 = 30000), not the
    // grblHAL factory default of 500 mm/min the firmware boots with.
    profile.hardware.maxSpeedMmPerSec = 500.0;  // 30000 mm/min
    profile.hardware.maxTravelMmPerSec = 500.0; // 30000 mm/min
    profile.hardware.accelerationMmPerSec2 = 1000.0;
    profile.hardware.axisCount = 2;
    profile.hardware.source.type = LaserSource::Type::Diode;
    profile.hardware.source.watts = 10.0;
    profile.hardware.source.spotDiameterUm = 100;

    profile.transport.kind = TransportKind::Virtual;
    profile.calibration.verified = true;

    return profile;
}

} // namespace machine
