#include "ToolpathBuilder.hpp"
#include "geometry/Offset.hpp"
#include "raster/DitheredRaster.hpp"
#include "raster/GraySource.hpp"
#include "raster/RasterConvert.hpp"
#include "vector/ContourGen.hpp"
#include "vector/FillGen.hpp"
#include "vector/OffsetFillGen.hpp"

#include <algorithm>
#include <memory>

namespace cam {

namespace {

// The group's pass count, narrowed to the IR's uint16 ONCE and only after
// clamping. `static_cast<std::uint16_t>(std::max(1, passes))` wrapped 65536
// to 0, and `for (pass = 0; pass < passes; ++pass)` then never ran: the
// operation's geometry disappeared from the job with nothing to show for it.
// ProjectFileService clamps on load too (that is where an out-of-range value
// gets in, since the panel's spin box cannot produce one) -- this is the
// backstop for every other writer.
std::uint16_t passCountOf(const OperationParams& params)
{
    return static_cast<std::uint16_t>(std::clamp(params.passes, 1, kMaxPasses));
}

// One LineSeg per consecutive pair of every run ContourGen handed back. An
// untreated contour is a single run and this is the walk it always was; a
// perforated one is several, and the gaps between them are simply where no
// segment exists -- the compiler's travel is inferred from the position gap
// (§B.2), so a skipped span needs nothing emitted to represent it.
void appendRunSegments(const std::vector<ContourRun>& runs, SettingsIndex settingsIdx,
                       std::uint32_t groupIdx, std::uint16_t passIndex, Toolpath& out)
{
    for (const ContourRun& run : runs) {
        for (std::size_t i = 0; i + 1 < run.size(); ++i) {
            SegmentRecord rec;
            rec.geom = LineSeg{run[i], run[i + 1]};
            rec.settings = settingsIdx;
            rec.groupIndex = groupIdx;
            rec.passIndex = passIndex;
            out.segments.push_back(rec);
            out.bounds = out.bounds.united(geometry::RectUm::fromPoints(run[i], run[i + 1]));
        }
    }
}

// A piercing or settling pause, as the IR's own DwellSeg: the backend turns
// it into its dwell command and Estimate already counts its milliseconds, so
// nothing downstream needed a new concept for this.
//
// The bounds are deliberately NOT extended by a dwell. It sits on a point the
// contour already contains, and a job's bounds are what the bed has to fit
// and what framing traces -- a stationary pause adds nothing to either.
void appendDwell(geometry::PointUm at, double milliseconds, SettingsIndex settingsIdx,
                 std::uint32_t groupIdx, std::uint16_t passIndex, Toolpath& out)
{
    SegmentRecord rec;
    rec.geom = DwellSeg{at, milliseconds};
    rec.settings = settingsIdx;
    rec.groupIndex = groupIdx;
    rec.passIndex = passIndex;
    out.segments.push_back(rec);
}

} // namespace

Toolpath buildToolpath(const JobSnapshot& snapshot, const std::atomic<bool>* cancel)
{
    const auto cancelled = [cancel]() {
        return cancel && cancel->load(std::memory_order_relaxed);
    };

    Toolpath toolpath;
    // Carried through verbatim: stage 1 is the only stage that can tell an
    // ObjectRef resolved to nothing or sat outside the work area, and
    // JobValidator (which sees only a Toolpath) is where both surface.
    toolpath.unresolvedObjects = snapshot.unresolvedObjects;
    toolpath.outOfWorkAreaObjects = snapshot.outOfWorkAreaObjects;

    // Same reason, and one pass over the whole snapshot rather than per
    // operation: the same text may be in a Fill and a Cut, and the warning is
    // about the OBJECT's font, not about how many operations happen to burn
    // it.
    for (const JobOperationSnapshot& op : snapshot.operations) {
        for (const JobObjectSnapshot& obj : op.objects) {
            if (!obj.fontSubstituted) continue;
            auto& ids = toolpath.substitutedFontObjects;
            if (std::find(ids.begin(), ids.end(), obj.sourceObject) == ids.end())
                ids.push_back(obj.sourceObject);
        }
    }

    for (const JobOperationSnapshot& op : snapshot.operations) {
        if (cancelled())
            return toolpath;

        // Dots has no generator. It was offered in the panel's Add menu,
        // persisted, and fell through to the vector contour branch below --
        // so "dot this" produced "cut the outline of this", with nothing
        // anywhere saying the mode is unimplemented. Recorded and skipped:
        // JobValidator refuses the job on this list, which is the honest
        // outcome until a dot generator exists.
        if (op.mode == OperationMode::Dots) {
            toolpath.unsupportedOperations.push_back(op.sourceOperation);
            continue;
        }

        const SettingsIndex settingsIdx{static_cast<std::uint32_t>(toolpath.settings.size())};
        toolpath.settings.push_back(op.params);

        // Raster/image operations (§F phase 2): one RasterSeg per object,
        // never expanded into (x,y,on) triples here (§C.6 -- that stays
        // lazy, pulled by the backend compiler at compile time). The
        // conversion DOES happen here (stage 3/generate), not in
        // JobSnapshot's stage 1/resolve, matching the module map (cam/raster/
        // lives in cam_lib's generate stage, not the resolve stage).
        //
        // The config is the OBJECT's (D1), never op.params.dither: two
        // operations burning the same image must not each redefine how it
        // was prepared. The operation's own field survives in the file only
        // so an old project can be migrated from it (D5).
        if (op.mode == OperationMode::ImageRaster) {
            for (const JobObjectSnapshot& obj : op.objects) {
                if (cancelled())
                    return toolpath;
                if (!obj.raster || obj.raster->width <= 0 || obj.raster->height <= 0)
                    continue;
                const JobObjectRaster& r = *obj.raster;

                const GraySource src{r.gray.data(), r.width, r.width, r.height};
                auto dithered = std::make_shared<DitheredRaster>(
                    convertRaster(src, obj.rasterProcess));

                const auto groupIdx = static_cast<std::uint32_t>(toolpath.groups.size());
                ToolpathGroup group;
                group.passes = passCountOf(op.params);
                group.sourceOperation = op.sourceOperation;
                toolpath.groups.push_back(group);

                const geometry::PointUm farCorner{r.originUm.x + r.stepXUm * r.width,
                                                  r.originUm.y + r.stepYUm * r.height};
                toolpath.bounds = toolpath.bounds.united(geometry::RectUm::fromPoints(r.originUm, farCorner));

                for (std::uint16_t pass = 0; pass < group.passes; ++pass) {
                    SegmentRecord rec;
                    RasterSeg seg;
                    seg.source = dithered; // shared across passes -- the buffer is immutable once dithered
                    seg.origin = r.originUm;
                    seg.stepX = r.stepXUm;
                    seg.stepY = r.stepYUm;
                    seg.method = op.params.scan;
                    seg.modulated = obj.rasterProcess.mode == RasterMode::Grayscale
                        || obj.rasterProcess.mode == RasterMode::Halftone;
                    seg.overscan = units::mmToUm(op.params.overscanMm);
                    rec.geom = std::move(seg);
                    rec.settings = settingsIdx;
                    rec.groupIndex = groupIdx;
                    rec.passIndex = pass;
                    toolpath.segments.push_back(std::move(rec));
                }
            }
            continue;
        }

        // Fill (§B.7/§F phase 2): scanline hatch INSTEAD of the outline --
        // a user wanting both an outline cut and a fill assigns the same
        // object to a separate Cut operation too (§C.5's reference model
        // already allows an object to belong to more than one operation).
        // `pitchUm` reuses OperationParams::dpi the same way raster does
        // (FillGen.hpp's own comment); the DIRECTION is ::scanAngleDeg and no
        // longer ::scan. The two shared `scan` until the hatch gained an
        // angle of its own, which capped a fill at horizontal or vertical
        // because that enum cannot say anything else -- its other job is to
        // carry the bidirectional bit a raster traversal needs, which a line
        // generator has no use for (travel ordering is a planning concern).
        if (op.mode == OperationMode::Fill) {
            const units::Micron pitchUm =
                units::mmToUm(units::kMmPerInch / std::max(1.0, op.params.dpi));

            for (const JobObjectSnapshot& obj : op.objects) {
                if (cancelled())
                    return toolpath;
                std::vector<HatchLine> lines =
                    generateHatch(obj.path, pitchUm, op.params.scanAngleDeg);
                // Cross-hatch is the same generator run again, perpendicular,
                // into the SAME group: the two families are one engraving and
                // splitting them would let the sequencer put an unrelated
                // shape between a fill and its own second direction.
                if (op.params.crossHatch) {
                    if (cancelled())
                        return toolpath;
                    const std::vector<HatchLine> cross =
                        generateHatch(obj.path, pitchUm, op.params.scanAngleDeg + 90.0);
                    lines.insert(lines.end(), cross.begin(), cross.end());
                }
                if (lines.empty()) continue;

                const auto groupIdx = static_cast<std::uint32_t>(toolpath.groups.size());
                ToolpathGroup group;
                group.closed = false;
                group.passes = passCountOf(op.params);
                group.sourceOperation = op.sourceOperation;
                toolpath.groups.push_back(group);

                for (std::uint16_t pass = 0; pass < group.passes; ++pass) {
                    for (const HatchLine& line : lines) {
                        SegmentRecord rec;
                        rec.geom = LineSeg{line.first, line.second};
                        rec.settings = settingsIdx;
                        rec.groupIndex = groupIdx;
                        rec.passIndex = pass;
                        toolpath.segments.push_back(rec);
                        toolpath.bounds =
                            toolpath.bounds.united(geometry::RectUm::fromPoints(line.first, line.second));
                    }
                }
            }
            continue;
        }

        // Fill Offset follows the same operation/parameter pipeline as Fill,
        // but generates successively inset closed contours rather than a
        // scanline hatch. It remains a distinct persisted mode.
        if (op.mode == OperationMode::FillOffset) {
            const units::Micron pitchUm =
                units::mmToUm(units::kMmPerInch / std::max(1.0, op.params.dpi));

            for (const JobObjectSnapshot& obj : op.objects) {
                if (cancelled())
                    return toolpath;
                const std::vector<geometry::Path> contours =
                    generateOffsetFill(obj.path, pitchUm);
                for (const geometry::Path& contour : contours) {
                    for (const auto& range : contour.subpaths()) {
                        const auto groupIdx = static_cast<std::uint32_t>(toolpath.groups.size());
                        ToolpathGroup group;
                        group.closed = true;
                        group.passes = passCountOf(op.params);
                        group.sourceOperation = op.sourceOperation;
                        toolpath.groups.push_back(group);

                        // Concentric engraving contours: the walk, and
                        // nothing else. Perforation, overcut and cut
                        // direction are Line-mode treatments of a CUT
                        // boundary -- an inset fill contour has no seam to
                        // close and no outside to lean away from.
                        const std::vector<ContourRun> runs{
                            contourPoints(contour, range, /*closed=*/true)};
                        for (std::uint16_t pass = 0; pass < group.passes; ++pass)
                            appendRunSegments(runs, settingsIdx, groupIdx, pass, toolpath);
                    }
                }
            }
            continue;
        }

        for (const JobObjectSnapshot& obj : op.objects) {
            if (cancelled())
                return toolpath;

            // Kerf compensation (§B.7/§G.3, Clipper2-backed
            // geometry::offsetContours): closed contours on any Line operation
            // (Cut, Score, Engrave/Line) move half the kerf width so the
            // finished geometry matches the drawn size despite the beam
            // removing material along the line.
            // Which WAY each one moves is `obj.contourRoles`: an outer contour
            // grows, a hole shrinks. OPEN subpaths pass through unchanged
            // regardless (§G.5's kerf_offset_closed_open).
            //
            // KerfDirection is the manual override when a contour's role is
            // wrong or an explicit inward/outward offset is desired.
            const bool applyKerf = op.params.kerfMm > 0.0;
            const units::Micron kerfOffsetUm = units::mmToUm(op.params.kerfMm) / 2;
            const geometry::Path kerfed = !applyKerf
                ? geometry::Path{}
                : op.params.kerfDirection == KerfDirection::Outward
                    ? geometry::offsetPath(obj.path, kerfOffsetUm,
                                           geometry::OffsetDirection::Outward)
                    : op.params.kerfDirection == KerfDirection::Inward
                        ? geometry::offsetPath(obj.path, kerfOffsetUm,
                                               geometry::OffsetDirection::Inward)
                        : geometry::offsetContours(obj.path, kerfOffsetUm, obj.contourRoles);
            const geometry::Path& contourPath = applyKerf ? kerfed : obj.path;

            const auto ranges = contourPath.subpaths();
            // Does ANY subpath carry an explicit ClosePath? This decides
            // whether obj.closed still has a job to do — see below.
            bool anyExplicitClose = false;
            for (const auto& range : ranges) {
                if (range.closed) { anyExplicitClose = true; break; }
            }

            for (const auto& range : ranges) {
                const auto groupIdx = static_cast<std::uint32_t>(toolpath.groups.size());
                ToolpathGroup group;
                // range.closed — whether THIS subpath ends in a ClosePath — is
                // authoritative. obj.closed is the shape's WHOLE-path authored
                // intent (ShapeTypes::VectorPath::closed), a single flag that
                // cannot describe a compound path, so it only decides for
                // geometry that states closure nowhere else.
                //
                // OR-ing the two unconditionally was wrong the moment compound
                // paths arrived: Combine can build one object out of a closed
                // outline and an open engraving line, and the aggregate flag
                // reads true because SOME subpath is closed. Every open
                // subpath would then get a closing edge it never had — a cut
                // the user never drew, burned into the material.
                group.closed = anyExplicitClose ? range.closed
                                                : obj.closed;
                group.passes = passCountOf(op.params);
                group.sourceOperation = op.sourceOperation;

                // Cut direction, overcut and perforation, all of which need
                // the whole polyline before they can decide anything -- which
                // is why they are a stage (cam/vector/ContourGen) and not a
                // branch inside the walk this used to be.
                const ContourOptions options =
                    contourOptionsFrom(op.params, group.closed);
                const std::vector<geometry::PointUm> basePts =
                    contourPoints(contourPath, range, group.closed);
                const bool hasOvercut =
                    options.overcutUm > 0 && !options.perforation && group.closed;
                const std::vector<ContourRun> finalRuns =
                    buildContourRuns(basePts, options);
                // On multi-pass closed cuts with overcut, apply the overcut
                // only on the FINAL pass: intermediate passes finish cleanly
                // at the start vertex so the next pass continues without a
                // rapid retract back over the seam.
                std::vector<ContourRun> intermediateRuns;
                if (hasOvercut && group.passes > 1) {
                    ContourOptions noOvercut = options;
                    noOvercut.overcutUm = 0;
                    intermediateRuns = buildContourRuns(basePts, noOvercut);
                }

                // Pauses are LINE-mode only and, among the three branches,
                // only here: a start/end pause lets air assist stabilize or
                // the gantry settle before/after each contour pass.
                const bool hasPauses =
                    op.params.startPauseMs > 0.0 || op.params.endPauseMs > 0.0;
                // A forced direction, pauses, or overcut are all decisions a
                // block reversal in TravelOptimize would silently undo (turning
                // an overcut into a lead-in overlap and reversing pass order).
                group.fixedOrder =
                    options.direction != CutDirection::Auto || hasPauses || hasOvercut;
                toolpath.groups.push_back(group);

                if (finalRuns.empty())
                    continue;

                for (std::uint16_t pass = 0; pass < group.passes; ++pass) {
                    const std::vector<ContourRun>& runs =
                        (hasOvercut && pass + 1 < group.passes && !intermediateRuns.empty())
                            ? intermediateRuns
                            : finalRuns;
                    if (op.params.startPauseMs > 0.0) {
                        appendDwell(runs.front().front(), op.params.startPauseMs,
                                    settingsIdx, groupIdx, pass, toolpath);
                    }
                    appendRunSegments(runs, settingsIdx, groupIdx, pass, toolpath);
                    if (op.params.endPauseMs > 0.0) {
                        appendDwell(runs.back().back(), op.params.endPauseMs,
                                    settingsIdx, groupIdx, pass, toolpath);
                    }
                }
            }
        }
    }

    if (!toolpath.bounds.isEmpty()) {
        toolpath.outline = {
            Point{toolpath.bounds.left, toolpath.bounds.top},
            Point{toolpath.bounds.right, toolpath.bounds.top},
            Point{toolpath.bounds.right, toolpath.bounds.bottom},
            Point{toolpath.bounds.left, toolpath.bounds.bottom},
        };
    }

    return toolpath;
}

} // namespace cam
