#pragma once

#include "core/LayerTreeNode.hpp"
#include "operations/Operation.hpp"
#include "operations/OperationSemanticColors.hpp"

#include <QColor>
#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

// Which operations an OBJECT belongs to, cheap enough to ask per row and per
// frame, which objects an assignment gesture may name, plus the one definition
// of the small coloured chips that say so on screen.
//
// It lives in core/ rather than operations/ because it JOINS the two: ops_lib
// is deliberately headless and references objects by id alone, with no idea
// the layer tree (and so an object's ancestry) exists.
namespace objops {

// ── What may hold an operation ───────────────────────────────────────────
//
// An operation references PATHS, never a grouper. A Group (and a Layer
// container) is the frame the user puts AROUND artwork: it carries no geometry
// of its own, so assigning one only ever means "every path inside it" -- and
// that is what assignment writes, rather than the container's own id.
//
// Storing the container instead produces the same toolpath (resolution
// recurses into it -- cam::appendResolvedObjects) and the wrong answer
// everywhere else: selecting one of the paths showed the operation unchecked,
// because the path genuinely was not a member, and regrouping changed what the
// job contained without touching an operation.
//
// A CompoundPath group is NOT a grouper and is deliberately a target: it IS
// one path, drawn as several contour children, which CAM resolves to ONE
// merged object (LayerTreeNode::GroupRole). Expanding it into its contours
// would hatch a part's holes instead of the ring between them.
inline bool isOperationTarget(const LayerTreeNode& node)
{
    if (node.type == LayerTreeNode::Type::Group)
        return node.isCompoundPath();
    // Adjustment and Effect nodes carry a `layer` too, and no geometry any
    // operation can read -- which is why this is a test on the TYPE and not on
    // the presence of a layer.
    return node.type == LayerTreeNode::Type::Layer && node.layer != nullptr;
}

// `node` itself when it is a target, every target inside it when it is a
// container, and nothing when it is neither. Appends, so one call per selected
// node builds the whole set; nothing is collected twice within one call, and
// THE selection invariant (Document::normalizeSelection) keeps an ancestor and
// its own descendant out of the same selection.
inline void collectOperationTargets(LayerTreeNode& node,
                                    std::vector<LayerTreeNode*>& out)
{
    if (isOperationTarget(node)) {
        out.push_back(&node);
        return;
    }
    if (node.type != LayerTreeNode::Type::Group)
        return;
    for (const std::unique_ptr<LayerTreeNode>& child : node.children) {
        if (child)
            collectOperationTargets(*child, out);
    }
}

// Whether an operation target is a raster/image layer rather than vector
// artwork (Shape, Text, or CompoundPath). Every node satisfying
// isOperationTarget() is either an image target or a vector target -- never
// both and never neither.
inline bool isImageOperationTarget(const LayerTreeNode& node)
{
    return node.type == LayerTreeNode::Type::Layer
        && node.layer != nullptr
        && !node.layer->isShapeLayer()
        && !node.layer->isTextLayer();
}

// Whether an operation identity is the image-engraving pair (Engrave +
// ImageRaster). Image layers may ONLY be assigned to this pair; non-image
// (vector) layers may NEVER be assigned to ImageRaster.
inline bool isImageRasterOperation(OperationProcess process, OperationMode mode)
{
    return process == OperationProcess::Engrave
        && mode == OperationMode::ImageRaster;
}

inline bool isImageRasterOperation(const Operation& operation)
{
    return isImageRasterOperation(operation.process, operation.mode);
}

// Can `node` be assigned to an operation with `(process, mode)`?
//   - Only operation targets (isOperationTarget) may be assigned at all.
//   - An image/raster layer is compatible ONLY with Engrave / ImageRaster.
//   - A non-image target (Shape, Text, CompoundPath) is compatible ONLY with
//     non-ImageRaster operations.
inline bool isCompatibleWithOperation(const LayerTreeNode& node,
                                      OperationProcess process,
                                      OperationMode mode)
{
    if (!isOperationTarget(node))
        return false;
    if (isImageOperationTarget(node))
        return isImageRasterOperation(process, mode);
    return mode != OperationMode::ImageRaster;
}

inline bool isCompatibleWithOperation(const LayerTreeNode& node,
                                      const Operation& operation)
{
    return isCompatibleWithOperation(node, operation.process, operation.mode);
}

// Like collectOperationTargets(), but keeps only targets compatible with
// `(process, mode)`.
inline void collectCompatibleOperationTargets(LayerTreeNode& node,
                                              OperationProcess process,
                                              OperationMode mode,
                                              std::vector<LayerTreeNode*>& out)
{
    if (isOperationTarget(node)) {
        if (isCompatibleWithOperation(node, process, mode))
            out.push_back(&node);
        return;
    }
    if (node.type != LayerTreeNode::Type::Group)
        return;
    for (const std::unique_ptr<LayerTreeNode>& child : node.children) {
        if (child)
            collectCompatibleOperationTargets(*child, process, mode, out);
    }
}

inline void collectCompatibleOperationTargets(LayerTreeNode& node,
                                              const Operation& operation,
                                              std::vector<LayerTreeNode*>& out)
{
    collectCompatibleOperationTargets(node, operation.process, operation.mode, out);
}

// Mirrors every operation membership from `srcRoot`'s subtree onto the matching
// nodes of `dstRoot`'s subtree (assumed to share `srcRoot`'s topology, e.g.
// built via LayerTreeNode::clone() and given fresh object ids).
//
// `opsByObject` is the reverse index from buildObjectToOperationsIndex().
// Walking the full subtree is what makes arraying a Group (or a CompoundPath
// with per-contour operations) preserve every assignment: a Group holds no
// membership on its own id (isOperationTarget), its children do.
inline void collectMirroredMemberships(
    const LayerTreeNode& srcRoot,
    const LayerTreeNode& dstRoot,
    const std::unordered_map<ObjectId, std::vector<OperationId>>& opsByObject,
    std::unordered_map<OperationId, std::vector<ObjectRef>>& outByOperation)
{
    std::vector<std::pair<const LayerTreeNode*, const LayerTreeNode*>> stack{
        {&srcRoot, &dstRoot}};
    while (!stack.empty()) {
        const auto [srcNode, dstNode] = stack.back();
        stack.pop_back();
        if (srcNode->id != kInvalidObjectId && dstNode->id != kInvalidObjectId) {
            if (const auto it = opsByObject.find(srcNode->id); it != opsByObject.end()) {
                for (OperationId opId : it->second)
                    outByOperation[opId].push_back(ObjectRef{dstNode->id});
            }
        }
        const std::size_t n = std::min(srcNode->children.size(), dstNode->children.size());
        // Push in reverse so children are visited (and assigned) in tree order.
        for (std::size_t i = n; i-- > 0;) {
            const LayerTreeNode* srcChild = srcNode->children[i].get();
            const LayerTreeNode* dstChild = dstNode->children[i].get();
            if (srcChild && dstChild)
                stack.push_back({srcChild, dstChild});
        }
    }
}

// ── The lookup ───────────────────────────────────────────────────────────
//
// Document::operations in reverse: object -> the operations referencing it.
// Rebuilt only when the operation state moved (Document::camGeneration), and
// the ANCESTOR walk stays at query time on purpose -- regrouping an object
// changes which operations cover it without touching an operation at all.
class Index {
public:
    void sync(const std::vector<Operation>& operations, std::uint64_t camGeneration)
    {
        if (m_operations == &operations && m_camGeneration == camGeneration)
            return;
        m_operations = &operations;
        m_camGeneration = camGeneration;
        m_byObject.clear();
        for (int i = 0; i < static_cast<int>(operations.size()); ++i) {
            for (const ObjectRef& ref : operations[i].objects) {
                if (ref.id != kInvalidObjectId)
                    m_byObject[ref.id].push_back(i);
            }
        }
    }

    // Positions in Document::operations -- i.e. EXECUTION order -- of every
    // operation that BURNS `node`: its own and its ancestors'. The ancestor
    // walk is what a contour of a compound part reads (the part is the
    // assignable object, not the contour -- isOperationTarget above) and what
    // a file written before a grouper stopped being assignable still resolves
    // through, exactly as cam::appendResolvedObjects resolves it for the
    // toolpath.
    //
    // Returns a reference to reusable scratch: valid until the next call to
    // this or to operationsCovering().
    const std::vector<int>& operationsFor(const LayerTreeNode& node) const
    {
        m_scratch.clear();
        appendSelfAndAncestors(node);
        return finishScratch();
    }

    // Every operation that burns `node` OR anything inside it -- the question
    // the on-screen chips ask, which is not the one the toolpath asks. A
    // grouper holds no operation of its own (isOperationTarget): assigning one
    // writes the paths inside it, and without the descendant walk a group's
    // row and the canvas frame around it would be the two places answering
    // "nothing is assigned" about artwork that is fully assigned.
    const std::vector<int>& operationsCovering(const LayerTreeNode& node) const
    {
        m_scratch.clear();
        appendSelfAndAncestors(node);
        appendDescendants(node);
        return finishScratch();
    }

private:
    void appendDirect(const LayerTreeNode& node) const
    {
        if (node.id == kInvalidObjectId)
            return;
        auto it = m_byObject.find(node.id);
        if (it == m_byObject.end())
            return;
        m_scratch.insert(m_scratch.end(), it->second.begin(), it->second.end());
    }

    void appendSelfAndAncestors(const LayerTreeNode& node) const
    {
        for (const LayerTreeNode* n = &node; n; n = n->parent)
            appendDirect(*n);
    }

    // Depth-first over the subtree. Only a container pays for it -- a path has
    // no children to walk -- and the callers ask it per visible row and per
    // selected object, never per object in the document.
    void appendDescendants(const LayerTreeNode& node) const
    {
        for (const std::unique_ptr<LayerTreeNode>& child : node.children) {
            if (!child)
                continue;
            appendDirect(*child);
            appendDescendants(*child);
        }
    }

    const std::vector<int>& finishScratch() const
    {
        std::sort(m_scratch.begin(), m_scratch.end());
        m_scratch.erase(std::unique(m_scratch.begin(), m_scratch.end()),
                        m_scratch.end());
        return m_scratch;
    }

    const std::vector<Operation>* m_operations = nullptr;
    std::uint64_t m_camGeneration = ~0ull;
    std::unordered_map<ObjectId, std::vector<int>> m_byObject;
    mutable std::vector<int> m_scratch;
};

// ── The on-screen chips ──────────────────────────────────────────────────
//
// Shared by the canvas selection frame and the Layers rows so the two cannot
// drift. A chip is a plain fill, no border.
inline constexpr int kIndicatorSizePx = 8;
inline constexpr int kIndicatorGapPx = 3;
// Clearance from whatever the chips sit under: the Layers label, and the
// canvas transform frame -- whose corner handles overhang it by their own
// half-size, so that gap has to be the larger one.
inline constexpr int kIndicatorLabelGapPx = 5;
inline constexpr int kIndicatorFrameGapPx = 10;
inline constexpr int kIndicatorMaxCount = 8;

// Walking `operations` (rather than the positions) keeps the chips in
// execution order and makes duplicates across the ancestor chain impossible.
inline std::vector<QColor> indicatorColors(const std::vector<Operation>& operations,
                                           const std::vector<int>& positions)
{
    std::vector<QColor> colors;
    if (positions.empty())
        return colors;
    colors.reserve(std::min<std::size_t>(positions.size(), kIndicatorMaxCount));
    for (int position : positions) {
        if (static_cast<int>(colors.size()) >= kIndicatorMaxCount)
            break;
        if (position < 0 || position >= static_cast<int>(operations.size()))
            continue;
        const Operation& op = operations[position];
        colors.push_back(op.color.isValid() ? op.color
                                            : operationSemanticPalette(op.process, op.mode)[0]);
    }
    return colors;
}

inline int indicatorStripWidth(int count)
{
    return count <= 0 ? 0
                      : count * kIndicatorSizePx + (count - 1) * kIndicatorGapPx;
}

} // namespace objops
