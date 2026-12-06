#pragma once

#include "DitheredRaster.hpp"
#include "geometry/PointUm.hpp"
#include "operations/OperationParams.hpp"
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

// Raster traversal (CAM-ARCHITECTURE.md §B.5, §F phase 2), ported from
// MeerK40t's tools/rasterplotter.py (MIT) -- see licenses/MeerK40t-MIT.txt.
// Only the modern (non-"legacy m2nano") horizontal/vertical traversals are
// ported, matching OperationParams::ScanMethod's own stated phase boundary:
// Crosshatch/Diagonal/Spiral are named there for forward compatibility but
// not implemented before phase 5 (B.5's greedy-neighbour/crossover/spiral/
// diagonal traversals are explicitly deferred too).
namespace cam {

struct RasterScanParams {
    geometry::PointUm origin;  // work-space µm position of pixel column/row 0
    units::Micron stepX = 0;   // µm per pixel column
    units::Micron stepY = 0;   // µm per pixel row
    units::Micron overscanUm = 0;
    // Encodes axis AND directionality together (mirrors RasterSeg::method,
    // §F phase 2) -- a separate `bidirectional` bool would just restate
    // half of what this already says, and risk going out of sync with it.
    ScanMethod method = ScanMethod::HorizontalBidirectional;
};

// One travel/cut sample in work-space µm. `on` false = travel (laser off);
// true = cut/burn to this point FROM the previous emitted sample. Mirrors
// MeerK40t's (x, y, on) triples (§B.5), plus the modulation the Grayscale
// and Newsprint modes need.
//
// `intensity` is the burn intensity of the run this sample ends (0..255,
// DitheredRaster's domain): a compiler scales the operation's power by it.
// `on` is exactly `intensity > 0`, so a binary raster behaves identically to
// before -- the whole chain is one run at 255 and nothing sees a new case.
struct RasterSample {
    geometry::PointUm pos;
    bool on = false;
    std::uint8_t intensity = 0;
    // True when this off-sample is the scan-axis overscan acceleration or
    // deceleration ramp rather than an inter-line step or blank-space skip.
    // The compiler emits overscan ramps as G1 F<speed> S0 at the engraving
    // feed rate so the head accelerates smoothly to speed before the
    // first lit pixel instead of overshooting at rapid G0 speed.
    bool overscan = false;
};

// Whether this traversal is implemented at all -- the four Horizontal/
// Vertical variants are, Crosshatch/Diagonal/Spiral are phase 5 (§F).
// Public so a caller can refuse the job BEFORE generating anything
// (JobValidator) instead of discovering it mid-compile.
bool isScanMethodSupported(ScanMethod method);

// THE TRAVERSAL, PULLED ONE SAMPLE AT A TIME.
//
// Same walk scanRaster() has always performed -- that function is now five
// lines on top of this class -- turned inside out so the CONSUMER paces it.
// §C.6 promised laziness end to end and a visitor could not deliver it: a
// compiler driven by a callback has nowhere to put the G-code it produces
// except a list, and for a 300 dpi photograph that list is millions of
// allocations standing between the user and the first byte on the wire.
// Pulling instead, the compiler takes one sample, emits one line, hands it
// over and keeps nothing.
//
// Memory is O(one scanline's chain list), never O(width*height): the only
// container is the current line's pixel chains, rebuilt per line.
class RasterScanCursor {
public:
    // Non-owning -- the raster must outlive the cursor. For a caller whose
    // raster is a local (scanRaster() itself, a test).
    RasterScanCursor(const DitheredRaster& raster, const RasterScanParams& params);
    // Owning, for a cursor that outlives the call that built it: a compiled
    // job streams for as long as the burn takes, and RasterSeg already holds
    // its source by shared_ptr for the same reason.
    RasterScanCursor(std::shared_ptr<const DitheredRaster> raster, const RasterScanParams& params);

    // False when this cursor will never produce a sample: an unsupported
    // `method` (isScanMethodSupported), an empty raster, or one with no lit
    // pixel anywhere. next() then simply reports no samples, which is
    // exactly what scanRaster() emits for the same inputs.
    bool isValid() const { return m_valid; }

    // Writes the next sample and returns true, or returns false once the
    // traversal is over. The sequence is byte-for-byte the one scanRaster()
    // visits, for every method, overscan and directionality.
    bool next(RasterSample& out);

    // 0..1 by SCANLINE -- how many of the non-blank lines the cursor has
    // left behind. O(1) and monotonic, which is what a progress bar needs;
    // a sample-exact fraction would mean counting the samples first, i.e.
    // the materialization this class exists to avoid.
    double progress() const;

    // Non-blank scanlines in this traversal: progress()'s denominator, and
    // the weight a compiler can give a whole RasterSeg next to a LineSeg
    // without expanding either. Known at construction, O(1) to read.
    int scanlineCount() const;

private:
    using Chain = std::pair<int, int>; // inclusive pixel-index range, all "on"
    enum class Phase { Line, Chain, Run, LineEnd, Done };

    void init();
    bool step();                   // one atomic action; false once the walk is over
    void buildChains();
    void emitLinePrologue();
    void push(geometry::PointUm pos, bool on, std::uint8_t intensity = 0, bool overscan = false);

    bool lineHasOn(int line) const;
    std::uint8_t pixel(int scanIndex, int line) const;
    // Scan-axis and line-axis pixel coordinates (fractional: a pixel's
    // bounds are [-0.5, +0.5] around its centre) to work space.
    geometry::PointUm at(double scan, double line) const;
    const Chain& chainAt(std::size_t cursor) const;
    double edgeStart() const { return m_forward ? -0.5 : 0.5; }
    double edgeEnd() const { return m_forward ? 0.5 : -0.5; }

    std::shared_ptr<const DitheredRaster> m_owned;
    const DitheredRaster* m_raster = nullptr;
    RasterScanParams m_params;

    bool m_valid = false;
    // Horizontal: the scan axis is X and a "line" is a row. Vertical is the
    // exact transpose, which is why one walk covers both instead of the two
    // near-identical copies this replaced.
    bool m_alongX = true;
    bool m_bidirectional = true;
    bool m_hasOverscan = false;
    double m_overscanPx = 0.0;
    int m_scanN = 0;               // pixels along the scan axis
    int m_lineLo = 0, m_lineHi = -1;
    int m_line = 0;
    bool m_forward = true;
    bool m_first = true;
    double m_lastScan = 0.0;
    std::vector<Chain> m_chains;   // the current line's, and nothing else
    std::size_t m_chainCursor = 0;
    int m_runPixel = 0, m_runTo = 0, m_runStep = 1;
    Phase m_phase = Phase::Line;
    // One step() can produce up to three samples (a line prologue's
    // pullback + climb + lead-in); next() hands them out one at a time.
    std::array<RasterSample, 3> m_out{};
    int m_outCount = 0, m_outIdx = 0;
};

// Lazy by construction (§C.6): `visit` is invoked once per sample as the
// scan proceeds; nothing in here materializes the whole sequence. A caller
// that wants the full list (a test, say) may still collect it into a
// vector from its own callback -- that cost is the caller's choice.
//
// Returns false, emitting nothing, for a `method` this stage does not
// implement (see isScanMethodSupported) -- an assert() used to stand there,
// which NDEBUG erases from the release build users actually run.
//
// Five lines over RasterScanCursor, so there is ONE traversal: every
// caller and every test of this function is also a test of the cursor the
// GRBL compiler streams from.
bool scanRaster(const DitheredRaster& raster, const RasterScanParams& params,
                const std::function<void(const RasterSample&)>& visit);

} // namespace cam
