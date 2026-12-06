#pragma once

#include "IControllerBackend.hpp"

#include <memory>
#include <vector>

// Runtime backend registry (CAM-ARCHITECTURE.md §C.1 rule 3: "Backends
// depend on machine_lib; machine_lib never depends on a backend...
// Registration is runtime, through a registry the application populates
// at startup"). main.cpp registers GrblBackend explicitly on startup --
// deliberately NOT via a static-initializer self-registration trick,
// because a translation unit inside a STATIC library can be dropped
// entirely by the linker if nothing else in the program references a
// symbol from it, silently losing the registration. An explicit call from
// code that is definitely linked (main.cpp) has no such failure mode.
class ControllerRegistry {
public:
    static ControllerRegistry& instance();

    void registerBackend(std::unique_ptr<IControllerBackend> backend);
    const IControllerBackend* backendById(const QString& id) const;
    const std::vector<std::unique_ptr<IControllerBackend>>& backends() const { return m_backends; }

private:
    ControllerRegistry() = default;

    std::vector<std::unique_ptr<IControllerBackend>> m_backends;
};
