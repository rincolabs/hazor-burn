#pragma once

#include "machine/controller/IControllerBackend.hpp"

// GRBL's registry entry (CAM-ARCHITECTURE.md §D.2) -- the only backend
// phase 1 ships (§F, §H: "GRBL is the only controller this plan ships").
// Owns transport construction: createSession() builds the right
// ITransport for profile.transport.kind and reparents it onto the new
// GrblSession (Qt ownership), since GrblSession itself stays agnostic
// about who constructed its transport (the same constructor also accepts
// an externally-owned MockTransport in tests).
class GrblBackend : public IControllerBackend {
public:
    QString id() const override;
    QString displayName() const override;
    std::vector<ControllerModel> models() const override;
    std::vector<TransportKind> transports() const override;
    ControllerCapabilities capabilitiesFor(const MachineProfile& profile) const override;
    std::unique_ptr<IJobCompiler> createCompiler() const override;
    std::unique_ptr<IDeviceSession> createSession(const MachineProfile& profile) const override;
};

// Explicit startup registration (CAM-ARCHITECTURE.md §C.1 rule 3: "the
// application populates" the registry) -- called once from main.cpp, not
// via static-initializer self-registration. See ControllerRegistry.hpp
// for why a static initializer inside a static library is the wrong tool
// here.
void registerGrblBackend();
