#pragma once

#include "GrblDialect.hpp"
#include "machine/controller/IJobCompiler.hpp"

// Stage 5 for the GRBL family (CAM-ARCHITECTURE.md §D.2): walks the
// Toolpath and emits G0/G1 with modal dirty-flag tracking (§B.12) -- S/F/
// G90/G21/M3-or-M4 are re-emitted only when they actually change. M3 vs
// M4 is chosen per-operation from OperationParams::powerMode (§B.12's
// lesson -- the thing raw command injection was a workaround for in
// MeerK40t). ArcSeg/QuadSeg/CubicSeg still make compile() REFUSE (§C.8,
// §E.3) rather than guess: no shape source produces arcs yet (§A.3.2), and
// shipping unverifiable geometry math (GRBL's G2/G3 need a derived arc
// center, not the 3-point form the IR stores) for a path nothing can
// exercise is the wrong trade here.
//
// compile() itself now only VALIDATES (§C.6): the G-code is produced line
// by line, as the job streams, by the IChunkSource it returns -- so a
// dithered photograph costs a few kilobytes and microseconds here instead
// of the gigabyte of QByteArrays a fully materialized job was. The lines
// are the compact modal form the professional senders emit (no spaces, no
// fixed decimals, no repeated word, G91 deltas inside a raster scanline),
// because on a 115200 baud link the line LENGTH is the engraving speed
// limit.
class GrblCompiler : public IJobCompiler {
public:
    explicit GrblCompiler(GrblDialect dialect = grbl11Dialect());

    ControllerCapabilities capabilities() const override;
    CompileResult compile(const cam::Toolpath& toolpath, const MachineProfile& profile,
                          const std::atomic<bool>* cancel = nullptr) override;
    // The form every product caller uses: the returned stream reads the
    // toolpath for as long as the job takes to send, so it shares ownership
    // of it rather than copying millions of segments. The reference
    // overload above forwards here with a copy.
    CompileResult compile(std::shared_ptr<const cam::Toolpath> toolpath,
                          const MachineProfile& profile,
                          const std::atomic<bool>* cancel = nullptr) override;

    // Fallback S-value denominator (CAM-ARCHITECTURE.md §C.2: "GRBL takes
    // S against $30 max") for callers with no MachineProfile history to
    // consult -- direct/test construction only. compile() prefers
    // `profile.controllerSettings.maxSpindleSpeed` (feat-discovery-machine.md
    // §5) when the profile carries a usable one; MachineController keeps
    // that field current from a live session before calling compile(), so
    // in product code this value is only ever read once nothing else is
    // known.
    void setMaxSpindleSpeedS(double value);

private:
    GrblDialect m_dialect;
    double m_maxSpindleSpeedS = 1000.0;
};
