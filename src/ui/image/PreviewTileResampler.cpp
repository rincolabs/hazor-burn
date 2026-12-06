#include "ui/image/PreviewTileResampler.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace previewtile {
namespace {

// Exact 1-D box overlap for one destination pixel covering [lo, hi] in source
// pixel-edge coordinates (source pixel i spans [i, i + 1]).
//
// Every interior pixel strictly between `first` and `last` has full overlap 1,
// so all interior taps share the single weight `wMid` and need no per-tap
// weight table.
struct BoxSpan {
    int first = 0;
    int last = 0;
    float wFirst = 1.0f;
    float wMid = 0.0f;
    float wLast = 0.0f;
};

BoxSpan makeSpan(double lo, double hi, int srcLen)
{
    const double maxCoord = static_cast<double>(srcLen);
    lo = std::clamp(lo, 0.0, maxCoord);
    hi = std::clamp(hi, 0.0, maxCoord);
    if (!(hi > lo)) {
        const int idx = std::clamp(static_cast<int>(std::floor(lo)), 0, srcLen - 1);
        return BoxSpan{idx, idx, 1.0f, 0.0f, 0.0f};
    }

    const int first = std::clamp(static_cast<int>(std::floor(lo)), 0, srcLen - 1);
    const int last = std::clamp(static_cast<int>(std::ceil(hi)) - 1, first, srcLen - 1);
    if (first == last) {
        return BoxSpan{first, first, 1.0f, 0.0f, 0.0f};
    }

    const double inv = 1.0 / (hi - lo);
    const double wf = std::max(0.0, static_cast<double>(first + 1) - lo) * inv;
    const double wl = std::max(0.0, hi - static_cast<double>(last)) * inv;
    const int midCount = last - first - 1;
    const double total = wf + wl + static_cast<double>(midCount) * inv;
    const double norm = total > 0.0 ? (1.0 / total) : 1.0;

    return BoxSpan{
        first,
        last,
        static_cast<float>(wf * norm),
        static_cast<float>(inv * norm),
        static_cast<float>(wl * norm),
    };
}

std::vector<BoxSpan> buildSpans(double srcStart, double step, int dstLen, int srcLen)
{
    std::vector<BoxSpan> spans(static_cast<std::size_t>(dstLen));
    for (int d = 0; d < dstLen; ++d) {
        spans[static_cast<std::size_t>(d)] = makeSpan(
            srcStart + static_cast<double>(d) * step,
            srcStart + static_cast<double>(d + 1) * step,
            srcLen);
    }
    return spans;
}

inline uchar clampByte(float v)
{
    const int rounded = static_cast<int>(v + 0.5f);
    return static_cast<uchar>(std::clamp(rounded, 0, 255));
}

QImage resampleGray8(const QImage& source, int physW, int physH,
                     const std::vector<BoxSpan>& xSpans,
                     const std::vector<BoxSpan>& ySpans)
{
    QImage out(physW, physH, QImage::Format_Grayscale8);
    if (out.isNull())
        return {};

    const uchar* srcBase = source.constBits();
    const qsizetype srcBpl = source.bytesPerLine();
    const BoxSpan* xData = xSpans.data();

    // Sliding 1-row horizontal cache: because ySpans advance monotonically,
    // adjacent output rows share at most one source row (or reuse the same
    // row repeatedly under magnification), so every source row is horizontally
    // filtered at most once while keeping working memory in L1 cache.
    std::vector<float> cachedRow(static_cast<std::size_t>(physW));
    std::vector<float> tempRow(static_cast<std::size_t>(physW));
    std::vector<float> accum(static_cast<std::size_t>(physW));
    int cachedSy = -1;

    const auto filterRow = [&](int sy, float* dst) {
        const uchar* srow = srcBase + static_cast<qsizetype>(sy) * srcBpl;
        for (int dx = 0; dx < physW; ++dx) {
            const BoxSpan& sp = xData[dx];
            if (sp.first == sp.last) {
                dst[dx] = static_cast<float>(srow[sp.first]);
            } else {
                float v = sp.wFirst * static_cast<float>(srow[sp.first])
                        + sp.wLast * static_cast<float>(srow[sp.last]);
                if (sp.last > sp.first + 1) {
                    int sum = 0;
                    for (int sx = sp.first + 1; sx < sp.last; ++sx)
                        sum += srow[sx];
                    v += sp.wMid * static_cast<float>(sum);
                }
                dst[dx] = v;
            }
        }
    };

    float* cachedPtr = cachedRow.data();
    float* tempPtr = tempRow.data();
    float* accumPtr = accum.data();

    for (int dy = 0; dy < physH; ++dy) {
        const BoxSpan& ysp = ySpans[static_cast<std::size_t>(dy)];
        uchar* drow = out.scanLine(dy);

        if (ysp.first == ysp.last) {
            if (cachedSy != ysp.first) {
                filterRow(ysp.first, cachedPtr);
                cachedSy = ysp.first;
            }
            for (int dx = 0; dx < physW; ++dx)
                drow[dx] = clampByte(cachedPtr[dx]);
            continue;
        }

        const float* firstRow = nullptr;
        if (cachedSy == ysp.first) {
            firstRow = cachedPtr;
        } else {
            filterRow(ysp.first, tempPtr);
            firstRow = tempPtr;
        }
        for (int dx = 0; dx < physW; ++dx)
            accumPtr[dx] = ysp.wFirst * firstRow[dx];

        for (int sy = ysp.first + 1; sy < ysp.last; ++sy) {
            filterRow(sy, tempPtr);
            for (int dx = 0; dx < physW; ++dx)
                accumPtr[dx] += ysp.wMid * tempPtr[dx];
        }

        filterRow(ysp.last, cachedPtr);
        cachedSy = ysp.last;
        for (int dx = 0; dx < physW; ++dx)
            drow[dx] = clampByte(accumPtr[dx] + ysp.wLast * cachedPtr[dx]);
    }
    return out;
}

QImage resampleRgbaPremul(const QImage& source, int physW, int physH,
                          const std::vector<BoxSpan>& xSpans,
                          const std::vector<BoxSpan>& ySpans)
{
    const QImage premul = (source.format() == QImage::Format_ARGB32_Premultiplied)
        ? source
        : source.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    if (premul.isNull())
        return {};

    QImage out(physW, physH, QImage::Format_ARGB32_Premultiplied);
    if (out.isNull())
        return {};

    const uchar* srcBase = premul.constBits();
    const qsizetype srcBpl = premul.bytesPerLine();
    const BoxSpan* xData = xSpans.data();
    const std::size_t rowFloats = static_cast<std::size_t>(physW) * 4;

    std::vector<float> cachedRow(rowFloats);
    std::vector<float> tempRow(rowFloats);
    std::vector<float> accum(rowFloats);
    int cachedSy = -1;

    const auto filterRow = [&](int sy, float* dst) {
        const uchar* srow = srcBase + static_cast<qsizetype>(sy) * srcBpl;
        for (int dx = 0; dx < physW; ++dx) {
            const BoxSpan& sp = xData[dx];
            float* outPx = dst + static_cast<std::size_t>(dx) * 4;
            const uchar* pFirst = srow + static_cast<std::size_t>(sp.first) * 4;
            if (sp.first == sp.last) {
                outPx[0] = static_cast<float>(pFirst[0]);
                outPx[1] = static_cast<float>(pFirst[1]);
                outPx[2] = static_cast<float>(pFirst[2]);
                outPx[3] = static_cast<float>(pFirst[3]);
            } else {
                const uchar* pLast = srow + static_cast<std::size_t>(sp.last) * 4;
                float c0 = sp.wFirst * static_cast<float>(pFirst[0])
                         + sp.wLast * static_cast<float>(pLast[0]);
                float c1 = sp.wFirst * static_cast<float>(pFirst[1])
                         + sp.wLast * static_cast<float>(pLast[1]);
                float c2 = sp.wFirst * static_cast<float>(pFirst[2])
                         + sp.wLast * static_cast<float>(pLast[2]);
                float c3 = sp.wFirst * static_cast<float>(pFirst[3])
                         + sp.wLast * static_cast<float>(pLast[3]);
                if (sp.last > sp.first + 1) {
                    int s0 = 0, s1 = 0, s2 = 0, s3 = 0;
                    for (int sx = sp.first + 1; sx < sp.last; ++sx) {
                        const uchar* p = srow + static_cast<std::size_t>(sx) * 4;
                        s0 += p[0];
                        s1 += p[1];
                        s2 += p[2];
                        s3 += p[3];
                    }
                    c0 += sp.wMid * static_cast<float>(s0);
                    c1 += sp.wMid * static_cast<float>(s1);
                    c2 += sp.wMid * static_cast<float>(s2);
                    c3 += sp.wMid * static_cast<float>(s3);
                }
                outPx[0] = c0;
                outPx[1] = c1;
                outPx[2] = c2;
                outPx[3] = c3;
            }
        }
    };

    float* cachedPtr = cachedRow.data();
    float* tempPtr = tempRow.data();
    float* accumPtr = accum.data();

    for (int dy = 0; dy < physH; ++dy) {
        const BoxSpan& ysp = ySpans[static_cast<std::size_t>(dy)];
        uchar* drow = out.scanLine(dy);

        if (ysp.first == ysp.last) {
            if (cachedSy != ysp.first) {
                filterRow(ysp.first, cachedPtr);
                cachedSy = ysp.first;
            }
            for (std::size_t i = 0; i < rowFloats; ++i)
                drow[i] = clampByte(cachedPtr[i]);
            continue;
        }

        const float* firstRow = nullptr;
        if (cachedSy == ysp.first) {
            firstRow = cachedPtr;
        } else {
            filterRow(ysp.first, tempPtr);
            firstRow = tempPtr;
        }
        for (std::size_t i = 0; i < rowFloats; ++i)
            accumPtr[i] = ysp.wFirst * firstRow[i];

        for (int sy = ysp.first + 1; sy < ysp.last; ++sy) {
            filterRow(sy, tempPtr);
            for (std::size_t i = 0; i < rowFloats; ++i)
                accumPtr[i] += ysp.wMid * tempPtr[i];
        }

        filterRow(ysp.last, cachedPtr);
        cachedSy = ysp.last;
        for (std::size_t i = 0; i < rowFloats; ++i)
            drow[i] = clampByte(accumPtr[i] + ysp.wLast * cachedPtr[i]);
    }
    return out;
}

} // namespace

QImage resampleTile(const QImage& source, const QSize& contentSize,
                    const QRect& tileRect, qreal devicePixelRatio)
{
    if (source.isNull() || contentSize.isEmpty() || tileRect.isEmpty())
        return {};

    const double dpr = (std::isfinite(static_cast<double>(devicePixelRatio))
                        && devicePixelRatio > 0.0)
        ? static_cast<double>(devicePixelRatio)
        : 1.0;

    const int physW = std::max(1, static_cast<int>(std::lround(tileRect.width() * dpr)));
    const int physH = std::max(1, static_cast<int>(std::lround(tileRect.height() * dpr)));

    const double scaleX = static_cast<double>(source.width()) / static_cast<double>(contentSize.width());
    const double scaleY = static_cast<double>(source.height()) / static_cast<double>(contentSize.height());

    const double srcX0 = static_cast<double>(tileRect.x()) * scaleX;
    const double srcX1 = static_cast<double>(tileRect.x() + tileRect.width()) * scaleX;
    const double srcY0 = static_cast<double>(tileRect.y()) * scaleY;
    const double srcY1 = static_cast<double>(tileRect.y() + tileRect.height()) * scaleY;

    const double stepX = (srcX1 - srcX0) / static_cast<double>(physW);
    const double stepY = (srcY1 - srcY0) / static_cast<double>(physH);

    const std::vector<BoxSpan> xSpans = buildSpans(srcX0, stepX, physW, source.width());
    const std::vector<BoxSpan> ySpans = buildSpans(srcY0, stepY, physH, source.height());

    QImage out = (source.format() == QImage::Format_Grayscale8)
        ? resampleGray8(source, physW, physH, xSpans, ySpans)
        : resampleRgbaPremul(source, physW, physH, xSpans, ySpans);
    if (!out.isNull())
        out.setDevicePixelRatio(dpr);
    return out;
}

} // namespace previewtile
