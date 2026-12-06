#pragma once

#include "cam/Toolpath.hpp"
#include "machine/capabilities/ControllerCapabilities.hpp"

#include <QByteArray>
#include <QString>
#include <memory>
#include <vector>

// The output of stage 5, compile (CAM-ARCHITECTURE.md §C.6/§C.8) -- one of
// three payload shapes depending on the backend's delivery model, because
// the shape genuinely differs: GRBL streams; Ruida must see the whole job
// before it can write a header (§B.13); galvo takes a typed command list
// (§D.4). A single struct with three optional payload fields, rather than
// three CompiledJob subclasses, because every consumer (Spooler,
// MachineController, a test) already has to switch on `delivery` to know
// what submit() even means.

// A lazily-pulled source of streamed bytes (the GRBL path) -- extends
// §C.6's raster laziness to compilation in general so a job is never
// fully materialized in memory before it is sent. next() must not be
// called once hasNext() is false.
class IChunkSource {
public:
    virtual ~IChunkSource() = default;
    virtual bool hasNext() const = 0;
    virtual QByteArray next() = 0;

    // Progress denominator, where knowable without materializing the
    // stream (a GRBL compiler walking an already-in-memory Toolpath knows
    // its own segment count up front even though it emits lines lazily).
    // -1 means unknown; callers must tolerate that (a raster stream is the
    // case where even this is not known ahead of time, §C.6).
    virtual int totalHint() const { return -1; }

    // THE ANSWER FOR A STREAM THAT CANNOT COUNT ITSELF.
    //
    // 0..1 of the job generated so far, for the lazily-compiled case where
    // totalHint() is -1: a raster's line count is not known until the last
    // pixel has been walked, and walking it up front to find out is exactly
    // the materialization §C.6 forbids. A scanline-based fraction costs
    // nothing and still gives a progress bar a real number instead of a
    // marquee.
    //
    // Negative means unavailable. It measures lines GENERATED, which runs
    // ahead of lines executed by whatever the controller still has queued --
    // a difference worth a fraction of a percent on the million-line jobs
    // this exists for, and the reason a stream that CAN count itself should
    // answer through totalHint() instead.
    virtual double progressFraction() const { return -1.0; }
};

struct DeviceCommand {
    QString name;
    std::vector<double> args;
};

struct CompiledJob {
    ControllerCapabilities::Delivery delivery = ControllerCapabilities::Delivery::Streamed;

    // Streamed
    std::unique_ptr<IChunkSource> stream;
    // UploadedBlob
    QByteArray blob;
    // CommandList
    std::vector<DeviceCommand> commands;

    cam::JobEstimate estimate;
    std::vector<QString> warnings; // e.g. "kerf ignored: unsupported" (§C.8)
};

// compile() returns this rather than throwing or returning a raw
// CompiledJob: a backend may legitimately REFUSE (missing capability,
// nothing to emit) rather than silently degrade (§C.8, §E.3) -- `job` is
// null exactly when `errorMessage` is non-empty.
struct CompileResult {
    std::shared_ptr<CompiledJob> job;
    QString errorMessage;

    bool ok() const { return job != nullptr; }
};
