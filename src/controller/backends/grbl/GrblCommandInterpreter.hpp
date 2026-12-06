#pragma once

#include "GrblDialect.hpp"
#include "machine/safety/ICommandInterpreter.hpp"

#include <QByteArrayView>
#include <memory>

// THE GRBL FAMILY'S ICommandInterpreter (docs/SAFETY-LAYER.md §3): reads
// what GrblSession is about to write the way grbl's own parser would --
// modal G-code (units, distance mode, motion mode, plane, spindle state
// and speed carried from line to line), the `$` system commands (jog,
// home, unlock, settings writes, queries) and the realtime bytes -- and
// turns each into a protocol-neutral CommandIntent for CommandGuard.
//
// Pure: no I/O, no transport, no timers. Constructed from the same
// GrblDialect the session streams with, because the line-length limit is
// the dialect's. Copyable, which is what clone() is.
//
// AND ALLOCATION-FREE on the normal path. This runs on the DEVICE thread,
// once per line a job streams (GrblSession::pumpJobStream evaluates the
// guard before the bytes go out), so a raster pays it per pixel: the
// compacted line and its words live in stack buffers interpret() hands
// down, and the numbers are read with std::from_chars where they lie. What
// does still allocate is the error text of a line that is REFUSED, which
// is a line the job stops on anyway.
class GrblCommandInterpreter : public machine::safety::ICommandInterpreter {
public:
    explicit GrblCommandInterpreter(GrblDialect dialect = grbl11Dialect());

    machine::safety::CommandIntent interpret(const QByteArray& line,
                                             const machine::safety::TrackedPosition& position) override;
    void commit() override;
    machine::safety::CommandIntent interpretRealtime(const QByteArray& bytes) override;
    void reset() override;
    void syncBeam(const machine::safety::BeamState& reported) override;
    std::unique_ptr<machine::safety::ICommandInterpreter> clone() const override;

    // The slice of grbl's parser state that changes what a LATER line
    // means. Power-on defaults are grbl's own (gc_init): G0 G17 G21 G90 G94
    // G54 M5 S0 F0.
    struct ModalState {
        enum class Motion { Rapid, Linear, ArcCw, ArcCcw, Probe, None };
        enum class Plane { XY, ZX, YZ };
        enum class Spindle { Off, Constant, Dynamic };
        Motion motion = Motion::Rapid;
        Plane plane = Plane::XY;
        bool absolute = true;      // G90 / G91
        bool inches = false;       // G21 / G20
        bool inverseTime = false;  // G94 / G93
        Spindle spindle = Spindle::Off;
        double s = 0.0;            // the modal S word
        double feedMmPerMin = 0.0; // the modal F word, already in mm/min
        int coordinateSystem = 54; // G54..G59
    };
    const ModalState& modal() const { return m_modal; }

private:
    // Views into interpret()'s own stack buffer, which outlives all three.
    machine::safety::CommandIntent interpretSystemCommand(
        QByteArrayView compact, const machine::safety::TrackedPosition& position);
    machine::safety::CommandIntent interpretJog(
        QByteArrayView body, const machine::safety::TrackedPosition& position);
    machine::safety::CommandIntent interpretGcode(
        QByteArrayView compact, const machine::safety::TrackedPosition& position);

    GrblDialect m_dialect;
    ModalState m_modal;
    // What m_modal becomes if the line most recently interpreted goes out.
    ModalState m_pending;
};
