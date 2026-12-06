#pragma once

#include <cstdint>

// A plain, Qt/OpenCV-free view over a grayscale pixel buffer (CAM-ARCHITECTURE.md
// §C.1: "CAM never sees QImage"). The UI/resolve boundary (cam::JobSnapshot,
// which already touches QImage) builds the owned buffer this points into;
// everything from here down (Dither, RasterScan) only ever sees this view.
namespace cam {

struct GraySource {
    const std::uint8_t* data = nullptr; // row-major, one byte per pixel, 0=black..255=white
    int stride = 0;                     // bytes per row; may exceed width for padding
    int width = 0;
    int height = 0;

    std::uint8_t at(int x, int y) const { return data[y * stride + x]; }
};

} // namespace cam
