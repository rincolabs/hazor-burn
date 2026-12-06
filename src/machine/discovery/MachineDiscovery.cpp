#include "MachineDiscovery.hpp"

#include <algorithm>

namespace {

// A probe candidate has to look like a USB-serial bridge: VID+PID is what
// separates a plugged-in controller from the legacy /dev/ttyS0-31 UARTs
// every Linux box enumerates whether or not anything is attached, and
// from Bluetooth/modem COM ports Windows reports. Not firmware evidence
// by itself (plenty of non-GRBL USB devices have a VID/PID too) -- just
// the filter that keeps "sonda toda porta serial" from becoming "sonda
// toda porta serial, incluindo as que nunca have anything to answer".
bool isProbeCandidate(const DiscoveredPort& port)
{
    if (port.busy) return false; // an active IDeviceSession already owns it
    if (!port.hasVendorId || !port.hasProductId) return false;
    // On Windows QSerialPortInfo also parses PCI VEN_/DEV_ (e.g. Intel AMT
    // SOL) and some Bluetooth SPP adapters as VID/PID. Probing those burns
    // ~12s per port (or blocks RFCOMM open) and can never be a USB laser
    // controller; they remain selectable in Manual Connection if ever needed.
    if (port.description.contains(QStringLiteral("Bluetooth"), Qt::CaseInsensitive)
        || port.description.contains(QStringLiteral("Active Management Technology"), Qt::CaseInsensitive))
        return false;
    return true;
}

MachineRecognition classifyRecognition(const GrblSettings& raw)
{
    const auto laserMode = raw.laserModeEnabled(); // $32
    return (laserMode && *laserMode) ? MachineRecognition::LaserMachine : MachineRecognition::GrblControllerOnly;
}

} // namespace

MachineDiscovery& MachineDiscovery::instance()
{
    static MachineDiscovery inst;
    return inst;
}

MachineDiscovery::MachineDiscovery()
{
    connect(&m_identifier, &GrblIdentifier::succeeded, this, &MachineDiscovery::onIdentifySucceeded);
    connect(&m_identifier, &GrblIdentifier::failed, this, &MachineDiscovery::onIdentifyFailed);
    // Not gated behind our own subscribe()/unsubscribe() -- whoever is
    // showing discovery UI (the Discover step) already pairs its
    // DeviceDiscovery::subscribe()/unsubscribe() around being visible, and
    // that is what actually drives DeviceDiscovery's poll timer. This
    // connection simply reacts whenever that timer is running; it never
    // asks DeviceDiscovery to poll on its own account.
    connect(&DeviceDiscovery::instance(), &DeviceDiscovery::portDisappeared, this,
            &MachineDiscovery::onPortDisappeared);
}

void MachineDiscovery::start()
{
    stopProbing();
    m_machines.clear();

    // Forces an up-to-date read independent of subscription state (the
    // Discover step's own subscribe() may not have ticked the 1s poll
    // yet) -- see DeviceDiscovery::refreshNow().
    DeviceDiscovery::instance().refreshNow();

    for (const DiscoveredPort& port : DeviceDiscovery::instance().ports()) {
        if (isProbeCandidate(port)) m_queue.push_back(port);
    }
    m_nextIndex = 0;
    m_scanning = true;
    emit scanStarted();
    probeNext();
}

void MachineDiscovery::cancel()
{
    stopProbing();
    if (m_scanning) {
        m_scanning = false;
        emit scanFinished();
    }
}

void MachineDiscovery::stopProbing()
{
    m_identifier.cancel();
    m_queue.clear();
    m_nextIndex = 0;
    m_currentLocation.clear();
}

void MachineDiscovery::probeNext()
{
    if (m_nextIndex >= m_queue.size()) {
        m_scanning = false;
        m_currentLocation.clear();
        emit scanFinished();
        return;
    }

    const DiscoveredPort port = m_queue[m_nextIndex++];
    m_currentLocation = port.systemLocation;
    emit probing(m_currentLocation);
    // Default baud list, prioritizing 115200 -- GrblIdentifier::defaultBaudRates().
    m_identifier.start(m_currentLocation);
}

void MachineDiscovery::onIdentifySucceeded(GrblIdentifyResult result)
{
    DiscoveredMachine machine;
    for (const DiscoveredPort& p : DeviceDiscovery::instance().ports()) {
        if (p.systemLocation != m_currentLocation) continue;
        machine.port = p;
        break;
    }
    if (machine.port.systemLocation.isEmpty()) machine.port.systemLocation = m_currentLocation;

    machine.baudRate = result.baudRate;
    machine.firmware = result.firmware;
    machine.settings = result.settings;
    machine.rawSettings = result.rawSettings;
    machine.status = result.status;
    machine.recognition = classifyRecognition(result.rawSettings);

    m_machines.push_back(machine);
    emit machineFound(machine);
    probeNext();
}

void MachineDiscovery::onIdentifyFailed(GrblIdentifyResult result)
{
    emit portRejected(m_currentLocation, result.failureReason, result.failureDetail);
    probeNext();
}

void MachineDiscovery::onPortDisappeared(const DiscoveredPort& port)
{
    const auto it = std::find_if(m_machines.begin(), m_machines.end(),
        [&](const DiscoveredMachine& m) { return m.port.systemLocation == port.systemLocation; });
    if (it == m_machines.end()) return; // a queued/mid-probe candidate -- GrblIdentifier's own
                                         // transport error handling already turns that into
                                         // a `failed` signal, so probeNext() is reached either way.
    m_machines.erase(it);
    emit machineLost(port.systemLocation);
}
