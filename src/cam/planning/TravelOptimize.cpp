#include "TravelOptimize.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <variant>

namespace cam {

namespace {

geometry::PointUm startOf(const SegmentRecord& rec)
{
    if (const auto* l = std::get_if<LineSeg>(&rec.geom)) return rec.reversed ? l->b : l->a;
    if (const auto* t = std::get_if<TravelSeg>(&rec.geom)) return rec.reversed ? t->b : t->a;
    if (const auto* r = std::get_if<RasterSeg>(&rec.geom)) return r->origin;
    if (const auto* d = std::get_if<DwellSeg>(&rec.geom)) return d->at;
    if (const auto* c = std::get_if<ControlOp>(&rec.geom)) return c->at;
    return geometry::PointUm{0, 0}; // ArcSeg/QuadSeg/CubicSeg: unused before any shape source produces one
}

geometry::PointUm endOf(const SegmentRecord& rec)
{
    if (const auto* l = std::get_if<LineSeg>(&rec.geom)) return rec.reversed ? l->a : l->b;
    if (const auto* t = std::get_if<TravelSeg>(&rec.geom)) return rec.reversed ? t->a : t->b;
    return startOf(rec); // raster/dwell/control: a single point, start==end
}

double distSq(geometry::PointUm a, geometry::PointUm b)
{
    const double dx = static_cast<double>(a.x - b.x);
    const double dy = static_cast<double>(a.y - b.y);
    return dx * dx + dy * dy;
}

struct Block {
    std::uint32_t groupIndex = 0;
    std::vector<SegmentRecord> segments; // original relative order, every pass included
};

// Flips both the traversal order AND each segment's own `reversed` flag
// (§B.2's O(1) reversal) -- the combination is what makes the block trace
// the identical geometry back to front instead of front to back.
void reverseBlock(Block& block)
{
    std::reverse(block.segments.begin(), block.segments.end());
    for (SegmentRecord& rec : block.segments) rec.reversed = !rec.reversed;
}

// One operation's span of groups, sequenced greedily among themselves.
// Returns where the head ends up, so the next span starts from there.
geometry::PointUm sequenceSpan(const Toolpath& toolpath, const std::vector<Block>& blocks,
                               std::size_t spanBegin, std::size_t spanEnd,
                               geometry::PointUm head,
                               std::vector<SegmentRecord>& ordered)
{
    std::vector<bool> placed(blocks.size(), true);
    std::size_t remaining = 0;
    for (std::size_t i = spanBegin; i < spanEnd; ++i) {
        if (blocks[i].segments.empty()) continue; // nothing to place, trivially "done"
        placed[i] = false;
        ++remaining;
    }

    while (remaining > 0) {
        // Eligible = not yet placed AND every group it `contains` is
        // already placed (§B.3's candidate generator). A contained group
        // in ANOTHER operation is not waited for: that operation's turn
        // is fixed by the card order and cannot be brought forward.
        // If NOTHING is eligible but groups remain -- only possible with
        // a contains relation that cycles, which real geometry should
        // never produce -- fall back to treating every remaining group as
        // eligible rather than looping forever; this is a defensive
        // fallback, not the intended path.
        std::vector<std::size_t> eligible;
        for (std::size_t i = spanBegin; i < spanEnd; ++i) {
            if (placed[i]) continue;
            bool ready = true;
            for (std::uint32_t child : toolpath.groups[i].contains) {
                if (child >= spanBegin && child < spanEnd && !placed[child]) {
                    ready = false;
                    break;
                }
            }
            if (ready) eligible.push_back(i);
        }
        if (eligible.empty()) {
            for (std::size_t i = spanBegin; i < spanEnd; ++i)
                if (!placed[i]) eligible.push_back(i);
        }

        std::size_t bestIdx = eligible.front();
        bool bestReversed = false;
        double bestDist = std::numeric_limits<double>::max();
        for (std::size_t i : eligible) {
            const double dStart = distSq(head, startOf(blocks[i].segments.front()));
            if (dStart < bestDist) { bestDist = dStart; bestIdx = i; bestReversed = false; }
            // Entering from the far end is only a candidate for a block that
            // may be turned around. ToolpathGroup::fixedOrder says it may
            // not: the generator chose this traversal (a forced cut
            // direction, or a start pause that has to stay at the start), and
            // a shorter rapid is not worth silently undoing it.
            if (toolpath.groups[i].fixedOrder)
                continue;
            const double dEnd = distSq(head, endOf(blocks[i].segments.back()));
            if (dEnd < bestDist) { bestDist = dEnd; bestIdx = i; bestReversed = true; }
        }

        Block chosen = blocks[bestIdx]; // copy: the original stays available if ever revisited (it is not)
        if (bestReversed) reverseBlock(chosen);
        for (const SegmentRecord& rec : chosen.segments) ordered.push_back(rec);
        head = endOf(chosen.segments.back());
        placed[bestIdx] = true;
        --remaining;
    }

    return head;
}

} // namespace

void optimizeTravel(Toolpath& toolpath, geometry::PointUm startAt)
{
    if (toolpath.groups.empty()) return;

    std::vector<Block> blocks(toolpath.groups.size());
    for (std::uint32_t g = 0; g < toolpath.groups.size(); ++g) blocks[g].groupIndex = g;
    for (SegmentRecord& rec : toolpath.segments) {
        if (rec.groupIndex < blocks.size()) blocks[rec.groupIndex].segments.push_back(rec);
    }

    std::vector<SegmentRecord> ordered;
    ordered.reserve(toolpath.segments.size());
    geometry::PointUm head = startAt; // the machine's origin; the first pick is whichever group starts closest to it

    // Operation boundaries are HARD. The Operation Flow's card order is the
    // execution order the user asked for (Document::operations), so this
    // stage sequences WITHIN one operation and never moves a group across
    // two -- the nearest group in the job may well belong to the operation
    // that runs last. ToolpathBuilder appends groups operation by
    // operation, so each run of equal sourceOperation is one operation's
    // span; a Toolpath that carries no operation identity at all (every
    // group kInvalidOperationId, e.g. a hand-built one) is one span and
    // sequences exactly as it did before.
    std::size_t spanBegin = 0;
    while (spanBegin < blocks.size()) {
        std::size_t spanEnd = spanBegin + 1;
        while (spanEnd < blocks.size()
               && toolpath.groups[spanEnd].sourceOperation
                      == toolpath.groups[spanBegin].sourceOperation) {
            ++spanEnd;
        }
        head = sequenceSpan(toolpath, blocks, spanBegin, spanEnd, head, ordered);
        spanBegin = spanEnd;
    }

    toolpath.segments = std::move(ordered);
}

} // namespace cam
