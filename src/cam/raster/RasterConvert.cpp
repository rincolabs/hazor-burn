#include "RasterConvert.hpp"

#include "Dither.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace cam {

namespace {

constexpr double kPi = 3.14159265358979323846;

// Separable 5x5 binomial blur — the kernel cv::GaussianBlur(5,5,0) reduces to,
// so the unsharp mask below matches ImageEngine::sharpen's shape on grey.
void blur5x5(const std::vector<std::uint8_t>& src, std::vector<std::uint8_t>& dst,
             int width, int height)
{
    static const int kTaps[5] = {1, 4, 6, 4, 1};
    std::vector<int> horizontal(static_cast<std::size_t>(width) * height, 0);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            int sum = 0;
            for (int t = -2; t <= 2; ++t) {
                const int xs = std::clamp(x + t, 0, width - 1);
                sum += kTaps[t + 2] * src[static_cast<std::size_t>(y) * width + xs];
            }
            horizontal[static_cast<std::size_t>(y) * width + x] = sum;
        }
    }
    dst.assign(static_cast<std::size_t>(width) * height, 0);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            int sum = 0;
            for (int t = -2; t <= 2; ++t) {
                const int ys = std::clamp(y + t, 0, height - 1);
                sum += kTaps[t + 2] * horizontal[static_cast<std::size_t>(ys) * width + x];
            }
            dst[static_cast<std::size_t>(y) * width + x] =
                static_cast<std::uint8_t>(std::clamp((sum + 128) / 256, 0, 255));
        }
    }
}

// Edge-preserving denoise, the same bilateral filter ImageEngine::noiseReduce
// runs (d = 2*strength+1, sigma = 50*strength) reduced to one channel. Blur
// would be wrong here: an engraving's detail IS its edges.
void bilateral(std::vector<std::uint8_t>& buf, int width, int height, double strength)
{
    const int radius = std::max(1, static_cast<int>(std::lround(strength)));
    const double sigmaSpace = std::max(1.0, strength * 50.0 / 10.0);
    const double sigmaRange = std::max(1.0, strength * 50.0);

    std::vector<double> spatial(static_cast<std::size_t>(2 * radius + 1) * (2 * radius + 1));
    for (int dy = -radius; dy <= radius; ++dy) {
        for (int dx = -radius; dx <= radius; ++dx) {
            const double d2 = static_cast<double>(dx * dx + dy * dy);
            spatial[static_cast<std::size_t>(dy + radius) * (2 * radius + 1) + (dx + radius)] =
                std::exp(-d2 / (2.0 * sigmaSpace * sigmaSpace));
        }
    }
    std::vector<double> rangeLut(256);
    for (int i = 0; i < 256; ++i)
        rangeLut[i] = std::exp(-static_cast<double>(i * i) / (2.0 * sigmaRange * sigmaRange));

    const std::vector<std::uint8_t> src = buf;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const int centre = src[static_cast<std::size_t>(y) * width + x];
            double weightSum = 0.0;
            double valueSum = 0.0;
            for (int dy = -radius; dy <= radius; ++dy) {
                const int ys = std::clamp(y + dy, 0, height - 1);
                for (int dx = -radius; dx <= radius; ++dx) {
                    const int xs = std::clamp(x + dx, 0, width - 1);
                    const int v = src[static_cast<std::size_t>(ys) * width + xs];
                    const double w =
                        spatial[static_cast<std::size_t>(dy + radius) * (2 * radius + 1)
                                + (dx + radius)]
                        * rangeLut[std::abs(v - centre)];
                    weightSum += w;
                    valueSum += w * v;
                }
            }
            buf[static_cast<std::size_t>(y) * width + x] = static_cast<std::uint8_t>(
                std::clamp(static_cast<int>(std::lround(valueSum / weightSum)), 0, 255));
        }
    }
}

void unsharpMask(std::vector<std::uint8_t>& buf, int width, int height, double strength)
{
    std::vector<std::uint8_t> blurred;
    blur5x5(buf, blurred, width, height);
    for (std::size_t i = 0; i < buf.size(); ++i) {
        const double sharpened = (1.0 + strength) * buf[i] - strength * blurred[i];
        buf[i] = static_cast<std::uint8_t>(
            std::clamp(static_cast<int>(std::lround(sharpened)), 0, 255));
    }
}

// The luminance the conversion actually reads: pre-filters applied, then the
// optional inversion. Denoise before sharpen, or sharpening amplifies exactly
// the noise the next step is meant to remove.
std::vector<std::uint8_t> prepareLuminance(const GraySource& src, const RasterProcessData& cfg)
{
    std::vector<std::uint8_t> buf(static_cast<std::size_t>(src.width) * src.height);
    for (int y = 0; y < src.height; ++y)
        for (int x = 0; x < src.width; ++x)
            buf[static_cast<std::size_t>(y) * src.width + x] = src.at(x, y);

    if (cfg.preDenoise > 0)
        bilateral(buf, src.width, src.height, cfg.preDenoise / 100.0 * 5.0);
    if (cfg.preSharpen > 0)
        unsharpMask(buf, src.width, src.height, cfg.preSharpen / 100.0 * 2.0);
    if (cfg.invert) {
        for (std::uint8_t& v : buf)
            v = static_cast<std::uint8_t>(255 - v);
    }
    return buf;
}

// 0 = leave the material alone, 1 = full power, with the tonal response
// applied. Dark source pixels burn, which is Dither.cpp's convention too.
double burnFraction(std::uint8_t luminance, double gamma)
{
    const double burn = static_cast<double>(255 - luminance) / 255.0;
    if (burn <= 0.0) return 0.0;
    return gamma == 1.0 ? burn : std::pow(burn, gamma);
}

// The tone, and only the tone. 0 is reserved for "does not burn" -- it is
// what RasterScan's blank skip tests, so a pixel that burns at all has to
// land on at least 1 however faint it is.
//
// The POWER this maps onto is the backend's half: a compiler reads the 0..255
// here and interpolates OperationParams' minPower01..power01 across it. The
// power floor used to be folded in right here, which baked one end of a power
// range into the pixel buffer while the other end stayed a compile-time
// decision -- and left the preview showing a floor the preview cannot know.
std::uint8_t grayscaleIntensity(std::uint8_t luminance, const RasterProcessData& cfg)
{
    const double burn = burnFraction(luminance, cfg.gamma);
    if (burn <= 0.0) return 0;
    return static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround(burn * 255.0)), 1, 255));
}

// A clustered-dot screen: the fraction of a cell a dot of this radius/width
// covers, so tone reproduces linearly (a 50% grey really does cover half the
// cell). Returns the screen threshold in 0..1 for the cell-local offset.
//
// Both area formulas are CLIPPED to the cell. The plain ones (pi*r², 2t²) are
// only the covered area while the dot still FITS inside the cell; past that
// they count area the cell does not have, so the screen needs more tone than
// it should to finish filling one -- the dark end of a Newsprint engrave came
// out lighter than asked (a diamond screen turned a 94% tone into 82%).
double screenThreshold(double du, double dv, int shape)
{
    switch (shape) {
        case 1: { // diamond: |du|+|dv| <= t covers 2t², less the four tips
                  // that stick out past the cell edges, (t-0.5)² each
            const double t = std::abs(du) + std::abs(dv);
            const double area = t <= 0.5
                ? 2.0 * t * t
                : 2.0 * t * t - 4.0 * (t - 0.5) * (t - 0.5);
            return std::clamp(area, 0.0, 1.0);
        }
        case 2: // line: a band of half-width t covers 2t, which reaches the
                // whole cell exactly at its edge -- nothing to clip
            return std::clamp(2.0 * std::abs(dv), 0.0, 1.0);
        default: { // round: a disc of radius r covers pi*r², less the four
                   // circular segments beyond the cell edges once r > 0.5.
                   // They cannot overlap: a point past two edges at once is
                   // further out than the cell corner, which caps r.
            const double r = std::sqrt(du * du + dv * dv);
            double area = kPi * r * r;
            if (r > 0.5) {
                const double segment = r * r * std::acos(0.5 / r)
                    - 0.5 * std::sqrt(std::max(0.0, r * r - 0.25));
                area -= 4.0 * segment;
            }
            return std::clamp(area, 0.0, 1.0);
        }
    }
}

DitheredRaster halftone(const std::vector<std::uint8_t>& lum, int width, int height,
                        const RasterProcessData& cfg)
{
    DitheredRaster out;
    out.width = width;
    out.height = height;
    out.pixels.resize(static_cast<std::size_t>(width) * height);

    const double cell = std::max(2, cfg.halftoneCellPx);
    const double radians = cfg.halftoneAngleDeg * kPi / 180.0;
    const double cosA = std::cos(radians);
    const double sinA = std::sin(radians);
    // One cell-step of ramp around the dot boundary, so an edge pixel burns at
    // partial power instead of jumping between off and full (D3's full range).
    const double soft = 1.0 / cell;

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const double burn =
                burnFraction(lum[static_cast<std::size_t>(y) * width + x], cfg.gamma);
            std::uint8_t intensity = 0;
            if (burn > 0.0) {
                const double u = (x * cosA + y * sinA) / cell;
                const double v = (-x * sinA + y * cosA) / cell;
                const double du = u - std::floor(u) - 0.5;
                const double dv = v - std::floor(v) - 0.5;
                const double s = screenThreshold(du, dv, cfg.halftoneShape);
                const double t = (burn - s) / soft + 0.5;
                intensity = static_cast<std::uint8_t>(
                    std::clamp(static_cast<int>(std::lround(std::clamp(t, 0.0, 1.0) * 255.0)), 0, 255));
            }
            out.pixels[static_cast<std::size_t>(y) * width + x] = intensity;
        }
    }
    return out;
}

} // namespace

DitheredRaster convertRaster(const GraySource& src, const RasterProcessData& cfg)
{
    DitheredRaster out;
    if (src.width <= 0 || src.height <= 0 || !src.data)
        return out;

    const std::vector<std::uint8_t> lum = prepareLuminance(src, cfg);
    const GraySource prepared{lum.data(), src.width, src.width, src.height};

    switch (cfg.mode) {
        case RasterMode::Ordered:
        case RasterMode::ErrorDiffusion:
            // Dither.cpp owns the kernels and the luminance->burn inversion.
            return ditherImage(prepared, cfg.algorithm);
        case RasterMode::Halftone:
            return halftone(lum, src.width, src.height, cfg);
        case RasterMode::Threshold:
        case RasterMode::Grayscale:
            break;
    }

    out.width = src.width;
    out.height = src.height;
    out.pixels.resize(lum.size());
    if (cfg.mode == RasterMode::Threshold) {
        const int level = std::clamp(cfg.thresholdLevel, 0, 255);
        for (std::size_t i = 0; i < lum.size(); ++i)
            out.pixels[i] = lum[i] <= level ? std::uint8_t{255} : std::uint8_t{0};
    } else {
        for (std::size_t i = 0; i < lum.size(); ++i)
            out.pixels[i] = grayscaleIntensity(lum[i], cfg);
    }
    return out;
}

} // namespace cam
