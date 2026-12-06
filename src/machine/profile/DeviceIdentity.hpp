#pragma once

#include <QString>
#include <cstdint>

// Which physical USB/serial device a MachineProfile's controller was last
// confirmed to be (feat-discovery-machine.md §9) -- NOT how to reach it
// right now (TransportConfig::serialPort, which a Linux reconnect can
// rename from /dev/ttyUSB0 to /dev/ttyUSB1). Lets reconnection recognize
// the same board on a different port instead of asking the user again.
struct DeviceIdentity {
    std::uint16_t vendorId = 0;
    std::uint16_t productId = 0;
    QString serialNumber;    // USB iSerialNumber, when the device reports one
    QString portPathHint;    // e.g. /dev/serial/by-id/... -- stable across replugs
    QString manufacturer;
    QString description;

    bool isEmpty() const
    {
        return vendorId == 0 && productId == 0 && serialNumber.isEmpty() && portPathHint.isEmpty();
    }

    // Exact-match only (§9): VID+PID alone never counts -- many GRBL boards
    // share the same USB-serial bridge chip, so two different machines can
    // report the identical VID/PID pair. A match needs either a non-empty
    // serial number alongside VID+PID, or a stable by-id path; whichever
    // this identity has populated, the candidate must agree on all of it.
    bool matches(std::uint16_t candidateVendorId, std::uint16_t candidateProductId,
                 const QString& candidateSerialNumber, const QString& candidatePortPathHint) const
    {
        if (!portPathHint.isEmpty() && !candidatePortPathHint.isEmpty())
            return portPathHint == candidatePortPathHint;

        if (!serialNumber.isEmpty() && !candidateSerialNumber.isEmpty()) {
            return vendorId == candidateVendorId && productId == candidateProductId
                && serialNumber == candidateSerialNumber;
        }

        return false; // VID+PID alone is deliberately not a match (§9)
    }
};
