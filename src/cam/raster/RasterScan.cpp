#include "RasterScan.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>

namespace cam {

bool isScanMethodSupported(ScanMethod method)
{
    switch (method) {
        case ScanMethod::HorizontalBidirectional:
        case ScanMethod::HorizontalUnidirectional:
        case ScanMethod::VerticalBidirectional:
        case ScanMethod::VerticalUnidirectional:
            return true;
        case ScanMethod::Crosshatch:
        case ScanMethod::Diagonal:
        case ScanMethod::Spiral:
            return false;
    }
    return false;
}

RasterScanCursor::RasterScanCursor(const DitheredRaster& raster, const RasterScanParams& params)
    : m_raster(&raster), m_params(params)
{
    init();
}

RasterScanCursor::RasterScanCursor(std::shared_ptr<const DitheredRaster> raster,
                                   const RasterScanParams& params)
    : m_owned(std::move(raster)), m_raster(m_owned.get()), m_params(params)
{
    init();
}

std::uint8_t RasterScanCursor::pixel(int scanIndex, int line) const
{
    return m_alongX ? m_raster->at(scanIndex, line) : m_raster->at(line, scanIndex);
}

bool RasterScanCursor::lineHasOn(int line) const
{
    for (int i = 0; i < m_scanN; ++i)
        if (pixel(i, line) != 0) return true;
    return false;
}

geometry::PointUm RasterScanCursor::at(double scan, double line) const
{
    // The scan axis is X for a horizontal traversal and Y for a vertical one;
    // the step applied to each coordinate is that coordinate's own, which is
    // what makes the vertical walk the exact transpose of the horizontal one.
    const double px = m_alongX ? scan : line;
    const double py = m_alongX ? line : scan;
    return geometry::PointUm{
        m_params.origin.x + static_cast<units::Micron>(std::llround(px * static_cast<double>(m_params.stepX))),
        m_params.origin.y + static_cast<units::Micron>(std::llround(py * static_cast<double>(m_params.stepY)))};
}

const RasterScanCursor::Chain& RasterScanCursor::chainAt(std::size_t cursor) const
{
    // Chains are always built in ascending index order; a right-to-left or
    // bottom-to-top sweep walks the same list backwards rather than
    // rebuilding it.
    return m_forward ? m_chains[cursor] : m_chains[m_chains.size() - 1 - cursor];
}

void RasterScanCursor::push(geometry::PointUm pos, bool on, std::uint8_t intensity, bool overscan)
{
    m_out[static_cast<std::size_t>(m_outCount++)] = RasterSample{pos, on, intensity, overscan};
}

void RasterScanCursor::init()
{
    if (!m_raster) return;
    switch (m_params.method) {
        case ScanMethod::HorizontalBidirectional:  m_alongX = true;  m_bidirectional = true;  break;
        case ScanMethod::HorizontalUnidirectional: m_alongX = true;  m_bidirectional = false; break;
        case ScanMethod::VerticalBidirectional:    m_alongX = false; m_bidirectional = true;  break;
        case ScanMethod::VerticalUnidirectional:   m_alongX = false; m_bidirectional = false; break;
        case ScanMethod::Crosshatch:
        case ScanMethod::Diagonal:
        case ScanMethod::Spiral:
            // Reported, never asserted. These three are phase 5
            // (CAM-ARCHITECTURE.md §F) and the enum is PERSISTED, so a .hburn
            // file can carry one -- and `build.sh --config Release` defines
            // NDEBUG, which turned the assert() that used to stand here into
            // a silent no-op in exactly the build users run: the raster
            // produced nothing and the job reported success. The caller
            // decides what an unsupported method means (JobValidator refuses
            // the job; GrblCompiler refuses to compile it), which is what
            // isValid() is for.
            return;
    }

    m_scanN = m_alongX ? m_raster->width : m_raster->height;
    const int lineN = m_alongX ? m_raster->height : m_raster->width;
    if (m_scanN <= 0 || lineN <= 0) return;
    const std::size_t requiredPixels =
        static_cast<std::size_t>(m_raster->width) * static_cast<std::size_t>(m_raster->height);
    if (m_raster->pixels.size() < requiredPixels) return;

    // First/last scanline (or column) that is not entirely blank -- the blank
    // margins outside this range are never visited at all, which is the whole
    // point of B.5's chain approach ("the head never travels across empty
    // pixels").
    m_lineLo = -1;
    for (int i = 0; i < lineN; ++i) {
        if (lineHasOn(i)) { m_lineLo = i; break; }
    }
    if (m_lineLo < 0) return; // no lit pixel anywhere
    for (int i = lineN - 1; i >= 0; --i) {
        if (lineHasOn(i)) { m_lineHi = i; break; }
    }

    const units::Micron scanStep = m_alongX ? m_params.stepX : m_params.stepY;
    m_hasOverscan = m_params.overscanUm > 0 && scanStep != 0;
    m_overscanPx = m_hasOverscan
        ? static_cast<double>(m_params.overscanUm) / static_cast<double>(scanStep) : 0.0;

    // The sweep starts forward (left-to-right / top-to-bottom) on the first
    // line: there is no start-corner field to choose otherwise.
    m_forward = true;
    m_lastScan = m_forward ? -0.5 : static_cast<double>(m_scanN) - 0.5;
    m_line = m_lineLo;
    m_phase = Phase::Line;
    m_valid = true;
}

// MeerK40t's _get_pixel_chains (§B.5): consecutive non-blank pixels along
// one scanline/column collapse into a single chain.
void RasterScanCursor::buildChains()
{
    m_chains.clear();
    bool inChain = false;
    for (int i = 0; i < m_scanN; ++i) {
        if (pixel(i, m_line) != 0) {
            if (inChain) m_chains.back().second = i;
            else { m_chains.emplace_back(i, i); inChain = true; }
        } else {
            inChain = false;
        }
    }
}

// Everything emitted before the line's first chain: the orthogonal (never
// diagonal) transition from the previous line, plus the overscan lead-in's
// pull-back when this line starts further out than the last one ended.
void RasterScanCursor::emitLinePrologue()
{
    const double edge = edgeStart();
    if (m_hasOverscan) {
        // Every scanline -- including the first, unidirectional returns, and
        // lines wider than the previous one -- gets a full lead-in ramp of
        // `m_overscanPx` BEFORE the first lit pixel.
        const double leadEdge = (m_forward ? m_chains.front().first : m_chains.back().second) + edge;
        const double leadStart = m_forward ? (leadEdge - m_overscanPx) : (leadEdge + m_overscanPx);
        if (m_first) {
            m_lastScan = leadStart;
            push(at(m_lastScan, m_line), false);
        } else {
            const bool needPullback = m_forward ? (m_lastScan > leadStart) : (m_lastScan < leadStart);
            if (needPullback) {
                m_lastScan = leadStart;
                push(at(m_lastScan, m_line - 1), false);
            }
            push(at(m_lastScan, m_line), false);
            if (m_lastScan != leadStart) {
                m_lastScan = leadStart;
                push(at(m_lastScan, m_line), false);
            }
        }
        return;
    }

    if (!m_first) {
        const double lo = m_chains.front().first;
        const double hi = m_chains.back().second;
        if (m_lastScan >= lo && m_lastScan <= hi) {
            m_lastScan = m_forward
                ? (m_bidirectional ? m_chains.front().first - 1 : m_chains.back().second + 1)
                : (m_chains.back().second + 1);
            push(at(m_lastScan, m_line - 1), false);
        }
    }
    push(at(m_lastScan, m_line), false);
}

bool RasterScanCursor::step()
{
    switch (m_phase) {
        case Phase::Line: {
            if (m_line > m_lineHi) { m_phase = Phase::Done; return false; }
            buildChains();
            if (m_chains.empty()) {
                // A fully blank line inside the extent just climbs: one
                // travel sample, no sideways motion, and neither the sweep
                // direction nor `m_first` changes.
                push(at(m_lastScan, m_line), false);
                ++m_line;
                return true;
            }
            emitLinePrologue();
            m_chainCursor = 0;
            m_phase = Phase::Chain;
            return true;
        }

        case Phase::Chain: {
            if (m_chainCursor >= m_chains.size()) { m_phase = Phase::LineEnd; return true; }
            const Chain& chain = chainAt(m_chainCursor);
            const double scanStart = (m_forward ? chain.first : chain.second) + edgeStart();
            if (m_lastScan != scanStart) {
                const bool isLeadIn = m_hasOverscan && m_chainCursor == 0;
                push(at(scanStart, m_line), false, 0, isLeadIn);
            }
            m_runPixel = m_forward ? chain.first : chain.second;
            m_runTo = m_forward ? chain.second : chain.first;
            m_runStep = m_forward ? 1 : -1;
            m_phase = Phase::Run;
            return true;
        }

        case Phase::Run: {
            // One cut sample per maximal run of EQUAL intensity inside the
            // chain, so a modulated row changes power exactly where its
            // pixels do -- and a flat area or a smooth gradient collapses
            // into a handful of samples instead of one per pixel, which is
            // what keeps a grayscale scanline inside the serial link's
            // budget. A binary chain is a single run at 255 and still emits
            // the one sample it always did.
            for (int i = m_runPixel;; i += m_runStep) {
                const std::uint8_t v = pixel(i, m_line);
                const bool last = i == m_runTo;
                if (last || pixel(i + m_runStep, m_line) != v) {
                    m_lastScan = i + edgeEnd();
                    push(at(m_lastScan, m_line), true, v);
                    if (last) {
                        ++m_chainCursor;
                        m_phase = Phase::Chain;
                    } else {
                        m_runPixel = i + m_runStep;
                    }
                    return true;
                }
            }
        }

        case Phase::LineEnd: {
            if (m_hasOverscan) {
                // The lead-out ramp: a full `m_overscanPx` past the last lit
                // pixel, so the head decelerates smoothly instead of
                // stopping on it.
                m_lastScan += (m_forward ? 1.0 : -1.0) * m_overscanPx;
                push(at(m_lastScan, m_line), false, 0, /*overscan=*/true);
            }
            if (m_bidirectional) m_forward = !m_forward;
            m_first = false;
            ++m_line;
            m_phase = Phase::Line;
            return true;
        }

        case Phase::Done:
            return false;
    }
    return false;
}

bool RasterScanCursor::next(RasterSample& out)
{
    if (!m_valid) return false;
    while (true) {
        if (m_outIdx < m_outCount) {
            out = m_out[static_cast<std::size_t>(m_outIdx++)];
            return true;
        }
        m_outIdx = m_outCount = 0;
        if (!step()) return false;
    }
}

int RasterScanCursor::scanlineCount() const
{
    return m_valid ? m_lineHi - m_lineLo + 1 : 0;
}

double RasterScanCursor::progress() const
{
    const int total = scanlineCount();
    if (total <= 0) return 1.0; // nothing to do is nothing left to do
    return std::clamp(static_cast<double>(m_line - m_lineLo) / static_cast<double>(total), 0.0, 1.0);
}

bool scanRaster(const DitheredRaster& raster, const RasterScanParams& params,
                const std::function<void(const RasterSample&)>& visit)
{
    // The method check is the cursor's too (isValid()), but the two answers
    // mean different things: an unsupported pattern is a REFUSAL this
    // function reports to its caller, while a blank raster is a valid scan
    // with no samples in it.
    if (!isScanMethodSupported(params.method)) return false;
    RasterScanCursor cursor(raster, params);
    RasterSample sample;
    while (cursor.next(sample)) visit(sample);
    return true;
}

} // namespace cam
