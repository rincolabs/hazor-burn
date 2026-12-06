#include "Dither.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

namespace cam {

namespace {

struct DiffusionTap { int dx, dy; double coeff; };
using DiffusionMap = std::vector<DiffusionTap>;

// Every table below is copied verbatim from the corresponding function in
// MeerK40t's image/dither.py (MIT, hitherdither-derived).
const DiffusionMap& floydSteinbergMap()
{
    static const DiffusionMap m = {{1, 0, 7.0 / 16}, {-1, 1, 3.0 / 16}, {0, 1, 5.0 / 16}, {1, 1, 1.0 / 16}};
    return m;
}
const DiffusionMap& atkinsonMap()
{
    static const DiffusionMap m = {{1, 0, 1.0 / 8}, {2, 0, 1.0 / 8}, {-1, 1, 1.0 / 8},
                                    {0, 1, 1.0 / 8}, {1, 1, 1.0 / 8}, {0, 2, 1.0 / 8}};
    return m;
}
const DiffusionMap& jarvisJudiceNinkeMap()
{
    static const DiffusionMap m = {
        {1, 0, 7.0 / 48}, {2, 0, 5.0 / 48}, {-2, 1, 3.0 / 48}, {-1, 1, 5.0 / 48}, {0, 1, 7.0 / 48},
        {1, 1, 5.0 / 48}, {2, 1, 3.0 / 48}, {-2, 2, 1.0 / 48}, {-1, 2, 3.0 / 48}, {0, 2, 5.0 / 48},
        {1, 2, 3.0 / 48}, {2, 2, 1.0 / 48}};
    return m;
}
const DiffusionMap& stuckiMap()
{
    static const DiffusionMap m = {
        {1, 0, 8.0 / 42}, {2, 0, 4.0 / 42}, {-2, 1, 2.0 / 42}, {-1, 1, 4.0 / 42}, {0, 1, 8.0 / 42},
        {1, 1, 4.0 / 42}, {2, 1, 2.0 / 42}, {-2, 2, 1.0 / 42}, {-1, 2, 2.0 / 42}, {0, 2, 4.0 / 42},
        {1, 2, 2.0 / 42}, {2, 2, 1.0 / 42}};
    return m;
}
const DiffusionMap& burkesMap()
{
    static const DiffusionMap m = {{1, 0, 8.0 / 32}, {2, 0, 4.0 / 32}, {-2, 1, 2.0 / 32},
                                    {-1, 1, 4.0 / 32}, {0, 1, 8.0 / 32}, {1, 1, 4.0 / 32}, {2, 1, 2.0 / 32}};
    return m;
}
const DiffusionMap& sierra3Map()
{
    static const DiffusionMap m = {{1, 0, 5.0 / 32}, {2, 0, 3.0 / 32}, {-2, 1, 2.0 / 32}, {-1, 1, 4.0 / 32},
                                    {0, 1, 5.0 / 32}, {1, 1, 4.0 / 32}, {2, 1, 2.0 / 32}, {-1, 2, 2.0 / 32},
                                    {0, 2, 3.0 / 32}, {1, 2, 2.0 / 32}};
    return m;
}
const DiffusionMap& sierra2Map()
{
    static const DiffusionMap m = {{1, 0, 4.0 / 16}, {2, 0, 3.0 / 16}, {-2, 1, 1.0 / 16},
                                    {-1, 1, 2.0 / 16}, {0, 1, 3.0 / 16}, {1, 1, 2.0 / 16}, {2, 1, 1.0 / 16}};
    return m;
}
const DiffusionMap& sierra24aMap()
{
    static const DiffusionMap m = {{1, 0, 2.0 / 4}, {-1, 1, 1.0 / 4}, {0, 1, 1.0 / 4}};
    return m;
}

// Generic error-diffusion pass: threshold each pixel at 127, diffuse the
// quantization error forward through the kernel's taps. Every kernel here
// only ever targets pixels not yet visited in row-major scan order (dy>0,
// or dy==0 with dx>0), so a single forward pass suffices -- matches every
// per-kernel function in dither.py, which all share exactly this shape.
void diffuse(std::vector<float>& buf, int width, int height, const DiffusionMap& kernel)
{
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            float& pixel = buf[static_cast<std::size_t>(y) * width + x];
            const float quantized = pixel <= 127.0f ? 0.0f : 255.0f;
            const float error = pixel - quantized;
            pixel = quantized;
            for (const DiffusionTap& tap : kernel) {
                const int xn = x + tap.dx;
                const int yn = y + tap.dy;
                if (xn >= 0 && xn < width && yn >= 0 && yn < height)
                    buf[static_cast<std::size_t>(yn) * width + xn] += static_cast<float>(error * tap.coeff);
            }
        }
    }
}

// MeerK40t's 8x8 Bayer matrix (image/dither.py bayer_dither), in its own
// 0..63 cell-order numbering. bayerThreshold() below is what turns a cell
// into a threshold in the burn domain.
const std::array<std::array<std::uint8_t, 8>, 8>& bayerMatrix()
{
    static const std::array<std::array<std::uint8_t, 8>, 8> m = {{
        {0, 48, 12, 60, 3, 51, 15, 63},
        {32, 16, 44, 28, 35, 19, 47, 31},
        {8, 56, 4, 52, 11, 59, 7, 55},
        {40, 24, 36, 20, 43, 27, 39, 23},
        {2, 50, 14, 62, 1, 49, 13, 61},
        {34, 18, 46, 30, 33, 17, 45, 29},
        {10, 58, 6, 54, 9, 57, 5, 53},
        {42, 26, 38, 22, 41, 25, 37, 21},
    }};
    return m;
}

// The cell's threshold, RESCALED to the 0..255 domain the buffer carries.
//
// The matrix numbers a cell's 64 positions 0..63; they are an ORDER, not a
// level, so a threshold is the cell's rank spread across the whole tonal
// range: (rank + 0.5) * 255/64, i.e. the midpoint of the 1/64 slice of tone
// that position represents. Comparing the 0..255 buffer against the raw rank
// instead -- which is what this used to do, as a literal port of dither.py --
// meant every burn value above 63 exceeded every cell in the matrix, so three
// quarters of the tonal range came out as solid full-power burn and the
// Ordered mode could only dither the lightest quarter of a picture.
double bayerThreshold(int x, int y)
{
    return (static_cast<double>(bayerMatrix()[y % 8][x % 8]) + 0.5) * (255.0 / 64.0);
}

void bayerDither(std::vector<float>& buf, int width, int height)
{
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            float& pixel = buf[static_cast<std::size_t>(y) * width + x];
            pixel = pixel > bayerThreshold(x, y) ? 255.0f : 0.0f;
        }
}

// MeerK40t's "bayer-blue" (image/dither.py bayer_blue_dither) draws a
// fresh np.random matrix and a fresh per-pixel random multiplier on EVERY
// call -- output cannot reproduce a golden buffer (CAM-ARCHITECTURE.md
// §G.5's dither_golden) and replanning the same job would silently
// produce a different toolpath every time, which is a real defect for a
// CAM tool even though it is harmless for MeerK40t's own interactive
// preview. Deliberate deviation, stated honestly: the "blue noise" and
// per-pixel jitter are derived from a fixed hash of (x,y) instead of
// std::rand, which keeps the algorithm's shape (the Bayer screen plus a
// jittered high-frequency texture) while making the output deterministic
// and reproducible.
std::uint32_t fixedHash(std::uint32_t x, std::uint32_t y)
{
    std::uint32_t h = x * 73856093u ^ y * 19349663u;
    h += 0x9e3779b9u;
    h = (h ^ (h >> 16)) * 0x21f0aaadu;
    h = (h ^ (h >> 15)) * 0x735a2d97u;
    return h ^ (h >> 15);
}

// How far a cell's threshold may be displaced, in the 0..255 burn domain.
// Four Bayer steps (255/64 each): enough to break the 8x8 grid up into
// something that reads as noise, small enough that the SCREEN still decides
// the tone rather than the hash.
constexpr double kBlueNoiseAmplitude = 4.0 * (255.0 / 64.0);

void bayerBlueDither(std::vector<float>& buf, int width, int height)
{
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const std::uint32_t h = fixedHash(static_cast<std::uint32_t>(x),
                                              static_cast<std::uint32_t>(y));
            // The noise displaces the THRESHOLD, not the already-quantized
            // result. Perturbing the result -- which is what this did before
            // -- flipped roughly one pixel in twelve to the opposite state
            // with no reference to the tone underneath, so the texture it
            // added came at the cost of the tone the screen had just
            // reproduced. Displacing the threshold instead keeps every pixel
            // a decision about its own value, and keeps the mean threshold
            // across a neighbourhood where the Bayer screen put it.
            const double offset =
                (static_cast<double>(h & 0xFFFF) / 65535.0 - 0.5) * 2.0 * kBlueNoiseAmplitude;
            // Capped BELOW 255, so a solid black region still burns solid:
            // the comparison is a strict >, and a threshold allowed to reach
            // 255 would punch holes in it wherever the hash landed high.
            // (White needs no equivalent floor: 0 > 0 is already false.)
            const double threshold = std::clamp(bayerThreshold(x, y) + offset, 0.0, 254.0);
            float& pixel = buf[static_cast<std::size_t>(y) * width + x];
            pixel = pixel > threshold ? 255.0f : 0.0f;
        }
    }
}

} // namespace

DitheredRaster ditherImage(const GraySource& src, DitherMethod method)
{
    DitheredRaster out;
    out.width = src.width;
    out.height = src.height;
    out.pixels.resize(static_cast<std::size_t>(src.width) * static_cast<std::size_t>(src.height));

    std::vector<float> buf(out.pixels.size());
    for (int y = 0; y < src.height; ++y)
        for (int x = 0; x < src.width; ++x)
            buf[static_cast<std::size_t>(y) * src.width + x] = static_cast<float>(255 - src.at(x, y));

    switch (method) {
        case DitherMethod::FloydSteinberg: diffuse(buf, src.width, src.height, floydSteinbergMap()); break;
        case DitherMethod::Atkinson: diffuse(buf, src.width, src.height, atkinsonMap()); break;
        case DitherMethod::JarvisJudiceNinke: diffuse(buf, src.width, src.height, jarvisJudiceNinkeMap()); break;
        case DitherMethod::Stucki: diffuse(buf, src.width, src.height, stuckiMap()); break;
        case DitherMethod::Burkes: diffuse(buf, src.width, src.height, burkesMap()); break;
        case DitherMethod::Sierra3: diffuse(buf, src.width, src.height, sierra3Map()); break;
        case DitherMethod::Sierra2: diffuse(buf, src.width, src.height, sierra2Map()); break;
        case DitherMethod::Sierra2_4a: diffuse(buf, src.width, src.height, sierra24aMap()); break;
        case DitherMethod::Bayer: bayerDither(buf, src.width, src.height); break;
        case DitherMethod::BayerBlue: bayerBlueDither(buf, src.width, src.height); break;
    }

    for (std::size_t i = 0; i < buf.size(); ++i)
        out.pixels[i] = buf[i] <= 0.0f ? std::uint8_t{0}
                       : buf[i] >= 255.0f ? std::uint8_t{255}
                                          : static_cast<std::uint8_t>(buf[i]);
    return out;
}

} // namespace cam
