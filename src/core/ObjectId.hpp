#pragma once

#include <cstdint>

// Stable identity for a LayerTreeNode (CAM-ARCHITECTURE.md §A.3.1, §C.3).
// Document addresses nodes positionally (activeFlatIndex / flat index),
// which re-targets silently on reorder — fine for a UI selection cursor, not
// safe for an Operation's object references. ObjectId is the id for
// references; flat index stays the index for the view (§C.3 point 5).
using ObjectId = std::uint64_t;
inline constexpr ObjectId kInvalidObjectId = 0;
