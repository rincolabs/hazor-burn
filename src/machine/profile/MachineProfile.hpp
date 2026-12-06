#pragma once

#include "MachineHardware.hpp"
#include "TransportConfig.hpp"
#include "UserMachineConfig.hpp"
#include "CalibrationData.hpp"
#include "DeviceIdentity.hpp"
#include "ControllerSettingsSnapshot.hpp"
#include <QHash>
#include <QString>
#include <cstdint>

// A REGISTERED MACHINE (CAM-ARCHITECTURE.md §C.2): hardware + which backend
// drives it + how to reach it + the user's choices + calibration. THIS is
// what gets persisted and listed in the UI — promotes NewDocumentDialog's
// old MachinePreset (name + work area only, §A.3.4) into a real model.
using MachineId = std::uint64_t;
inline constexpr MachineId kInvalidMachineId = 0;

struct MachineProfile {
    MachineId id = kInvalidMachineId;
    QString name;
    QString backendId;    // "grbl", "ruida", "galvo-jcz" — empty until a backend exists to set it
    QString backendModel; // dialect/model within the family, e.g. "grbl-1.1"
    // The catalogued MachineModel (MachineModelStore) this registered machine
    // IS one of -- "Two Trees TS2-10", say. Distinct from `hardware.model`
    // (free text, shown as a fallback while this is unset): this is what
    // ties the machine to built-in OperationPresets (feat-preset-manager.md),
    // never the free text, so renaming hardware.model cannot silently
    // detach a profile from its presets. 0 = not pointed at a catalog entry.
    std::uint64_t modelId = 0;
    MachineHardware hardware;
    TransportConfig transport;
    UserMachineConfig user;
    CalibrationData calibration;
    DeviceIdentity device;                          // last confirmed physical controller (§9)
    ControllerSettingsSnapshot controllerSettings;   // last known/verified $n values (§3)

    // Edit Machine's Firmware tab (GrblSettingsCatalog.hpp), keyed by the `n`
    // in `$n`. firmwareValues is the offline copy: the last full snapshot the
    // tab has ever known for this machine, shown even when nothing is
    // connected. firmwareBackup is captured once, from the first real read
    // this profile ever gets, and never overwritten after -- what a future
    // "restore to default" restores. Both empty until the Firmware tab has
    // actually talked to this machine.
    QHash<int, double> firmwareValues;
    QHash<int, double> firmwareBackup;
    // Original text of string-typed `$n=v` settings (WiFi SSID/password, etc.)
    // that cannot be represented losslessly as a double in firmwareValues.
    QHash<int, QString> firmwareTextValues;
    QHash<int, QString> firmwareTextBackup;
};
