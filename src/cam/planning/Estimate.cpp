#include "Estimate.hpp"

#include "../raster/RasterScan.hpp"
#include <cmath>
#include <optional>
#include <variant>

namespace cam {

namespace {

double lengthUm(geometry::PointUm a, geometry::PointUm b)
{
    const double dx = static_cast<double>(b.x - a.x);
    const double dy = static_cast<double>(b.y - a.y);
    return std::sqrt(dx * dx + dy * dy);
}

// RasterSeg carries no pre-expanded point list (§C.6) -- the only way to
// get an accurate travel/cut split is to actually pull scanRaster()'s
// stream, the same walk GrblCompiler's own RasterSeg branch does at
// compile time. Not expensive relative to the dithering RasterSeg's own
// source already paid for once (O(width x height) either way).
void accumulateRaster(const RasterSeg& seg, double& travelUm, double& cutUm, double& overscanUm)
{
    if (!seg.source) return;
    RasterScanParams params;
    params.origin = seg.origin;
    params.stepX = seg.stepX;
    params.stepY = seg.stepY;
    params.overscanUm = seg.overscan;
    params.method = seg.method;

    std::optional<geometry::PointUm> last;
    scanRaster(*seg.source, params, [&](const RasterSample& sample) {
        if (last) {
            const double d = lengthUm(*last, sample.pos);
            if (sample.on) cutUm += d;
            else if (sample.overscan) overscanUm += d;
            else travelUm += d;
        }
        last = sample.pos;
    });
}

} // namespace

JobEstimate estimateJob(const Toolpath& toolpath, double travelMmPerSec)
{
    JobEstimate estimate;
    double totalOverscanUm = 0.0;
    std::optional<geometry::PointUm> head;

    for (const SegmentRecord& rec : toolpath.segments) {
        if (const auto* line = std::get_if<LineSeg>(&rec.geom)) {
            const geometry::PointUm a = rec.reversed ? line->b : line->a;
            const geometry::PointUm b = rec.reversed ? line->a : line->b;
            if (head && *head != a) estimate.travelDistanceUm += lengthUm(*head, a);
            const double cutLenUm = lengthUm(a, b);
            estimate.cutDistanceUm += cutLenUm;
            // Per-segment speed, not a single job-wide guess: different
            // operations (a fast Cut, a slow Engrave) legitimately run at
            // different speeds on the SAME toolpath.
            if (rec.settings.value < toolpath.settings.size()) {
                const double speed = toolpath.settings[rec.settings.value].speedMmPerSec;
                if (speed > 0.0) estimate.estimatedSeconds += (cutLenUm / units::kMicronPerMm) / speed;
            }
            head = b;
        } else if (const auto* travel = std::get_if<TravelSeg>(&rec.geom)) {
            const geometry::PointUm a = rec.reversed ? travel->b : travel->a;
            const geometry::PointUm b = rec.reversed ? travel->a : travel->b;
            if (head && *head != a) estimate.travelDistanceUm += lengthUm(*head, a);
            estimate.travelDistanceUm += lengthUm(a, b);
            head = b;
        } else if (const auto* raster = std::get_if<RasterSeg>(&rec.geom)) {
            double rasterCutUm = 0.0;
            double rasterOverscanUm = 0.0;
            accumulateRaster(*raster, estimate.travelDistanceUm, rasterCutUm, rasterOverscanUm);
            estimate.cutDistanceUm += rasterCutUm;
            // Overscan ramps are off-beam travel (laser S0), but executed at
            // the operation's engraving feed rate (G1 F<speed> S0), so their
            // time is billed at cut speed here and their distance is added to
            // travelDistanceUm after rapid travel time is computed below.
            totalOverscanUm += rasterOverscanUm;
            if (rec.settings.value < toolpath.settings.size()) {
                const double speed = toolpath.settings[rec.settings.value].speedMmPerSec;
                if (speed > 0.0) {
                    estimate.estimatedSeconds +=
                        ((rasterCutUm + rasterOverscanUm) / units::kMicronPerMm) / speed;
                }
            }
            head.reset(); // RasterScan's own first sample re-establishes position; no gap to infer here
        } else if (const auto* dwell = std::get_if<DwellSeg>(&rec.geom)) {
            if (head && *head != dwell->at) estimate.travelDistanceUm += lengthUm(*head, dwell->at);
            estimate.estimatedSeconds += dwell->milliseconds / 1000.0;
            head = dwell->at;
        } else if (const auto* control = std::get_if<ControlOp>(&rec.geom)) {
            if (head && *head != control->at) estimate.travelDistanceUm += lengthUm(*head, control->at);
            // MILLISECONDS, like DwellSeg::milliseconds right above and like
            // the field itself says (Toolpath.hpp). This read `value` as
            // seconds and so counted a 500 ms wait as 500 s -- the same
            // 1000x unit split that FINDING 8 / rec 18 settled for the
            // COMPILER (both emit "G4 P0.500"; test_audit_gcode.cpp's
            // dwell_and_control_wait_agree_on_milliseconds pins it) while
            // this call site was missed.
            if (control->kind == ControlOp::Wait)
                estimate.estimatedSeconds += control->value / 1000.0;
            head = control->at;
        }
        // ArcSeg/QuadSeg/CubicSeg: unused before any shape source produces one (§A.3.2).
    }

    // Cut time was already accumulated per-segment above, at each
    // segment's own speed; only travel time (one job-wide rapid speed,
    // §F's documented MachineProfile-threading gap) is left to add here.
    if (travelMmPerSec > 0.0)
        estimate.estimatedSeconds += (estimate.travelDistanceUm / units::kMicronPerMm) / travelMmPerSec;
    estimate.travelDistanceUm += totalOverscanUm;

    return estimate;
}

} // namespace cam
