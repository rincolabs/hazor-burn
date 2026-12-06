#pragma once

#include "DitheredRaster.hpp"
#include "GraySource.hpp"
#include "operations/OperationParams.hpp"

// Error-diffusion / ordered dithering (CAM-ARCHITECTURE.md §B.6, §F phase
// 2). Ported from MeerK40t's image/dither.py, itself taken from
// hitherdither (MIT, copyright hbldh) -- see licenses/MeerK40t-MIT.txt and
// licenses/hitherdither-MIT.txt. BayerBlue is the one deliberate deviation
// from a literal port; see Dither.cpp's own comment for why.
namespace cam {

// `src` is luminance (0 = black, 255 = white, ordinary image convention).
// The output buffer is in the BURN-INTENSITY domain instead: 255 = burn
// (source was dark), 0 = skip (source was light). Folding that inversion
// in here means every caller downstream of DitheredRaster already holds
// the on/off decision directly, never a "visual appearance" byte that
// still needs RasterCut's own (255-pixel)/255 filter applied separately.
DitheredRaster ditherImage(const GraySource& src, DitherMethod method);

} // namespace cam
