#pragma once

#include <QImage>
#include <QRect>
#include <QSize>
#include <QtGlobal>

namespace previewtile {

// Resample the `tileRect` region of `source` when the whole image is displayed
// at logical size `contentSize` on a surface with `devicePixelRatio` (>= 1.0).
//
// Uses an exact separable area-box filter across the entire zoom range -- the
// CPU mirror of the canvas's view-step sampler (SamplingShaderLib.hpp,
// uSharpMagnify):
//   * Minification (< 100%): exact area integration over every overlapped
//     source pixel, conserving tone and avoiding the 2-tap bilinear aliasing
//     QImage::scaled(Qt::SmoothTransformation) falls back to between 50% and
//     100% (which turns dither/halftone screens into moire waves).
//   * Identity (100% at 1x DPR): 1-tap bit-exact copy.
//   * Magnification (> 100%): sub-texel area box -- integer zooms (200%, 300%,
//     ...) stay flat crisp k x k burn pixels with zero blur, while fractional
//     zooms (150%, Fit, fractional DPR) keep pixel interiors flat and blend
//     only the single boundary pixel, avoiding the uneven-width plaid distortion
//     and brightness drift of Qt::FastTransformation.
//
// The returned QImage is sized in physical pixels (`qRound(tileRect.size() *
// dpr)`) with its devicePixelRatio set to `dpr`, so QPainter blits it 1:1 onto
// HiDPI surfaces without a second nearest-neighbour stretch.
QImage resampleTile(const QImage& source, const QSize& contentSize,
                    const QRect& tileRect, qreal devicePixelRatio = 1.0);

} // namespace previewtile
