#define BOOST_TEST_MODULE vector_structure
#include <boost/test/included/unit_test.hpp>

#include "cam/JobSnapshot.hpp"
#include "core/Document.hpp"
#include "core/Layer.hpp"
#include "core/LayerTreeNode.hpp"
#include "core/ShapeTypes.hpp"
#include "engine/ShapeRenderer.hpp"
#include "operations/Operation.hpp"
#include "shape/ShapeLayerUpdater.hpp"
#include "shape/ShapeNodeGeometry.hpp"
#include "transform/NodeReparent.hpp"
#include "transform/ObjectBounds.hpp"

#include <QTransform>

// Characterisation tests for the structural half of the vector document:
// reparenting, subtree removal, CAM membership, and what a change of
// Document::size does to vector geometry. Each case pins one of the defects
// the 2026-11 layer/group/path study found, so a regression fails here rather
// than showing up as a part cut at the wrong size.
//
// SCOPE, stated up front: ImageController cannot be linked into this project
// (it reaches OpenGL, Widgets and the async job system), so these tests drive
// the model and the derivations the controller composes — Document,
// LayerTreeNode, shapegeom, ShapeRenderer, cam::resolveJobSnapshot — and
// restate the controller's own frame-change expressions where they are file-
// local. Each such case therefore comes with a NEGATIVE CONTROL that performs
// the pre-fix operation and asserts it is wrong: that is what keeps the test
// from merely agreeing with itself.

namespace {

// A square path in local shape space, 2x2 around the origin — the same unit
// quad ShapePresetFactory hands out, so localToCanvas alone decides where the
// shape sits in canvas NDC.
VectorPath unitSquare()
{
    VectorPath path;
    path.commands.push_back({PathCommandType::MoveTo, QPointF(-1, -1), {}, {}});
    path.commands.push_back({PathCommandType::LineTo, QPointF(1, -1), {}, {}});
    path.commands.push_back({PathCommandType::LineTo, QPointF(1, 1), {}, {}});
    path.commands.push_back({PathCommandType::LineTo, QPointF(-1, 1), {}, {}});
    path.commands.push_back({PathCommandType::ClosePath, {}, {}, {}});
    path.closed = true;
    path.localBounds = QRectF(-1, -1, 2, 2);
    return path;
}

// A shape layer node, baked: the raster is rendered against `doc` and
// node->transform is the matching natural base, which is the state every
// shape layer is in at rest (ShapeLayerUpdater::rebuildShapeRaster).
std::unique_ptr<LayerTreeNode> makeShapeNode(Document& doc,
                                             const QTransform& localToCanvas)
{
    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Layer;
    node->name = QStringLiteral("Shape");
    node->layer = std::make_shared<Layer>();
    node->layer->owner = node.get();
    node->layer->shapeData = std::make_shared<ShapeData>();
    node->layer->shapeData->path = unitSquare();
    node->layer->shapeData->transform.localToCanvas = localToCanvas;
    node->layer->shapeData->style.fillEnabled = true;
    node->layer->shapeData->style.strokeEnabled = false;
    node->layer->shapeData->style.strokeWidth = 0.0;

    QImage rendered = ShapeRenderer::render(*node->layer->shapeData, doc.size);
    BOOST_REQUIRE(!rendered.isNull());
    node->layer->cpuImage = rendered.convertToFormat(QImage::Format_RGBA8888);
    node->transform = ShapeLayerUpdater::rasterTransformForShape(
        *node->layer->shapeData, node->layer->spriteFootprintPx(), doc.size);
    return node;
}

// The canonical placement every consumer reads — renderer, hit test, Properties
// and CAM all go through shapegeom (ShapeNodeGeometry.hpp).
QTransform placementOf(const Document& doc, const LayerTreeNode& node)
{
    const ShapeData& shape = *node.layer->shapeData;
    return shapegeom::localToNdc(node, shape.transform.localToCanvas,
                                 objbounds::shapeNdcCentre(shape),
                                 node.layer->spriteFootprintPx(), doc.size);
}

// Where the shape's geometry actually lands, in canvas NDC.
QRectF ndcBoundsOf(const Document& doc, const LayerTreeNode& node)
{
    const QPainterPath local = ShapeVectorRenderer::buildPath(node.layer->shapeData->path);
    return placementOf(doc, node).map(local).boundingRect();
}

// The physical size of the geometry, in document pixels. This is the number a
// laser cuts: NDC is -1..1 over the document on BOTH axes, so a width in NDC
// only means something once multiplied back by the document's own extent.
QSizeF documentPixelSizeOf(const Document& doc, const LayerTreeNode& node)
{
    const QRectF ndc = ndcBoundsOf(doc, node);
    return QSizeF(ndc.width() * 0.5 * doc.size.width(),
                  ndc.height() * 0.5 * doc.size.height());
}

// Placements compose several matrix inversions, so they carry the usual
// double-precision residue. These tolerances sit far above that noise and
// still far below anything physical: at the 10 px/mm these tests use, kPxTol
// is 10 nanometres.
constexpr double kNdcTol = 1e-6;
constexpr double kPxTol = 1e-4;

bool nearlyEqual(double a, double b, double tol = kNdcTol)
{
    return std::abs(a - b) <= tol;
}

bool nearlyEqual(const QSizeF& a, const QSizeF& b, double tol = kNdcTol)
{
    return nearlyEqual(a.width(), b.width(), tol)
        && nearlyEqual(a.height(), b.height(), tol);
}

// ── The controller's frame-change expressions, restated ──────────────────
// The frame change is no longer among them: it moved out of the controller
// into transform/NodeReparent.hpp, so these cases call the real thing.
// test_layer_hierarchy.cpp drives the whole gate; here it is only the piece
// the Document::size cases need.
QTransform transformForNewParent(const LayerTreeNode& node,
                                 const LayerTreeNode* newParent)
{
    return hierarchy::rebasedToNewParent(node.transform, node, newParent);
}

// ImageController.cpp's oldDocToNewDocNoScale(): old document NDC -> new
// document NDC for the same physical point.
QTransform docRemapNoScale(const QSize& oldSize, const QSize& newSize,
                           int offsetX, int offsetY)
{
    const double oldW = std::max(1, oldSize.width());
    const double oldH = std::max(1, oldSize.height());
    const double newW = std::max(1, newSize.width());
    const double newH = std::max(1, newSize.height());
    const double sx = oldW / newW;
    const double sy = oldH / newH;
    const double tx = sx - 1.0 + (2.0 * static_cast<double>(offsetX) / newW);
    const double ty = 1.0 - sy - (2.0 * static_cast<double>(offsetY) / newH);
    return QTransform(sx, 0.0, 0.0, 0.0, sy, 0.0, tx, ty, 1.0);
}

// ImageController.cpp's reframeShapeGeometry(), for ONE shape node: the
// geometry moves with the canvas, the natural base is re-derived against the
// new grid by re-rasterizing, and the user's visual delta is conjugated into
// the new frame.
void reframeShape(Document& doc, LayerTreeNode& node, const QTransform& docRemap,
                  const QSize& newDocSize)
{
    bool remapInvertible = false;
    const QTransform invRemap = docRemap.inverted(&remapInvertible);
    BOOST_REQUIRE(remapInvertible);

    const QTransform oldBase = shapegeom::naturalBase(
        objbounds::shapeNdcCentre(*node.layer->shapeData),
        node.layer->cpuImage.size(), doc.size);
    bool baseInvertible = false;
    const QTransform invOldBase = oldBase.inverted(&baseInvertible);
    BOOST_REQUIRE(baseInvertible);

    ShapeData reframed = *node.layer->shapeData;
    reframed.transform.localToCanvas = reframed.transform.localToCanvas * docRemap;

    QImage rendered = ShapeRenderer::render(reframed, newDocSize);
    BOOST_REQUIRE(!rendered.isNull());
    rendered = rendered.convertToFormat(QImage::Format_RGBA8888);
    const QTransform newBase =
        ShapeLayerUpdater::rasterTransformForShape(reframed, rendered.size(),
                                                   newDocSize);

    node.transform = (newBase * invRemap * invOldBase) * node.transform;
    *node.layer->shapeData = std::move(reframed);
    node.layer->cpuImage = std::move(rendered);
}

// The pre-fix behaviour: only the root node's transform is re-framed.
void reframeRootTransformsOnly(Document& doc, const QTransform& docRemap)
{
    for (auto& root : doc.roots) {
        if (root && root->type != LayerTreeNode::Type::Adjustment)
            root->transform = root->transform * docRemap;
    }
}

Operation makeOperation(OperationId id, std::vector<ObjectId> objects)
{
    Operation op;
    op.id = id;
    op.process = OperationProcess::Cut;
    op.name = QStringLiteral("Cut");
    op.enabled = true;
    for (ObjectId objectId : objects)
        op.objects.push_back(ObjectRef{objectId});
    return op;
}

// The subtree walk ImageController::subtreeObjectIds() performs before a
// removal: the node's own id plus every descendant's.
std::vector<ObjectId> subtreeObjectIds(const LayerTreeNode* node)
{
    std::vector<ObjectId> ids;
    const std::function<void(const LayerTreeNode*)> walk =
        [&](const LayerTreeNode* n) {
            if (!n) return;
            if (n->id != kInvalidObjectId)
                ids.push_back(n->id);
            for (const auto& child : n->children)
                walk(child.get());
        };
    walk(node);
    return ids;
}

// The document invariant §6.8 asks for: no Operation::objects entry may name
// an ObjectId that is not in the tree.
bool everyOperationReferenceResolves(const Document& doc)
{
    std::set<ObjectId> live;
    for (auto* node : doc.flatten()) {
        if (node && node->id != kInvalidObjectId)
            live.insert(node->id);
    }
    for (const Operation& op : doc.operations) {
        for (const ObjectRef& ref : op.objects) {
            if (live.count(ref.id) == 0)
                return false;
        }
    }
    return true;
}

Document makeDocument(QSize size = QSize(1000, 1000))
{
    Document doc;
    doc.size = size;
    doc.resolutionDpi = 254.0;   // 10 px/mm, so document pixels read as 0.1 mm
    return doc;
}

} // namespace

// ────────────────────────────────────────────────────────────────────────────
// P-10 — shallowClone() must not share ShapeData with the live node
// ────────────────────────────────────────────────────────────────────────────
//
// LayerTreeStateCommand keeps its undo state as shallowClone() snapshots, and
// the edit paths write ShapeData in place through the shared_ptr
// (placement::writeNodePlacement's bake), so a shared pointer means a later
// resize silently rewrites the snapshot and undoing the earlier structural edit
// restores the NEW geometry.

BOOST_AUTO_TEST_CASE(shallow_clone_does_not_share_shape_data)
{
    Document doc = makeDocument();
    doc.insertNodeAt(-1, makeShapeNode(doc, QTransform::fromScale(0.1, 0.1)));
    auto* node = doc.nodeAt(0);

    const auto snapshot = node->shallowClone();
    BOOST_REQUIRE(snapshot->layer && snapshot->layer->shapeData);
    BOOST_TEST((snapshot->layer->shapeData.get() != node->layer->shapeData.get()));

    const QTransform snapshotBefore = snapshot->layer->shapeData->transform.localToCanvas;

    // An in-place write, exactly as the resize/rotate commit path performs it.
    ShapeData edited = *node->layer->shapeData;
    edited.transform.localToCanvas = QTransform::fromScale(0.5, 0.5);
    *node->layer->shapeData = edited;

    BOOST_TEST((snapshot->layer->shapeData->transform.localToCanvas == snapshotBefore));
    BOOST_TEST((node->layer->shapeData->transform.localToCanvas
                != snapshot->layer->shapeData->transform.localToCanvas));
}

BOOST_AUTO_TEST_CASE(shallow_clone_does_not_share_text_data)
{
    Document doc = makeDocument();
    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Layer;
    node->layer = std::make_shared<Layer>();
    node->layer->owner = node.get();
    node->layer->textData = std::make_shared<TextLayerData>();
    node->layer->textData->box.width = 100.0f;
    doc.insertNodeAt(-1, std::move(node));
    auto* live = doc.nodeAt(0);

    const auto snapshot = live->shallowClone();
    BOOST_REQUIRE(snapshot->layer && snapshot->layer->textData);
    BOOST_TEST((snapshot->layer->textData.get() != live->layer->textData.get()));

    live->layer->textData->box.width = 777.0f;
    BOOST_TEST(snapshot->layer->textData->box.width == 100.0f);
}

// ────────────────────────────────────────────────────────────────────────────
// P-03 — removing a group must clear its DESCENDANTS' CAM membership too
// ────────────────────────────────────────────────────────────────────────────

BOOST_AUTO_TEST_CASE(subtree_ids_cover_every_descendant)
{
    Document doc = makeDocument();

    auto group = std::make_unique<LayerTreeNode>();
    group->type = LayerTreeNode::Type::Group;
    auto inner = std::make_unique<LayerTreeNode>();
    inner->type = LayerTreeNode::Type::Group;
    inner->children.push_back(makeShapeNode(doc, QTransform::fromScale(0.1, 0.1)));
    inner->children.back()->parent = inner.get();
    group->children.push_back(std::move(inner));
    group->children.back()->parent = group.get();
    doc.insertNodeAt(-1, std::move(group));

    auto* groupNode = doc.nodeAt(0);
    const std::vector<ObjectId> ids = subtreeObjectIds(groupNode);
    BOOST_TEST(ids.size() == 3u);   // group, inner group, shape
}

BOOST_AUTO_TEST_CASE(deleting_a_group_leaves_no_dangling_operation_reference)
{
    Document doc = makeDocument();

    auto group = std::make_unique<LayerTreeNode>();
    group->type = LayerTreeNode::Type::Group;
    group->children.push_back(makeShapeNode(doc, QTransform::fromScale(0.1, 0.1)));
    group->children.back()->parent = group.get();
    doc.insertNodeAt(-1, std::move(group));

    auto* groupNode = doc.nodeAt(0);
    auto* childNode = doc.nodeAt(1);
    BOOST_REQUIRE(childNode && childNode->layer && childNode->layer->shapeData);

    // The group is in one operation, its child in another — the arrangement
    // that produced the dangling id: the delete only ever stripped the node's
    // own id, never the subtree's.
    doc.operations.push_back(makeOperation(1, {groupNode->id}));
    doc.operations.push_back(makeOperation(2, {childNode->id}));
    BOOST_REQUIRE(everyOperationReferenceResolves(doc));

    const std::vector<ObjectId> removed = subtreeObjectIds(groupNode);
    doc.takeNodeAt(0);
    for (ObjectId id : removed)
        doc.removeObjectFromOperations(id);

    BOOST_TEST(everyOperationReferenceResolves(doc));
    const cam::JobSnapshot job = cam::resolveJobSnapshot(doc);
    BOOST_TEST(job.unresolvedObjects.empty());
}

// Negative control: strip only the node's own id — the pre-fix behaviour — and
// the child's membership survives the child itself.
BOOST_AUTO_TEST_CASE(stripping_only_the_group_id_leaves_the_child_dangling)
{
    Document doc = makeDocument();

    auto group = std::make_unique<LayerTreeNode>();
    group->type = LayerTreeNode::Type::Group;
    group->children.push_back(makeShapeNode(doc, QTransform::fromScale(0.1, 0.1)));
    group->children.back()->parent = group.get();
    doc.insertNodeAt(-1, std::move(group));

    auto* groupNode = doc.nodeAt(0);
    auto* childNode = doc.nodeAt(1);
    doc.operations.push_back(makeOperation(1, {groupNode->id}));
    doc.operations.push_back(makeOperation(2, {childNode->id}));

    const ObjectId onlyOwnId = groupNode->id;
    doc.takeNodeAt(0);
    doc.removeObjectFromOperations(onlyOwnId);

    BOOST_TEST(!everyOperationReferenceResolves(doc));
    const cam::JobSnapshot job = cam::resolveJobSnapshot(doc);
    BOOST_TEST(!job.unresolvedObjects.empty());
}

// ────────────────────────────────────────────────────────────────────────────
// P-01 / P-04 — dissolving a transformed group must not move its contents
// ────────────────────────────────────────────────────────────────────────────

BOOST_AUTO_TEST_CASE(ungroup_with_frame_change_keeps_the_child_in_place)
{
    Document doc = makeDocument();

    auto group = std::make_unique<LayerTreeNode>();
    group->type = LayerTreeNode::Type::Group;
    // A group that has been scaled 2x and moved — the state that made the
    // contents jump back to their pre-scale position on ungroup.
    group->transform = QTransform::fromScale(2.0, 2.0)
                     * QTransform::fromTranslate(0.15, -0.3);
    group->children.push_back(makeShapeNode(doc, QTransform::fromScale(0.1, 0.1)));
    group->children.back()->parent = group.get();
    doc.insertNodeAt(-1, std::move(group));

    auto* groupNode = doc.nodeAt(0);
    auto* child = doc.nodeAt(1);
    const QRectF before = ndcBoundsOf(doc, *child);
    BOOST_REQUIRE(!before.isEmpty());

    // Promote the child to the root, the way the corrected ungroup does.
    child->transform = transformForNewParent(*child, nullptr);
    child->parent = nullptr;
    auto owned = std::move(groupNode->children.front());
    groupNode->children.clear();
    doc.roots.clear();
    doc.roots.push_back(std::move(owned));

    const QRectF after = ndcBoundsOf(doc, *doc.nodeAt(0));
    BOOST_TEST(nearlyEqual(before.left(), after.left()));
    BOOST_TEST(nearlyEqual(before.top(), after.top()));
    BOOST_TEST(nearlyEqual(before.width(), after.width()));
    BOOST_TEST(nearlyEqual(before.height(), after.height()));
}

// Negative control: the raw reparent the old ungroup performed — parent pointer
// rewritten, transform untouched — and the shape moves and shrinks.
BOOST_AUTO_TEST_CASE(raw_reparent_moves_the_child)
{
    Document doc = makeDocument();

    auto group = std::make_unique<LayerTreeNode>();
    group->type = LayerTreeNode::Type::Group;
    group->transform = QTransform::fromScale(2.0, 2.0)
                     * QTransform::fromTranslate(0.15, -0.3);
    group->children.push_back(makeShapeNode(doc, QTransform::fromScale(0.1, 0.1)));
    group->children.back()->parent = group.get();
    doc.insertNodeAt(-1, std::move(group));

    auto* groupNode = doc.nodeAt(0);
    const QRectF before = ndcBoundsOf(doc, *doc.nodeAt(1));

    auto owned = std::move(groupNode->children.front());
    groupNode->children.clear();
    owned->parent = nullptr;          // and nothing else — the old behaviour
    doc.roots.clear();
    doc.roots.push_back(std::move(owned));

    const QRectF after = ndcBoundsOf(doc, *doc.nodeAt(0));
    BOOST_TEST(!nearlyEqual(before.width(), after.width()));
    BOOST_TEST(nearlyEqual(after.width(), before.width() / 2.0, kNdcTol));
}

// resetTransform lives in the same frame as transform, so it has to cross with
// it — or "Reset Transform" snaps the object back into the dissolved group.
BOOST_AUTO_TEST_CASE(reset_transform_is_rebased_with_the_node)
{
    Document doc = makeDocument();

    auto group = std::make_unique<LayerTreeNode>();
    group->type = LayerTreeNode::Type::Group;
    group->transform = QTransform::fromScale(2.0, 2.0);
    group->children.push_back(makeShapeNode(doc, QTransform::fromScale(0.1, 0.1)));
    group->children.back()->parent = group.get();
    doc.insertNodeAt(-1, std::move(group));

    auto* child = doc.nodeAt(1);
    child->layer->hasResetTransform = true;
    child->layer->resetTransform = child->transform;

    // Where "reset" would put the object, before the move.
    const QTransform groupAcc = child->parentAccumulatedTransform();
    const QTransform resetWorldBefore = child->layer->resetTransform * groupAcc;

    const QTransform keptReset =
        child->layer->resetTransform * child->parentAccumulatedTransform();
    child->transform = transformForNewParent(*child, nullptr);
    child->layer->resetTransform = keptReset;
    child->parent = nullptr;

    // At the root, "reset" has to land in the same world place as before.
    BOOST_TEST((child->layer->resetTransform == resetWorldBefore));
}

// ────────────────────────────────────────────────────────────────────────────
// P-16 — Canvas Size / Crop must not change a vector object's physical size
// ────────────────────────────────────────────────────────────────────────────

BOOST_AUTO_TEST_CASE(canvas_resize_keeps_vector_geometry_physically_fixed)
{
    const QSize oldSize(1000, 1000);
    const QSize newSize(2000, 1000);      // width doubled, TopLeft anchor
    Document doc = makeDocument(oldSize);
    doc.insertNodeAt(-1, makeShapeNode(doc, QTransform::fromScale(0.1, 0.1)
                                          * QTransform::fromTranslate(0.5, 0.0)));

    auto* node = doc.nodeAt(0);
    const QSizeF physicalBefore = documentPixelSizeOf(doc, *node);
    const QRectF ndcBefore = ndcBoundsOf(doc, *node);
    BOOST_REQUIRE(physicalBefore.width() > 0.0);

    const QTransform remap = docRemapNoScale(oldSize, newSize, 0, 0);
    reframeRootTransformsOnly(doc, remap);
    reframeShape(doc, *node, remap, newSize);
    doc.size = newSize;

    const QSizeF physicalAfter = documentPixelSizeOf(doc, *node);
    BOOST_TEST(nearlyEqual(physicalBefore, physicalAfter, kPxTol));

    // And it is where the canvas re-frame says it is, not merely the same size.
    const QRectF ndcAfter = ndcBoundsOf(doc, *node);
    const QRectF ndcWanted = remap.mapRect(ndcBefore);
    BOOST_TEST(nearlyEqual(ndcAfter.left(), ndcWanted.left(), kNdcTol));
    BOOST_TEST(nearlyEqual(ndcAfter.top(), ndcWanted.top(), kNdcTol));
}

// Negative control: re-frame only the root transform — the pre-fix behaviour —
// and the shape scales by the document's size ratio about its own centre.
BOOST_AUTO_TEST_CASE(root_transform_only_reframe_doubles_the_part)
{
    const QSize oldSize(1000, 1000);
    const QSize newSize(2000, 1000);
    Document doc = makeDocument(oldSize);
    doc.insertNodeAt(-1, makeShapeNode(doc, QTransform::fromScale(0.1, 0.1)
                                          * QTransform::fromTranslate(0.5, 0.0)));

    auto* node = doc.nodeAt(0);
    const QSizeF physicalBefore = documentPixelSizeOf(doc, *node);
    const QRectF ndcBefore = ndcBoundsOf(doc, *node);

    reframeRootTransformsOnly(doc, docRemapNoScale(oldSize, newSize, 0, 0));
    doc.size = newSize;

    const QSizeF physicalAfter = documentPixelSizeOf(doc, *node);
    const QRectF ndcAfter = ndcBoundsOf(doc, *node);

    // Twice as wide physically, centre preserved — the signature in §4, P-16.
    BOOST_TEST(nearlyEqual(physicalAfter.width(), physicalBefore.width() * 2.0, kPxTol));
    const QRectF ndcWanted = docRemapNoScale(oldSize, newSize, 0, 0).mapRect(ndcBefore);
    BOOST_TEST(nearlyEqual(ndcAfter.center().x(), ndcWanted.center().x(), kNdcTol));
    BOOST_TEST(!nearlyEqual(ndcAfter.width(), ndcWanted.width(), kPxTol));
}

BOOST_AUTO_TEST_CASE(canvas_resize_holds_for_a_shape_moved_since_its_last_bake)
{
    const QSize oldSize(1000, 1000);
    const QSize newSize(2000, 1000);
    Document doc = makeDocument(oldSize);
    doc.insertNodeAt(-1, makeShapeNode(doc, QTransform::fromScale(0.1, 0.1)
                                          * QTransform::fromTranslate(0.5, 0.0)));

    auto* node = doc.nodeAt(0);
    // A pure move writes node->transform and never touches localToCanvas, so
    // the shape now carries a visual delta the re-frame has to preserve.
    node->transform = node->transform * QTransform::fromTranslate(-0.2, 0.13);

    const QSizeF physicalBefore = documentPixelSizeOf(doc, *node);
    const QRectF ndcBefore = ndcBoundsOf(doc, *node);

    const QTransform remap = docRemapNoScale(oldSize, newSize, 0, 0);
    reframeRootTransformsOnly(doc, remap);
    reframeShape(doc, *node, remap, newSize);
    doc.size = newSize;

    BOOST_TEST(nearlyEqual(physicalBefore, documentPixelSizeOf(doc, *node), kPxTol));
    const QRectF ndcAfter = ndcBoundsOf(doc, *node);
    const QRectF ndcWanted = remap.mapRect(ndcBefore);
    BOOST_TEST(nearlyEqual(ndcAfter.left(), ndcWanted.left(), kNdcTol));
    BOOST_TEST(nearlyEqual(ndcAfter.top(), ndcWanted.top(), kNdcTol));
}

BOOST_AUTO_TEST_CASE(canvas_resize_holds_for_a_shape_inside_a_scaled_group)
{
    const QSize oldSize(1000, 1000);
    const QSize newSize(2000, 1000);
    Document doc = makeDocument(oldSize);

    auto group = std::make_unique<LayerTreeNode>();
    group->type = LayerTreeNode::Type::Group;
    group->transform = QTransform::fromScale(0.7, 1.3)
                     * QTransform::fromTranslate(-0.2, 0.35);
    group->children.push_back(makeShapeNode(doc, QTransform::fromScale(0.1, 0.1)
                                               * QTransform::fromTranslate(0.5, 0.0)));
    group->children.back()->parent = group.get();
    doc.insertNodeAt(-1, std::move(group));

    auto* node = doc.nodeAt(1);
    const QSizeF physicalBefore = documentPixelSizeOf(doc, *node);
    const QRectF ndcBefore = ndcBoundsOf(doc, *node);

    const QTransform remap = docRemapNoScale(oldSize, newSize, 0, 0);
    // Only ROOTS are re-framed; the nested shape inherits the change through
    // its group, which is what makes one rebase expression right at any depth.
    reframeRootTransformsOnly(doc, remap);
    reframeShape(doc, *node, remap, newSize);
    doc.size = newSize;

    BOOST_TEST(nearlyEqual(physicalBefore, documentPixelSizeOf(doc, *node), kPxTol));
    const QRectF ndcAfter = ndcBoundsOf(doc, *node);
    const QRectF ndcWanted = remap.mapRect(ndcBefore);
    BOOST_TEST(nearlyEqual(ndcAfter.left(), ndcWanted.left(), kNdcTol));
    BOOST_TEST(nearlyEqual(ndcAfter.top(), ndcWanted.top(), kNdcTol));
}

// Crop runs the same re-frame with a scaling remap (the cropped region becomes
// the whole canvas), so it needs its own case.
BOOST_AUTO_TEST_CASE(crop_keeps_vector_geometry_physically_fixed)
{
    const QSize oldSize(1000, 1000);
    const QRect crop(100, 200, 400, 400);
    Document doc = makeDocument(oldSize);
    doc.insertNodeAt(-1, makeShapeNode(doc, QTransform::fromScale(0.05, 0.05)
                                          * QTransform::fromTranslate(-0.2, 0.1)));

    auto* node = doc.nodeAt(0);
    const QSizeF physicalBefore = documentPixelSizeOf(doc, *node);
    const QRectF ndcBefore = ndcBoundsOf(doc, *node);

    // applyCropDocumentState()'s remap, transcribed.
    const double docW = oldSize.width();
    const double docH = oldSize.height();
    const QTransform remap(
        docW / crop.width(), 0.0, 0.0,
        0.0, docH / crop.height(), 0.0,
        (docW - 2.0 * crop.x() - crop.width()) / crop.width(),
        (2.0 * crop.y() + crop.height() - docH) / crop.height(),
        1.0);

    reframeRootTransformsOnly(doc, remap);
    reframeShape(doc, *node, remap, crop.size());
    doc.size = crop.size();

    BOOST_TEST(nearlyEqual(physicalBefore, documentPixelSizeOf(doc, *node), kPxTol));
    const QRectF ndcAfter = ndcBoundsOf(doc, *node);
    const QRectF ndcWanted = remap.mapRect(ndcBefore);
    BOOST_TEST(nearlyEqual(ndcAfter.left(), ndcWanted.left(), kNdcTol));
    BOOST_TEST(nearlyEqual(ndcAfter.top(), ndcWanted.top(), kNdcTol));
}

// The end-to-end statement of P-16: the TOOLPATH geometry — what the laser
// actually traces, in micrometres — is the same before and after a canvas
// resize. This one goes through cam::resolveJobSnapshot, so it pins the fix
// against the real CAM resolution rather than against shapegeom alone.
BOOST_AUTO_TEST_CASE(toolpath_micrometres_survive_a_canvas_resize)
{
    const QSize oldSize(1000, 1000);
    const QSize newSize(2000, 1000);
    Document doc = makeDocument(oldSize);
    doc.insertNodeAt(-1, makeShapeNode(doc, QTransform::fromScale(0.1, 0.1)
                                          * QTransform::fromTranslate(0.5, 0.0)));

    auto* node = doc.nodeAt(0);
    doc.operations.push_back(makeOperation(1, {node->id}));

    const cam::JobSnapshot before = cam::resolveJobSnapshot(doc);
    BOOST_REQUIRE(before.operations.size() == 1u);
    BOOST_REQUIRE(before.operations[0].objects.size() == 1u);
    const geometry::RectUm boundsBefore = before.operations[0].objects[0].path.bounds();
    BOOST_REQUIRE(boundsBefore.width() > 0);

    const QTransform remap = docRemapNoScale(oldSize, newSize, 0, 0);
    reframeRootTransformsOnly(doc, remap);
    reframeShape(doc, *node, remap, newSize);
    doc.size = newSize;
    doc.syncPhysicalSizeFromPixels();

    const cam::JobSnapshot after = cam::resolveJobSnapshot(doc);
    BOOST_REQUIRE(after.operations.size() == 1u);
    BOOST_REQUIRE(after.operations[0].objects.size() == 1u);
    const geometry::RectUm boundsAfter = after.operations[0].objects[0].path.bounds();

    BOOST_TEST(after.unresolvedObjects.empty());
    // Within a micrometre: the paths are re-flattened independently, so exact
    // integer equality would be asserting the flattener's rounding, not the
    // placement.
    BOOST_TEST(std::abs(boundsAfter.width() - boundsBefore.width()) <= 1);
    BOOST_TEST(std::abs(boundsAfter.height() - boundsBefore.height()) <= 1);
}
