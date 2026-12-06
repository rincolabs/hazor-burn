#define BOOST_TEST_MODULE rasterconvert
#include <boost/test/included/unit_test.hpp>

#include "cam/raster/Dither.hpp"
#include "cam/raster/RasterConvert.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace {

cam::GraySource makeSource(const std::vector<std::uint8_t>& pixels, int w, int h)
{
    return cam::GraySource{pixels.data(), w, w, h};
}

// A horizontal 0..255 ramp, which is the one input that exercises every tone.
std::vector<std::uint8_t> ramp(int w, int h)
{
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(w) * h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            pixels[static_cast<std::size_t>(y) * w + x] =
                static_cast<std::uint8_t>(x * 255 / std::max(1, w - 1));
    return pixels;
}

bool isBinary(const cam::DitheredRaster& raster)
{
    return std::all_of(raster.pixels.begin(), raster.pixels.end(),
                       [](std::uint8_t v) { return v == 0 || v == 255; });
}

} // namespace

// The two dithering modes must be EXACTLY what ditherImage() produces -- the
// whole point of RasterConvert is to dispatch to the one implementation, not
// to grow a second one (D2). A drift here means the dialog's preview and the
// toolpath could disagree.
BOOST_AUTO_TEST_CASE(dither_modes_delegate_to_dither_image)
{
    const std::vector<std::uint8_t> pixels = ramp(16, 4);
    const cam::GraySource src = makeSource(pixels, 16, 4);

    RasterProcessData diffusion;
    diffusion.mode = RasterMode::ErrorDiffusion;
    diffusion.algorithm = DitherMethod::Stucki;
    BOOST_TEST(cam::convertRaster(src, diffusion).pixels
               == cam::ditherImage(src, DitherMethod::Stucki).pixels,
               boost::test_tools::per_element());

    RasterProcessData ordered;
    ordered.mode = RasterMode::Ordered;
    ordered.algorithm = DitherMethod::Bayer;
    BOOST_TEST(cam::convertRaster(src, ordered).pixels
               == cam::ditherImage(src, DitherMethod::Bayer).pixels,
               boost::test_tools::per_element());
}

// Threshold is explicit and exact: luminance at or below the level burns at
// full power, everything above is skipped. No kernel, no intermediate values.
BOOST_AUTO_TEST_CASE(threshold_is_exact_at_the_level)
{
    const std::vector<std::uint8_t> pixels = {0, 99, 100, 101, 200, 255};
    const cam::GraySource src = makeSource(pixels, 6, 1);
    RasterProcessData cfg;
    cfg.mode = RasterMode::Threshold;
    cfg.thresholdLevel = 100;

    const cam::DitheredRaster out = cam::convertRaster(src, cfg);
    BOOST_TEST(out.width == 6);
    BOOST_TEST(out.height == 1);
    BOOST_TEST(out.at(0, 0) == 255);
    BOOST_TEST(out.at(1, 0) == 255);
    BOOST_TEST(out.at(2, 0) == 255);   // at the level: burns
    BOOST_TEST(out.at(3, 0) == 0);     // one above: skipped
    BOOST_TEST(out.at(4, 0) == 0);
    BOOST_TEST(out.at(5, 0) == 0);
}

// Grayscale is the mode D3 widened DitheredRaster for: white still skips,
// black is still full power, and everything between is modulated rather than
// dithered.
BOOST_AUTO_TEST_CASE(grayscale_modulates_and_keeps_white_blank)
{
    const std::vector<std::uint8_t> pixels = {255, 192, 128, 64, 0};
    const cam::GraySource src = makeSource(pixels, 5, 1);
    RasterProcessData cfg;
    cfg.mode = RasterMode::Grayscale;

    const cam::DitheredRaster out = cam::convertRaster(src, cfg);
    BOOST_TEST(out.at(0, 0) == 0);     // pure white never burns
    BOOST_TEST(out.at(4, 0) == 255);   // pure black is full power
    // Monotonically darker source == monotonically more power.
    BOOST_TEST(out.at(1, 0) < out.at(2, 0));
    BOOST_TEST(out.at(2, 0) < out.at(3, 0));
    BOOST_TEST(out.at(2, 0) == 127);   // 128 luminance -> 127/255 of the power
}

// 0 means "does not burn" and nothing else: it is the value RasterScan's
// blank skip tests, so the very faintest BURNING pixel has to clear it even
// though its tone rounds to nothing. White, equally, must never be lifted off
// 0 -- that would scorch the whole background and destroy the skip.
//
// The power FLOOR this file used to apply here (a `minIntensity01` on the
// object) is gone: the low end of the power range is OperationParams::
// minPower01 now, interpolated by the backend against the 0..255 below.
// test_grblcompiler.cpp owns that half.
BOOST_AUTO_TEST_CASE(grayscale_reserves_zero_for_no_burn)
{
    const std::vector<std::uint8_t> pixels = {255, 254, 128};
    const cam::GraySource src = makeSource(pixels, 3, 1);
    RasterProcessData cfg;
    cfg.mode = RasterMode::Grayscale;

    const cam::DitheredRaster out = cam::convertRaster(src, cfg);
    BOOST_TEST(out.at(0, 0) == 0);     // white: no burn
    BOOST_TEST(out.at(1, 0) == 1);     // 1/255 of a tone still has to burn
    BOOST_TEST(out.at(2, 0) == 127);
}

// Invert swaps which end of the tone range burns. Checked on Threshold
// because its result is exact.
BOOST_AUTO_TEST_CASE(invert_swaps_which_tones_burn)
{
    const std::vector<std::uint8_t> pixels = {0, 255};
    const cam::GraySource src = makeSource(pixels, 2, 1);
    RasterProcessData cfg;
    cfg.mode = RasterMode::Threshold;
    cfg.thresholdLevel = 128;
    cfg.invert = true;

    const cam::DitheredRaster out = cam::convertRaster(src, cfg);
    BOOST_TEST(out.at(0, 0) == 0);
    BOOST_TEST(out.at(1, 0) == 255);
}

// Newsprint reproduces tone through dot AREA, so a uniform mid grey has to
// cover about half of each cell. The tolerance is the soft dot edge, not
// slack: a screen that is systematically dark or light would miss it.
BOOST_AUTO_TEST_CASE(halftone_covers_the_tone_it_is_given)
{
    const std::vector<std::uint8_t> pixels(64 * 64, 128);
    const cam::GraySource src = makeSource(pixels, 64, 64);
    RasterProcessData cfg;
    cfg.mode = RasterMode::Halftone;
    cfg.halftoneCellPx = 8;
    cfg.halftoneAngleDeg = 0.0;

    const cam::DitheredRaster out = cam::convertRaster(src, cfg);
    double total = 0.0;
    for (std::uint8_t v : out.pixels)
        total += v / 255.0;
    const double coverage = total / out.pixels.size();
    BOOST_TEST(coverage > 0.40);
    BOOST_TEST(coverage < 0.60);
}

// The same claim at the DARK end, for every dot shape -- where the dot no
// longer fits inside its cell and the unclipped area formulas (pi*r^2, 2t^2)
// start counting area the cell does not have. They over-state coverage, so
// the screen asks more tone than it should to finish filling a cell, and the
// darkest part of a Newsprint engrave comes out lighter than requested: a
// diamond screen turned a 94% tone into 82%.
//
// The tolerance is the screen's OWN resolution, 1/cell: a dot grown on a
// pixel grid can only step its coverage one grid line at a time, and the
// line screen -- which varies in one axis only -- has exactly `cell` steps
// to spend. Nothing slacker than that, which is why the clipping bug (6.5
// points out at this cell size) does not fit inside it.
BOOST_AUTO_TEST_CASE(halftone_fills_the_dark_end_for_every_shape)
{
    constexpr int kCell = 16;
    for (int shape = 0; shape <= 2; ++shape) {
        for (int luminance : {8, 16, 48, 96, 160, 208}) {
            const std::vector<std::uint8_t> pixels(128 * 128,
                                                   static_cast<std::uint8_t>(luminance));
            const cam::GraySource src = makeSource(pixels, 128, 128);
            RasterProcessData cfg;
            cfg.mode = RasterMode::Halftone;
            cfg.halftoneCellPx = kCell;
            cfg.halftoneAngleDeg = 0.0;
            cfg.halftoneShape = shape;

            const cam::DitheredRaster out = cam::convertRaster(src, cfg);
            double total = 0.0;
            for (std::uint8_t v : out.pixels)
                total += v / 255.0;
            const double coverage = total / out.pixels.size();
            const double expected = (255.0 - luminance) / 255.0;
            BOOST_TEST(std::abs(coverage - expected) < 1.0 / kCell);
        }
    }
}

// A blank input produces a blank raster in every mode: nothing downstream
// (RasterScan's chains, the estimate, the overlay) should see a single lit
// pixel for an image that is entirely white.
BOOST_AUTO_TEST_CASE(white_input_never_burns_in_any_mode)
{
    const std::vector<std::uint8_t> white(256, 255);
    const cam::GraySource src = makeSource(white, 16, 16);
    for (const rasterprocess::ModeInfo& info : rasterprocess::modes()) {
        RasterProcessData cfg;
        cfg.mode = info.mode;
        const cam::DitheredRaster out = cam::convertRaster(src, cfg);
        for (std::uint8_t v : out.pixels)
            BOOST_TEST(v == 0);
    }
}

// Every binary mode stays binary, which is what makes D3 a widening and not a
// behaviour change: a dithered job compiles to exactly the words it used to.
BOOST_AUTO_TEST_CASE(binary_modes_stay_binary)
{
    const std::vector<std::uint8_t> pixels = ramp(32, 8);
    const cam::GraySource src = makeSource(pixels, 32, 8);
    for (RasterMode mode : {RasterMode::Threshold, RasterMode::Ordered,
                            RasterMode::ErrorDiffusion}) {
        RasterProcessData cfg;
        cfg.mode = mode;
        cfg.algorithm = mode == RasterMode::Ordered ? DitherMethod::Bayer
                                                    : DitherMethod::FloydSteinberg;
        BOOST_TEST(isBinary(cam::convertRaster(src, cfg)));
    }
}

// The pre-filters are the D4 reason Sharpen and Denoise are not adjustment
// layers: they read a neighbourhood. Both must leave a FLAT field flat --
// a filter that shifts a uniform tone would shift the whole engraving.
BOOST_AUTO_TEST_CASE(pre_filters_leave_a_flat_field_flat)
{
    const std::vector<std::uint8_t> flat(256, 128);
    const cam::GraySource src = makeSource(flat, 16, 16);
    RasterProcessData cfg;
    cfg.mode = RasterMode::Grayscale;
    cfg.preSharpen = 100;
    cfg.preDenoise = 100;

    const cam::DitheredRaster out = cam::convertRaster(src, cfg);
    for (std::uint8_t v : out.pixels)
        BOOST_TEST(v == out.at(0, 0));
}

// The persisted vocabulary round-trips: a .hburn carries these ids, so a mode
// or kernel name that stops resolving silently re-burns an old file with
// different settings.
BOOST_AUTO_TEST_CASE(mode_and_algorithm_ids_round_trip)
{
    for (const rasterprocess::ModeInfo& info : rasterprocess::modes()) {
        BOOST_TEST(static_cast<int>(rasterprocess::modeFromId(rasterprocess::modeId(info.mode)))
                   == static_cast<int>(info.mode));
    }
    for (const rasterprocess::AlgorithmInfo& info : rasterprocess::algorithms()) {
        BOOST_TEST(static_cast<int>(rasterprocess::algorithmFromId(
                       rasterprocess::algorithmId(info.method)))
                   == static_cast<int>(info.method));
    }
    RasterProcessData cfg;
    cfg.mode = RasterMode::Halftone;
    cfg.algorithm = DitherMethod::Sierra2;
    cfg.thresholdLevel = 77;
    cfg.gamma = 2.5;
    cfg.halftoneCellPx = 12;
    cfg.halftoneAngleDeg = 30.0;
    cfg.halftoneShape = 2;
    cfg.invert = true;
    cfg.preSharpen = 40;
    cfg.preDenoise = 15;

    const RasterProcessData back = RasterProcessData::fromParams(cfg.toParams());
    BOOST_TEST(static_cast<int>(back.mode) == static_cast<int>(cfg.mode));
    BOOST_TEST(static_cast<int>(back.algorithm) == static_cast<int>(cfg.algorithm));
    BOOST_TEST(back.thresholdLevel == cfg.thresholdLevel);
    BOOST_TEST(back.gamma == cfg.gamma);
    BOOST_TEST(back.halftoneCellPx == cfg.halftoneCellPx);
    BOOST_TEST(back.halftoneAngleDeg == cfg.halftoneAngleDeg);
    BOOST_TEST(back.halftoneShape == cfg.halftoneShape);
    BOOST_TEST(back.invert == cfg.invert);
    BOOST_TEST(back.preSharpen == cfg.preSharpen);
    BOOST_TEST(back.preDenoise == cfg.preDenoise);
}

// D5: an old project's dither lived on the operation. The migration has to
// reproduce it exactly, including picking the mode the kernel belongs to --
// Bayer under ErrorDiffusion would quietly change what an old file burns.
BOOST_AUTO_TEST_CASE(migration_from_operation_params_picks_the_right_mode)
{
    OperationParams params;
    params.dither = DitherMethod::Burkes;
    RasterProcessData migrated = RasterProcessData::fromOperationParams(params);
    BOOST_TEST(static_cast<int>(migrated.mode) == static_cast<int>(RasterMode::ErrorDiffusion));
    BOOST_TEST(static_cast<int>(migrated.algorithm) == static_cast<int>(DitherMethod::Burkes));

    params.dither = DitherMethod::BayerBlue;
    migrated = RasterProcessData::fromOperationParams(params);
    BOOST_TEST(static_cast<int>(migrated.mode) == static_cast<int>(RasterMode::Ordered));
    BOOST_TEST(static_cast<int>(migrated.algorithm) == static_cast<int>(DitherMethod::BayerBlue));
}
