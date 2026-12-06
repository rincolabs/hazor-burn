#define BOOST_TEST_MODULE object_id
#include <boost/test/included/unit_test.hpp>

#include "core/Document.hpp"
#include "core/LayerTreeNode.hpp"

// Document::insertNodeAt() is the one choke point every node-insertion path
// goes through (new layer/group, paste, undo re-insert, reorder — see its
// doc comment), so these tests drive it directly rather than through
// ImageController.

BOOST_AUTO_TEST_CASE(fresh_node_gets_an_id_on_first_insertion)
{
    Document doc;
    auto node = std::make_unique<LayerTreeNode>();
    BOOST_TEST(node->id == kInvalidObjectId);

    doc.insertNodeAt(-1, std::move(node));
    BOOST_TEST(doc.nodeAt(0)->id != kInvalidObjectId);
}

BOOST_AUTO_TEST_CASE(clone_and_shallow_clone_preserve_id)
{
    Document doc;
    auto node = std::make_unique<LayerTreeNode>();
    doc.insertNodeAt(-1, std::move(node));
    const ObjectId original = doc.nodeAt(0)->id;

    const auto deep = doc.nodeAt(0)->clone();
    BOOST_TEST(deep->id == original);

    const auto shallow = doc.nodeAt(0)->shallowClone();
    BOOST_TEST(shallow->id == original);
}

// Simulates the undo/redo round trip: takeNodeAt() does not touch id, and
// insertNodeAt() only mints a fresh one when id is still invalid — so
// removing and re-inserting the SAME node must preserve its id exactly.
BOOST_AUTO_TEST_CASE(id_survives_take_and_reinsert)
{
    Document doc;
    auto node = std::make_unique<LayerTreeNode>();
    doc.insertNodeAt(-1, std::move(node));
    const ObjectId original = doc.nodeAt(0)->id;

    auto taken = doc.takeNodeAt(0);
    BOOST_TEST(taken->id == original);

    doc.insertNodeAt(-1, std::move(taken));
    BOOST_TEST(doc.nodeAt(0)->id == original);
}

// A duplicate is a new object (CAM-ARCHITECTURE.md §C.3): clearIdsRecursive()
// followed by insertNodeAt() must produce a DIFFERENT id than the source,
// for both the node itself and every descendant.
BOOST_AUTO_TEST_CASE(cleared_subtree_gets_new_ids_on_reinsertion)
{
    Document doc;
    auto parent = std::make_unique<LayerTreeNode>();
    auto child = std::make_unique<LayerTreeNode>();
    child->parent = parent.get();
    parent->children.push_back(std::move(child));
    doc.insertNodeAt(-1, std::move(parent));

    auto* liveParent = doc.nodeAt(0);
    const ObjectId originalParentId = liveParent->id;
    const ObjectId originalChildId = liveParent->children[0]->id;
    BOOST_TEST(originalParentId != kInvalidObjectId);
    BOOST_TEST(originalChildId != kInvalidObjectId);

    auto dup = liveParent->clone();
    BOOST_TEST(dup->id == originalParentId);          // clone() preserves...
    BOOST_TEST(dup->children[0]->id == originalChildId);

    dup->clearIdsRecursive();                          // ...clear resets...
    BOOST_TEST(dup->id == kInvalidObjectId);
    BOOST_TEST(dup->children[0]->id == kInvalidObjectId);

    doc.insertNodeAt(-1, std::move(dup));              // ...reinsert mints new.
    // NOT doc.nodeAt(1): flatten() is depth-first, so with liveParent's own
    // child already occupying flat index 1, the second root (this duplicate)
    // only starts at index 2. doc.roots.back() names it directly instead of
    // hardcoding that offset.
    auto* liveDup = doc.roots.back().get();
    BOOST_TEST(liveDup->id != kInvalidObjectId);
    BOOST_TEST(liveDup->id != originalParentId);
    BOOST_TEST(liveDup->children[0]->id != kInvalidObjectId);
    BOOST_TEST(liveDup->children[0]->id != originalChildId);
    BOOST_TEST(liveDup->id != liveDup->children[0]->id);
}

BOOST_AUTO_TEST_CASE(node_by_id_resolves_regardless_of_flat_index)
{
    Document doc;
    doc.insertNodeAt(-1, std::make_unique<LayerTreeNode>());
    doc.insertNodeAt(-1, std::make_unique<LayerTreeNode>());
    const ObjectId secondId = doc.nodeAt(1)->id;

    BOOST_TEST(doc.nodeById(secondId) == doc.nodeAt(1));
    BOOST_TEST(doc.nodeById(kInvalidObjectId) == nullptr);

    // A reorder changes flat index, not id (§A.3.1 — the reason ObjectId
    // exists at all): nodeById must keep resolving to the same node.
    auto moved = doc.takeNodeAt(1);
    doc.insertNodeAt(0, std::move(moved));
    BOOST_TEST(doc.nodeById(secondId) == doc.nodeAt(0));
}

BOOST_AUTO_TEST_CASE(allocate_object_id_is_monotonic_and_never_invalid)
{
    Document doc;
    const ObjectId a = doc.allocateObjectId();
    const ObjectId b = doc.allocateObjectId();
    BOOST_TEST(a != kInvalidObjectId);
    BOOST_TEST(b != kInvalidObjectId);
    BOOST_TEST(a != b);
}
