#pragma once

#include <QByteArray>
#include <QString>
#include <optional>
#include <vector>

// GRBL and its forks differ in details, not in kind (CAM-ARCHITECTURE.md
// §D.2) -- one dialect struct + a small table, not a subclass per fork.
// Phase 1 shipped exactly one entry, grbl 1.1; phase 2 (§F) adds grblHAL
// and FluidNC as table entries, both still `$n=v`/G2-G3/M3-M4 compatible
// at the protocol level -- Marlin and Smoothieware stay out (§H.4):
// Marlin's settings model isn't `$n=v` at all (`settingsViaDollar` is
// where that would surface), and neither has been run against real
// hardware (§H's "cannot be validated without hardware" list applies to
// grblHAL/FluidNC too -- the table entry below is the documented best
// understanding of each protocol, not a tested claim).
enum class LineEnding { LF, CRLF };

inline QByteArray lineEndingBytes(LineEnding ending)
{
    return ending == LineEnding::CRLF ? QByteArrayLiteral("\r\n") : QByteArrayLiteral("\n");
}

struct GrblDialect {
    QString id;
    QString displayName;
    bool supportsM4Dynamic = false;   // grbl 1.1f+ / grblHAL; Marlin differs
    bool supportsG2G3 = true;
    bool statusReportsWco = false;    // work-coordinate offset in <...>
    bool supportsRealtimeOverrides = false; // 0x90-0x9F feed/power overrides
    bool settingsViaDollar = true;    // Marlin uses M-codes instead
    QString laserOnConstant = QStringLiteral("M3");
    QString laserOnDynamic;           // empty where unsupported
    QString laserOff = QStringLiteral("M5");
    // Air assist, which on every grbl-family board is the flood-coolant pin:
    // M8 on, M9 off. EMPTY means the dialect cannot express it, and the
    // compiler then emits nothing at all rather than a line the controller
    // would answer error:20 to -- which, mid-job, halts the run.
    QString airAssistOn;
    QString airAssistOff;
    // THE RX WINDOW TO USE UNTIL THE BOARD STATES ITS OWN. A fallback, not a
    // claim: `$I`'s `[OPT:flags,blocks,rxBytes]` is where the real figure
    // comes from, and GrblSession promotes to it the moment that line
    // arrives. What is left here is what to stream against on a board that
    // does not answer `$I`, or whose answer carries no third field -- so it
    // has to be the SMALLEST any board in the family could have, because the
    // cost of guessing high is an overflowed RX buffer, and an overflowed
    // GRBL RX buffer drops characters mid-line.
    int defaultPlanningBufferBytes = 127; // grbl's own RX_BUFFER_SIZE 128, minus the terminator
    LineEnding lineEnding = LineEnding::LF;
    // The most characters one line may hold once spaces and comments are
    // stripped (which is how grbl counts them): grbl 1.1's LINE_BUFFER_SIZE
    // is 80 including the terminator, so 79. Past it the line is reported
    // as error:1 and -- mid-job -- halts the run, so GrblCommandInterpreter
    // refuses it before it goes out.
    int maxLineLength = 79;
};

// Phase 1's only dialect, still the default everywhere a profile has not
// named a model.
inline const GrblDialect& grbl11Dialect()
{
    static const GrblDialect dialect = [] {
        GrblDialect d;
        d.id = QStringLiteral("grbl-1.1");
        d.displayName = QStringLiteral("grbl 1.1");
        d.supportsM4Dynamic = true;
        d.supportsG2G3 = true;
        d.statusReportsWco = true;
        d.supportsRealtimeOverrides = true;
        d.settingsViaDollar = true;
        d.laserOnConstant = QStringLiteral("M3");
        d.laserOnDynamic = QStringLiteral("M4");
        d.laserOff = QStringLiteral("M5");
        d.airAssistOn = QStringLiteral("M8");
        d.airAssistOff = QStringLiteral("M9");
        d.defaultPlanningBufferBytes = 127;
        d.lineEnding = LineEnding::LF;
        return d;
    }();
    return dialect;
}

// grblHAL: a superset of grbl 1.1 (ARM/ESP32 ports), same `$n=v` settings
// model and `M3`/`M4`/`M5` laser commands, and on most boards a larger
// serial RX buffer -- but only on most. This entry used to assert 255 for
// every one of them (grblHAL's commonly-cited default, never measured here),
// and a fallback that is larger than the real buffer is the one error in
// this table that corrupts G-code: an iMXRT or STM32 port built with a
// 128-byte RX buffer, streamed against a 255-byte window, overflows and
// DROPS characters, turning a queued "G1 X100 Y50" into a different,
// syntactically valid move. So the fallback is grbl's floor, and the real
// size is read from `[OPT:...,blocks,rxBytes]` at connect
// (GrblSession::handleLine's BuildInfo branch) -- which is also how a board
// with a 1 KB buffer gets to use it.
inline const GrblDialect& grblHalDialect()
{
    static const GrblDialect dialect = [] {
        GrblDialect d;
        d.id = QStringLiteral("grblhal");
        d.displayName = QStringLiteral("grblHAL");
        d.supportsM4Dynamic = true;
        d.supportsG2G3 = true;
        d.statusReportsWco = true;
        d.supportsRealtimeOverrides = true;
        d.settingsViaDollar = true;
        d.laserOnConstant = QStringLiteral("M3");
        d.laserOnDynamic = QStringLiteral("M4");
        d.laserOff = QStringLiteral("M5");
        d.airAssistOn = QStringLiteral("M8");
        d.airAssistOff = QStringLiteral("M9");
        d.defaultPlanningBufferBytes = 127; // promoted from [OPT:...] -- see above
        d.lineEnding = LineEnding::LF;
        d.maxLineLength = 257; // grblHAL's LINE_BUFFER_SIZE is 258
        return d;
    }();
    return dialect;
}

// FluidNC (ESP32): keeps grbl's streaming protocol and `M3`/`M4`/`M5`
// laser commands for compatibility, but its persistent configuration is
// YAML, not `$n=v` -- `settingsViaDollar` is left true here only for the
// RUNTIME `$`/`?`/realtime-byte handshake (§B.12), which FluidNC documents
// as grbl-compatible; reading/writing the YAML config itself is out of
// scope (nothing in GrblSettings parses YAML). Unvalidated on real
// hardware, same as grblHAL (§H.4).
inline const GrblDialect& fluidNcDialect()
{
    static const GrblDialect dialect = [] {
        GrblDialect d;
        d.id = QStringLiteral("fluidnc");
        d.displayName = QStringLiteral("FluidNC");
        d.supportsM4Dynamic = true;
        d.supportsG2G3 = true;
        d.statusReportsWco = true;
        d.supportsRealtimeOverrides = true;
        d.settingsViaDollar = true;
        d.laserOnConstant = QStringLiteral("M3");
        d.laserOnDynamic = QStringLiteral("M4");
        d.laserOff = QStringLiteral("M5");
        d.airAssistOn = QStringLiteral("M8");
        d.airAssistOff = QStringLiteral("M9");
        d.defaultPlanningBufferBytes = 127;
        d.lineEnding = LineEnding::LF;
        return d;
    }();
    return dialect;
}

// Every dialect this backend offers (GrblBackend::models(), §C.8) --
// adding one more is a table entry here, nothing else (§D.2).
inline const std::vector<const GrblDialect*>& allGrblDialects()
{
    static const std::vector<const GrblDialect*> dialects = {
        &grbl11Dialect(), &grblHalDialect(), &fluidNcDialect()};
    return dialects;
}

// Resolves a MachineProfile::backendModel id to its dialect table entry.
// Empty/unknown returns nullopt rather than guessing grbl 1.1 -- the
// caller (GrblCompiler::compile(), §D.2) decides the fallback so the
// "no model chosen yet" and "model chosen but misspelled" cases stay
// distinguishable if that ever matters.
inline std::optional<GrblDialect> dialectById(const QString& id)
{
    if (id.isEmpty())
        return std::nullopt;
    for (const GrblDialect* d : allGrblDialects()) {
        if (d->id == id)
            return *d;
    }
    return std::nullopt;
}
