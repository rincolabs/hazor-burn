#pragma once

#include <QTransform>

#include <memory>
#include <vector>

class Document;
class LayerTreeNode;

// The one gate for "this object now lives THERE".
//
// Five code paths used to move a node between containers — group, ungroup,
// move-to-group, move-out-of-group and the layer panel's drag-and-drop — and
// each of them had to remember the same two things, in the same order, before
// touching the tree:
//
//   1. a node's `transform` is LOCAL to its parent, so crossing a container
//      boundary has to absorb the frame difference or the object jumps on
//      screen (the whole point of grouping being non-destructive);
//   2. `Layer::resetTransform` is expressed in that same frame, so it travels
//      with `transform` or a later "Reset Transform" snaps the object back into
//      a container it no longer lives in.
//
// Four of the five remembered (1); three of them forgot (2). This is the
// equivalent of Inkscape's `SPItem::doWriteTransform` being the only writer of
// a transform: one entry point, so there is exactly one place the rule lives.
//
// What deliberately does NOT happen here: nothing about `Document::operations`.
// Reparenting changes neither an object's id nor its geometry, so its CAM
// membership is untouched by definition. Dissolving a container is a different
// operation — there the group's own id stops existing and its children inherit
// what it was cutting, which is the caller's `retargetOperations` call, not
// this gate's business.
namespace hierarchy {

// `at` meaning "after the last existing sibling".
constexpr int kAppend = -1;

// The frame change applied to an arbitrary LOCAL matrix of `node`:
//
//   want:  T_new * acc(newParent) == T_old * acc(oldParent)
//   so:    T_new == T_old * acc(oldParent) * acc(newParent)^-1
//
// (Qt applies left-to-right, and accumulatedTransform() is
// T_node * T_parent * T_grandparent * …, so acc(parent) is exactly the part
// the node itself contributes nothing to.) Stated separately from reparent()
// because `transform` is not the only matrix living in that frame.
QTransform rebasedToNewParent(const QTransform& local,
                              const LayerTreeNode& node,
                              const LayerTreeNode* newParent);

// The list `node` actually lives in: its parent's children, or the document
// roots for a top-level node.
std::vector<std::unique_ptr<LayerTreeNode>>& siblingsOf(Document& doc,
                                                        LayerTreeNode* parent);

// Where `node` sits in its own sibling list, or -1 when it is not there.
int positionInParent(Document& doc, LayerTreeNode* node);

// Removes `node` from the tree without destroying it. The returned node keeps
// its `parent` pointer, because every caller either reinserts it immediately
// (this is the first half of a move) or reads the old frame off it.
std::unique_ptr<LayerTreeNode> detach(Document& doc, LayerTreeNode* node);

// Moves `node` into `newParent` (nullptr = the document root) at position
// `at`, keeping the object exactly where it is on screen and keeping its
// Reset Transform baseline meaningful.
//
// `at` indexes the destination list AFTER `node` has been detached, which is
// what makes a within-parent reorder expressible as the same call: "move to
// index 3" means the same thing whether or not index 3 is currently occupied
// by the node itself.
//
// Returns false — changing nothing — when `node` is not in `doc`, or when
// `newParent` is `node` or one of its own descendants, which would cut the
// subtree out of the document and leak it.
bool reparent(Document& doc, LayerTreeNode* node, LayerTreeNode* newParent,
              int at = kAppend);

} // namespace hierarchy
