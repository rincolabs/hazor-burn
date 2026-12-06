#pragma once

#include <cstdint>
#include <vector>

// The real definition of the type forward-declared in Toolpath.hpp's
// RasterSeg (CAM-ARCHITECTURE.md §C.6/§F phase 2). An OWNED buffer of BURN
// INTENSITIES: 0 = skip, 255 = full power, and anything between is a
// modulated pixel (feat-image-raster-flow.md D3). The binary modes still
// write only 0/255, so nothing about them changed; Grayscale and Newsprint
// use the whole range, which is why one type covers both instead of a second
// one branching through RasterScan, Estimate, the overlay and every
// compiler.
//
// RasterSeg holds this by shared_ptr<const DitheredRaster> so a compiled
// job's raster data outlives the QImage/GraySource it was built from, which
// a UI edit can free or mutate the moment resolveJobSnapshot() returns.
namespace cam {

struct DitheredRaster {
    std::vector<std::uint8_t> pixels; // row-major, width*height, one burn intensity per pixel
    int width = 0;
    int height = 0;

    std::uint8_t at(int x, int y) const { return pixels[static_cast<std::size_t>(y) * width + x]; }
};

} // namespace cam
