#pragma once

#include "CompiledJob.hpp"
#include "machine/profile/MachineProfile.hpp"

#include <atomic>
#include <memory>

// PURE (CAM-ARCHITECTURE.md §C.8): no I/O, no sockets, no timers -- fully
// unit-testable against golden files (grbl_golden_gcode). One instance per
// connected machine's backend family; GrblBackend::createCompiler() is
// phase 1's only product implementor until the Phase 1 blob-delivery
// probe (test-only, §F step 12) exercises a second one.
class IJobCompiler {
public:
    virtual ~IJobCompiler() = default;
    virtual ControllerCapabilities capabilities() const = 0;
    // Refuses with a reason rather than silently degrading (§C.8).
    //
    // `cancel` is the same abort token machine::planJob() takes, and is here
    // for the same reason: this stage is proportional to the job, a dithered
    // photograph is millions of G-code lines, and the Preview runs it on a
    // worker thread with a Cancel button in front of the user. Without it
    // Cancel was accepted by the dialog and then ignored for as long as the
    // compile took -- and because one worker thread serialises the requests,
    // the NEXT preview sat behind it doing nothing, which is what "I cancelled
    // and tried again and it hung" actually was. Giving up returns no job and
    // NO error message: a cancellation is not a refusal, and nothing should be
    // reported to a user who asked for it. Still pure (§C.8) -- an atomic
    // flag is read, not I/O.
    virtual CompileResult compile(const cam::Toolpath& toolpath, const MachineProfile& profile,
                                  const std::atomic<bool>* cancel = nullptr) = 0;

    // The same call for a caller that already holds the toolpath by
    // shared_ptr -- which every product caller does (MachineController's
    // PlanOutcome, SimulationBuilder's worker). A LAZY stream outlives
    // compile() by the whole length of the burn and has to read the
    // toolpath while it streams, so the alternative to sharing ownership
    // here is copying every segment of a job that can hold millions of
    // them. Default-implemented by forwarding, so a backend with nothing
    // to gain from it (the blob-delivery probe, a Ruida compiler that must
    // see the whole job anyway) implements only the reference form.
    virtual CompileResult compile(std::shared_ptr<const cam::Toolpath> toolpath,
                                  const MachineProfile& profile,
                                  const std::atomic<bool>* cancel = nullptr)
    {
        if (!toolpath) {
            CompileResult result;
            result.errorMessage = QStringLiteral("Compiler was handed a null toolpath");
            return result;
        }
        return compile(*toolpath, profile, cancel);
    }
};
