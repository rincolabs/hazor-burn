#pragma once

#include <QString>
#include <cstdint>

// How to reach a connected machine (CAM-ARCHITECTURE.md §D.1). The same
// transport kind serves different controller families (TCP: GRBL and
// Ruida) and the same family serves different transports (GRBL: serial,
// TCP), which is why this is its own small value type rather than a field
// on MachineHardware or baked into a backend.
// Virtual is not a link at all: it addresses the grblHAL firmware compiled
// into this application (src/machine/simulator/). It is a TransportKind rather
// than a separate backend because that is exactly what varies -- the controller
// family, its protocol and its flow control are the real GRBL ones, reached
// through function calls and memory instead of a wire.
enum class TransportKind { Serial, Tcp, Udp, Usb, Virtual };

struct TransportConfig {
    TransportKind kind = TransportKind::Serial;

    // Serial
    QString serialPort;
    int baudRate = 115200;

    // Tcp / Udp
    QString host;
    std::uint16_t port = 0;

    // Usb (phase 3+: Ruida, galvo)
    std::uint16_t usbVendorId = 0;
    std::uint16_t usbProductId = 0;
};
