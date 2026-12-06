#pragma once

#include "core/ObjectId.hpp"

// A reference to a design object by stable identity, resolved through
// Document::nodeById() at use time (CAM-ARCHITECTURE.md §C.5). Never a raw
// LayerTreeNode*: Operation::objects must survive a reorder, an undo/redo
// cycle and a save/load round trip, none of which a pointer does.
struct ObjectRef {
    ObjectId id = kInvalidObjectId;
};
