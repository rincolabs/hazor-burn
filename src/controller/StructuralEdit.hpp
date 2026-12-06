#pragma once

#include "Commands.hpp"
#include "core/Document.hpp"
#include "core/LayerTreeNode.hpp"

#include <QString>

#include <algorithm>
#include <memory>
#include <set>
#include <unordered_set>
#include <vector>

// The shared scaffolding every structural edit is built from: snapshot the
// tree, let the caller mutate it through raw node pointers, recompute the
// selection from the surviving pointers, and hand back ONE command.
//
// Lived in ImageController_Vector.cpp's anonymous namespace while that file was
// the only one doing tree surgery. The Array helper
// (ImageController_Helpers.cpp) is the second, and a second copy of this is
// exactly the kind of parallel source of truth that drifts: the `finish()`
// below encodes three separate hard-won details (the keepSet instead of a
// quadratic scan, the `active` fallback order, normalizing BEFORE the command
// records the state) that a re-implementation would get subtly wrong.
namespace structedit {

using NodeList = std::vector<std::unique_ptr<LayerTreeNode>>;

// shallowClone, not clone: the snapshot is copy-on-write, so taking it does not
// copy a single layer's pixels.
inline NodeList cloneRoots(const NodeList& roots)
{
    NodeList clones;
    clones.reserve(roots.size());
    for (const auto& r : roots) {
        if (r)
            clones.push_back(r->shallowClone());
    }
    return clones;
}

inline int flatIndexOf(const Document* doc, const LayerTreeNode* target)
{
    if (!doc || !target) return -1;
    const auto flat = doc->flatten();
    for (int i = 0; i < static_cast<int>(flat.size()); ++i) {
        if (flat[i] == target) return i;
    }
    return -1;
}

// The selected nodes, topmost-first (ascending flat index) — the INPUT side of
// the same shared vocabulary: these pointers are what a caller mutates and
// then hands to finish() as `keep`.
//
// "Roots" is a statement about the selection itself rather than a filter
// applied here: Document::normalizeSelection() guarantees no selected node has
// a selected ancestor, so every member of the set already IS a root. This used
// to re-derive that rule, as did MainWindow::currentTransformTarget() — two
// copies of an invariant that belongs to the selection.
//
// `transformableOnly` leans on LayerTreeNode::canTransform(), which already
// excludes an adjustment, a Layer container (traversed by selection, never a
// target) and a position-locked node. Anything that cannot be moved cannot be
// replicated across a sheet either, so the Array helper wants exactly this.
inline std::vector<LayerTreeNode*> selectionRoots(const Document* doc,
                                                  bool transformableOnly)
{
    std::vector<LayerTreeNode*> out;
    if (!doc) return out;
    const auto flat = doc->flatten();
    for (int idx : doc->selectedFlatIndices) {
        if (idx < 0 || idx >= static_cast<int>(flat.size())) continue;
        auto* node = flat[idx];
        if (!node) continue;
        if (transformableOnly && !node->canTransform()) continue;
        out.push_back(node);
    }
    return out;
}

// Shared scaffolding for a structural edit: snapshot, mutate, reselect, push.
struct StructuralEdit {
    Document* doc = nullptr;
    NodeList beforeRoots;
    int beforeActive = -1;
    std::set<int> beforeSelected;

    explicit StructuralEdit(Document* d)
        : doc(d)
        , beforeRoots(cloneRoots(d->roots))
        , beforeActive(d->activeFlatIndex)
        , beforeSelected(d->selectedFlatIndices)
    {}

    // Reselects `keep` at their post-mutation flat indices and returns the
    // finished command, or nullptr when nothing changed.
    std::unique_ptr<Command> finish(const std::vector<LayerTreeNode*>& keep,
                                    const LayerTreeNode* makeActive,
                                    const QString& label)
    {
        std::set<int> selected;
        int active = -1;
        // A set, not a scan of `keep` per flat node: an import of a few
        // thousand paths put both counts in the thousands and this was tens of
        // millions of pointer comparisons for a selection. The order the
        // `active` fallback resolves in is preserved exactly — the FIRST kept
        // node wins unless `makeActive` itself matches, which is the condition
        // below, in the same sequence.
        const std::unordered_set<const LayerTreeNode*> keepSet(keep.begin(), keep.end());
        const auto flat = doc->flatten();
        for (int i = 0; i < static_cast<int>(flat.size()); ++i) {
            if (!keepSet.count(flat[i]))
                continue;
            selected.insert(i);
            if (flat[i] == makeActive || active < 0)
                active = i;
        }
        if (makeActive) {
            const int explicitActive = flatIndexOf(doc, makeActive);
            if (explicitActive >= 0) active = explicitActive;
        }
        if (active < 0)
            active = std::min(beforeActive, std::max(0, doc->flatCount() - 1));

        doc->activeFlatIndex = active;
        doc->selectedFlatIndices = selected;
        // `keep` is a list of node pointers the caller assembled, so nothing
        // has checked it against the hierarchy rule. Normalize BEFORE the
        // command records the state, or undo/redo would reinstate a selection
        // the invariant forbids.
        doc->normalizeSelection();
        active = doc->activeFlatIndex;
        selected = doc->selectedFlatIndices;

        return std::make_unique<LayerTreeStateCommand>(
            doc, std::move(beforeRoots), beforeActive, beforeSelected,
            cloneRoots(doc->roots), active, selected, label);
    }
};

} // namespace structedit
