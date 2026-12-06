#pragma once

#include <QMetaType>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTimer>
#include <cstdint>
#include <vector>

// What the OS reports about one serial port (feat-discovery-machine.md §3's
// Discover step) -- metadata only, never a connection. systemLocation is
// the canonical port target TransportConfig::serialPort and
// SerialTransport::open() want (e.g. "/dev/ttyUSB0" on Linux, "COM3" on
// Windows -- normalized via normalizeSerialPortLocation() so "\\\\.\\COM3",
// "com3", and "COM3" all compare equal and display cleanly); portName is
// the short OS name (e.g. "ttyUSB0" / "COM3").
QString normalizeSerialPortLocation(const QString& location);

struct DiscoveredPort {
    QString portName;
    QString systemLocation;
    QString description;
    QString manufacturer;
    QString serialNumber;
    bool hasVendorId = false;
    std::uint16_t vendorId = 0;
    bool hasProductId = false;
    std::uint16_t productId = 0;
    QString byIdPath; // /dev/serial/by-id/... when resolvable (Linux only)

    // An active IDeviceSession already holds this port open (set via
    // DeviceDiscovery::setBusyPorts(), §1's "não abrir repetidamente portas
    // já utilizadas por uma sessão ativa") -- informational for the UI,
    // never acted on by DeviceDiscovery itself (it never opens anything).
    bool busy = false;

    bool operator==(const DiscoveredPort& other) const
    {
        return portName == other.portName && systemLocation == other.systemLocation
            && description == other.description && manufacturer == other.manufacturer
            && serialNumber == other.serialNumber && hasVendorId == other.hasVendorId
            && vendorId == other.vendorId && hasProductId == other.hasProductId
            && productId == other.productId && byIdPath == other.byIdPath && busy == other.busy;
    }
};

// Enumerates serial ports as an application-level service (one instance,
// like MachineStore) rather than something each dialog owns -- the Add
// Machine wizard, Manage Machines, MachinePanel and the reconnection flow
// (feat-discovery-machine.md §5) all watch the SAME list instead of each
// polling the OS independently. NEVER opens a port -- only reads
// QSerialPortInfo metadata -- so it can run whenever something is watching
// without risking an active session or job (§5's "não interferir na
// comunicação de uma máquina já conectada").
//
// QSerialPortInfo has no cross-platform hotplug signal, so polling is the
// only portable option; the timer runs only while at least one subscriber
// is registered (ref-counted by subscribe()/unsubscribe()), so an idle app
// with no discovery UI open does no polling at all.
class DeviceDiscovery : public QObject {
    Q_OBJECT

public:
    static DeviceDiscovery& instance();

    void subscribe();   // ref-counted: starts polling on the first caller
    void unsubscribe();

    // Forces an immediate rescan (e.g. a user-pressed Refresh), independent
    // of subscription state or the poll interval.
    void refreshNow();

    const std::vector<DiscoveredPort>& ports() const { return m_ports; }

    // Ports an active IDeviceSession already holds -- the caller
    // (MainWindow, wired to MachineController's connection state) is
    // responsible for keeping this in sync; DeviceDiscovery only reflects
    // it in DiscoveredPort::busy, it never decides this on its own.
    void setBusyPorts(const QSet<QString>& systemLocations);

signals:
    void portAppeared(DiscoveredPort port);
    void portDisappeared(DiscoveredPort port);
    void portsChanged(std::vector<DiscoveredPort> ports);

private:
    DeviceDiscovery();
    void poll();

    QTimer m_timer;
    int m_subscriberCount = 0;
    std::vector<DiscoveredPort> m_ports;
    QSet<QString> m_busyPorts;
};

Q_DECLARE_METATYPE(DiscoveredPort)
