#pragma once

#include "Operation.hpp"
#include <unordered_map>
#include <vector>

// Derives which operations reference each object, ON DEMAND (CAM-ARCHITECTURE.md
// §C.5) — never stored on the object itself. MeerK40t stores a back-list on
// the element and needs a tree integrity checker to keep the two directions
// in sync (§B.10); a derived index cannot desynchronize because there is
// only one direction to begin with. Cheap enough to rebuild on every call at
// CAM-planning cadence (plan/validate/compile, not per-frame); callers that
// need it in a tighter loop should cache the result keyed on camGeneration.
std::unordered_map<ObjectId, std::vector<OperationId>>
buildObjectToOperationsIndex(const std::vector<Operation>& operations);

// Every operation id referencing `object`, in Document::operations order
// (which IS execution order). Empty if the object is unreferenced.
std::vector<OperationId> operationsReferencing(
    const std::vector<Operation>& operations, ObjectId object);
