#pragma once

#include "controller/backends/grbl/GrblIdentifier.hpp"
#include "controller/backends/grbl/GrblSettings.hpp"
#include "machine/controller/IDeviceSession.hpp"
#include "machine/transport/DeviceDiscovery.hpp"

#include <QObject>
#include <QString>
#include <vector>

// Whether a recognized GRBL controller showed laser-specific evidence.
// $32 is the one setting that actually SAYS "this is a laser controller"
// -- $30 (max power)/$100/$101 (steps/mm)/$130/$131 (max travel) are
// shown to the user as supporting context on the card, but never promote
// a controller to LaserMachine by themselves: a plotter or a CNC router
// is just as GRBL as a laser cutter, and $32 defaults to 0 on stock
// firmware either way, so GrblControllerOnly is the expected outcome for
// a lot of perfectly real laser hardware that simply has not had its
// laser mode enabled yet -- it stays selectable, just flagged.
enum class MachineRecognition { LaserMachine, GrblControllerOnly };

// One serial port that passed a real GRBL handshake during a scan --
// everything the Discover step needs to render a card and seed the rest
// of the wizard, without re-deriving it from GrblIdentifyResult itself.
struct DiscoveredMachine {
    DiscoveredPort port;
    int baudRate = 0;
    FirmwareInfo firmware;
    ControllerSettingsSnapshot settings; // the curated subset ($30/$32/$130/$131/...)
    GrblSettings rawSettings;            // every $n=v this handshake read ($100/$101 included)
    MachineStatus status;                // this attempt's last "?" reply
    MachineRecognition recognition = MachineRecognition::GrblControllerOnly;
};

// Independent discovery/recognition service for the Add Machine wizard's
// Discover step -- replaces "list every serial port" with "list every
// port that answered a real GRBL handshake". Deliberately thin: it reuses
// DeviceDiscovery for port enumeration/hotplug and GrblIdentifier for the
// actual handshake (baud cycling, timeouts, firmware/$I/$$ parsing) and
// adds exactly the one thing neither already does -- driving
// GrblIdentifier across every USB candidate port, one at a time, and
// classifying what answers.
//
// One instance (like DeviceDiscovery/MachineStore): the wizard and
// anything else that ever wants "what machines are out there" watch the
// SAME scan instead of each opening ports independently -- there is
// exactly one prober at a time, matching the "one owner of the port"
// rule GrblIdentifier's own header already documents.
//
// Never probes a port DeviceDiscovery reports as busy (an active
// IDeviceSession already owns it) or one without USB VID/PID metadata
// (skips legacy /dev/ttyS* UARTs on Linux and Bluetooth/modem COM ports
// on Windows -- real laser controllers arrive over a USB-serial bridge).
// Never sends anything beyond what GrblIdentifier itself sends ($I, $$,
// ?) -- no motion, no homing, no laser, no settings writes.
class MachineDiscovery : public QObject {
    Q_OBJECT

public:
    static MachineDiscovery& instance();

    // Starts a fresh scan, discarding any previous results. Safe to call
    // while a scan is already running (restarts it).
    void start();
    // User-facing "Refresh Devices" -- same thing, named for the call site.
    void refresh() { start(); }
    // Stops probing further candidates. Results already found are kept
    // (machines() still returns them) -- only a fresh start()/refresh()
    // discards them.
    void cancel();

    bool isScanning() const { return m_scanning; }
    const std::vector<DiscoveredMachine>& machines() const { return m_machines; }

signals:
    void scanStarted();
    // A candidate port is being probed right now -- for a "Checking
    // /dev/ttyUSB0…" progress line.
    void probing(QString systemLocation);
    void machineFound(DiscoveredMachine machine);
    // A candidate failed identification. Most of these are not errors --
    // most ports on a system are simply not laser controllers -- but
    // PermissionDenied/Busy are worth surfacing to the user (the Discover
    // step's own "Permissões no Linux" requirement).
    void portRejected(QString systemLocation, GrblIdentifyFailureReason reason, QString detail);
    // A previously found machine's port disappeared (hotplug mid-review).
    void machineLost(QString systemLocation);
    void scanFinished();

private:
    MachineDiscovery();

    void stopProbing(); // internal teardown, no scanFinished signal
    void probeNext();
    void onIdentifySucceeded(GrblIdentifyResult result);
    void onIdentifyFailed(GrblIdentifyResult result);
    void onPortDisappeared(const DiscoveredPort& port);

    GrblIdentifier m_identifier;
    std::vector<DiscoveredPort> m_queue;
    std::size_t m_nextIndex = 0;
    QString m_currentLocation;
    bool m_scanning = false;

    std::vector<DiscoveredMachine> m_machines;
};
