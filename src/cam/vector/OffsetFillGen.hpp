#pragma once

#include "geometry/Path.hpp"

#include <vector>

namespace cam {

// Builds concentric closed contours from the source boundary toward its
// interior. `pitchUm` is the spacing between contours and uses the same DPI
// parameter as the existing hatch fill.
std::vector<geometry::Path> generateOffsetFill(const geometry::Path& path,
                                               units::Micron pitchUm);

} // namespace cam
