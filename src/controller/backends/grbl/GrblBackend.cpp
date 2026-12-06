#include "GrblBackend.hpp"

#include "GrblCompiler.hpp"
#include "GrblSession.hpp"
#include "machine/controller/ControllerRegistry.hpp"
#include "machine/transport/SerialTransport.hpp"
#include "machine/transport/SimulatorTransport.hpp"
#include "machine/transport/TcpTransport.hpp"

QString GrblBackend::id() const { return QStringLiteral("grbl"); }
QString GrblBackend::displayName() const { return QStringLiteral("GRBL"); }

std::vector<ControllerModel> GrblBackend::models() const
{
    std::vector<ControllerModel> models;
    for (const GrblDialect* d : allGrblDialects())
        models.push_back(ControllerModel{d->id, d->displayName});
    return models;
}

std::vector<TransportKind> GrblBackend::transports() const
{
    // Virtual is intentionally absent: this list is what a user may choose for
    // a machine they are adding, and the virtual machine is not one of those --
    // there is exactly one, registered by the application itself.
    return {TransportKind::Serial, TransportKind::Tcp};
}

ControllerCapabilities GrblBackend::capabilitiesFor(const MachineProfile& profile) const
{
    // §D.2: a dialect/model within the family is one of models(), not a
    // separate backend -- resolve it from the profile the same way
    // GrblCompiler::compile() does, falling back to grbl 1.1 when the
    // profile has not chosen one yet.
    ControllerCapabilities caps =
        GrblCompiler(dialectById(profile.backendModel).value_or(grbl11Dialect())).capabilities();
    // If a prior handshake/firmware read recorded $22 on this profile, honour
    // it offline too so the UI does not claim homing before the live $$ lands.
    if (const auto it = profile.firmwareValues.constFind(22);
        it != profile.firmwareValues.constEnd()) {
        const bool homing = it.value() != 0.0;
        caps.homing = homing;
        caps.physicalHoming = homing;
    }
    return caps;
}

std::unique_ptr<IJobCompiler> GrblBackend::createCompiler() const
{
    return std::make_unique<GrblCompiler>();
}

std::unique_ptr<IDeviceSession> GrblBackend::createSession(const MachineProfile& profile) const
{
    ITransport* transport = nullptr;
    switch (profile.transport.kind) {
        case TransportKind::Serial: transport = new SerialTransport(); break;
        case TransportKind::Tcp: transport = new TcpTransport(); break;
        // The Hazor Virtual Machine: the same GrblSession, talking to the
        // firmware embedded in this application instead of to a board.
        case TransportKind::Virtual: transport = new SimulatorTransport(); break;
        case TransportKind::Udp:
        case TransportKind::Usb:
            return nullptr; // phase 3+ (Ruida/galvo); no adapter exists yet
    }
    // Same dialect resolution capabilitiesFor()/GrblCompiler use -- the
    // session reads the line ending and the planning-buffer size from it.
    auto session = std::make_unique<GrblSession>(
        transport, profile, dialectById(profile.backendModel).value_or(grbl11Dialect()));
    transport->setParent(session.get()); // Qt parent-child: the session now owns it
    return session;
}

void registerGrblBackend()
{
    ControllerRegistry::instance().registerBackend(std::make_unique<GrblBackend>());
}
