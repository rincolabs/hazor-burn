#define BOOST_TEST_MODULE operation_targets
#include <boost/test/included/unit_test.hpp>

#include "cam/JobSnapshot.hpp"
#include "cam/ToolpathBuilder.hpp"
#include "controller/Commands.hpp"
#include "core/Document.hpp"
#include "core/Layer.hpp"
#include "core/LayerTreeNode.hpp"
#include "core/ObjectOperationIndex.hpp"
#include "core/ShapeTypes.hpp"
#include "io/ProjectFileService.hpp"
#include "smartobject/DocumentContainer.hpp"
#include "text/TextTypes.hpp"

#include <QTemporaryDir>
#include <QTransform>
#include <algorithm>
#include <string>
#include <vector>

// An operation references PATHS, never a grouper
// (objops::isOperationTarget in core/ObjectOperationIndex.hpp).
//
// A Group and a Layer container are frames the user puts AROUND artwork: they
// carry no geometry, so assigning one means "every path inside it" and that is
// what assignment writes. Storing the container instead produced the same
// toolpath -- resolution recurses into it -- and the wrong answer everywhere
// else: the paths it held reported no membership at all, so selecting one
// showed the operation unchecked, and regrouping changed what the job
// contained without touching an operation.
//
// What this file pins is the rule and the one claim it rests on:
//
//   the rule       -- what is a target and what expands into targets
//   the equivalence-- expanding a group changes not a single Toolpath segment
//   the migration  -- a file written before the rule opens under it
//
// SCOPE: ImageController is not linkable in this project (OpenGL, Widgets, the
// async job system -- see test_vector_structure.cpp's own note), so the
// expansion is driven through the shared helper the controller calls, and the
// migration through a real ProjectFileService round trip.

namespace {

// A closed square in canvas NDC, as a shape layer stores it (mirrors
// test_operation_order.cpp's addSquare). Not inserted: the caller decides
// whether it lands at the root or inside a group.
std::unique_ptr<LayerTreeNode> makeSquare(double ndcLeft, double ndcTop, double ndcSize,
                                          const QString& name)
{
    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Layer;
    node->name = name;
    node->layer = std::make_shared<Layer>();
    node->layer->owner = node.get();

    auto shapeData = std::make_shared<ShapeData>();
    VectorPath& path = shapeData->path;
    path.commands.push_back({PathCommandType::MoveTo, {0, 0}, {}, {}});
    path.commands.push_back({PathCommandType::LineTo, {1, 0}, {}, {}});
    path.commands.push_back({PathCommandType::LineTo, {1, 1}, {}, {}});
    path.commands.push_back({PathCommandType::LineTo, {0, 1}, {}, {}});
    path.commands.push_back({PathCommandType::ClosePath, {}, {}, {}});
    path.closed = true;
    shapeData->transform.localToCanvas =
        QTransform(ndcSize, 0, 0, -ndcSize, ndcLeft, ndcTop);
    node->layer->shapeData = shapeData;

    // The baked raster every shape layer carries in the app; the project
    // reader refuses a layer whose image will not decode.
    QImage image(16, 16, QImage::Format_RGBA8888);
    image.fill(Qt::transparent);
    node->layer->cpuImage = image;
    return node;
}

std::unique_ptr<LayerTreeNode> makeRasterImage(const QString& name)
{
    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Layer;
    node->name = name;
    node->layer = std::make_shared<Layer>();
    node->layer->owner = node.get();

    QImage image(16, 16, QImage::Format_RGBA8888);
    image.fill(Qt::black);
    node->layer->cpuImage = image;
    return node;
}

std::unique_ptr<LayerTreeNode> makeText(const QString& name)
{
    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Layer;
    node->name = name;
    node->layer = std::make_shared<Layer>();
    node->layer->owner = node.get();
    node->layer->textData = std::make_shared<TextLayerData>();

    QImage image(16, 16, QImage::Format_RGBA8888);
    image.fill(Qt::transparent);
    node->layer->cpuImage = image;
    return node;
}

Operation makeOperation(OperationId id, OperationProcess process, OperationMode mode,
                        const std::vector<ObjectId>& objects = {})
{
    Operation op;
    op.id = id;
    op.process = process;
    op.mode = mode;
    op.params.power01 = 0.5;
    op.params.speedMmPerSec = 20.0;
    for (ObjectId object : objects)
        op.objects.push_back(ObjectRef{object});
    return op;
}

std::unique_ptr<LayerTreeNode> makeContainer(LayerTreeNode::GroupRole role,
                                             const QString& name)
{
    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Group;
    node->groupRole = role;
    node->name = name;
    return node;
}

void adopt(LayerTreeNode& parent, std::unique_ptr<LayerTreeNode> child)
{
    child->parent = &parent;
    parent.children.push_back(std::move(child));
}

Document makeDocument()
{
    Document doc;
    doc.size = QSize(1000, 1000);
    doc.resolutionDpi = 96.0;
    return doc;
}

Operation makeCut(OperationId id, const std::vector<ObjectId>& objects)
{
    Operation op;
    op.id = id;
    op.process = OperationProcess::Cut;
    op.mode = OperationMode::Line;
    op.name = QStringLiteral("Cut");
    op.params.power01 = 0.5;
    op.params.speedMmPerSec = 20.0;
    for (ObjectId object : objects)
        op.objects.push_back(ObjectRef{object});
    return op;
}

std::vector<ObjectId> targetIdsOf(LayerTreeNode& node)
{
    std::vector<LayerTreeNode*> targets;
    objops::collectOperationTargets(node, targets);
    std::vector<ObjectId> ids;
    ids.reserve(targets.size());
    for (const LayerTreeNode* target : targets)
        ids.push_back(target->id);
    return ids;
}

std::vector<ObjectId> memberIdsOf(const Operation& op)
{
    std::vector<ObjectId> ids;
    ids.reserve(op.objects.size());
    for (const ObjectRef& ref : op.objects)
        ids.push_back(ref.id);
    return ids;
}

// Every segment of a toolpath as comparable text, including the group index:
// "not a single segment changes" is a statement about the emitted cut, and
// which group a segment belongs to decides lead-ins and ordering
// (test_compound_path.cpp's own reasoning).
std::vector<std::string> segmentsOf(const cam::Toolpath& toolpath)
{
    std::vector<std::string> out;
    for (const cam::SegmentRecord& record : toolpath.segments) {
        const auto* line = std::get_if<cam::LineSeg>(&record.geom);
        if (!line) continue;
        out.push_back("g" + std::to_string(record.groupIndex)
                      + " p" + std::to_string(record.passIndex)
                      + " (" + std::to_string(line->a.x) + "," + std::to_string(line->a.y)
                      + ")->(" + std::to_string(line->b.x) + "," + std::to_string(line->b.y) + ")");
    }
    return out;
}

std::vector<std::string> toolpathOf(const Document& doc)
{
    return segmentsOf(cam::buildToolpath(cam::resolveJobSnapshot(doc)));
}

} // namespace

// ── The rule ───────────────────────────────────────────────────────────────

BOOST_AUTO_TEST_CASE(a_path_is_a_target_and_a_grouper_is_not)
{
    Document doc = makeDocument();

    auto group = makeContainer(LayerTreeNode::GroupRole::Group, QStringLiteral("Group"));
    adopt(*group, makeSquare(-0.5, 0.5, 0.3, QStringLiteral("Square")));
    doc.insertNodeAt(-1, std::move(group));
    doc.insertNodeAt(-1, makeContainer(LayerTreeNode::GroupRole::Layer,
                                       QStringLiteral("Layer 1")));
    doc.insertNodeAt(-1, makeContainer(LayerTreeNode::GroupRole::CompoundPath,
                                       QStringLiteral("Part")));

    const std::vector<LayerTreeNode*> flat = doc.flatten();
    BOOST_REQUIRE_EQUAL(flat.size(), 4u);

    BOOST_TEST(!objops::isOperationTarget(*flat[0]));  // the Group
    BOOST_TEST(objops::isOperationTarget(*flat[1]));   // the square inside it
    BOOST_TEST(!objops::isOperationTarget(*flat[2]));  // the Layer container
    // A CompoundPath group is a PATH, drawn as several contour children: it is
    // the even-odd unit cam_lib resolves, so it stays the assignable object.
    BOOST_TEST(objops::isOperationTarget(*flat[3]));

    // An adjustment node carries a `layer` and no geometry for a laser.
    auto adjustment = std::make_unique<LayerTreeNode>();
    adjustment->type = LayerTreeNode::Type::Adjustment;
    adjustment->layer = std::make_shared<Layer>();
    BOOST_TEST(!objops::isOperationTarget(*adjustment));
}

BOOST_AUTO_TEST_CASE(a_group_resolves_to_every_path_inside_it)
{
    Document doc = makeDocument();

    auto outer = makeContainer(LayerTreeNode::GroupRole::Group, QStringLiteral("Outer"));
    adopt(*outer, makeSquare(-0.9, 0.9, 0.3, QStringLiteral("A")));
    auto inner = makeContainer(LayerTreeNode::GroupRole::Group, QStringLiteral("Inner"));
    adopt(*inner, makeSquare(-0.1, 0.1, 0.3, QStringLiteral("B")));
    adopt(*inner, makeSquare(0.5, -0.5, 0.3, QStringLiteral("C")));
    adopt(*outer, std::move(inner));
    doc.insertNodeAt(-1, std::move(outer));

    const std::vector<LayerTreeNode*> flat = doc.flatten();
    BOOST_REQUIRE_EQUAL(flat.size(), 5u);   // outer, A, inner, B, C

    // Depth-first in child order, and not one container id among them.
    BOOST_TEST(targetIdsOf(*flat[0])
               == std::vector<ObjectId>({flat[1]->id, flat[3]->id, flat[4]->id}));
    // A path stands for itself.
    BOOST_TEST(targetIdsOf(*flat[1]) == std::vector<ObjectId>({flat[1]->id}));
}

BOOST_AUTO_TEST_CASE(a_compound_part_resolves_to_itself_not_its_contours)
{
    Document doc = makeDocument();

    auto group = makeContainer(LayerTreeNode::GroupRole::Group, QStringLiteral("Group"));
    auto part = makeContainer(LayerTreeNode::GroupRole::CompoundPath, QStringLiteral("Part"));
    adopt(*part, makeSquare(-0.8, 0.8, 0.6, QStringLiteral("Outline")));
    adopt(*part, makeSquare(-0.4, 0.4, 0.2, QStringLiteral("Hole")));
    adopt(*group, std::move(part));
    doc.insertNodeAt(-1, std::move(group));

    const std::vector<LayerTreeNode*> flat = doc.flatten();
    BOOST_REQUIRE_EQUAL(flat.size(), 4u);   // group, part, outline, hole

    // The part, not its two contours -- expanding them would hatch a hole
    // instead of the ring, and kerf it from the wrong side.
    BOOST_TEST(targetIdsOf(*flat[0]) == std::vector<ObjectId>({flat[1]->id}));
    // A contour is still assignable in its own right (a hole cut at its own
    // power), which is what makes it a target when it is what was selected.
    BOOST_TEST(targetIdsOf(*flat[3]) == std::vector<ObjectId>({flat[3]->id}));
}

// ── The equivalence the rule rests on ──────────────────────────────────────

// Naming the group and naming the paths it holds are the same job. If this
// ever stops holding, expanding an assignment stops being a refactor of the
// bookkeeping and starts changing what the machine cuts.
BOOST_AUTO_TEST_CASE(expanding_a_group_does_not_change_the_toolpath)
{
    const auto build = [](bool assignTheGroup) {
        Document doc = makeDocument();
        auto group = makeContainer(LayerTreeNode::GroupRole::Group, QStringLiteral("Group"));
        adopt(*group, makeSquare(-0.9, 0.9, 0.3, QStringLiteral("A")));
        adopt(*group, makeSquare(-0.1, 0.1, 0.3, QStringLiteral("B")));
        doc.insertNodeAt(-1, std::move(group));

        const std::vector<LayerTreeNode*> flat = doc.flatten();
        doc.operations.push_back(assignTheGroup
            ? makeCut(1, {flat[0]->id})
            : makeCut(1, {flat[1]->id, flat[2]->id}));
        return toolpathOf(doc);
    };

    const std::vector<std::string> viaGroup = build(/*assignTheGroup=*/true);
    const std::vector<std::string> viaPaths = build(/*assignTheGroup=*/false);
    BOOST_REQUIRE(!viaGroup.empty());
    BOOST_TEST(viaGroup == viaPaths);
}

// ── The migration ──────────────────────────────────────────────────────────

// A .hburn written before the rule names a container; it opens naming the
// paths that container holds, so every later reader agrees with the toolpath
// about who is a member.
BOOST_AUTO_TEST_CASE(a_file_naming_a_group_opens_naming_its_paths)
{
    QTemporaryDir dir;
    BOOST_REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("grouped.hburn"));

    ObjectId groupId = kInvalidObjectId;
    std::vector<ObjectId> childIds;
    {
        Document doc = makeDocument();
        auto group = makeContainer(LayerTreeNode::GroupRole::Group, QStringLiteral("Group"));
        adopt(*group, makeSquare(-0.9, 0.9, 0.3, QStringLiteral("A")));
        adopt(*group, makeSquare(-0.1, 0.1, 0.3, QStringLiteral("B")));
        doc.insertNodeAt(-1, std::move(group));

        const std::vector<LayerTreeNode*> flat = doc.flatten();
        groupId = flat[0]->id;
        childIds = {flat[1]->id, flat[2]->id};
        // The pre-rule state, written directly: the container's own id.
        doc.operations.push_back(makeCut(1, {groupId}));

        QString error;
        BOOST_REQUIRE_MESSAGE(ProjectFileService::saveProject(doc, path, &error),
                              error.toStdString());
    }

    const ContainerLoadResult loaded = ProjectFileService::loadContainer(path);
    BOOST_REQUIRE_MESSAGE(loaded.ok, loaded.error.toStdString());
    const auto reopened = loaded.container->rootDocument();
    BOOST_REQUIRE(reopened != nullptr);
    BOOST_REQUIRE_EQUAL(reopened->operations.size(), 1u);

    const std::vector<ObjectId> members = memberIdsOf(reopened->operations.front());
    BOOST_TEST(members == childIds);
    // Said separately because it is the point: the container is gone from the
    // list, not merely joined by its children.
    BOOST_TEST(std::count(members.begin(), members.end(), groupId) == 0);
}

// A part is not a grouper: the same round trip leaves a CompoundPath group
// exactly where it was, because expanding it would change the cut.
BOOST_AUTO_TEST_CASE(a_file_naming_a_compound_part_keeps_naming_the_part)
{
    QTemporaryDir dir;
    BOOST_REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("part.hburn"));

    ObjectId partId = kInvalidObjectId;
    {
        Document doc = makeDocument();
        auto part = makeContainer(LayerTreeNode::GroupRole::CompoundPath,
                                  QStringLiteral("Part"));
        adopt(*part, makeSquare(-0.8, 0.8, 0.6, QStringLiteral("Outline")));
        adopt(*part, makeSquare(-0.4, 0.4, 0.2, QStringLiteral("Hole")));
        doc.insertNodeAt(-1, std::move(part));

        partId = doc.flatten().front()->id;
        doc.operations.push_back(makeCut(1, {partId}));

        QString error;
        BOOST_REQUIRE_MESSAGE(ProjectFileService::saveProject(doc, path, &error),
                              error.toStdString());
    }

    const ContainerLoadResult loaded = ProjectFileService::loadContainer(path);
    BOOST_REQUIRE_MESSAGE(loaded.ok, loaded.error.toStdString());
    const auto reopened = loaded.container->rootDocument();
    BOOST_REQUIRE(reopened != nullptr);
    BOOST_REQUIRE_EQUAL(reopened->operations.size(), 1u);
    BOOST_TEST(memberIdsOf(reopened->operations.front())
               == std::vector<ObjectId>({partId}));
}

// ── Layer / operation type compatibility ───────────────────────────────────

BOOST_AUTO_TEST_CASE(image_layers_only_match_engrave_image_raster_and_vectors_never_do)
{
    Document doc = makeDocument();
    doc.insertNodeAt(-1, makeSquare(-0.5, 0.5, 0.3, QStringLiteral("Shape")));
    doc.insertNodeAt(-1, makeText(QStringLiteral("Text")));
    doc.insertNodeAt(-1, makeContainer(LayerTreeNode::GroupRole::CompoundPath,
                                       QStringLiteral("Compound")));
    doc.insertNodeAt(-1, makeRasterImage(QStringLiteral("Photo")));

    const std::vector<LayerTreeNode*> flat = doc.flatten();
    BOOST_REQUIRE_EQUAL(flat.size(), 4u);
    const LayerTreeNode& shape = *flat[0];
    const LayerTreeNode& text = *flat[1];
    const LayerTreeNode& compound = *flat[2];
    const LayerTreeNode& photo = *flat[3];

    BOOST_TEST(!objops::isImageOperationTarget(shape));
    BOOST_TEST(!objops::isImageOperationTarget(text));
    BOOST_TEST(!objops::isImageOperationTarget(compound));
    BOOST_TEST(objops::isImageOperationTarget(photo));

    const std::vector<std::pair<OperationProcess, OperationMode>> vectorOps{
        {OperationProcess::Cut, OperationMode::Line},
        {OperationProcess::Score, OperationMode::Line},
        {OperationProcess::Engrave, OperationMode::Line},
        {OperationProcess::Engrave, OperationMode::Fill},
        {OperationProcess::Engrave, OperationMode::FillOffset},
        {OperationProcess::Engrave, OperationMode::Dots},
    };
    for (const auto& [process, mode] : vectorOps) {
        BOOST_TEST(objops::isCompatibleWithOperation(shape, process, mode));
        BOOST_TEST(objops::isCompatibleWithOperation(text, process, mode));
        BOOST_TEST(objops::isCompatibleWithOperation(compound, process, mode));
        BOOST_TEST(!objops::isCompatibleWithOperation(photo, process, mode));
    }

    BOOST_TEST(!objops::isCompatibleWithOperation(shape, OperationProcess::Engrave, OperationMode::ImageRaster));
    BOOST_TEST(!objops::isCompatibleWithOperation(text, OperationProcess::Engrave, OperationMode::ImageRaster));
    BOOST_TEST(!objops::isCompatibleWithOperation(compound, OperationProcess::Engrave, OperationMode::ImageRaster));
    BOOST_TEST(objops::isCompatibleWithOperation(photo, OperationProcess::Engrave, OperationMode::ImageRaster));
}

BOOST_AUTO_TEST_CASE(assign_objects_command_blocks_incompatible_layers)
{
    Document doc = makeDocument();
    doc.insertNodeAt(-1, makeSquare(-0.5, 0.5, 0.3, QStringLiteral("Shape")));
    doc.insertNodeAt(-1, makeText(QStringLiteral("Text")));
    doc.insertNodeAt(-1, makeRasterImage(QStringLiteral("Photo")));

    const std::vector<LayerTreeNode*> flat = doc.flatten();
    const ObjectId shapeId = flat[0]->id;
    const ObjectId textId = flat[1]->id;
    const ObjectId photoId = flat[2]->id;

    doc.operations.push_back(makeOperation(1, OperationProcess::Cut, OperationMode::Line));
    doc.operations.push_back(makeOperation(2, OperationProcess::Engrave, OperationMode::ImageRaster));

    // Trying to assign only an image layer to Cut must be a no-op.
    const std::uint64_t genBeforeBlocked = doc.camGeneration;
    AssignObjectsCommand assignImageToCut(
        &doc, 1, {ObjectRef{photoId}}, QStringLiteral("Assign"));
    assignImageToCut.execute();
    BOOST_TEST(doc.operations[0].objects.empty());
    BOOST_TEST(doc.camGeneration == genBeforeBlocked);

    // Trying to assign shape/text layers to ImageRaster must be a no-op.
    AssignObjectsCommand assignVectorToRaster(
        &doc, 2, {ObjectRef{shapeId}, ObjectRef{textId}}, QStringLiteral("Assign"));
    assignVectorToRaster.execute();
    BOOST_TEST(doc.operations[1].objects.empty());
    BOOST_TEST(doc.camGeneration == genBeforeBlocked);

    // Mixed batch keeps only compatible objects for each operation, and undo reverts cleanly.
    AssignObjectsCommand assignMixedToCut(
        &doc, 1, {ObjectRef{shapeId}, ObjectRef{photoId}, ObjectRef{textId}}, QStringLiteral("Assign"));
    assignMixedToCut.execute();
    BOOST_TEST(memberIdsOf(doc.operations[0]) == std::vector<ObjectId>({shapeId, textId}));
    assignMixedToCut.undo();
    BOOST_TEST(doc.operations[0].objects.empty());

    AssignObjectsCommand assignMixedToRaster(
        &doc, 2, {ObjectRef{shapeId}, ObjectRef{photoId}, ObjectRef{textId}}, QStringLiteral("Assign"));
    assignMixedToRaster.execute();
    BOOST_TEST(memberIdsOf(doc.operations[1]) == std::vector<ObjectId>({photoId}));
    assignMixedToRaster.undo();
    BOOST_TEST(doc.operations[1].objects.empty());
}

BOOST_AUTO_TEST_CASE(mixed_group_migration_keeps_only_compatible_targets)
{
    QTemporaryDir dir;
    BOOST_REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("mixed_group.hburn"));

    ObjectId shapeId = kInvalidObjectId;
    ObjectId photoId = kInvalidObjectId;
    {
        Document doc = makeDocument();
        auto group = makeContainer(LayerTreeNode::GroupRole::Group, QStringLiteral("Group"));
        adopt(*group, makeSquare(-0.5, 0.5, 0.3, QStringLiteral("Shape")));
        adopt(*group, makeRasterImage(QStringLiteral("Photo")));
        doc.insertNodeAt(-1, std::move(group));

        const std::vector<LayerTreeNode*> flat = doc.flatten();
        const ObjectId groupId = flat[0]->id;
        shapeId = flat[1]->id;
        photoId = flat[2]->id;

        doc.operations.push_back(makeOperation(1, OperationProcess::Cut, OperationMode::Line, {groupId}));
        doc.operations.push_back(makeOperation(2, OperationProcess::Engrave, OperationMode::ImageRaster, {groupId}));

        QString error;
        BOOST_REQUIRE_MESSAGE(ProjectFileService::saveProject(doc, path, &error),
                              error.toStdString());
    }

    const ContainerLoadResult loaded = ProjectFileService::loadContainer(path);
    BOOST_REQUIRE_MESSAGE(loaded.ok, loaded.error.toStdString());
    const auto reopened = loaded.container->rootDocument();
    BOOST_REQUIRE(reopened != nullptr);
    BOOST_REQUIRE_EQUAL(reopened->operations.size(), 2u);
    BOOST_TEST(memberIdsOf(reopened->operations[0]) == std::vector<ObjectId>({shapeId}));
    BOOST_TEST(memberIdsOf(reopened->operations[1]) == std::vector<ObjectId>({photoId}));
}
