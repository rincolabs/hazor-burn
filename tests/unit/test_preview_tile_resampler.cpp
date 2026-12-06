#define BOOST_TEST_MODULE preview_tile_resampler
#include <boost/test/included/unit_test.hpp>

#include "ui/image/PreviewTileResampler.hpp"

#include <QColor>
#include <QImage>

#include <algorithm>
#include <cmath>
#include <vector>

namespace {

QImage makeCheckerboardGray8(int w, int h)
{
    QImage img(w, h, QImage::Format_Grayscale8);
    for (int y = 0; y < h; ++y) {
        uchar* row = img.scanLine(y);
        for (int x = 0; x < w; ++x)
            row[x] = ((x + y) & 1) ? 255 : 0;
    }
    return img;
}

QImage makeBayer50Gray8(int w, int h)
{
    static constexpr int kBayer8[8][8] = {
        { 0, 32,  8, 40,  2, 34, 10, 42},
        {48, 16, 56, 24, 50, 18, 58, 26},
        {12, 44,  4, 36, 14, 46,  6, 38},
        {60, 28, 52, 20, 62, 30, 54, 22},
        { 3, 35, 11, 43,  1, 33,  9, 41},
        {51, 19, 59, 27, 49, 17, 57, 25},
        {15, 47,  7, 39, 13, 45,  5, 37},
        {63, 31, 55, 23, 61, 29, 53, 21},
    };
    QImage img(w, h, QImage::Format_Grayscale8);
    for (int y = 0; y < h; ++y) {
        uchar* row = img.scanLine(y);
        for (int x = 0; x < w; ++x)
            row[x] = (128.0 > (kBayer8[y & 7][x & 7] + 0.5) * 255.0 / 64.0) ? 255 : 0;
    }
    return img;
}

struct ImageStats {
    int minVal = 255;
    int maxVal = 0;
    double mean = 0.0;
    double stddev = 0.0;
};

ImageStats grayStats(const QImage& img)
{
    ImageStats st;
    double sum = 0.0;
    double sumSq = 0.0;
    for (int y = 0; y < img.height(); ++y) {
        const uchar* row = img.constScanLine(y);
        for (int x = 0; x < img.width(); ++x) {
            const int v = row[x];
            st.minVal = std::min(st.minVal, v);
            st.maxVal = std::max(st.maxVal, v);
            sum += v;
            sumSq += static_cast<double>(v) * v;
        }
    }
    const double n = static_cast<double>(img.width()) * img.height();
    st.mean = sum / n;
    st.stddev = std::sqrt(std::max(0.0, sumSq / n - st.mean * st.mean));
    return st;
}

} // namespace

// At 100% zoom and 1x DPR the resampler must be a bit-exact copy of the
// requested tile, with zero blurring or rounding drift.
BOOST_AUTO_TEST_CASE(identity_is_bit_exact)
{
    const QImage src = makeBayer50Gray8(64, 48);
    const QRect tile(11, 7, 37, 29);
    const QImage out = previewtile::resampleTile(src, src.size(), tile, 1.0);

    BOOST_TEST(out.width() == tile.width());
    BOOST_TEST(out.height() == tile.height());
    BOOST_TEST(static_cast<int>(out.format()) == static_cast<int>(QImage::Format_Grayscale8));
    for (int y = 0; y < tile.height(); ++y) {
        for (int x = 0; x < tile.width(); ++x) {
            BOOST_TEST(out.constScanLine(y)[x]
                       == src.constScanLine(tile.y() + y)[tile.x() + x]);
        }
    }
}

// Integer magnifications (200%, 300%, 400%) must render each burn pixel as a
// solid, flat k x k block -- no smoothing across pixel interiors.
BOOST_AUTO_TEST_CASE(integer_magnification_stays_crisp)
{
    const QImage src = makeCheckerboardGray8(16, 16);
    for (int factor : {2, 3, 4}) {
        const QSize content = src.size() * factor;
        const QImage out = previewtile::resampleTile(
            src, content, QRect(QPoint(0, 0), content), 1.0);
        BOOST_TEST(out.width() == content.width());
        BOOST_TEST(out.height() == content.height());
        for (int y = 0; y < content.height(); ++y) {
            for (int x = 0; x < content.width(); ++x) {
                const uchar expected = src.constScanLine(y / factor)[x / factor];
                BOOST_TEST(out.constScanLine(y)[x] == expected);
            }
        }
    }
}

// Fractional magnification (125%, 150%) must conserve the mean tone of a
// dithered pattern instead of shifting brightness or creating uneven nearest-
// neighbour plaid stripes, while keeping pixel interiors pure 0 / 255.
BOOST_AUTO_TEST_CASE(fractional_magnification_conserves_tone_and_symmetry)
{
    const QImage src = makeCheckerboardGray8(120, 120);
    for (double zoom : {1.25, 1.5}) {
        const QSize content(qRound(src.width() * zoom), qRound(src.height() * zoom));
        const QImage out = previewtile::resampleTile(
            src, content, QRect(QPoint(0, 0), content), 1.0);
        const ImageStats st = grayStats(out);
        // True mean is 127.5; nearest-neighbour at 150% drifted to ~141.7.
        BOOST_TEST(std::abs(st.mean - 127.5) <= 1.0);
        BOOST_TEST(st.minVal == 0);
        BOOST_TEST(st.maxVal == 255);
    }

    // Specifically at 150% on a 1D alternating stripe [0, 255, 0, 255, ...],
    // every 3 output pixels must repeat [0, 128, 255] symmetrically.
    QImage stripes(20, 2, QImage::Format_Grayscale8);
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 20; ++x)
            stripes.scanLine(y)[x] = (x & 1) ? 255 : 0;
    const QSize content(30, 3);
    const QImage out = previewtile::resampleTile(
        stripes, content, QRect(QPoint(0, 0), content), 1.0);
    const uchar* row = out.constScanLine(0);
    for (int x = 0; x < 30; x += 3) {
        BOOST_TEST(row[x] == 0);
        BOOST_TEST(row[x + 1] == 128);
        BOOST_TEST(row[x + 2] == 255);
    }
}

// Between 50% and 100%, Qt::SmoothTransformation drops back to 2-tap bilinear
// interpolation and turns a flat 50% Bayer dither into 0..255 moire waves
// (stddev ~43). Exact area-box integration must conserve tone with tight
// variance across the entire minification range.
BOOST_AUTO_TEST_CASE(minification_in_half_to_one_avoids_bilinear_moire)
{
    const QImage bayer = makeBayer50Gray8(256, 256);
    for (double zoom : {0.25, 1.0 / 3.0, 0.5, 0.6, 2.0 / 3.0, 0.75}) {
        const QSize content(qRound(bayer.width() * zoom), qRound(bayer.height() * zoom));
        const QImage out = previewtile::resampleTile(
            bayer, content, QRect(QPoint(0, 0), content), 1.0);
        const ImageStats st = grayStats(out);
        BOOST_TEST(std::abs(st.mean - 127.5) <= 1.0);
        if (zoom <= 0.67) {
            // At 60% and 66.7%, exact box keeps stddev <= 11 (vs ~43 bilinear).
            BOOST_TEST(st.stddev <= 12.0);
        } else {
            BOOST_TEST(st.stddev <= 24.0);
        }
    }
}

// Panning composes a cropped tileRect inside contentSize. Every pixel of that
// sub-tile must match the corresponding pixel of a full-frame resample, so
// panning never shifts or tears the dither pattern.
BOOST_AUTO_TEST_CASE(subtile_matches_full_frame_resample)
{
    const QImage src = makeBayer50Gray8(200, 160);
    for (double zoom : {0.37, 0.6667, 1.5, 3.0}) {
        const QSize content(qRound(src.width() * zoom), qRound(src.height() * zoom));
        const QImage full = previewtile::resampleTile(
            src, content, QRect(QPoint(0, 0), content), 1.0);
        const QRect sub(content.width() / 5, content.height() / 4,
                        std::max(1, content.width() / 2),
                        std::max(1, content.height() / 2));
        const QImage tile = previewtile::resampleTile(src, content, sub, 1.0);

        BOOST_TEST(tile.width() == sub.width());
        BOOST_TEST(tile.height() == sub.height());
        for (int y = 0; y < sub.height(); ++y) {
            for (int x = 0; x < sub.width(); ++x) {
                BOOST_TEST(tile.constScanLine(y)[x]
                           == full.constScanLine(sub.y() + y)[sub.x() + x]);
            }
        }
    }
}

// On a 2x HiDPI display, 50% logical zoom is 100% physical zoom: the resampler
// must produce physical-resolution pixels matching the source 1:1 and tag the
// output with devicePixelRatio == 2.0.
BOOST_AUTO_TEST_CASE(hidpi_2x_at_half_zoom_is_physically_one_to_one)
{
    const QImage src = makeBayer50Gray8(80, 60);
    const QSize logicalContent(40, 30);
    const QRect logicalTile(5, 3, 20, 15);
    const QImage out = previewtile::resampleTile(src, logicalContent, logicalTile, 2.0);

    BOOST_TEST(out.width() == 40);
    BOOST_TEST(out.height() == 30);
    BOOST_TEST(out.devicePixelRatio() == 2.0);
    for (int y = 0; y < out.height(); ++y) {
        for (int x = 0; x < out.width(); ++x) {
            BOOST_TEST(out.constScanLine(y)[x]
                       == src.constScanLine(logicalTile.y() * 2 + y)[logicalTile.x() * 2 + x]);
        }
    }
}

// Color inputs (used by Trace Image's source view) go through the 4-channel
// premultiplied path and must agree with the Grayscale8 path on achromatic data.
BOOST_AUTO_TEST_CASE(rgba_path_matches_gray8_path)
{
    const QImage gray = makeBayer50Gray8(96, 72);
    const QImage rgb = gray.convertToFormat(QImage::Format_RGB32);
    const QSize content(64, 48); // 66.7%
    const QRect tile(8, 6, 40, 30);

    const QImage outGray = previewtile::resampleTile(gray, content, tile, 1.0);
    const QImage outRgb = previewtile::resampleTile(rgb, content, tile, 1.0);

    BOOST_TEST(outRgb.width() == outGray.width());
    BOOST_TEST(outRgb.height() == outGray.height());
    for (int y = 0; y < outGray.height(); ++y) {
        for (int x = 0; x < outGray.width(); ++x) {
            const int g = outGray.constScanLine(y)[x];
            const QRgb p = outRgb.pixel(x, y);
            BOOST_TEST(qRed(p) == g);
            BOOST_TEST(qGreen(p) == g);
            BOOST_TEST(qBlue(p) == g);
            BOOST_TEST(qAlpha(p) == 255);
        }
    }
}
