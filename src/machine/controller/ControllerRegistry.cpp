#include "ControllerRegistry.hpp"

ControllerRegistry& ControllerRegistry::instance()
{
    static ControllerRegistry registry;
    return registry;
}

void ControllerRegistry::registerBackend(std::unique_ptr<IControllerBackend> backend)
{
    if (!backend) return;
    // Re-registering the same id (e.g. a test constructing its own
    // registry-adjacent setup twice) replaces rather than duplicates.
    const QString id = backend->id();
    for (auto& existing : m_backends) {
        if (existing->id() == id) {
            existing = std::move(backend);
            return;
        }
    }
    m_backends.push_back(std::move(backend));
}

const IControllerBackend* ControllerRegistry::backendById(const QString& id) const
{
    for (const auto& backend : m_backends)
        if (backend->id() == id) return backend.get();
    return nullptr;
}
