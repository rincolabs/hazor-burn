#include "DeviceDiscovery.hpp"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSerialPortInfo>
#include <algorithm>

namespace {

// /dev/serial/by-id/* are symlinks to the same device nodes
// QSerialPortInfo::systemLocation() reports -- resolving the reverse
// mapping is what lets a MachineProfile remember a port stably across
// replugs (feat-discovery-machine.md §9: "/dev/ttyUSB0 pode se tornar
// /dev/ttyUSB1"). Linux-only.
QString resolveByIdPath(const QString& systemLocation)
{
#ifdef Q_OS_LINUX
    QDir byIdDir(QStringLiteral("/dev/serial/by-id"));
    if (!byIdDir.exists()) return {};

    const QString canonicalTarget = QFileInfo(systemLocation).canonicalFilePath();
    if (canonicalTarget.isEmpty()) return {};

    const auto entries = byIdDir.entryInfoList(QDir::NoDotAndDotDot | QDir::System | QDir::Files);
    for (const QFileInfo& entry : entries) {
        if (entry.isSymLink() && entry.symLinkTarget() == canonicalTarget)
            return entry.filePath();
    }
#else
    Q_UNUSED(systemLocation)
#endif
    return {};
}

DiscoveredPort buildPort(const QSerialPortInfo& info, const QSet<QString>& busyPorts)
{
    DiscoveredPort port;
    port.portName = info.portName();
    port.systemLocation = normalizeSerialPortLocation(info.systemLocation());
    port.description = info.description();
    port.manufacturer = info.manufacturer();
    port.serialNumber = info.serialNumber();
    port.hasVendorId = info.hasVendorIdentifier();
    port.vendorId = port.hasVendorId ? info.vendorIdentifier() : 0;
    port.hasProductId = info.hasProductIdentifier();
    port.productId = port.hasProductId ? info.productIdentifier() : 0;
    port.byIdPath = resolveByIdPath(port.systemLocation);
    port.busy = busyPorts.contains(port.systemLocation);
    return port;
}

} // namespace

QString normalizeSerialPortLocation(const QString& location)
{
    const QString trimmed = location.trimmed();
    // On Windows QSerialPortInfo::systemLocation() returns "\\\\.\\COM3",
    // whereas users type "COM3" or "com3". QSerialPort::setPortName()
    // accepts uppercase "COM1".."COM256" directly (and prepends "\\\\.\\"
    // internally only when the prefix is uppercase "COM"), so normalizing to
    // "COM<N>" fixes COM10+ typed in lowercase, keeps UI labels readable,
    // and guarantees exact matching across DeviceDiscovery, setBusyPorts(),
    // manual identification, and replug detection.
    static const QRegularExpression winComRe(QStringLiteral(R"(^(?:\\\\\.\\)?(COM\d+)$)"),
                                             QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = winComRe.match(trimmed);
    if (match.hasMatch())
        return match.captured(1).toUpper();
    return trimmed;
}

DeviceDiscovery& DeviceDiscovery::instance()
{
    static DeviceDiscovery inst;
    return inst;
}

DeviceDiscovery::DeviceDiscovery()
{
    m_timer.setInterval(1000);
    connect(&m_timer, &QTimer::timeout, this, &DeviceDiscovery::poll);
}

void DeviceDiscovery::subscribe()
{
    if (m_subscriberCount++ == 0) {
        poll(); // first subscriber gets an immediate reading, not a 1s wait
        m_timer.start();
    }
}

void DeviceDiscovery::unsubscribe()
{
    if (m_subscriberCount == 0) return; // defensive: never go negative
    if (--m_subscriberCount == 0)
        m_timer.stop();
}

void DeviceDiscovery::refreshNow()
{
    poll();
}

void DeviceDiscovery::setBusyPorts(const QSet<QString>& systemLocations)
{
    QSet<QString> normalized;
    normalized.reserve(systemLocations.size());
    for (const QString& location : systemLocations) {
        const QString canonical = normalizeSerialPortLocation(location);
        if (!canonical.isEmpty())
            normalized.insert(canonical);
    }
    if (m_busyPorts == normalized) return;
    m_busyPorts = std::move(normalized);
    poll(); // reflect the busy-flag change immediately, not on the next tick
}

void DeviceDiscovery::poll()
{
    std::vector<DiscoveredPort> next;
    for (const QSerialPortInfo& info : QSerialPortInfo::availablePorts())
        next.push_back(buildPort(info, m_busyPorts));

    const auto findByLocation = [](const std::vector<DiscoveredPort>& list, const QString& location) {
        return std::find_if(list.begin(), list.end(),
            [&](const DiscoveredPort& p) { return p.systemLocation == location; });
    };

    for (const DiscoveredPort& p : next) {
        if (findByLocation(m_ports, p.systemLocation) == m_ports.end())
            emit portAppeared(p);
    }
    for (const DiscoveredPort& old : m_ports) {
        if (findByLocation(next, old.systemLocation) == next.end())
            emit portDisappeared(old);
    }

    if (next != m_ports) {
        m_ports = std::move(next);
        emit portsChanged(m_ports);
    }
}
