#include "NodeReparent.hpp"

#include "core/Document.hpp"
#include "core/LayerTreeNode.hpp"

#include <algorithm>

namespace hierarchy {

using NodeList = std::vector<std::unique_ptr<LayerTreeNode>>;

QTransform rebasedToNewParent(const QTransform& local,
                              const LayerTreeNode& node,
                              const LayerTreeNode* newParent)
{
    const QTransform oldParentAcc = node.parentAccumulatedTransform();
    const QTransform newParentAcc =
        newParent ? newParent->accumulatedTransform() : QTransform();
    if (oldParentAcc == newParentAcc)
        return local;               // same frame; leave the matrix untouched
    bool invertible = false;
    const QTransform invNew = newParentAcc.inverted(&invertible);
    if (!invertible)
        return local;
    return local * oldParentAcc * invNew;
}

NodeList& siblingsOf(Document& doc, LayerTreeNode* parent)
{
    return parent ? parent->children : doc.roots;
}

int positionInParent(Document& doc, LayerTreeNode* node)
{
    if (!node) return -1;
    NodeList& sibs = siblingsOf(doc, node->parent);
    for (int i = 0; i < static_cast<int>(sibs.size()); ++i) {
        if (sibs[i].get() == node) return i;
    }
    return -1;
}

std::unique_ptr<LayerTreeNode> detach(Document& doc, LayerTreeNode* node)
{
    const int pos = positionInParent(doc, node);
    if (pos < 0) return {};
    // A Layer-type parent's children are its Single-Layer-Mode adjustments, so
    // one leaving changes what that layer composites to: its thumbnail and its
    // effected bake are now stale. Same rule as Document::takeNodeAt, stated
    // here so every detach gets it. A no-op for the ordinary case, where the
    // parent is a Group or the document root.
    if (node->parent && node->parent->type == LayerTreeNode::Type::Layer) {
        node->parent->thumbnailDirty = true;
        node->parent->invalidateEffectedBake();
    }
    NodeList& sibs = siblingsOf(doc, node->parent);
    std::unique_ptr<LayerTreeNode> owned = std::move(sibs[pos]);
    sibs.erase(sibs.begin() + pos);
    return owned;
}

bool reparent(Document& doc, LayerTreeNode* node, LayerTreeNode* newParent,
              int at)
{
    if (!node) return false;
    if (newParent == node || (newParent && newParent->isDescendantOf(node)))
        return false;

    // Both matrices are read while the node is still in its OLD frame — the
    // rebase is defined in terms of the parent chain it is about to leave, so
    // reading either after the detach would compute it against the wrong
    // ancestry (or, for a root-bound node, against no ancestry at all).
    const QTransform kept = rebasedToNewParent(node->transform, *node, newParent);
    const bool hadReset = node->layer && node->layer->hasResetTransform;
    const QTransform keptReset = hadReset
        ? rebasedToNewParent(node->layer->resetTransform, *node, newParent)
        : QTransform();

    std::unique_ptr<LayerTreeNode> owned = detach(doc, node);
    if (!owned) return false;

    owned->transform = kept;
    owned->parent = newParent;
    if (hadReset)
        owned->layer->resetTransform = keptReset;

    NodeList& dest = siblingsOf(doc, newParent);
    const int end = static_cast<int>(dest.size());
    const int clamped = (at < 0) ? end : std::clamp(at, 0, end);
    dest.insert(dest.begin() + clamped, std::move(owned));
    return true;
}

} // namespace hierarchy
