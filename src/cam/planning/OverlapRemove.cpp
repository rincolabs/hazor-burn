#include "OverlapRemove.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace cam {

namespace {

// A kept burn: what the machine will actually trace once this pass is done,
// which is what every later segment is compared against. A trimmed segment
// contributes its SURVIVING pieces and not its original extent -- the span
// taken out of it is not burned, so it covers nothing and must not stop a
// third part's edge from being kept.
struct Piece {
    geometry::PointUm a, b;
    double ux = 0.0, uy = 0.0; // unit direction a->b, cached for symmetric collinearity tests
    double len = 0.0;
    std::uint32_t group = 0;
};

Piece makePiece(geometry::PointUm a, geometry::PointUm b, std::uint32_t group)
{
    const double dx = static_cast<double>(b.x - a.x);
    const double dy = static_cast<double>(b.y - a.y);
    const double len = std::sqrt(dx * dx + dy * dy);
    const double inv = len > 0.0 ? 1.0 / len : 0.0;
    return Piece{a, b, dx * inv, dy * inv, len, group};
}

// floor division, which `/` is not for negative operands: work space has no
// negative coordinates today, but a toolpath translated by a Start From
// reference can, and an off-by-one cell there would be a silent miss.
std::int64_t cellIndex(units::Micron v, units::Micron cell)
{
    return v >= 0 ? v / cell : -(((-v) + cell - 1) / cell);
}

std::uint64_t cellKey(std::int64_t cx, std::int64_t cy)
{
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(cx)) << 32)
        | static_cast<std::uint64_t>(static_cast<std::uint32_t>(cy));
}

// Every grid cell the segment passes through and no others (Amanatides-Woo
// voxel traversal). The obvious alternative -- the cells of its bounding box
// -- is unusable at this scale: one 300mm diagonal hatch line's box is
// 150x150 cells, and a fill operation has thousands of them, so indexing a
// fill would cost more memory than the toolpath.
template <class F>
void walkCells(geometry::PointUm a, geometry::PointUm b, units::Micron cell, F&& visit)
{
    std::int64_t cx = cellIndex(a.x, cell);
    std::int64_t cy = cellIndex(a.y, cell);
    const std::int64_t ex = cellIndex(b.x, cell);
    const std::int64_t ey = cellIndex(b.y, cell);
    visit(cx, cy);
    if (cx == ex && cy == ey) return;

    const double dx = static_cast<double>(b.x - a.x);
    const double dy = static_cast<double>(b.y - a.y);
    const int stepX = dx > 0.0 ? 1 : (dx < 0.0 ? -1 : 0);
    const int stepY = dy > 0.0 ? 1 : (dy < 0.0 ? -1 : 0);
    constexpr double kNever = std::numeric_limits<double>::max();

    // Parameter (0..1 along the segment) at which the next cell boundary is
    // crossed on each axis, and how much parameter one whole cell costs.
    double tMaxX = stepX != 0
        ? (static_cast<double>((cx + (stepX > 0 ? 1 : 0)) * cell) - static_cast<double>(a.x)) / dx
        : kNever;
    double tMaxY = stepY != 0
        ? (static_cast<double>((cy + (stepY > 0 ? 1 : 0)) * cell) - static_cast<double>(a.y)) / dy
        : kNever;
    const double tDeltaX = stepX != 0 ? static_cast<double>(cell) / std::abs(dx) : kNever;
    const double tDeltaY = stepY != 0 ? static_cast<double>(cell) / std::abs(dy) : kNever;

    // Bounded rather than "until the end cell is reached": the exit test is
    // integer but the comparison that drives the stepping is floating point,
    // and a rounding tie on an exact diagonal must not be able to hang a
    // build of the job.
    const std::int64_t limit = std::abs(ex - cx) + std::abs(ey - cy) + 2;
    for (std::int64_t i = 0; i < limit && (cx != ex || cy != ey); ++i) {
        if (tMaxX < tMaxY) {
            cx += stepX;
            tMaxX += tDeltaX;
        } else {
            cy += stepY;
            tMaxY += tDeltaY;
        }
        visit(cx, cy);
    }
}

// One operation + one pass worth of kept burns, indexed by grid cell.
struct Bucket {
    std::vector<Piece> pieces;
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> cells;
    // Which query last looked at each piece. A piece spans several cells and
    // the lookup below reads nine of them per step, so without this the
    // collinearity test would run on the same piece dozens of times.
    std::vector<std::uint32_t> seenBy;
    std::uint32_t query = 0;
};

void addPiece(Bucket& bucket, const Piece& piece, units::Micron cell)
{
    const auto index = static_cast<std::uint32_t>(bucket.pieces.size());
    bucket.pieces.push_back(piece);
    bucket.seenBy.push_back(0); // query numbers start at 1, so nothing is pre-seen
    walkCells(piece.a, piece.b, cell, [&bucket, index](std::int64_t cx, std::int64_t cy) {
        bucket.cells[cellKey(cx, cy)].push_back(index);
    });
}

// Every piece that could possibly be collinear with a->b. Pieces are indexed
// by the cells they cross and looked up with a one-cell margin around the
// cells the QUERY crosses: two lines within `tolerance` of each other are at
// most one cell apart because the cell is at least twice the tolerance, so
// the margin is what makes "indexed exactly, queried loosely" exhaustive.
template <class F>
void forEachNear(Bucket& bucket, geometry::PointUm a, geometry::PointUm b,
                 units::Micron cell, F&& fn)
{
    const std::uint32_t q = ++bucket.query;
    walkCells(a, b, cell, [&](std::int64_t cx, std::int64_t cy) {
        for (std::int64_t ox = -1; ox <= 1; ++ox) {
            for (std::int64_t oy = -1; oy <= 1; ++oy) {
                const auto it = bucket.cells.find(cellKey(cx + ox, cy + oy));
                if (it == bucket.cells.end()) continue;
                for (const std::uint32_t index : it->second) {
                    if (bucket.seenBy[index] == q) continue;
                    bucket.seenBy[index] = q;
                    fn(bucket.pieces[index]);
                }
            }
        }
    });
}

using SpanKey = std::pair<std::uint32_t, std::uint16_t>; // (groupIndex, passIndex)

// A start/end pause belongs to the contour it brackets, and trimming moves
// where that contour begins and ends. Left alone, the dwell sits at a point
// the head no longer has any reason to visit -- a rapid out and back for a
// pause that was meant to happen AT the first cut -- and a group whose every
// millimetre was already burned keeps paying for pauses around nothing.
//
// `hadLines` is the set of (group, pass) spans that carried cuts BEFORE
// trimming: a span that never had any (a raster operation) owns its dwells
// for reasons this pass knows nothing about and is not touched.
// When a shared edge is punched out of the MIDDLE of a closed contour, the
// remaining edges wrap cleanly around the original seam (last.b == first.a)
// with a single interior gap. Leaving them in authored order forces an
// unnecessary rapid jump across that gap because TravelOptimize treats each
// group as an indivisible block. Rotating the span to start immediately after
// the gap turns it back into one continuous cut.
//
// Skipped for `fixedOrder` groups (forced cut direction, pauses, overcut) so
// authored start/end semantics stay intact.
void rotateBrokenClosedSpans(Toolpath& toolpath)
{
    auto& segments = toolpath.segments;
    const auto spanOf = [](const SegmentRecord& rec) {
        return SpanKey{rec.groupIndex, rec.passIndex};
    };

    std::size_t begin = 0;
    while (begin < segments.size()) {
        std::size_t end = begin + 1;
        while (end < segments.size() && spanOf(segments[end]) == spanOf(segments[begin]))
            ++end;

        const std::uint32_t g = segments[begin].groupIndex;
        if (g < toolpath.groups.size()
            && toolpath.groups[g].closed
            && !toolpath.groups[g].fixedOrder) {
            std::size_t firstLine = end, lastLine = end;
            bool pureLines = true;
            for (std::size_t i = begin; i < end; ++i) {
                if (std::holds_alternative<LineSeg>(segments[i].geom)) {
                    if (firstLine == end) firstLine = i;
                    lastLine = i;
                } else if (firstLine != end) {
                    pureLines = false;
                }
            }

            if (pureLines && firstLine < lastLine) {
                const auto& first = std::get<LineSeg>(segments[firstLine].geom);
                const auto& last = std::get<LineSeg>(segments[lastLine].geom);
                if (last.b == first.a) {
                    int breaks = 0;
                    std::size_t breakIdx = end;
                    for (std::size_t i = firstLine; i < lastLine; ++i) {
                        const auto& cur = std::get<LineSeg>(segments[i].geom);
                        const auto& next = std::get<LineSeg>(segments[i + 1].geom);
                        if (cur.b != next.a) {
                            ++breaks;
                            breakIdx = i + 1;
                        }
                    }
                    if (breaks == 1) {
                        std::rotate(segments.begin() + static_cast<std::ptrdiff_t>(firstLine),
                                    segments.begin() + static_cast<std::ptrdiff_t>(breakIdx),
                                    segments.begin() + static_cast<std::ptrdiff_t>(lastLine + 1));
                    }
                }
            }
        }

        begin = end;
    }
}

void repairSpanDwells(std::vector<SegmentRecord>& segments,
                      const std::vector<SpanKey>& hadLines)
{
    const auto spanOf = [](const SegmentRecord& rec) {
        return SpanKey{rec.groupIndex, rec.passIndex};
    };
    const auto carriedLines = [&hadLines](const SpanKey& key) {
        return std::binary_search(hadLines.begin(), hadLines.end(), key);
    };

    std::vector<bool> drop(segments.size(), false);
    bool anyDropped = false;

    std::size_t begin = 0;
    while (begin < segments.size()) {
        std::size_t end = begin + 1;
        while (end < segments.size() && spanOf(segments[end]) == spanOf(segments[begin]))
            ++end;

        std::size_t firstLine = end, lastLine = end;
        for (std::size_t i = begin; i < end; ++i) {
            if (!std::holds_alternative<LineSeg>(segments[i].geom)) continue;
            if (firstLine == end) firstLine = i;
            lastLine = i;
        }

        if (firstLine == end) {
            if (carriedLines(spanOf(segments[begin]))) {
                for (std::size_t i = begin; i < end; ++i) {
                    if (!std::holds_alternative<DwellSeg>(segments[i].geom)) continue;
                    drop[i] = true;
                    anyDropped = true;
                }
            }
        } else {
            const auto& first = std::get<LineSeg>(segments[firstLine].geom);
            const auto& last = std::get<LineSeg>(segments[lastLine].geom);
            for (std::size_t i = begin; i < end; ++i) {
                auto* dwell = std::get_if<DwellSeg>(&segments[i].geom);
                if (!dwell) continue;
                dwell->at = i < firstLine ? first.a : (i > lastLine ? last.b : dwell->at);
            }
        }

        begin = end;
    }

    if (!anyDropped) return;
    std::size_t write = 0;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        if (drop[i]) continue;
        if (write != i) segments[write] = std::move(segments[i]);
        ++write;
    }
    segments.resize(write);
}

} // namespace

void removeOverlappingLines(Toolpath& toolpath, const OverlapRemovalSettings& settings)
{
    toolpath.overlapRemoval = OverlapRemovalReport{};
    if (!settings.enabled || toolpath.segments.empty()) return;

    const double tolUm =
        std::max(1.0, settings.toleranceMm * static_cast<double>(units::kMicronPerMm));
    const double minOverlapUm =
        std::max(1.0, settings.minOverlapMm * static_cast<double>(units::kMicronPerMm));
    const double minFragmentUm =
        std::max(0.0, settings.minFragmentMm * static_cast<double>(units::kMicronPerMm));
    // At least twice the tolerance, so forEachNear's one-cell margin is
    // exhaustive, and never smaller than 2mm, so a long line is a walk of
    // tens of cells instead of thousands.
    const units::Micron cell =
        std::max<units::Micron>(2 * static_cast<units::Micron>(std::ceil(tolUm)), 2000);

    // One bucket per (operation, pass): the two boundaries this pass must
    // never cross. See the header for why -- score-then-cut lives across
    // operations, and a multi-pass cut IS the repeat the user asked for.
    using BucketKey = std::pair<OperationId, std::uint16_t>;
    std::map<BucketKey, Bucket> buckets;
    const auto bucketKeyOf = [&toolpath](const SegmentRecord& rec) {
        const OperationId op = rec.groupIndex < toolpath.groups.size()
            ? toolpath.groups[rec.groupIndex].sourceOperation
            : kInvalidOperationId;
        return BucketKey{op, rec.passIndex};
    };

    std::vector<SpanKey> hadLines;
    std::vector<SegmentRecord> out;
    out.reserve(toolpath.segments.size());
    std::vector<std::pair<double, double>> covered;
    std::vector<std::pair<double, double>> merged;
    std::vector<std::pair<double, double>> effective;

    for (const SegmentRecord& rec : toolpath.segments) {
        const auto* line = std::get_if<LineSeg>(&rec.geom);
        if (!line) {
            out.push_back(rec);
            continue;
        }
        hadLines.push_back(SpanKey{rec.groupIndex, rec.passIndex});

        const double ax = static_cast<double>(line->a.x);
        const double ay = static_cast<double>(line->a.y);
        const double dx = static_cast<double>(line->b.x) - ax;
        const double dy = static_cast<double>(line->b.y) - ay;
        const double len = std::sqrt(dx * dx + dy * dy);
        if (len <= 0.0) {
            out.push_back(rec); // a point covers nothing and is covered by nothing
            continue;
        }
        const double ux = dx / len, uy = dy / len;
        const double nx = -uy, ny = ux;

        Bucket& bucket = buckets[bucketKeyOf(rec)];
        covered.clear();
        forEachNear(bucket, line->a, line->b, cell, [&](const Piece& piece) {
            // A group is never compared against itself, and that is what
            // keeps every DELIBERATE self-overlap intact: an overcut closes a
            // contour by running past its own start on purpose, and a path
            // that doubles back retraces itself because it was drawn that
            // way. Both would otherwise read as a line asked for twice. The
            // shared edges this pass exists for are between DIFFERENT
            // contours, so nothing it is for is lost by the exclusion.
            if (piece.group == rec.groupIndex) return;

            // Nearly parallel (~10 deg): prevents a tiny segment crossing at a
            // steep angle (shorter than 2 * tolUm) from passing the endpoint
            // distance check below and punching a notch out of a line it merely
            // crosses.
            if (std::abs(ux * piece.uy - uy * piece.ux) > 0.18) return;

            const double q0x = static_cast<double>(piece.a.x) - ax;
            const double q0y = static_cast<double>(piece.a.y) - ay;
            const double q1x = static_cast<double>(piece.b.x) - ax;
            const double q1y = static_cast<double>(piece.b.y) - ay;

            // Symmetric collinearity test: measure the SHORTER segment's
            // endpoints against the LONGER segment's infinite support. Testing
            // a long piece's distant endpoints against a short query line's
            // support amplifies tiny (even 1 um) rounding tilts into false
            // rejections and makes the outcome depend on segment order.
            if (piece.len <= len) {
                if (std::abs(q0x * nx + q0y * ny) > tolUm) return;
                if (std::abs(q1x * nx + q1y * ny) > tolUm) return;
            } else {
                const double pnx = -piece.uy, pny = piece.ux;
                const double r0x = ax - static_cast<double>(piece.a.x);
                const double r0y = ay - static_cast<double>(piece.a.y);
                const double r1x = static_cast<double>(line->b.x - piece.a.x);
                const double r1y = static_cast<double>(line->b.y - piece.a.y);
                if (std::abs(r0x * pnx + r0y * pny) > tolUm) return;
                if (std::abs(r1x * pnx + r1y * pny) > tolUm) return;
            }

            double t0 = q0x * ux + q0y * uy;
            double t1 = q1x * ux + q1y * uy;
            if (t0 > t1) std::swap(t0, t1);
            const double lo = std::max(0.0, t0);
            const double hi = std::min(len, t1);
            if (hi <= lo) return;
            covered.emplace_back(lo, hi);
        });

        // Merge raw covered intervals BEFORE applying minOverlapUm so a shared
        // edge broken into short sub-pieces (e.g. flattened curve chords or
        // subdivided polylines) accumulates its true combined overlap length.
        effective.clear();
        if (!covered.empty()) {
            std::sort(covered.begin(), covered.end());
            merged.clear();
            for (const auto& span : covered) {
                if (!merged.empty() && span.first <= merged.back().second + 1.0) {
                    merged.back().second = std::max(merged.back().second, span.second);
                } else {
                    merged.push_back(span);
                }
            }
            for (const auto& span : merged) {
                // Full coverage of a short segment (len < minOverlapUm, e.g. a
                // flattened curve chord on a shared arc) still removes it:
                // dropping a segment whole never splits a contour or adds a
                // rapid move.
                if (span.first <= 0.5 && span.second >= len - 0.5) {
                    effective.emplace_back(0.0, len);
                } else if (span.second - span.first >= minOverlapUm) {
                    effective.push_back(span);
                }
            }
        }

        if (effective.empty()) {
            // Pushed VERBATIM rather than rebuilt from (ux, uy): a segment
            // nothing overlaps keeps its exact endpoints, so a contour whose
            // neighbours were untouched stays connected to the micrometre.
            out.push_back(rec);
            addPiece(bucket, makePiece(line->a, line->b, rec.groupIndex), cell);
            continue;
        }

        const auto pointAt = [&](double t) {
            return geometry::PointUm{
                static_cast<units::Micron>(std::llround(ax + ux * t)),
                static_cast<units::Micron>(std::llround(ay + uy * t))};
        };

        double keptUm = 0.0;
        int emitted = 0;
        const auto emitPiece = [&](double from, double to) {
            if (to - from < minFragmentUm) return;
            // The original endpoints, not recomputed ones, wherever a kept
            // piece still reaches an end of the segment: same reason as above.
            const geometry::PointUm pa = from <= 0.0 ? line->a : pointAt(from);
            const geometry::PointUm pb = to >= len ? line->b : pointAt(to);
            if (pa == pb) return; // rounded to nothing at micrometre resolution
            SegmentRecord piece = rec;
            piece.geom = LineSeg{pa, pb};
            out.push_back(piece);
            addPiece(bucket, makePiece(pa, pb, rec.groupIndex), cell);
            keptUm += to - from;
            ++emitted;
        };

        // The gaps between the merged covered spans are what is left to burn.
        double cursor = 0.0;
        for (const auto& span : effective) {
            if (span.first > cursor) emitPiece(cursor, span.first);
            cursor = std::max(cursor, span.second);
        }
        if (cursor < len) emitPiece(cursor, len);

        toolpath.overlapRemoval.removedLengthUm += len - keptUm;
        if (emitted == 0)
            ++toolpath.overlapRemoval.segmentsRemoved;
        else if (len - keptUm > 0.5) // half a micrometre: rounding, not a trim
            ++toolpath.overlapRemoval.segmentsTrimmed;
    }

    toolpath.segments = std::move(out);

    rotateBrokenClosedSpans(toolpath);

    std::sort(hadLines.begin(), hadLines.end());
    hadLines.erase(std::unique(hadLines.begin(), hadLines.end()), hadLines.end());
    repairSpanDwells(toolpath.segments, hadLines);
}

} // namespace cam
