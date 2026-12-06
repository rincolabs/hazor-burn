#include "GrblCompiler.hpp"

#include "cam/raster/RasterScan.hpp"
#include "geometry/Units.hpp"
#include "machine/profile/MachineView.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <variant>

namespace {

struct Endpoints { geometry::PointUm start, end; };

// O(1) reversal (§B.2): SegmentRecord::reversed swaps which endpoint is
// "start" rather than storing reversed data.
Endpoints endpointsOf(const cam::LineSeg& seg, bool reversed)
{
    return reversed ? Endpoints{seg.b, seg.a} : Endpoints{seg.a, seg.b};
}
Endpoints endpointsOf(const cam::TravelSeg& seg, bool reversed)
{
    return reversed ? Endpoints{seg.b, seg.a} : Endpoints{seg.a, seg.b};
}

bool isVerticalScan(ScanMethod method)
{
    return method == ScanMethod::VerticalBidirectional
        || method == ScanMethod::VerticalUnidirectional;
}

// ── THE LINE, AND WHY ITS LENGTH IS A FEATURE ─────────────────────────
//
// A raster's bottleneck is not the CPU, it is the serial link: 115200 baud
// is ~11.5 kB/s, so at 0.1 mm per pixel every byte per line costs about
// 1 mm/s of achievable engraving speed. The old `G1 X123.4500 Y100.0000
// S543.1373` was 33 bytes -- a hard ceiling near 30 mm/s, which is
// starvation by arithmetic on a job asked to run at 100-300 mm/s, and
// starvation with the beam on is a burn mark.
//
// This builder is what the professional senders emit instead (
// LaserGRBL's GrblFile.cs): no spaces, no fixed decimals, no word that
// has not changed. The same pixel becomes `X0.1S543` -- 9 bytes with the
// terminator, 3.6x the throughput on the same port. GRBL strips spaces
// before counting a line against its 80-character buffer, so they were
// never anything but wire time.
//
// Formatting is integer arithmetic on a stack buffer: no QString, no
// locale, no allocation per field. The only allocation a line costs is the
// one QByteArray handed to the caller.
class LineBuilder {
public:
    void reset() { m_len = 0; }

    void text(const char* word) { put(word, std::strlen(word)); }
    void text(const QByteArray& word) { put(word.constData(), static_cast<std::size_t>(word.size())); }

    // An X/Y coordinate: micrometres in, millimetres out, with up to 3
    // decimals (1 µm is units::Micron's own resolution, and finer than any
    // laser's mechanics) and the trailing zeros and bare decimal point
    // dropped -- 12500 µm is "12.5", 10000 is "10".
    //
    // Integer arithmetic all the way, so the text is the EXACT value: no
    // double ever rounds "12.5" into "12.4999", which also makes a G91
    // delta exact (see LazyGrblChunkSource::axisWords).
    void coord(char axis, std::int64_t um)
    {
        put(axis);
        std::uint64_t magnitude;
        if (um < 0) {
            put('-');
            magnitude = static_cast<std::uint64_t>(-(um + 1)) + 1u; // INT64_MIN-safe
        } else {
            magnitude = static_cast<std::uint64_t>(um);
        }
        putUnsigned(magnitude / 1000u);
        putFraction(static_cast<unsigned>(magnitude % 1000u), 3);
    }

    // An S, F or P word: `decimals` places at most, trailing zeros dropped,
    // and nothing at all after the point when the value is whole.
    void number(char word, double value, int decimals)
    {
        put(word);
        if (!std::isfinite(value)) { put('0'); return; }
        const bool negative = value < 0.0;
        double magnitude = negative ? -value : value;
        std::uint64_t scale = 1;
        for (int i = 0; i < decimals; ++i) scale *= 10u;
        const double scaledValue = magnitude * static_cast<double>(scale);
        // Clamped rather than wrapped: an absurd F or S is JobValidator's
        // and CommandGuard's to refuse, and a silently wrapped integer
        // would hide it from both.
        const std::uint64_t scaled = scaledValue >= 9.2e18
            ? static_cast<std::uint64_t>(9.2e18)
            : static_cast<std::uint64_t>(std::llround(scaledValue));
        if (negative && scaled != 0) put('-');
        putUnsigned(scaled / scale);
        putFraction(static_cast<unsigned>(scaled % scale), decimals);
    }

    QByteArray take(const QByteArray& eol)
    {
        QByteArray out;
        out.reserve(static_cast<qsizetype>(m_len) + eol.size());
        out.append(m_buf, static_cast<qsizetype>(m_len));
        out.append(eol);
        m_len = 0;
        return out;
    }

private:
    void put(char c)
    {
        if (m_len < sizeof(m_buf)) m_buf[m_len++] = c;
    }
    void put(const char* s, std::size_t n)
    {
        for (std::size_t i = 0; i < n; ++i) put(s[i]);
    }
    void putUnsigned(std::uint64_t value)
    {
        char digits[20];
        std::size_t n = 0;
        do { digits[n++] = static_cast<char>('0' + value % 10u); value /= 10u; } while (value != 0);
        while (n > 0) put(digits[--n]);
    }
    // `fraction` as exactly `digits` decimals, trailing zeros trimmed off
    // and the point omitted when nothing is left.
    void putFraction(unsigned fraction, int digits)
    {
        if (fraction == 0 || digits <= 0) return;
        char text[8];
        for (int i = digits - 1; i >= 0; --i) {
            text[i] = static_cast<char>('0' + fraction % 10u);
            fraction /= 10u;
        }
        std::size_t n = static_cast<std::size_t>(digits);
        while (n > 1 && text[n - 1] == '0') --n;
        put('.');
        put(text, n);
    }

    // The longest line this emits is a motion word, two coordinates, an F
    // and an S -- about 55 characters with implausibly large numbers, and
    // the dialect refuses anything past 79 anyway (GrblDialect::
    // maxLineLength). 128 is room to spare, and put() clamps rather than
    // overrunning if that reasoning is ever wrong.
    char m_buf[128];
    std::size_t m_len = 0;
};

// A raster's scanline is worth more to a progress bar than a single
// LineSeg: a binary dither emits a handful of G-code lines per scanline,
// a grayscale one many more. One documented constant rather than a
// measurement, because progressFraction() is a SHAPE and not a count --
// see IChunkSource::progressFraction.
constexpr double kLinesPerScanline = 4.0;

// THE COMPILED JOB, GENERATED AS IT IS SENT (§C.6).
//
// Holds the Toolpath, the dialect and its own modal state, and produces the
// NEXT G-code line only when the consumer asks for it. What this replaced
// was a std::vector<QByteArray> of the whole job: a 300 x 300 mm grayscale
// photograph at 300 dpi is 5-12 million lines, i.e. 600 MB to 1.5 GB of
// QByteArrays and seconds of CPU before the first byte could reach the
// machine. compile() now returns in microseconds with a few kilobytes
// behind it, and the pixels are walked at the rate the controller drains
// them.
//
// Memory is O(1) in the job: one scanline's chain list inside
// RasterScanCursor, one formatting buffer, and a short queue of lines a
// single generator step produced (a segment transition is at most
// M5 + M8 + G0 + G1).
class LazyGrblChunkSource final : public IChunkSource {
public:
    LazyGrblChunkSource(std::shared_ptr<const cam::Toolpath> toolpath, GrblDialect dialect,
                        machine::MachineView view, double maxSpindleSpeedS, bool hasRaster)
        : m_toolpath(std::move(toolpath))
        , m_dialect(std::move(dialect))
        , m_view(view)
        , m_maxSpindleSpeedS(maxSpindleSpeedS)
        , m_eol(lineEndingBytes(m_dialect.lineEnding))
        , m_laserOff(m_dialect.laserOff.toUtf8())
        , m_laserOnConstant(m_dialect.laserOnConstant.toUtf8())
        , m_laserOnDynamic(m_dialect.laserOnDynamic.toUtf8())
        , m_airAssistOn(m_dialect.airAssistOn.toUtf8())
        , m_airAssistOff(m_dialect.airAssistOff.toUtf8())
    {
        // GRBL's PWM is a discrete 8-12 bit register, so an S word with
        // four decimals spends five bytes per pixel saying something the
        // controller cannot act on. Below a scale of 100 the decimals are
        // real resolution (a board whose $30 is 1 takes S0..S1), and then
        // they are kept.
        m_integerPower = m_maxSpindleSpeedS >= 100.0;
        measureWeights();
        // Pure vector jobs have no raster to expand: an allocation-free
        // dry-run counts their exact line total in O(segments), so
        // GrblSession keeps its planner-adjusted (Bf:) progress tracking
        // and starvation diagnostics instead of falling back to a raw
        // generated-fraction estimate. Raster jobs keep totalHint() == -1
        // and never touch a pixel up front (§C.6).
        if (!hasRaster)
            countVectorLines();
        fill();
    }

    bool hasNext() const override { return !m_buffered.empty(); }

    QByteArray next() override
    {
        if (m_buffered.empty()) return {};
        QByteArray out = std::move(m_buffered.front());
        m_buffered.pop_front();
        // One line is always generated ahead, which is what lets hasNext()
        // stay const and honest: "is there another line" is answered from
        // the queue rather than by running the generator inside a const
        // method.
        if (m_buffered.empty()) fill();
        return out;
    }

    // Exact emitted line count for vector-only jobs; -1 whenever the job
    // contains a raster (where counting would mean walking every pixel up
    // front, §C.6), in which case progressFraction() below takes over.
    int totalHint() const override { return m_totalHint; }

    double progressFraction() const override
    {
        if (m_phase == Phase::Done && m_buffered.empty()) return 1.0;
        if (m_totalWeight <= 0.0) return 0.0;
        double done = m_doneWeight;
        if (m_cursor) done += m_segmentWeight * m_cursor->progress();
        const double fraction = std::clamp(done / m_totalWeight, 0.0, 1.0);
        // Never report 1.0 while lines are still buffered to be pulled:
        // a short job or the final epilogue would otherwise claim 100%
        // before its last lines have even left the stream.
        return std::min(fraction, 0.999);
    }

private:
    enum class Phase { Preamble, Segments, Epilogue, Done };
    enum class Spindle { Off, Constant, Dynamic };
    // Unknown, not Rapid: the controller's real modal motion mode is
    // whatever an earlier job, jog or console line left behind, so the
    // first move states its own word rather than inheriting one.
    enum class Motion { Unknown, Rapid, Linear };

    // ── the generator ─────────────────────────────────────────────────

    void fill()
    {
        while (m_buffered.empty() && m_phase != Phase::Done)
            step();
    }

    void step()
    {
        switch (m_phase) {
            case Phase::Preamble: emitPreamble(); m_phase = Phase::Segments; return;
            case Phase::Segments: stepSegments(); return;
            case Phase::Epilogue: emitEpilogue(); m_phase = Phase::Done; return;
            case Phase::Done: return;
        }
    }

    void stepSegments()
    {
        if (m_cursor) { stepRaster(); return; }
        if (m_segment >= m_toolpath->segments.size()) {
            m_phase = Phase::Epilogue;
            return;
        }
        emitSegment(m_toolpath->segments[m_segment]);
    }

    // Advancing the segment cursor is its own step so the raster branch can
    // hold the slot open across millions of pulls, and so progressFraction()
    // has one place to credit the work from.
    void finishSegment()
    {
        m_doneWeight += m_segmentWeight;
        m_segmentWeight = 0.0;
        ++m_segment;
    }

    void emitSegment(const cam::SegmentRecord& record)
    {
        m_segmentWeight = weightOf(record);

        if (std::holds_alternative<cam::DwellSeg>(record.geom)) {
            const auto& seg = std::get<cam::DwellSeg>(record.geom);
            // Always extinguish the beam before a stationary dwell: travelTo()
            // returns early when the head is already at seg.at (every endPauseMs
            // and every pass 2+ startPauseMs on a closed contour), which would
            // otherwise emit G4 with M3 S>0 still modal.
            ensureLaserOff();
            // Air before the dwell: a start pause precedes the contour's first
            // cut, so opening the valve here lets air build before the beam
            // strikes.
            if (record.settings.value < m_toolpath->settings.size())
                setAirAssist(m_toolpath->settings[record.settings.value].airAssist);
            travelTo(toDevice(seg.at));
            m_build.reset();
            // One unit for every dwell, whichever IR segment it came from:
            // both DwellSeg::milliseconds and ControlOp::Wait::value are
            // MILLISECONDS, and "G4 P" takes seconds.
            m_build.text("G4");
            m_build.number('P', seg.milliseconds / 1000.0, 3);
            pushLine();
            finishSegment();
            return;
        }

        if (std::holds_alternative<cam::ControlOp>(record.geom)) {
            const auto& seg = std::get<cam::ControlOp>(record.geom);
            switch (seg.kind) {
                case cam::ControlOp::Home:
                case cam::ControlOp::PhysicalHome:
                    ensureLaserOff();
                    emitWord("$H");
                    m_pos.reset();            // position is only known again via the next status report
                    m_motion = Motion::Unknown; // re-state G0/G1 explicitly on the first move after homing
                    break;
                case cam::ControlOp::Goto:
                    travelTo(toDevice(seg.at));
                    break;
                case cam::ControlOp::Wait:
                    // Milliseconds, like DwellSeg -- always extinguish the
                    // beam before a stationary wait.
                    ensureLaserOff();
                    m_build.reset();
                    m_build.text("G4");
                    m_build.number('P', seg.value / 1000.0, 3);
                    pushLine();
                    break;
                case cam::ControlOp::SetOutput:
                case cam::ControlOp::WaitInput:
                case cam::ControlOp::Beep:
                    // M62/M66 have no grbl equivalent and are refused by
                    // compile() before this stream exists -- a lazy stream
                    // has nobody left to report a refusal TO. Beep has no
                    // equivalent either and is simply nothing.
                    break;
            }
            finishSegment();
            return;
        }

        if (std::holds_alternative<cam::RasterSeg>(record.geom)) {
            const auto& seg = std::get<cam::RasterSeg>(record.geom);
            if (!seg.source) { finishSegment(); return; }
            const OperationParams& params = m_toolpath->settings[record.settings.value];
            cam::RasterScanParams scanParams;
            scanParams.origin = seg.origin;
            scanParams.stepX = seg.stepX;
            scanParams.stepY = seg.stepY;
            scanParams.overscanUm = seg.overscan;
            scanParams.method = seg.method;
            // Owns the pixels for as long as it streams; the segment slot
            // stays open until the cursor runs dry (stepRaster()). Skip
            // air/spindle setup when the raster has no lit pixels at all.
            m_cursor.emplace(seg.source, scanParams);
            if (!m_cursor->isValid()) {
                m_cursor.reset();
                finishSegment();
                return;
            }
            setAirAssist(params.airAssist);
            beginRasterMode(params);
            m_rasterSettings = record.settings.value;
            return;
        }

        // LineSeg or TravelSeg -- the only motion types reaching here
        // (Raster was just handled above; Arc/Quad/Cubic were refused up
        // front).
        const bool isTravel = std::holds_alternative<cam::TravelSeg>(record.geom);
        const Endpoints ends = isTravel
            ? endpointsOf(std::get<cam::TravelSeg>(record.geom), record.reversed)
            : endpointsOf(std::get<cam::LineSeg>(record.geom), record.reversed);
        const geometry::PointUm start = toDevice(ends.start);
        const geometry::PointUm end = toDevice(ends.end);

        if (isTravel) {
            travelTo(start);
            travelTo(end);
            finishSegment();
            return;
        }

        const OperationParams& params = m_toolpath->settings[record.settings.value];
        setAirAssist(params.airAssist);
        travelTo(start);
        cutTo(end, params);
        finishSegment();
    }

    void stepRaster()
    {
        cam::RasterSample sample;
        if (!m_cursor->next(sample)) {
            // Absolute again before anything else reads the stream: the next
            // segment, the epilogue, a console echo and a resumed job all
            // take coordinates at face value.
            setRelative(false);
            m_cursor.reset();
            finishSegment();
            return;
        }

        const geometry::PointUm target = toDevice(sample.pos);
        const OperationParams& params = m_toolpath->settings[m_rasterSettings];
        if (sample.on) rasterBurnTo(target, params, sample.intensity);
        else if (sample.overscan) rasterOverscanTo(target, params);
        else rasterSkipTo(target);

        // RELATIVE FROM THE SECOND SAMPLE ON.
        //
        // The first sample positions the head in G90, which is what makes
        // every delta after it checkable: CommandGuard refuses a relative
        // move from a position nobody has stated, and the absolute one
        // resolves it. From here the scanline is deltas -- `X0.1` instead of
        // `X123.456 Y100` -- and because the delta is computed from the
        // QUANTIZED target in whole micrometres (axisWords()), summing five
        // thousand of them lands on exactly the absolute coordinate the
        // scan asked for. No float accumulator, no drift.
        if (!m_relative && m_pos) setRelative(true);
    }

    // ── the preamble and the epilogue ─────────────────────────────────

    void emitPreamble()
    {
        // The laser is put in a KNOWN state before anything moves. The
        // compiler used to emit only G21/G90 and ASSUME the spindle was off,
        // so ensureLaserOff() emitted nothing ahead of the first rapid -- and
        // when the controller's real modal state was M3 with S!=0 (left over
        // from an aborted job, a frame, a manual test fire) that rapid
        // crossed the material firing, because with $32=0 grbl does not shut
        // the output off for a G0. LaserGRBL's own resume path sends an
        // explicit `M5 G0 ...` for exactly this reason
        // (GrblCore.ContinueProgramFromKnown).
        //
        // laserOff goes FIRST so that even a controller that rejects a later
        // preamble line is already dark. G94 and G54 are asserted for the
        // same "inherit no modal state" reason: feed numbers below are
        // mm/min, which G93 (inverse time) would reinterpret, and every
        // coordinate is in work space, which a leftover G55-G59 would offset.
        // MeerK40t's GRBL driver tracks G90/G94/G21 as dirty modals it emits
        // up front in the same way.
        emitWord(m_laserOff);                 // laser off before the first motion
        if (!m_airAssistOff.isEmpty())
            emitWord(m_airAssistOff);         // and the air pin, for the same reason
        emitWord("G21");                      // units: millimetres
        emitWord("G90");                      // absolute positioning
        emitWord("G94");                      // feed is mm/min, not inverse time
        emitWord("G54");                      // work coordinate system 1, no leftover offset
    }

    void emitEpilogue()
    {
        // G90 before anything else: a stream that ended inside a raster
        // (nothing does today -- stepRaster() restores it -- but a future
        // segment kind might) must not leave the controller reading the next
        // job's coordinates as offsets.
        setRelative(false);
        ensureLaserOff();
        // The compiler emits no M2/M30, so grbl's own program-end reset
        // (which restores M9) never runs: the pin stays latched after the
        // last line unless this says otherwise.
        setAirAssist(false);
    }

    // ── modal state ───────────────────────────────────────────────────

    void pushLine()
    {
        if (m_counting) {
            m_build.reset();
            ++m_countedLines;
            return;
        }
        m_buffered.push_back(m_build.take(m_eol));
    }

    void countVectorLines()
    {
        m_counting = true;
        m_countedLines = 0;
        while (m_phase != Phase::Done)
            step();
        m_totalHint = m_countedLines <= static_cast<std::size_t>(std::numeric_limits<int>::max())
            ? static_cast<int>(m_countedLines) : -1;
        m_counting = false;
        m_phase = Phase::Preamble;
        m_segment = 0;
        m_cursor.reset();
        m_rasterSettings = 0;
        m_spindle = Spindle::Off;
        m_airOn = false;
        m_motion = Motion::Unknown;
        m_relative = false;
        m_pos.reset();
        m_lastFeed.reset();
        m_lastPowerS.reset();
        m_build.reset();
        m_doneWeight = 0.0;
        m_segmentWeight = 0.0;
    }

    void emitWord(const char* word)
    {
        m_build.reset();
        m_build.text(word);
        pushLine();
    }
    void emitWord(const QByteArray& word)
    {
        m_build.reset();
        m_build.text(word);
        pushLine();
    }

    geometry::PointUm toDevice(geometry::PointUm workUm) const { return m_view.toDevice(workUm); }

    void setRelative(bool want)
    {
        if (m_relative == want) return;
        emitWord(want ? "G91" : "G90");
        m_relative = want;
    }

    void motionWord(Motion want)
    {
        if (m_motion == want) return;
        m_build.text(want == Motion::Rapid ? "G0" : "G1");
        m_motion = want;
    }

    // X and Y, each emitted only when it has something to say: an axis that
    // did not change is modal in GRBL, and in G91 a zero delta is nothing at
    // all. Returns whether the line moves the head.
    bool axisWords(geometry::PointUm target)
    {
        // Relative mode is only ever entered from a known position (see
        // stepRaster), which is what makes the delta below meaningful; the
        // condition states that rather than trusting it.
        if (m_relative && m_pos) {
            const std::int64_t dx = target.x - m_pos->x;
            const std::int64_t dy = target.y - m_pos->y;
            if (dx != 0) m_build.coord('X', dx);
            if (dy != 0) m_build.coord('Y', dy);
            return dx != 0 || dy != 0;
        }
        bool moves = false;
        if (!m_pos || m_pos->x != target.x) { m_build.coord('X', target.x); moves = true; }
        if (!m_pos || m_pos->y != target.y) { m_build.coord('Y', target.y); moves = true; }
        return moves;
    }

    bool movesTo(geometry::PointUm target) const { return !m_pos || *m_pos != target; }

    void ensureLaserOff()
    {
        if (m_spindle != Spindle::Off) {
            emitWord(m_laserOff);
            m_spindle = Spindle::Off;
        }
    }

    // Air for THIS operation's segments (OperationParams::airAssist). Called
    // before the travel INTO a cut, not at the cut itself: the air has to be
    // moving by the time the beam strikes, or the first millimetre is the one
    // that chars. A dialect with no command for it emits nothing at all --
    // plain grbl answers error:20 to a code it lacks, and mid-job that halts
    // the run rather than being the no-op it would need to be.
    //
    // M8/M9 forces grbl to synchronize the planner (bringing motion to a full
    // stop), so the laser MUST be switched off first -- switching air between
    // two operations while M3 S>0 is still modal would fire the beam in place.
    void setAirAssist(bool want)
    {
        if (want == m_airOn || m_airAssistOn.isEmpty()) return;
        ensureLaserOff();
        emitWord(want ? m_airAssistOn : m_airAssistOff);
        m_airOn = want;
    }

    // PowerMode::Default resolves to Dynamic (M4) whenever the dialect
    // supports it (GRBL 1.1+ laser-mode convention: power scales with speed
    // through corners and raster acceleration ramps), falling back to
    // Constant (M3) on dialects without M4. Constant (M3) remains available
    // as an explicit per-operation override.
    Spindle resolveSpindle(PowerMode mode) const
    {
        if (mode == PowerMode::Constant) return Spindle::Constant;
        return m_dialect.supportsM4Dynamic ? Spindle::Dynamic : Spindle::Constant;
    }

    const QByteArray& spindleWord(Spindle spindle) const
    {
        return spindle == Spindle::Dynamic ? m_laserOnDynamic : m_laserOnConstant;
    }

    // The S word that will actually go out, rounded the way the formatter
    // will round it. Tracked in this form so two runs whose powers differ
    // below the controller's own resolution emit ONE S word rather than the
    // same number twice -- on a smooth gradient that is most of them.
    //
    // Rounded, but never ABOVE $30 (in either integer or 4-decimal mode):
    // the controller would clamp an S past its own scale and the safety
    // layer refuses the line outright (CommandGuard's PowerExceedsLimit),
    // which mid-job ends the run.
    double quantizePower(double powerS) const
    {
        if (!std::isfinite(powerS)) return 0.0;
        const double scale = m_integerPower ? 1.0 : 10000.0;
        const double rounded = std::round(powerS * scale);
        const double ceiling = std::floor(m_maxSpindleSpeedS * scale + 1e-9);
        return std::max(0.0, std::min(rounded, ceiling)) / scale;
    }

    void appendFeed(double feed)
    {
        const double qFeed = std::isfinite(feed) ? std::round(feed * 1000.0) / 1000.0 : 0.0;
        if (!m_lastFeed || *m_lastFeed != qFeed) {
            m_build.number('F', qFeed, 3);
            m_lastFeed = qFeed;
        }
    }
    void appendPower(double powerS)
    {
        if (!m_lastPowerS || *m_lastPowerS != powerS) {
            m_build.number('S', powerS, m_integerPower ? 0 : 4);
            m_lastPowerS = powerS;
        }
    }

    double feedOf(const OperationParams& params) const
    {
        return params.speedMmPerSec * 60.0; // mm/min, as G21 expects
    }

    // ── moves ─────────────────────────────────────────────────────────

    // Travel is inferred from a position gap (MeerK40t's model, §B.2) --
    // phase 1 produces no explicit TravelSeg (ToolpathBuilder emits only
    // LineSeg, §F), so this is what actually repositions the head between
    // disjoint groups.
    void travelTo(geometry::PointUm target)
    {
        if (!movesTo(target)) return;
        ensureLaserOff();
        m_build.reset();
        motionWord(Motion::Rapid);
        axisWords(target);
        pushLine();
        m_pos = target;
    }

    // Shared by both LineSeg (one call per segment) and RasterSeg (one call
    // per raster sample, §F phase 2) -- a cut move always continues from
    // wherever the previous call left `m_pos`, exactly like MeerK40t's
    // CutCode stream (§B.2): no separate "move to the segment's own start"
    // step the way `travelTo` needs for a disjoint LineSeg, because both
    // callers already guarantee continuity.
    void cutTo(geometry::PointUm target, const OperationParams& params)
    {
        if (!movesTo(target)) {
            // A zero-length cut emits nothing: skip spindle setup as well as
            // the move so we neither force an unnecessary planner sync (M3/M4)
            // nor send a bare S word with no motion (BeamWithoutMotion).
            return;
        }

        const Spindle want = resolveSpindle(params.powerMode);
        if (m_spindle != want) {
            // Mode and S0 on ONE line, as beginRasterMode() below already
            // does: a bare M3 enables the output at whatever S the
            // controller's parser still holds -- M5 does not clear it, so
            // the previous job's last power survives -- and with $32=0 that
            // fires at the start point until this segment's own S arrives.
            // It is also precisely the line the safety layer refuses
            // (CommandGuard's beam-without-motion rule), for that reason.
            m_build.reset();
            m_build.text(spindleWord(want));
            m_build.number('S', 0.0, 0);
            pushLine();
            m_spindle = want;
            m_lastPowerS = 0.0; // S0 is modal now; the segment's own S follows on its G1
        }

        // power01 is "normalized 0..1" by contract and was multiplied
        // straight into S: 2.5 asked for S2500 (grbl clamps internally, so
        // the app's number and the machine's behaviour diverged in silence)
        // and a negative value emitted a negative S. JobValidator rejects
        // an out-of-range power before a job can be submitted; clamping
        // here as well keeps every OTHER caller -- a test, an export, a
        // future automation path -- from emitting an S no controller will
        // honour as written.
        const double powerS =
            quantizePower(std::clamp(params.power01, 0.0, 1.0) * m_maxSpindleSpeedS);

        m_build.reset();
        motionWord(Motion::Linear);
        axisWords(target);
        appendFeed(feedOf(params));
        appendPower(powerS);
        pushLine();
        m_pos = target;
    }

    // ── Raster, in laser mode (§F phase 2, rec 12) ────────────────────
    // A raster used to go out through travelTo()/cutTo(), which meant an
    // "M5" for every gap in the image and an "M3" for every chain of lit
    // pixels. Both M-codes force grbl to SYNC THE PLANNER: the gantry comes
    // to a full stop and re-accelerates at every pixel gap, which on a
    // photo is thousands of times -- slow, and it burns the first pixel of
    // each chain deeper because the head is barely moving there.
    //
    // The laser-mode idiom (LaserGRBL's own PWM path, GrblFile.cs: "{lOn}
    // S0" once, then S changes only) is used instead: enable the laser ONCE
    // per raster segment at S0, then every sample is a move whose S carries
    // the power. S0 is what keeps the beam off during a gap -- not the
    // G-code word, and not $32 -- so an off move is safe even on a
    // controller whose laser mode is disabled.
    void beginRasterMode(const OperationParams& params)
    {
        const Spindle want = resolveSpindle(params.powerMode);
        if (m_spindle != want) {
            // Mode and zero power on ONE line, so there is no instant where
            // the laser is enabled at a power left over from an earlier
            // segment.
            m_build.reset();
            m_build.text(spindleWord(want));
            m_build.number('S', 0.0, 0);
            pushLine();
            m_spindle = want;
            m_lastPowerS = 0.0;
        } else if (!m_lastPowerS || *m_lastPowerS != 0.0) {
            m_build.reset();
            m_build.number('S', 0.0, 0);
            pushLine();
            m_lastPowerS = 0.0;
        }
    }

    // An off sample: rapid, with S0 asserted on the same line when the
    // modal power is not already zero. Deliberately NOT travelTo(), whose
    // ensureLaserOff() is the M5 this whole path exists to avoid.
    void rasterSkipTo(geometry::PointUm target)
    {
        if (!movesTo(target)) return;
        m_build.reset();
        motionWord(Motion::Rapid);
        axisWords(target);
        appendPower(0.0);
        pushLine();
        m_pos = target;
    }

    // An overscan acceleration/deceleration ramp: G1 at the engraving feed
    // rate with S0 (beam off), so the head reaches exact burn speed before
    // the first lit pixel and decelerates smoothly past the last one without
    // overshooting toward rapid G0 speed.
    void rasterOverscanTo(geometry::PointUm target, const OperationParams& params)
    {
        if (!movesTo(target)) return;
        m_build.reset();
        motionWord(Motion::Linear);
        axisWords(target);
        appendFeed(feedOf(params));
        appendPower(0.0);
        pushLine();
        m_pos = target;
    }

    // A lit sample: the same G1 cutTo() emits, minus the spindle-mode
    // bookkeeping beginRasterMode() already did (going through cutTo() here
    // would re-emit M3 after every rasterSkipTo, which is the bug).
    //
    // `intensity` is the sample's own burn intensity (DitheredRaster's 0..255
    // domain), which scales the operation's power -- that is how Grayscale and
    // Newsprint reach the machine. A binary raster's samples are all 255, so
    // the word emitted is byte-for-byte what it was before.
    void rasterBurnTo(geometry::PointUm target, const OperationParams& params,
                      std::uint8_t intensity)
    {
        // The sample's intensity interpolates the operation's power RANGE:
        // minPower01 at intensity 1, power01 at 255. That is how a Grayscale
        // or Halftone engrave reaches the machine as depth rather than as
        // on/off, and minPower01 is the end of it that used to be folded
        // into the pixel buffer by cam/raster instead (RasterConvert.cpp).
        //
        // A BINARY raster is unaffected whatever minPower01 says: every one
        // of its samples is 255, so the term below is power01 * $30 -- the
        // identical S this emitted before the floor existed here. And the
        // floor cannot scorch the background, because intensity 0 never
        // arrives: RasterScan's blank skip reports those as `on == false`
        // and they go through rasterSkipTo's S0.
        const double maxP = std::clamp(params.power01, 0.0, 1.0);
        const double minP = std::min(std::clamp(params.minPower01, 0.0, 1.0), maxP);
        const double powerS = quantizePower(
            (minP + (maxP - minP) * (static_cast<double>(intensity) / 255.0)) * m_maxSpindleSpeedS);

        if (!movesTo(target)) {
            // A ZERO-LENGTH BURN EMITS NOTHING.
            //
            // With X and Y both modal there would be no axis word left on
            // the line, so what went out would be a bare `S543`: the beam
            // armed with the head still, which CommandGuard refuses outright
            // (BeamWithoutMotion) and would end the job. Nothing is lost by
            // dropping it -- m_lastPowerS is left alone, so the next move
            // that does go somewhere carries this sample's power.
            return;
        }
        m_build.reset();
        motionWord(Motion::Linear);
        axisWords(target);
        appendFeed(feedOf(params));
        appendPower(powerS);
        pushLine();
        m_pos = target;
    }

    // ── progress weights ──────────────────────────────────────────────

    double weightOf(const cam::SegmentRecord& record) const
    {
        if (const auto* seg = std::get_if<cam::RasterSeg>(&record.geom)) {
            if (!seg->source) return 1.0;
            // The raster's own line count, O(1) and without touching a
            // pixel: the blank margins RasterScanCursor skips are counted
            // here too, which costs the bar a little accuracy on a sparse
            // image and costs the compile nothing.
            const int lines = isVerticalScan(seg->method) ? seg->source->width : seg->source->height;
            return std::max(1, lines) * kLinesPerScanline;
        }
        return 1.0;
    }

    void measureWeights()
    {
        m_totalWeight = 0.0;
        for (const cam::SegmentRecord& record : m_toolpath->segments)
            m_totalWeight += weightOf(record);
    }

    // ── state ─────────────────────────────────────────────────────────

    std::shared_ptr<const cam::Toolpath> m_toolpath;
    GrblDialect m_dialect;
    machine::MachineView m_view;
    double m_maxSpindleSpeedS = 1000.0;
    bool m_integerPower = true;

    // The dialect's words as the bytes they go out as, converted once
    // instead of per line.
    QByteArray m_eol;
    QByteArray m_laserOff;
    QByteArray m_laserOnConstant;
    QByteArray m_laserOnDynamic;
    QByteArray m_airAssistOn;
    QByteArray m_airAssistOff;

    Phase m_phase = Phase::Preamble;
    std::size_t m_segment = 0;
    std::optional<cam::RasterScanCursor> m_cursor;
    std::uint32_t m_rasterSettings = 0;

    // Modal tracking. Spindle and air start at an ASSERTED state rather
    // than a hoped-for one: the preamble emits laserOff and airAssistOff
    // before anything moves, so Off/false are facts about the controller.
    Spindle m_spindle = Spindle::Off;
    bool m_airOn = false;
    Motion m_motion = Motion::Unknown;
    bool m_relative = false;
    // Device-space µm, exact: integers, so comparing them is exact and a
    // G91 delta taken from them is exact.
    std::optional<geometry::PointUm> m_pos;
    std::optional<double> m_lastFeed;
    std::optional<double> m_lastPowerS;

    LineBuilder m_build;
    std::deque<QByteArray> m_buffered;
    bool m_counting = false;
    std::size_t m_countedLines = 0;
    int m_totalHint = -1;

    double m_totalWeight = 0.0;
    double m_doneWeight = 0.0;
    double m_segmentWeight = 0.0;
};

} // namespace

GrblCompiler::GrblCompiler(GrblDialect dialect) : m_dialect(std::move(dialect)) {}

ControllerCapabilities GrblCompiler::capabilities() const
{
    ControllerCapabilities caps;
    caps.delivery = ControllerCapabilities::Delivery::Streamed;
    caps.nativeArcs = m_dialect.supportsG2G3;
    caps.nativeCubics = false;
    caps.nativeRaster = false;
    caps.adjustablePower = true;
    caps.dynamicPowerMode = m_dialect.supportsM4Dynamic;
    caps.constantPowerMode = true;
    caps.perSegmentPower = true;
    caps.homing = true;
    caps.physicalHoming = true;
    caps.softLimits = true;
    caps.pauseResume = true;
    caps.pauseIsLossless = true;        // '!'/'~' realtime feed hold/resume -- §B.12
    caps.stopPreservesPosition = false; // 0x18 soft reset does NOT -- §B.12
    caps.realtimeOverrides = m_dialect.supportsRealtimeOverrides;
    caps.airAssist = !m_dialect.airAssistOn.isEmpty();
    caps.positionReporting = true;
    caps.statusPolling = true;
    caps.alarmReporting = true;
    caps.redDotPreview = false;
    caps.framing = true;
    return caps;
}

void GrblCompiler::setMaxSpindleSpeedS(double value)
{
    m_maxSpindleSpeedS = value > 0.0 ? value : 1000.0;
}

CompileResult GrblCompiler::compile(const cam::Toolpath& toolpath, const MachineProfile& profile,
                                    const std::atomic<bool>* cancel)
{
    // The stream reads the toolpath for as long as the job streams, so it
    // has to own it. Product callers hand over a shared_ptr and pay nothing
    // (IJobCompiler's other overload); this form copies the segment list
    // once for a caller holding a local Toolpath -- a test, mostly. The
    // raster PIXELS are shared either way: RasterSeg holds them by
    // shared_ptr.
    return compile(std::make_shared<const cam::Toolpath>(toolpath), profile, cancel);
}

// COMPILE IS NOW A VALIDATION PASS (§C.6).
//
// Everything this used to do line by line is done by LazyGrblChunkSource as
// the job streams, so what is left here is O(segments) and must be
// COMPLETE: a lazy stream has nobody to report a refusal to half way
// through a burn. Anything the stream cannot express has to be caught
// below, before a CompiledJob exists at all.
CompileResult GrblCompiler::compile(std::shared_ptr<const cam::Toolpath> toolpath,
                                    const MachineProfile& profile,
                                    const std::atomic<bool>* cancel)
{
    CompileResult result;
    if (!toolpath) {
        result.errorMessage = QStringLiteral("GrblCompiler was handed a null toolpath");
        return result;
    }

    // A cancelled compile returns this: no job, and deliberately no
    // errorMessage. `job == nullptr` with an empty message is what the caller
    // reads as "gave up", as against the refusals below which carry a reason
    // (§C.8). Nothing is reported to a user who asked for it.
    //
    // Checked per segment, which is now the whole cost of this stage: the
    // raster expansion that used to need a check every 1024 pixels does not
    // happen here any more.
    const auto cancelled = [cancel]() {
        return cancel && cancel->load(std::memory_order_relaxed);
    };

    bool hasRaster = false;
    for (const auto& record : toolpath->segments) {
        if (cancelled())
            return {};

        if (std::holds_alternative<cam::ArcSeg>(record.geom) ||
            std::holds_alternative<cam::QuadSeg>(record.geom) ||
            std::holds_alternative<cam::CubicSeg>(record.geom)) {
            result.errorMessage = QStringLiteral(
                "GrblCompiler cannot emit curved segments yet (no shape source produces them, CAM-ARCHITECTURE.md §A.3.2)");
            return result;
        }

        if (const auto* op = std::get_if<cam::ControlOp>(&record.geom)) {
            if (op->kind == cam::ControlOp::SetOutput || op->kind == cam::ControlOp::WaitInput) {
                // M62/M66 are LinuxCNC/grblHAL codes; plain grbl answers
                // error:20 (unsupported command) to both -- which, now that
                // an error stops the job, would abort mid-run instead of
                // being the no-op the old code assumed. Refused up front,
                // like the curve segments above: the compiler says what it
                // cannot express rather than emitting something the
                // controller will reject.
                result.errorMessage = QStringLiteral(
                    "GrblCompiler cannot emit digital I/O control (M62/M66 are not grbl) -- "
                    "no toolpath stage produces one yet");
                return result;
            }
            continue;
        }

        if (const auto* seg = std::get_if<cam::RasterSeg>(&record.geom)) {
            if (!cam::isScanMethodSupported(seg->method)) {
                // scanRaster() used to assert() here, which NDEBUG erases
                // from the release build: the raster emitted nothing and the
                // job reported success. JobValidator refuses this before a
                // job can be submitted; refusing here too covers every
                // other caller of compile().
                result.errorMessage = QStringLiteral(
                    "GrblCompiler cannot emit this raster scan pattern yet (crosshatch, "
                    "diagonal and spiral are not implemented) -- pick horizontal or vertical");
                return result;
            }
            if (seg->source && record.settings.value >= toolpath->settings.size()) {
                result.errorMessage = QStringLiteral(
                    "GrblCompiler was handed a raster segment with no operation settings");
                return result;
            }
            if (seg->source)
                hasRaster = true;
            continue;
        }

        // A cut's power, speed and air come from its settings index, and the
        // stream reads it per segment with nobody left to refuse to -- so an
        // index that does not exist is caught here rather than read out of
        // bounds mid-burn.
        if (std::holds_alternative<cam::LineSeg>(record.geom)
            && record.settings.value >= toolpath->settings.size()) {
            result.errorMessage = QStringLiteral(
                "GrblCompiler was handed a cut segment with no operation settings");
            return result;
        }
    }

    // The dialect is chosen per-profile, not per-compiler-instance: compile()
    // is the one call that always has a MachineProfile (§D.2), while the
    // constructor-injected dialect (m_dialect) exists for direct/test
    // construction, so it stays the fallback rather than being replaced.
    // This is deliberately additive -- no IJobCompiler/IControllerBackend
    // signature changed to carry the profile through, because compile()
    // already receives one.
    const GrblDialect dialect = dialectById(profile.backendModel).value_or(m_dialect);

    const machine::MachineView view = makeMachineView(profile.hardware, profile.user);

    // §5: same reasoning as the dialect resolution above -- compile()
    // already receives the full profile, so the verified/live-resolved
    // $30 (MachineController keeps profile.controllerSettings.maxSpindleSpeed
    // current before calling compile()) is read from there directly rather
    // than requiring a GRBL-specific setter on the generic IJobCompiler
    // interface. m_maxSpindleSpeedS (settable via setMaxSpindleSpeedS(),
    // still useful for direct/test construction with no profile history)
    // is only the fallback when the profile itself carries no usable value.
    const double maxSpindleSpeedS = profile.controllerSettings.maxSpindleSpeed.isUsableForGcode()
        ? *profile.controllerSettings.maxSpindleSpeed.value : m_maxSpindleSpeedS;

    auto job = std::make_shared<CompiledJob>();
    job->delivery = ControllerCapabilities::Delivery::Streamed;
    job->estimate = toolpath->estimate;
    job->stream = std::make_unique<LazyGrblChunkSource>(std::move(toolpath), dialect, view,
                                                        maxSpindleSpeedS, hasRaster);
    result.job = std::move(job);
    return result;
}
