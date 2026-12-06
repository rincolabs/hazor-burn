#pragma once

#include "IDeviceSession.hpp"
#include "IJobCompiler.hpp"
#include "machine/profile/TransportConfig.hpp"

#include <QString>
#include <memory>
#include <vector>

// The registry entry: one per controller family (CAM-ARCHITECTURE.md §C.8).
// A dialect/model within the family (grbl-1.1, grblhal, ...) is NOT a
// separate backend -- it is one of `models()`, consumed by
// createCompiler()/createSession() to pick the right table entry (§D.2).
struct ControllerModel {
    QString id;          // "grbl-1.1", "grblhal"
    QString displayName;
};

class IControllerBackend {
public:
    virtual ~IControllerBackend() = default;
    virtual QString id() const = 0;          // "grbl"
    virtual QString displayName() const = 0; // "GRBL"
    virtual std::vector<ControllerModel> models() const = 0;
    virtual std::vector<TransportKind> transports() const = 0;
    virtual ControllerCapabilities capabilitiesFor(const MachineProfile& profile) const = 0;
    virtual std::unique_ptr<IJobCompiler> createCompiler() const = 0;
    virtual std::unique_ptr<IDeviceSession> createSession(const MachineProfile& profile) const = 0;
};
