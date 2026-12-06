#define BOOST_TEST_MODULE layer_hierarchy
#include <boost/test/included/unit_test.hpp>

#include "core/Document.hpp"
#include "core/Layer.hpp"
#include "core/LayerTreeNode.hpp"
#include "transform/NodeReparent.hpp"

#include <QTransform>

// Phase 3 of the 2026-11 layer/group/path study: hierarchy and selection.
//
// Three things are pinned here, and the first two are driven through the REAL
// implementation rather than a restatement — which is the point of the gate
// having moved out of ImageController:
//
//   1. hierarchy::reparent() — the one door a node changes parent through.
//   2. Document's selection invariant — no selected node has a selected
//      ancestor, enforced in the model instead of in each consumer.
//   3. GroupRole::Layer — a container that selection traverses rather than
//      targets. Its click rule lives in CanvasView (not linkable here, it is
//      a QOpenGLWidget), so that one case restates the rule and carries a
//      negative control that performs the pre-fix walk and asserts it is
//      wrong, following test_vector_structure.cpp's convention.

namespace {

Document makeDocument()
{
    Document doc;
    doc.size = QSize(1000, 1000);
    doc.resolutionDpi = 254.0;   // 10 px/mm, so a document pixel reads as 0.1 mm
    return doc;
}

// A plain spatial node. No pixels and no shape payload: everything reparenting
// touches is matrix state, and accumulatedTransform() is pure arithmetic over
// the parent chain, so a raster buffer would only slow the test down.
std::unique_ptr<LayerTreeNode> makeNode(const QTransform& local,
                                        const QString& name = QStringLiteral("Object"))
{
    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Layer;
    node->name = name;
    node->transform = local;
    node->layer = std::make_shared<Layer>();
    node->layer->owner = node.get();
    node->layer->resetTransform = local;
    node->layer->hasResetTransform = true;
    return node;
}

std::unique_ptr<LayerTreeNode> makeGroup(
    const QTransform& local,
    LayerTreeNode::GroupRole role = LayerTreeNode::GroupRole::Group,
    const QString& name = QStringLiteral("Group"))
{
    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Group;
    node->groupRole = role;
    node->name = name;
    node->transform = local;
    return node;
}

// Appends `child` under `parent` (nullptr = the document root) WITHOUT any
// frame change — the raw tree surgery the fixtures are built from, so a test
// that then calls reparent() is measuring reparent() and nothing else.
LayerTreeNode* adopt(Document& doc, LayerTreeNode* parent,
                     std::unique_ptr<LayerTreeNode> child)
{
    LayerTreeNode* raw = child.get();
    raw->parent = parent;
    raw->id = doc.allocateObjectId();
    (parent ? parent->children : doc.roots).push_back(std::move(child));
    return raw;
}

void requireSameTransform(const QTransform& a, const QTransform& b,
                          const char* what)
{
    constexpr double kTol = 1e-9;
    BOOST_TEST_CONTEXT(what) {
        BOOST_CHECK_SMALL(a.m11() - b.m11(), kTol);
        BOOST_CHECK_SMALL(a.m12() - b.m12(), kTol);
        BOOST_CHECK_SMALL(a.m21() - b.m21(), kTol);
        BOOST_CHECK_SMALL(a.m22() - b.m22(), kTol);
        BOOST_CHECK_SMALL(a.dx() - b.dx(), kTol);
        BOOST_CHECK_SMALL(a.dy() - b.dy(), kTol);
    }
}

std::vector<QString> namesOf(const std::vector<std::unique_ptr<LayerTreeNode>>& list)
{
    std::vector<QString> out;
    for (const auto& n : list)
        out.push_back(n ? n->name : QString());
    return out;
}

// CanvasView::resolveClickTarget, restated: the hit leaf's ancestor sitting
// directly inside the editing context, then descending past any container that
// selection traverses.
LayerTreeNode* resolveClickTarget(LayerTreeNode* leaf, LayerTreeNode* context)
{
    if (!leaf) return nullptr;
    LayerTreeNode* inside = leaf->ancestorInside(context);
    if (!inside)
        inside = leaf->rootAncestor();
    while (inside && inside != leaf && inside->isSelectionTransparent()) {
        LayerTreeNode* deeper = leaf->ancestorInside(inside);
        if (!deeper) break;
        inside = deeper;
    }
    return inside;
}

// The pre-fix walk: no notion of a traversed container.
LayerTreeNode* resolveClickTargetWithoutRoles(LayerTreeNode* leaf,
                                              LayerTreeNode* context)
{
    if (!leaf) return nullptr;
    if (LayerTreeNode* inside = leaf->ancestorInside(context))
        return inside;
    return leaf->rootAncestor();
}

} // namespace

// ────────────────────────────────────────────────────────────────────────────
// One reparent (item 16)
// ────────────────────────────────────────────────────────────────────────────

BOOST_AUTO_TEST_CASE(reparent_into_a_scaled_group_keeps_the_object_in_place)
{
    Document doc = makeDocument();
    auto* group = adopt(doc, nullptr,
                        makeGroup(QTransform::fromScale(2.0, 2.0)
                                  * QTransform::fromTranslate(0.3, -0.1)));
    auto* object = adopt(doc, nullptr,
                         makeNode(QTransform::fromTranslate(0.25, 0.5)));

    const QTransform worldBefore = object->accumulatedTransform();
    BOOST_REQUIRE(hierarchy::reparent(doc, object, group, hierarchy::kAppend));

    BOOST_CHECK(object->parent == group);
    requireSameTransform(object->accumulatedTransform(), worldBefore,
                         "world placement after entering a scaled group");
}

BOOST_AUTO_TEST_CASE(reparent_out_of_a_scaled_group_keeps_the_object_in_place)
{
    Document doc = makeDocument();
    auto* group = adopt(doc, nullptr, makeGroup(QTransform::fromScale(0.5, 3.0)));
    auto* object = adopt(doc, group, makeNode(QTransform::fromTranslate(-0.2, 0.4)));

    const QTransform worldBefore = object->accumulatedTransform();
    BOOST_REQUIRE(hierarchy::reparent(doc, object, nullptr, 0));

    BOOST_CHECK(object->parent == nullptr);
    requireSameTransform(object->accumulatedTransform(), worldBefore,
                         "world placement after leaving a scaled group");
}

BOOST_AUTO_TEST_CASE(reparent_takes_the_reset_transform_baseline_with_it)
{
    Document doc = makeDocument();
    auto* group = adopt(doc, nullptr, makeGroup(QTransform::fromScale(4.0, 4.0)));
    auto* object = adopt(doc, nullptr, makeNode(QTransform::fromTranslate(0.1, 0.1)));

    // The baseline a later "Reset Transform" would restore, in world terms.
    const QTransform resetWorldBefore =
        object->layer->resetTransform * object->parentAccumulatedTransform();

    BOOST_REQUIRE(hierarchy::reparent(doc, object, group, hierarchy::kAppend));

    const QTransform resetWorldAfter =
        object->layer->resetTransform * object->parentAccumulatedTransform();
    requireSameTransform(resetWorldAfter, resetWorldBefore,
                         "Reset Transform baseline after a reparent");

    // The negative control: had only `transform` crossed the boundary, the
    // baseline would still name the OLD frame and a reset would throw the
    // object 4x out of the group.
    const QTransform naive =
        QTransform::fromTranslate(0.1, 0.1) * object->parentAccumulatedTransform();
    BOOST_CHECK(std::abs(naive.dx() - resetWorldBefore.dx()) > 1e-6);
}

BOOST_AUTO_TEST_CASE(reparent_refuses_to_move_a_group_into_its_own_subtree)
{
    Document doc = makeDocument();
    auto* outer = adopt(doc, nullptr, makeGroup(QTransform()));
    auto* inner = adopt(doc, outer, makeGroup(QTransform()));

    BOOST_CHECK(!hierarchy::reparent(doc, outer, inner, hierarchy::kAppend));
    BOOST_CHECK(!hierarchy::reparent(doc, outer, outer, hierarchy::kAppend));
    // Nothing moved, and nothing leaked out of the document.
    BOOST_CHECK_EQUAL(doc.roots.size(), 1u);
    BOOST_CHECK(outer->parent == nullptr);
    BOOST_CHECK(inner->parent == outer);
}

BOOST_AUTO_TEST_CASE(reparent_within_a_parent_is_a_reorder)
{
    Document doc = makeDocument();
    adopt(doc, nullptr, makeNode(QTransform(), QStringLiteral("A")));
    adopt(doc, nullptr, makeNode(QTransform(), QStringLiteral("B")));
    auto* c = adopt(doc, nullptr, makeNode(QTransform(), QStringLiteral("C")));

    // `at` indexes the destination list AFTER the detach, which is what makes
    // "send to back" (index == last) expressible as the same call.
    BOOST_REQUIRE(hierarchy::reparent(doc, c, nullptr, 0));
    const std::vector<QString> expected{QStringLiteral("C"), QStringLiteral("A"),
                                        QStringLiteral("B")};
    BOOST_CHECK(namesOf(doc.roots) == expected);
    requireSameTransform(c->transform, QTransform(),
                         "a same-parent move applies no frame change");
}

BOOST_AUTO_TEST_CASE(ungroup_through_the_gate_leaves_the_children_where_they_were)
{
    Document doc = makeDocument();
    adopt(doc, nullptr, makeNode(QTransform(), QStringLiteral("Above")));
    auto* group = adopt(doc, nullptr,
                        makeGroup(QTransform::fromScale(2.0, 0.5)
                                      * QTransform::fromTranslate(0.1, 0.2),
                                  LayerTreeNode::GroupRole::Group,
                                  QStringLiteral("G")));
    auto* first = adopt(doc, group,
                        makeNode(QTransform::fromTranslate(0.3, 0.0),
                                 QStringLiteral("First")));
    auto* second = adopt(doc, group,
                         makeNode(QTransform::fromTranslate(-0.4, 0.1),
                                  QStringLiteral("Second")));
    adopt(doc, nullptr, makeNode(QTransform(), QStringLiteral("Below")));

    const QTransform firstWorld = first->accumulatedTransform();
    const QTransform secondWorld = second->accumulatedTransform();

    // Exactly what ImageController::ungroupSelectedNodes does: promote each
    // child into the group's own slot, in order, then erase the empty group.
    const int pos = hierarchy::positionInParent(doc, group);
    BOOST_REQUIRE_EQUAL(pos, 1);
    BOOST_REQUIRE(hierarchy::reparent(doc, first, nullptr, pos));
    BOOST_REQUIRE(hierarchy::reparent(doc, second, nullptr, pos + 1));
    BOOST_REQUIRE(hierarchy::detach(doc, group));

    requireSameTransform(first->accumulatedTransform(), firstWorld,
                         "first child after the group dissolved");
    requireSameTransform(second->accumulatedTransform(), secondWorld,
                         "second child after the group dissolved");

    // The promoted children take the group's place in the stack, in order —
    // the whole reason the slot is reused instead of appending.
    const std::vector<QString> expected{
        QStringLiteral("Above"), QStringLiteral("First"),
        QStringLiteral("Second"), QStringLiteral("Below")};
    BOOST_CHECK(namesOf(doc.roots) == expected);
}

// ────────────────────────────────────────────────────────────────────────────
// The selection invariant (item 17 / P-15)
// ────────────────────────────────────────────────────────────────────────────

BOOST_AUTO_TEST_CASE(selecting_a_group_and_its_child_keeps_only_the_group)
{
    Document doc = makeDocument();
    auto* group = adopt(doc, nullptr, makeGroup(QTransform()));
    adopt(doc, group, makeNode(QTransform()));
    adopt(doc, group, makeNode(QTransform()));

    // Flat order is depth-first: 0 = the group, 1 and 2 = its children.
    doc.selectedFlatIndices = {0, 1, 2};
    doc.activeFlatIndex = 2;
    doc.normalizeSelection();

    const std::set<int> expected{0};
    BOOST_CHECK(doc.selectedFlatIndices == expected);
    // The active cursor cannot be left pointing at something no longer in the
    // set: the Properties page and the layer panel both read it.
    BOOST_CHECK_EQUAL(doc.activeFlatIndex, 0);
}

BOOST_AUTO_TEST_CASE(a_range_across_a_group_collapses_to_its_roots)
{
    Document doc = makeDocument();
    adopt(doc, nullptr, makeNode(QTransform()));          // 0
    auto* group = adopt(doc, nullptr, makeGroup(QTransform()));  // 1
    adopt(doc, group, makeNode(QTransform()));            // 2
    adopt(doc, group, makeNode(QTransform()));            // 3
    adopt(doc, nullptr, makeNode(QTransform()));          // 4

    doc.selectRange(0, 4);

    const std::set<int> expected{0, 1, 4};
    BOOST_CHECK(doc.selectedFlatIndices == expected);
}

BOOST_AUTO_TEST_CASE(ctrl_clicking_a_child_of_a_selected_group_is_refused)
{
    Document doc = makeDocument();
    auto* group = adopt(doc, nullptr, makeGroup(QTransform()));
    adopt(doc, group, makeNode(QTransform()));

    doc.selectNode(0, /*addToSelection=*/false);     // the group
    doc.selectNode(1, /*addToSelection=*/true);      // its child

    const std::set<int> expected{0};
    BOOST_CHECK(doc.selectedFlatIndices == expected);
}

BOOST_AUTO_TEST_CASE(adding_a_group_drops_an_already_selected_child)
{
    Document doc = makeDocument();
    auto* group = adopt(doc, nullptr, makeGroup(QTransform()));
    adopt(doc, group, makeNode(QTransform()));

    doc.selectNode(1, /*addToSelection=*/false);     // the child first
    doc.selectNode(0, /*addToSelection=*/true);      // then the group

    // Whichever arrives last, the surviving set is the ancestor — which is
    // what makes the two halves of Inkscape's rule one pass.
    const std::set<int> expected{0};
    BOOST_CHECK(doc.selectedFlatIndices == expected);
}

BOOST_AUTO_TEST_CASE(a_sibling_selection_is_left_alone)
{
    Document doc = makeDocument();
    adopt(doc, nullptr, makeNode(QTransform()));
    adopt(doc, nullptr, makeNode(QTransform()));
    adopt(doc, nullptr, makeNode(QTransform()));

    doc.selectedFlatIndices = {0, 1, 2};
    doc.activeFlatIndex = 1;
    doc.normalizeSelection();

    const std::set<int> expected{0, 1, 2};
    BOOST_CHECK(doc.selectedFlatIndices == expected);
    BOOST_CHECK_EQUAL(doc.activeFlatIndex, 1);
}

// ────────────────────────────────────────────────────────────────────────────
// Layer containers (item 18 / §6.6)
// ────────────────────────────────────────────────────────────────────────────

BOOST_AUTO_TEST_CASE(only_a_layer_role_group_is_selection_transparent)
{
    auto plain = makeGroup(QTransform(), LayerTreeNode::GroupRole::Group);
    auto container = makeGroup(QTransform(), LayerTreeNode::GroupRole::Layer);
    auto leaf = makeNode(QTransform());

    BOOST_CHECK(!plain->isSelectionTransparent());
    BOOST_CHECK(container->isSelectionTransparent());
    BOOST_CHECK(!leaf->isSelectionTransparent());

    // Both are editing contexts a click can descend into; only the role
    // decides whether the container is ever the answer.
    BOOST_CHECK(plain->isSelectionContainer());
    BOOST_CHECK(container->isSelectionContainer());

    // Transformable in the model, never offered in the UI (§6.6).
    BOOST_CHECK(plain->canTransform());
    BOOST_CHECK(!container->canTransform());
}

BOOST_AUTO_TEST_CASE(a_click_resolves_past_a_layer_container_to_the_object)
{
    Document doc = makeDocument();
    auto* container = adopt(doc, nullptr,
                            makeGroup(QTransform(), LayerTreeNode::GroupRole::Layer,
                                      QStringLiteral("Layer 1")));
    auto* group = adopt(doc, container, makeGroup(QTransform()));
    auto* leaf = adopt(doc, group, makeNode(QTransform()));

    // At the document root, the click is answered by the outermost GROUP
    // inside the Layer — the Layer itself is traversed, not selected.
    BOOST_CHECK(resolveClickTarget(leaf, nullptr) == group);

    // The negative control: without the role, the same click selects the
    // container, so a Layer behaves as one giant object.
    BOOST_CHECK(resolveClickTargetWithoutRoles(leaf, nullptr) == container);

    // Inside that group, the click reaches the object itself — unchanged.
    BOOST_CHECK(resolveClickTarget(leaf, group) == leaf);
}

BOOST_AUTO_TEST_CASE(nested_layer_containers_are_all_traversed)
{
    Document doc = makeDocument();
    auto* outer = adopt(doc, nullptr,
                        makeGroup(QTransform(), LayerTreeNode::GroupRole::Layer));
    auto* inner = adopt(doc, outer,
                        makeGroup(QTransform(), LayerTreeNode::GroupRole::Layer));
    auto* leaf = adopt(doc, inner, makeNode(QTransform()));

    BOOST_CHECK(resolveClickTarget(leaf, nullptr) == leaf);
}

BOOST_AUTO_TEST_CASE(a_layer_container_at_the_root_is_not_exited)
{
    Document doc = makeDocument();
    auto* container = adopt(doc, nullptr,
                            makeGroup(QTransform(), LayerTreeNode::GroupRole::Layer));
    adopt(doc, container, makeNode(QTransform()));

    doc.setEditingGroup(container);
    BOOST_REQUIRE(doc.editingGroup() == container);
    // "Don't leave a layer to the root": at the root objects sit in front of
    // and behind whole layers, which is what makes it a meaningless level.
    BOOST_CHECK(!doc.exitEditingGroup());
    BOOST_CHECK(doc.editingGroup() == container);
}

BOOST_AUTO_TEST_CASE(a_plain_group_at_the_root_is_exited_to_the_root)
{
    Document doc = makeDocument();
    auto* group = adopt(doc, nullptr, makeGroup(QTransform()));
    adopt(doc, group, makeNode(QTransform()));

    doc.setEditingGroup(group);
    BOOST_CHECK(doc.exitEditingGroup());
    BOOST_CHECK(doc.editingGroup() == nullptr);
}

BOOST_AUTO_TEST_CASE(a_group_nested_in_a_layer_is_exited_to_that_layer)
{
    Document doc = makeDocument();
    auto* container = adopt(doc, nullptr,
                            makeGroup(QTransform(), LayerTreeNode::GroupRole::Layer));
    auto* group = adopt(doc, container, makeGroup(QTransform()));
    adopt(doc, group, makeNode(QTransform()));

    doc.setEditingGroup(group);
    BOOST_CHECK(doc.exitEditingGroup());
    BOOST_CHECK(doc.editingGroup() == container);
    // ...and from there, no further.
    BOOST_CHECK(!doc.exitEditingGroup());
}

BOOST_AUTO_TEST_CASE(a_layer_container_survives_a_clone)
{
    Document doc = makeDocument();
    auto* container = adopt(doc, nullptr,
                            makeGroup(QTransform(), LayerTreeNode::GroupRole::Layer));
    adopt(doc, container, makeNode(QTransform()));

    // Undo holds shallowClone() snapshots, so a role that did not survive the
    // clone would be lost by the first structural edit's undo.
    const auto shallow = container->shallowClone();
    BOOST_CHECK(shallow->groupRole == LayerTreeNode::GroupRole::Layer);
    const auto deep = container->clone();
    BOOST_CHECK(deep->groupRole == LayerTreeNode::GroupRole::Layer);
}

BOOST_AUTO_TEST_CASE(a_child_leaving_a_scaled_layer_container_stays_put)
{
    // A Layer carries no transform in practice, but nothing forbids one, and
    // the rebase must not quietly depend on it being the identity.
    Document doc = makeDocument();
    auto* container = adopt(doc, nullptr,
                            makeGroup(QTransform::fromScale(3.0, 3.0),
                                      LayerTreeNode::GroupRole::Layer));
    auto* object = adopt(doc, container,
                         makeNode(QTransform::fromTranslate(0.2, -0.3)));

    const QTransform worldBefore = object->accumulatedTransform();
    BOOST_REQUIRE(hierarchy::reparent(doc, object, nullptr, 0));
    requireSameTransform(object->accumulatedTransform(), worldBefore,
                         "world placement after leaving a scaled Layer");
}
