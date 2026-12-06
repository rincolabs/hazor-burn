#pragma once

#include "CommandIntent.hpp"

#include <QByteArray>
#include <memory>
#include <optional>

namespace machine::safety {

// What the guard knows about where the head is, handed to the interpreter
// so a relative move can be resolved to an absolute target. Commanded
// frame, millimetres (see AxisTarget). The offset is the controller's
// work-coordinate offset (machine = commanded + offset), the one fact a
// machine-coordinate move (GRBL's G53) needs; unknown until the controller
// reports it, and "unknown" is deliberately not zero.
struct TrackedPosition {
    std::optional<double> x;
    std::optional<double> y;
    std::optional<double> z;
    std::optional<double> offsetX;
    std::optional<double> offsetY;
    std::optional<double> offsetZ;
};

// ONE CONTROLLER FAMILY'S DECODER (docs/SAFETY-LAYER.md §3): turns what the
// session is about to write into a CommandIntent, reading it the way the
// controller would -- which for a modal protocol like G-code means
// remembering the units, distance mode, motion mode and beam state every
// earlier line established.
//
// interpret() and commit() are split on purpose. A line the guard BLOCKS
// is never sent, so it must not change the modal state either: a refused
// `G91` must not make the next absolute move read as relative. The
// interpreter computes the modal consequences during interpret() and
// applies them only when commit() is called.
class ICommandInterpreter {
public:
    virtual ~ICommandInterpreter() = default;

    // Decodes one command (one line, without its terminator) against the
    // committed modal state and the position the guard tracks.
    virtual CommandIntent interpret(const QByteArray& line, const TrackedPosition& position) = 0;
    // Applies the modal consequences of the most recent interpret().
    virtual void commit() = 0;
    // The out-of-band channel, where the family has one (GRBL's realtime
    // bytes). Never refused by the guard -- it is the operator's brake --
    // but a reset still has to be understood.
    virtual CommandIntent interpretRealtime(const QByteArray& bytes) = 0;
    // Back to the controller's power-on modal state.
    virtual void reset() = 0;
    // The controller reported its output at this level while at rest: the
    // modal beam state is corrected UPWARDS to match, so a lost "beam off"
    // line cannot leave the guard believing the beam is dark. Never down:
    // an output of zero does not clear the controller's modal power word
    // (GRBL keeps S across M5), and the next bare "beam on" fires at it.
    virtual void syncBeam(const BeamState& reported) = 0;
    // A copy carrying the same modal state. The guard judges an
    // all-or-nothing batch (a framing loop, a test pulse) on a copy and
    // adopts it only if every line passed.
    virtual std::unique_ptr<ICommandInterpreter> clone() const = 0;
};

} // namespace machine::safety
