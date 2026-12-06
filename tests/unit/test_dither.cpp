#define BOOST_TEST_MODULE dither
#include <boost/test/included/unit_test.hpp>

#include "cam/raster/Dither.hpp"
#include <array>
#include <cmath>
#include <vector>

namespace {

cam::GraySource makeSource(const std::vector<std::uint8_t>& pixels, int w, int h)
{
    return cam::GraySource{pixels.data(), w, w, h};
}

const std::array<DitherMethod, 10>& everyMethod()
{
    static const std::array<DitherMethod, 10> methods = {
        DitherMethod::FloydSteinberg, DitherMethod::Atkinson, DitherMethod::JarvisJudiceNinke,
        DitherMethod::Stucki, DitherMethod::Burkes, DitherMethod::Sierra3,
        DitherMethod::Sierra2, DitherMethod::Sierra2_4a, DitherMethod::Bayer,
        DitherMethod::BayerBlue};
    return methods;
}

// The ordered screen's threshold for one cell position, in the 0..255 burn
// domain -- the same (rank + 0.5) * 255/64 Dither.cpp derives, restated here
// so the test pins the SPEC rather than reading the implementation back.
double bayerThreshold(int x, int y)
{
    static const std::array<std::array<std::uint8_t, 8>, 8> matrix = {{
        {0, 48, 12, 60, 3, 51, 15, 63},
        {32, 16, 44, 28, 35, 19, 47, 31},
        {8, 56, 4, 52, 11, 59, 7, 55},
        {40, 24, 36, 20, 43, 27, 39, 23},
        {2, 50, 14, 62, 1, 49, 13, 61},
        {34, 18, 46, 30, 33, 17, 45, 29},
        {10, 58, 6, 54, 9, 57, 5, 53},
        {42, 26, 38, 22, 41, 25, 37, 21},
    }};
    return (static_cast<double>(matrix[y % 8][x % 8]) + 0.5) * (255.0 / 64.0);
}

} // namespace

// Pure white input (luminance 255) is burn-intensity 0 everywhere -- every
// kernel must quantize that to "skip" (0) with no exceptions. The two
// ordered ones are included: an ordered screen's lowest threshold is above
// zero and the comparison is a strict >, so blank paper stays blank however
// the screen or its noise lands.
BOOST_AUTO_TEST_CASE(white_input_is_all_skip)
{
    const std::vector<std::uint8_t> white(64, 255);
    const cam::GraySource src = makeSource(white, 8, 8);
    for (DitherMethod m : everyMethod()) {
        const cam::DitheredRaster out = cam::ditherImage(src, m);
        for (std::uint8_t p : out.pixels)
            BOOST_TEST(p == 0);
    }
}

// Pure black input (luminance 0) is burn-intensity 255 everywhere -- every
// kernel must quantize that to "burn" (255) with no exceptions, the ordered
// ones included: a solid black region with holes punched in it by the screen
// (or by BayerBlue's noise reaching 255) is not a dither, it is a defect.
BOOST_AUTO_TEST_CASE(black_input_is_all_burn)
{
    const std::vector<std::uint8_t> black(64, 0);
    const cam::GraySource src = makeSource(black, 8, 8);
    for (DitherMethod m : everyMethod()) {
        const cam::DitheredRaster out = cam::ditherImage(src, m);
        for (std::uint8_t p : out.pixels)
            BOOST_TEST(p == 255);
    }
}

// Hand-computed golden case (CAM-ARCHITECTURE.md §G.5 dither_golden): a
// single row of mid-gray (luminance 128, burn-intensity 127 exactly) run
// through Floyd-Steinberg's forward-only (dy=0, dx=+1, coeff=7/16) tap
// produces the alternating pattern below -- every intermediate value stays
// an exact binary fraction (7/16 = 0.4375), so this is exact, not
// tolerance-based.
BOOST_AUTO_TEST_CASE(floyd_steinberg_known_pattern)
{
    const std::vector<std::uint8_t> midGray(4, 128);
    const cam::GraySource src = makeSource(midGray, 4, 1);
    const cam::DitheredRaster out = cam::ditherImage(src, DitherMethod::FloydSteinberg);
    const std::array<std::uint8_t, 4> expected = {0, 255, 0, 255};
    BOOST_TEST(out.pixels.size() == 4);
    for (std::size_t i = 0; i < 4; ++i)
        BOOST_TEST(out.pixels[i] == expected[i]);
}

// Bayer's own threshold boundary: the screen compares with a strict ">"
// against (rank + 0.5) * 255/64, which is never a whole number (the
// numerator is always odd), so the two integers either side of it bracket
// the decision exactly -- below stays off, one more turns on.
//
// This is the test that pins the RESCALING. Comparing the 0..255 buffer
// against the raw 0..63 rank -- the literal port this started as -- put the
// whole boundary below burn-intensity 64, so every tone darker than a light
// grey came out as solid full-power burn and the Ordered mode could only
// dither the lightest quarter of a picture.
BOOST_AUTO_TEST_CASE(bayer_threshold_is_strict_greater_than)
{
    std::vector<std::uint8_t> belowThreshold(64), aboveThreshold(64);
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            const int below = static_cast<int>(std::floor(bayerThreshold(x, y)));
            belowThreshold[y * 8 + x] = static_cast<std::uint8_t>(255 - below);
            aboveThreshold[y * 8 + x] = static_cast<std::uint8_t>(255 - (below + 1));
        }
    }

    const cam::DitheredRaster offEverywhere = cam::ditherImage(makeSource(belowThreshold, 8, 8), DitherMethod::Bayer);
    for (std::uint8_t p : offEverywhere.pixels) BOOST_TEST(p == 0);

    const cam::DitheredRaster onEverywhere = cam::ditherImage(makeSource(aboveThreshold, 8, 8), DitherMethod::Bayer);
    for (std::uint8_t p : onEverywhere.pixels) BOOST_TEST(p == 255);
}

// What the rescaling is FOR: an ordered screen reproduces tone, so a flat
// mid-grey field must come out with about half its pixels lit. The literal
// port lit all of them.
BOOST_AUTO_TEST_CASE(bayer_reproduces_a_flat_tone)
{
    for (DitherMethod m : {DitherMethod::Bayer, DitherMethod::BayerBlue}) {
        for (int luminance : {64, 128, 192}) {
            const std::vector<std::uint8_t> flat(64 * 64, static_cast<std::uint8_t>(luminance));
            const cam::DitheredRaster out = cam::ditherImage(makeSource(flat, 64, 64), m);
            double lit = 0.0;
            for (std::uint8_t p : out.pixels) lit += p != 0 ? 1.0 : 0.0;
            const double coverage = lit / static_cast<double>(out.pixels.size());
            const double expected = (255.0 - luminance) / 255.0;
            BOOST_TEST(std::abs(coverage - expected) < 0.05);
        }
    }
}

// BayerBlue is the one deliberate deviation from a literal MeerK40t port
// (Dither.cpp's own comment): fixed-hash jitter instead of std::rand, so
// calling it twice on the same input must reproduce the exact same buffer
// -- the whole reason for the deviation.
BOOST_AUTO_TEST_CASE(bayer_blue_dither_is_deterministic)
{
    std::vector<std::uint8_t> gradient(64);
    for (int i = 0; i < 64; ++i) gradient[i] = static_cast<std::uint8_t>(i * 4);
    const cam::GraySource src = makeSource(gradient, 8, 8);

    const cam::DitheredRaster a = cam::ditherImage(src, DitherMethod::BayerBlue);
    const cam::DitheredRaster b = cam::ditherImage(src, DitherMethod::BayerBlue);
    BOOST_TEST(a.pixels == b.pixels);
}
