#include "AdjustmentTypes.hpp"

#include "ColorBalanceData.hpp"
#include "CurvesData.hpp"
#include "HueSaturationData.hpp"

#include <QColor>

#include <algorithm>
#include <array>
#include <cmath>

namespace adjustments {

const std::vector<AdjustmentInfo>& registry()
{
    // Order defines menu order. shaderId must match the `uAdjustmentType`
    // branches in the GPU adjustment shader (GPUViewport_Shaders.cpp).
    static const std::vector<AdjustmentInfo> kRegistry = {
        { QStringLiteral("grayscale"),    QStringLiteral("Grayscale"),     0 },
        { QStringLiteral("curves"),       QStringLiteral("Curves"),        1 },
        { QStringLiteral("colorbalance"), QStringLiteral("Color Balance"), 2 },
        { QStringLiteral("huesaturation"), QStringLiteral("Hue/Saturation"), 3 },
        // Plain tone transfers (feat-image-raster-flow.md B6): the four an
        // engraving actually needs. All LUT, all one shader branch.
        { QStringLiteral("exposure"),     QStringLiteral("Exposure"),      5 },
        { QStringLiteral("brightness"),   QStringLiteral("Brightness"),    6 },
        { QStringLiteral("contrast"),     QStringLiteral("Contrast"),      7 },
        { QStringLiteral("levels"),       QStringLiteral("Levels"),        8 },
    };
    return kRegistry;
}

namespace {
unsigned char toneByte(double v)
{
    return static_cast<unsigned char>(
        std::clamp(static_cast<int>(std::lround(v)), 0, 255));
}
} // namespace

bool buildCurveLuts(const AdjustmentData& data,
                    std::array<unsigned char, 256>& rLut,
                    std::array<unsigned char, 256>& gLut,
                    std::array<unsigned char, 256>& bLut)
{
    if (data.type != QLatin1String("curves"))
        return false;
    const curves::CurvesData cd = curves::CurvesData::fromParams(data.params);
    cd.buildCombinedLuts(rLut, gLut, bLut);
    return true;
}

bool buildToneLuts(const AdjustmentData& data,
                   std::array<unsigned char, 256>& rLut,
                   std::array<unsigned char, 256>& gLut,
                   std::array<unsigned char, 256>& bLut)
{
    std::array<unsigned char, 256> lut{};
    if (data.type == QLatin1String("exposure")) {
        const double ev = std::clamp(
            data.params.value(QStringLiteral("exposureEv"), 0.0).toDouble(), -5.0, 5.0);
        const double gain = std::pow(2.0, ev);
        for (int v = 0; v < 256; ++v)
            lut[v] = toneByte(v * gain);
    } else if (data.type == QLatin1String("brightness")) {
        const double amount = std::clamp(
            data.params.value(QStringLiteral("brightness"), 0.0).toDouble(), -100.0, 100.0);
        const double offset = amount * 2.55;
        for (int v = 0; v < 256; ++v)
            lut[v] = toneByte(v + offset);
    } else if (data.type == QLatin1String("contrast")) {
        const double amount = std::clamp(
            data.params.value(QStringLiteral("contrast"), 0.0).toDouble(), -100.0, 100.0);
        // -100 collapses to flat mid grey, 0 is identity, +100 doubles the
        // slope around the midpoint.
        const double slope = 1.0 + amount / 100.0;
        for (int v = 0; v < 256; ++v)
            lut[v] = toneByte((v - 128.0) * slope + 128.0);
    } else if (data.type == QLatin1String("levels")) {
        const double inBlack = std::clamp(
            data.params.value(QStringLiteral("inBlack"), 0.0).toDouble(), 0.0, 255.0);
        const double inWhite = std::clamp(
            data.params.value(QStringLiteral("inWhite"), 255.0).toDouble(), 0.0, 255.0);
        const double gamma = std::clamp(
            data.params.value(QStringLiteral("gamma"), 1.0).toDouble(), 0.1, 10.0);
        const double outBlack = std::clamp(
            data.params.value(QStringLiteral("outBlack"), 0.0).toDouble(), 0.0, 255.0);
        const double outWhite = std::clamp(
            data.params.value(QStringLiteral("outWhite"), 255.0).toDouble(), 0.0, 255.0);
        // An inverted or collapsed input range would divide by zero; the
        // slider pair allows it, so the span is floored instead of trusted.
        const double span = std::max(1.0, inWhite - inBlack);
        for (int v = 0; v < 256; ++v) {
            const double t = std::clamp((v - inBlack) / span, 0.0, 1.0);
            lut[v] = toneByte(outBlack + std::pow(t, 1.0 / gamma) * (outWhite - outBlack));
        }
    } else {
        return false;
    }
    rLut = lut;
    gLut = lut;
    bLut = lut;
    return true;
}

bool buildColorBalanceLuts(const AdjustmentData& data,
                           std::array<unsigned char, 256>& rLut,
                           std::array<unsigned char, 256>& gLut,
                           std::array<unsigned char, 256>& bLut,
                           bool& preserveLuminosity)
{
    if (data.type != QLatin1String("colorbalance"))
        return false;
    const colorbalance::ColorBalanceData cb =
        colorbalance::ColorBalanceData::fromParams(data.params);
    cb.buildTransferLuts(rLut, gLut, bLut);
    preserveLuminosity = cb.preserveLuminosity;
    return true;
}

bool isKnown(const QString& id)
{
    return shaderId(id) >= 0;
}

QString displayName(const QString& id)
{
    for (const auto& info : registry()) {
        if (info.id == id)
            return info.displayName;
    }
    return id;
}

int shaderId(const QString& id)
{
    for (const auto& info : registry()) {
        if (info.id == id)
            return info.shaderId;
    }
    return -1;
}

namespace {

inline uchar toByte(float v)
{
    return static_cast<uchar>(std::clamp(static_cast<int>(std::lround(v)), 0, 255));
}

inline float luma601(float r, float g, float b)
{
    return 0.299f * r + 0.587f * g + 0.114f * b;
}

// Re-fits an RGB triple (0..255) into gamut while preserving its luma, exactly
// like the GLSL clipColor() used by the blend/adjustment shaders. Used by the
// Color Balance "Preserve Luminosity" pass so the CPU projection matches the
// live GPU frame.
inline void clipColor255(float& r, float& g, float& b)
{
    const float l = luma601(r, g, b);
    const float n = std::min({ r, g, b });
    const float x = std::max({ r, g, b });
    if (n < 0.0f && l - n != 0.0f) {
        r = l + (r - l) * l / (l - n);
        g = l + (g - l) * l / (l - n);
        b = l + (b - l) * l / (l - n);
    }
    if (x > 255.0f && x - l != 0.0f) {
        r = l + (r - l) * (255.0f - l) / (x - l);
        g = l + (g - l) * (255.0f - l) / (x - l);
        b = l + (b - l) * (255.0f - l) / (x - l);
    }
}

// Shifts an RGB triple (0..255) so its luma matches `targetL`, clipping back
// into gamut — the setLum() of the W3C compositing math.
inline void setLuma255(float& r, float& g, float& b, float targetL)
{
    const float d = targetL - luma601(r, g, b);
    r += d; g += d; b += d;
    clipColor255(r, g, b);
}

} // namespace

void apply(QImage& image, const AdjustmentData& data, float opacity,
           const QImage& mask, const QPoint& maskTopLeft, float maskDensity)
{
    if (image.isNull() || opacity <= 0.0f)
        return;
    if (shaderId(data.type) < 0)
        return;

    // Channel byte offsets for the supported 4-byte formats.
    int rIdx, gIdx, bIdx, aIdx;
    switch (image.format()) {
    case QImage::Format_ARGB32:
    case QImage::Format_ARGB32_Premultiplied:
    case QImage::Format_RGB32:
        // Stored as 0xAARRGGBB — little-endian byte order B,G,R,A.
        bIdx = 0; gIdx = 1; rIdx = 2; aIdx = 3;
        break;
    case QImage::Format_RGBA8888:
    case QImage::Format_RGBA8888_Premultiplied:
        rIdx = 0; gIdx = 1; bIdx = 2; aIdx = 3;
        break;
    default:
        image = image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        if (image.isNull())
            return;
        bIdx = 0; gIdx = 1; rIdx = 2; aIdx = 3;
        break;
    }

    // Premultiplied content must be un-premultiplied before a non-linear
    // transform (curves) and re-premultiplied after, so semi-transparent edges
    // are colored correctly — exactly what the GPU shader does. Grayscale is a
    // linear combination, so it is correct in either space.
    const bool premultiplied =
        image.format() == QImage::Format_ARGB32_Premultiplied
        || image.format() == QImage::Format_RGBA8888_Premultiplied;

    const bool isCurves = data.type == QLatin1String("curves");
    const bool isColorBalance = data.type == QLatin1String("colorbalance");
    const bool isHueSat = data.type == QLatin1String("huesaturation");
    // Curves, Color Balance and the four tone transfers all resolve to
    // per-channel LUTs; Color Balance adds an optional luma-restoring pass on
    // top (handled per pixel).
    std::array<unsigned char, 256> rLut{}, gLut{}, bLut{};
    bool preserveLuminosity = false;
    const bool isTone = buildToneLuts(data, rLut, gLut, bLut);
    const bool isLutTransform = isCurves || isColorBalance || isTone;
    if (isLutTransform) {
        if (isCurves)
            buildCurveLuts(data, rLut, gLut, bLut);
        else if (isColorBalance)
            buildColorBalanceLuts(data, rLut, gLut, bLut, preserveLuminosity);
        // Identity transform with no luma restoration: nothing to do.
        bool identity = true;
        for (int v = 0; v < 256 && identity; ++v)
            identity = rLut[v] == v && gLut[v] == v && bLut[v] == v;
        if (identity)
            return;
    }

    // Hue/Saturation can't be a per-channel LUT (band membership depends on the
    // pixel's hue), so it runs the shared per-pixel model directly.
    huesaturation::HueSaturationData hs;
    if (isHueSat) {
        hs = huesaturation::HueSaturationData::fromParams(data.params);
        if (hs.isIdentity())
            return;
    }
    // Both LUT transforms and Hue/Saturation are non-linear, so semi-transparent
    // premultiplied pixels must be un-premultiplied before the transform.
    const bool isColorTransform = isLutTransform || isHueSat;

    const bool hasMask = !mask.isNull() && mask.format() == QImage::Format_Grayscale8;
    const float density = std::clamp(maskDensity, 0.0f, 1.0f);
    const int w = image.width();
    const int h = image.height();

    for (int y = 0; y < h; ++y) {
        uchar* row = image.scanLine(y);
        const uchar* maskRow = nullptr;
        if (hasMask) {
            const int my = y - maskTopLeft.y();
            if (my >= 0 && my < mask.height())
                maskRow = mask.constScanLine(my);
        }
        for (int x = 0; x < w; ++x) {
            float f = opacity;
            if (hasMask) {
                // Outside the mask buffer counts as white (fully applied),
                // matching the layer-mask sampling convention.
                int m = 255;
                if (maskRow) {
                    const int mx = x - maskTopLeft.x();
                    if (mx >= 0 && mx < mask.width())
                        m = maskRow[mx];
                }
                const float maskAlpha = 1.0f + (m / 255.0f - 1.0f) * density;
                f *= maskAlpha;
            }
            if (f <= 0.0f)
                continue;

            uchar* px = row + x * 4;
            const float r = px[rIdx], g = px[gIdx], b = px[bIdx];
            float ar, ag, ab;

            if (isColorTransform) {
                const int a = px[aIdx];
                if (premultiplied && a == 0)
                    continue; // fully transparent: no color to adjust
                // Un-premultiply to straight color, run the transform, re-premultiply.
                float sr = r, sg = g, sb = b;
                if (premultiplied && a < 255) {
                    const float inv = 255.0f / static_cast<float>(a);
                    sr = std::min(255.0f, r * inv);
                    sg = std::min(255.0f, g * inv);
                    sb = std::min(255.0f, b * inv);
                }
                if (isHueSat) {
                    // Shared HSL model — straight color in [0,1].
                    float nr = sr / 255.0f, ng = sg / 255.0f, nb = sb / 255.0f;
                    hs.applyPixel(nr, ng, nb);
                    ar = nr * 255.0f; ag = ng * 255.0f; ab = nb * 255.0f;
                } else {
                    ar = rLut[static_cast<int>(sr)];
                    ag = gLut[static_cast<int>(sg)];
                    ab = bLut[static_cast<int>(sb)];
                    // Color Balance can restore the source luma so only the colour
                    // balance shifts, not the brightness (matches the GPU shader).
                    if (preserveLuminosity)
                        setLuma255(ar, ag, ab, luma601(sr, sg, sb));
                }
                if (premultiplied && a < 255) {
                    const float k = static_cast<float>(a) / 255.0f;
                    ar *= k; ag *= k; ab *= k;
                }
            } else {
                // grayscale — linear, premultiplied-safe.
                const float gray = 0.299f * r + 0.587f * g + 0.114f * b;
                ar = ag = ab = gray;
            }

            px[rIdx] = toByte(r + (ar - r) * f);
            px[gIdx] = toByte(g + (ag - g) * f);
            px[bIdx] = toByte(b + (ab - b) * f);
        }
    }
}

} // namespace adjustments
