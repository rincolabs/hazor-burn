#define BOOST_TEST_MODULE rasterscan
#include <boost/test/included/unit_test.hpp>

#include "cam/raster/RasterScan.hpp"

#include <array>
#include <memory>
#include <optional>
#include <vector>

namespace {

cam::DitheredRaster makeRaster(std::vector<std::uint8_t> pixels, int w, int h)
{
    cam::DitheredRaster r;
    r.pixels = std::move(pixels);
    r.width = w;
    r.height = h;
    return r;
}

std::vector<cam::RasterSample> collect(const cam::DitheredRaster& raster, const cam::RasterScanParams& params)
{
    std::vector<cam::RasterSample> out;
    cam::scanRaster(raster, params, [&](const cam::RasterSample& s) { out.push_back(s); });
    return out;
}

} // namespace

// A fully blank raster has no pixel chain anywhere -- the whole point of
// chain-based scanning (CAM-ARCHITECTURE.md §B.5: "the head never travels
// across empty pixels") is that this costs nothing, not even a single
// travel sample.
BOOST_AUTO_TEST_CASE(blank_raster_emits_nothing)
{
    const cam::DitheredRaster raster = makeRaster(std::vector<std::uint8_t>(9, 0), 3, 3);
    cam::RasterScanParams params;
    params.stepX = 1000;
    params.stepY = 1000;
    params.method = ScanMethod::HorizontalBidirectional;
    BOOST_TEST(collect(raster, params).empty());
}

// A single-row, single-chain raster (CAM-ARCHITECTURE.md §B.5's
// _plot_horizontal, pixel [0,255,0]) should produce exactly: a travel to
// the sweep's starting edge, a travel to the chain's leading edge, and a
// cut to the chain's trailing edge -- matching the pixel's own [-0.5,+0.5]
// bounds at 1000 µm/px.
BOOST_AUTO_TEST_CASE(single_chain_produces_expected_samples)
{
    const cam::DitheredRaster raster = makeRaster({0, 255, 0}, 3, 1);
    cam::RasterScanParams params;
    params.stepX = 1000;
    params.stepY = 1000;
    params.method = ScanMethod::HorizontalBidirectional;

    const auto samples = collect(raster, params);
    BOOST_TEST(samples.size() == 3u);
    if (samples.size() == 3u) {
        BOOST_TEST(samples[0].pos.x == -500);
        BOOST_TEST(samples[0].on == false);
        BOOST_TEST(samples[1].pos.x == 500);
        BOOST_TEST(samples[1].on == false);
        BOOST_TEST(samples[2].pos.x == 1500);
        BOOST_TEST(samples[2].on == true);
    }
}

// Blank rows/columns strictly outside the non-blank extent are never
// visited at all (not even a climb sample) -- a raster with content only
// on its middle row must not scan rows above/below it.
BOOST_AUTO_TEST_CASE(raster_chain_extraction_skips_blank_margins)
{
    std::vector<std::uint8_t> pixels(9, 0);
    pixels[3] = 255; pixels[4] = 255; pixels[5] = 255; // middle row, all on
    const cam::DitheredRaster raster = makeRaster(pixels, 3, 3);
    cam::RasterScanParams params;
    params.stepX = 1000;
    params.stepY = 1000;
    params.method = ScanMethod::HorizontalBidirectional;

    const auto samples = collect(raster, params);
    for (const auto& s : samples)
        BOOST_TEST(s.pos.y == 1000); // the only row ever visited is row index 1
}

// Bidirectional sweeping must alternate direction between scanlines: row 0
// (left-to-right) approaches its cut from a lower X, row 1 (right-to-left,
// same chain position) approaches from a HIGHER X than its own cut --
// i.e. the sample immediately before each row's cut moves in opposite
// directions between the two rows.
BOOST_AUTO_TEST_CASE(bidirectional_alternates_direction)
{
    const cam::DitheredRaster raster = makeRaster({0, 255, 0, 0, 255, 0}, 3, 2);
    cam::RasterScanParams params;
    params.stepX = 1000;
    params.stepY = 1000;
    params.method = ScanMethod::HorizontalBidirectional;

    const auto samples = collect(raster, params);
    std::vector<units::Micron> approachXByRow(2, 0), cutXByRow(2, 0);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        if (!samples[i].on) continue;
        const int row = static_cast<int>(samples[i].pos.y / 1000);
        cutXByRow[row] = samples[i].pos.x;
        approachXByRow[row] = i > 0 ? samples[i - 1].pos.x : samples[i].pos.x;
    }
    // Row 0: approached from the left (lower X), cuts toward +X (1500).
    BOOST_TEST(approachXByRow[0] < cutXByRow[0]);
    BOOST_TEST(cutXByRow[0] == 1500);
    // Row 1: approached from the right (higher X), cuts toward -X (500) --
    // the opposite direction from row 0, which is the whole point of
    // alternating the sweep.
    BOOST_TEST(approachXByRow[1] > cutXByRow[1]);
    BOOST_TEST(cutXByRow[1] == 500);
}

// §C.6's laziness contract, exercised on a large raster: scanRaster must
// not need a container proportional to width*height to run -- a plain
// counting callback (no storage at all) is enough to drive it to
// completion, which is only possible because samples are pushed to the
// callback one at a time rather than collected internally first.
BOOST_AUTO_TEST_CASE(raster_stream_is_lazy_on_a_large_raster)
{
    constexpr int kSize = 2000;
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(kSize) * kSize, 0);
    for (int y = 0; y < kSize; y += 10)
        for (int x = 0; x < kSize; ++x)
            pixels[static_cast<std::size_t>(y) * kSize + x] = 255;
    const cam::DitheredRaster raster = makeRaster(std::move(pixels), kSize, kSize);

    cam::RasterScanParams params;
    params.stepX = 10;
    params.stepY = 10;
    params.method = ScanMethod::HorizontalBidirectional;

    std::size_t count = 0;
    cam::scanRaster(raster, params, [&](const cam::RasterSample&) { ++count; });
    BOOST_TEST(count > 0u);
}

BOOST_AUTO_TEST_CASE(overscan_provides_lead_in_and_lead_out_on_first_row_and_widening_rows)
{
    // Row 0: [0, 255, 0, 0]; Row 1: [255, 255, 255, 255] (wider on both sides).
    const cam::DitheredRaster raster = makeRaster(
        {0, 255, 0, 0,
         255, 255, 255, 255}, 4, 2);
    cam::RasterScanParams params;
    params.origin = {10000, 10000};
    params.stepX = 1000;
    params.stepY = 1000;
    params.overscanUm = 3000;
    params.method = ScanMethod::HorizontalBidirectional;

    const auto samples = collect(raster, params);
    // Row 0 (L->R): first lit pixel edge is 10500, so lead-in starts at 7500.
    BOOST_REQUIRE(samples.size() >= 4u);
    BOOST_TEST(samples[0].pos.x == 7500);
    BOOST_TEST(!samples[0].on);
    BOOST_TEST(samples[1].pos.x == 10500);
    BOOST_TEST(!samples[1].on);
    BOOST_TEST(samples[1].overscan);
    BOOST_TEST(samples[2].pos.x == 11500);
    BOOST_TEST(samples[2].on);
    BOOST_TEST(samples[3].pos.x == 14500);
    BOOST_TEST(!samples[3].on);
    BOOST_TEST(samples[3].overscan);

    // Row 1 (R->L): right edge is 13500, so lead-in MUST start at 16500
    // (full 3000 um overscan, even though row 0 ended at 14500).
    bool sawRow1LeadIn = false;
    for (std::size_t i = 1; i < samples.size(); ++i) {
        if (samples[i].pos.y == 11000 && samples[i].overscan && samples[i].pos.x == 13500) {
            BOOST_TEST(samples[i - 1].pos.x == 16500);
            sawRow1LeadIn = true;
        }
    }
    BOOST_TEST(sawRow1LeadIn);
}

BOOST_AUTO_TEST_CASE(unidirectional_overscan_provides_lead_in_on_every_row)
{
    const cam::DitheredRaster raster = makeRaster({255, 255, 255, 255}, 2, 2);
    cam::RasterScanParams params;
    params.origin = {10000, 10000};
    params.stepX = 1000;
    params.stepY = 1000;
    params.overscanUm = 3000;
    params.method = ScanMethod::HorizontalUnidirectional;

    const auto samples = collect(raster, params);
    int leadIns = 0;
    for (std::size_t i = 1; i < samples.size(); ++i) {
        if (samples[i].overscan && samples[i].pos.x == 9500) {
            BOOST_TEST(samples[i - 1].pos.x == 6500);
            ++leadIns;
        }
    }
    BOOST_TEST(leadIns == 2); // both row 0 and row 1 get full 3 mm lead-in
}

// ──────────────────────────────── P1.1: the same traversal, pulled

namespace {

std::vector<cam::RasterSample> pull(const cam::DitheredRaster& raster,
                                    const cam::RasterScanParams& params)
{
    std::vector<cam::RasterSample> out;
    cam::RasterScanCursor cursor(raster, params);
    cam::RasterSample sample;
    while (cursor.next(sample)) out.push_back(sample);
    return out;
}

bool sameSamples(const std::vector<cam::RasterSample>& a, const std::vector<cam::RasterSample>& b)
{
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].pos != b[i].pos || a[i].on != b[i].on
            || a[i].intensity != b[i].intensity || a[i].overscan != b[i].overscan)
            return false;
    }
    return true;
}

} // namespace

// ONE TRAVERSAL, TWO SHAPES.
//
// scanRaster() is now five lines over RasterScanCursor, and the GRBL
// compiler streams from the cursor directly (§C.6). The claim that makes
// that safe is this one: pulling produces exactly what visiting did --
// same samples, same order, same intensities, same overscan flags -- for
// every method, both directionalities and with and without overscan. If
// the two ever part company, every raster test above is testing a path the
// product no longer runs.
BOOST_AUTO_TEST_CASE(the_cursor_produces_exactly_what_scanraster_visits)
{
    const std::vector<cam::DitheredRaster> rasters = {
        makeRaster({0, 255, 0}, 3, 1),                                  // one chain
        makeRaster({0, 0, 0, 0}, 2, 2),                                 // blank
        makeRaster({255, 0, 255, 0, 255, 255, 0, 0}, 4, 2),             // two rows, three chains
        makeRaster({0, 64, 128, 255, 255, 128, 0, 0, 32, 32, 32, 255}, 4, 3), // modulated runs
        makeRaster({255, 255, 255, 255, 255, 255, 255, 255, 255}, 3, 3), // solid
        makeRaster({0, 0, 0, 255, 0, 0, 0, 0, 0}, 3, 3),                // single lit pixel
    };
    const std::array<ScanMethod, 4> methods = {
        ScanMethod::HorizontalBidirectional,
        ScanMethod::HorizontalUnidirectional,
        ScanMethod::VerticalBidirectional,
        ScanMethod::VerticalUnidirectional,
    };

    for (const cam::DitheredRaster& raster : rasters) {
        for (ScanMethod method : methods) {
            for (units::Micron overscan : {units::Micron{0}, units::Micron{3000}}) {
                cam::RasterScanParams params;
                params.origin = {10000, 20000};
                params.stepX = 1000;
                params.stepY = 800; // deliberately different, so a swapped axis shows
                params.overscanUm = overscan;
                params.method = method;
                BOOST_TEST(sameSamples(collect(raster, params), pull(raster, params)));
            }
        }
    }
}

// An unsupported pattern is reported, not asserted (the enum is PERSISTED,
// so a .hburn file can carry one) -- and the cursor says so up front, which
// is what lets GrblCompiler refuse the job before a stream exists.
BOOST_AUTO_TEST_CASE(an_unsupported_method_makes_an_invalid_cursor)
{
    const cam::DitheredRaster raster = makeRaster({255, 255}, 2, 1);
    cam::RasterScanParams params;
    params.stepX = 1000;
    params.stepY = 1000;
    params.method = ScanMethod::Crosshatch;

    cam::RasterScanCursor cursor(raster, params);
    BOOST_TEST(!cursor.isValid());
    cam::RasterSample sample;
    BOOST_TEST(!cursor.next(sample));
    BOOST_TEST(!cam::scanRaster(raster, params, [](const cam::RasterSample&) {}));
}

// A blank raster is a VALID scan with nothing in it, which is a different
// answer from an unsupported one: scanRaster() returns true and emits
// nothing at all.
BOOST_AUTO_TEST_CASE(a_blank_raster_is_an_invalid_cursor_but_a_valid_scan)
{
    const cam::DitheredRaster raster = makeRaster(std::vector<std::uint8_t>(9, 0), 3, 3);
    cam::RasterScanParams params;
    params.stepX = 1000;
    params.stepY = 1000;
    params.method = ScanMethod::HorizontalBidirectional;

    cam::RasterScanCursor cursor(raster, params);
    BOOST_TEST(!cursor.isValid());
    BOOST_TEST(cursor.scanlineCount() == 0);
    BOOST_TEST(cam::scanRaster(raster, params, [](const cam::RasterSample&) {}));
}

// RUN-LENGTH BY INTENSITY, which is what keeps a grayscale scanline inside
// the serial link's budget: a flat area or a smooth gradient must not emit
// one sample per pixel. Eight identical pixels are ONE cut sample; eight
// distinct ones are eight.
BOOST_AUTO_TEST_CASE(equal_intensity_pixels_collapse_into_one_sample)
{
    cam::RasterScanParams params;
    params.stepX = 1000;
    params.stepY = 1000;
    params.method = ScanMethod::HorizontalBidirectional;

    const cam::DitheredRaster flat = makeRaster(std::vector<std::uint8_t>(8, 128), 8, 1);
    const auto flatSamples = pull(flat, params);
    int flatCuts = 0;
    for (const auto& s : flatSamples) if (s.on) ++flatCuts;
    BOOST_TEST(flatCuts == 1);
    BOOST_TEST(flatSamples.back().pos.x == 7500); // the whole run, edge to edge

    const cam::DitheredRaster ramp = makeRaster({10, 20, 30, 40, 50, 60, 70, 80}, 8, 1);
    int rampCuts = 0;
    for (const auto& s : pull(ramp, params)) if (s.on) ++rampCuts;
    BOOST_TEST(rampCuts == 8);
}

// Progress is by SCANLINE and monotonic -- a progress bar's requirement,
// and the only figure available in O(1) without walking the pixels first.
BOOST_AUTO_TEST_CASE(cursor_progress_runs_from_zero_to_one_over_the_non_blank_rows)
{
    // Rows 1..3 have content; rows 0 and 4 are blank margins the traversal
    // never visits, so they are not part of the denominator.
    std::vector<std::uint8_t> pixels(20, 0);
    for (int y = 1; y <= 3; ++y)
        for (int x = 0; x < 4; ++x)
            pixels[static_cast<std::size_t>(y) * 4 + x] = 255;
    const cam::DitheredRaster raster = makeRaster(std::move(pixels), 4, 5);

    cam::RasterScanParams params;
    params.stepX = 1000;
    params.stepY = 1000;
    params.method = ScanMethod::HorizontalBidirectional;

    cam::RasterScanCursor cursor(raster, params);
    BOOST_REQUIRE(cursor.isValid());
    BOOST_TEST(cursor.scanlineCount() == 3);
    BOOST_TEST(cursor.progress() == 0.0);

    double last = 0.0;
    cam::RasterSample sample;
    while (cursor.next(sample)) {
        BOOST_TEST(cursor.progress() >= last);
        last = cursor.progress();
    }
    BOOST_TEST(cursor.progress() == 1.0);
}

// The owning constructor: a compiled job streams for the whole length of a
// burn, long after the stage that built the cursor returned, so the cursor
// has to be able to keep the pixels alive by itself.
BOOST_AUTO_TEST_CASE(an_owning_cursor_outlives_the_shared_pointer_handed_to_it)
{
    cam::RasterScanParams params;
    params.stepX = 1000;
    params.stepY = 1000;
    params.method = ScanMethod::HorizontalBidirectional;

    std::optional<cam::RasterScanCursor> cursor;
    {
        auto raster = std::make_shared<cam::DitheredRaster>(makeRaster({0, 255, 0}, 3, 1));
        cursor.emplace(raster, params);
        BOOST_TEST(raster.use_count() == 2); // the cursor holds the second one
    }

    int samples = 0;
    cam::RasterSample sample;
    while (cursor->next(sample)) ++samples;
    BOOST_TEST(samples == 3);
}

// Defensive guard: a truncated pixel buffer must never read out of bounds.
BOOST_AUTO_TEST_CASE(a_truncated_pixel_buffer_makes_an_invalid_cursor)
{
    cam::DitheredRaster broken;
    broken.width = 4;
    broken.height = 4;
    broken.pixels = {255, 255}; // 2 bytes instead of 16

    cam::RasterScanParams params;
    params.stepX = 1000;
    params.stepY = 1000;
    params.method = ScanMethod::HorizontalBidirectional;

    cam::RasterScanCursor cursor(broken, params);
    BOOST_TEST(!cursor.isValid());
    cam::RasterSample sample;
    BOOST_TEST(!cursor.next(sample));
}
