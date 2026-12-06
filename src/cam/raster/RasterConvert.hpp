#pragma once

#include "DitheredRaster.hpp"
#include "GraySource.hpp"
#include "core/RasterProcessData.hpp"

// Luminance -> burn intensity, the ONE implementation (feat-image-raster-flow.md
// D2). ToolpathBuilder calls it to generate a RasterSeg and the Prepare Image
// dialog calls it to draw its preview, so what the user sees is what the
// machine burns -- a second copy in the UI would be a second answer.
//
// Threshold / Ordered / ErrorDiffusion delegate to Dither.hpp; Grayscale and
// Halftone are generated here. The pre-filters (D4) run on a working copy of
// the source first: they read a neighbourhood, which is exactly why they are
// not adjustment layers.
//
// RasterProcessData lives in core/ because LayerTreeNode owns it, but it is a
// plain POD -- no QImage crosses this boundary (GraySource.hpp's own note).
namespace cam {

DitheredRaster convertRaster(const GraySource& src, const RasterProcessData& cfg);

} // namespace cam
