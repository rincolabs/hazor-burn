#define BOOST_TEST_MODULE operation_order
#include <boost/test/included/unit_test.hpp>

#include "cam/JobSnapshot.hpp"
#include "cam/ToolpathBuilder.hpp"
#include "cam/planning/InnerFirst.hpp"
#include "cam/planning/TravelOptimize.hpp"
#include "controller/CommandHistory.hpp"
#include "controller/Commands.hpp"
#include "controller/backends/grbl/GrblCompiler.hpp"
#include "core/Document.hpp"
#include "core/LayerTreeNode.hpp"
#include "io/ProjectFileService.hpp"
#include "smartobject/DocumentContainer.hpp"

#include <QDir>
#include <QRegularExpression>
#include <QTemporaryDir>

#include <algorithm>
#include <cmath>
#include <vector>

// feat-operation-card-order.md: the Operation Flow's card order IS the
// execution order, from Document::operations all the way to the G-code.
// What this file pins is the SEQUENCE, in both halves of the claim:
//
//   model  — reordering, undo/redo, persistence, add/remove/disable
//   CAM    — the toolpath and the G-code follow that sequence, and stage
//            4's travel optimization may reorder WITHIN an operation but
//            never across two
//
// The CAM cases deliberately inspect the Toolpath/G-code rather than
// Document::operations: "the cards moved" and "the machine runs them in
// that order" are different claims, and only the second one matters.

namespace {

// ── Fixtures ────────────────────────────────────────────────────────────

// A closed square placed at a known spot in canvas NDC, as a shape layer
// stores it (mirrors test_toolpath.cpp's addSquareLayer, with the placement
// in localToCanvas and node->transform left at rest). `ndcLeft`/`ndcTop` are
// the square's top-left corner in NDC, where y points UP.
LayerTreeNode* addSquare(Document& doc, double ndcLeft, double ndcTop, double ndcSize)
{
    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Layer;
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

    auto* raw = node.get();
    doc.insertNodeAt(-1, std::move(node));
    return raw;
}

// The baked raster every shape layer carries in the app. Only the save/
// reopen case needs it: the project writer stores the layer's own pixels
// and the reader refuses a layer whose image will not decode.
void bakeRaster(LayerTreeNode* node)
{
    QImage image(16, 16, QImage::Format_RGBA8888);
    image.fill(Qt::transparent);
    node->layer->cpuImage = image;
}

// One operation per object, each identifiable by its own power: the power
// is what survives into the G-code as an S word, so a power sequence read
// back out of the compiled job IS the operation sequence.
OperationId addOperation(Document& doc, OperationProcess process, OperationMode mode,
                         const QString& name,
                         double power01, const std::vector<ObjectId>& objects)
{
    Operation op;
    op.id = doc.allocateOperationId();
    op.process = process;
    op.mode = mode;
    op.name = name;
    op.color = QColor(Qt::red);
    op.params.power01 = power01;
    op.params.powerMode = PowerMode::Constant;
    op.params.speedMmPerSec = 20.0;
    for (ObjectId id : objects) op.objects.push_back(ObjectRef{id});
    doc.operations.push_back(op);
    return op.id;
}

std::unique_ptr<Document> makeDocument()
{
    auto doc = std::make_unique<Document>();
    doc->size = QSize(1000, 1000);
    doc->resolutionDpi = 96.0;
    return doc;
}

// ImageController::reorderOperation() restated: the controller is not
// linkable in this project (OpenGL, Widgets, the async job system), so the
// three lines it runs -- clamp the destination, execute, push for undo --
// are reproduced here. The COMMAND itself is the real one.
void reorderOperation(Document& doc, CommandHistory& history, int fromIndex, int toIndex)
{
    if (fromIndex < 0 || fromIndex >= static_cast<int>(doc.operations.size())) return;
    const int target = std::clamp(toIndex, 0, static_cast<int>(doc.operations.size()) - 1);
    if (fromIndex == target) return;

    auto cmd = std::make_unique<ReorderOperationsCommand>(
        &doc, fromIndex, target, QStringLiteral("Reorder Operations"));
    cmd->execute();
    history.push(std::move(cmd));
}

std::vector<QString> operationNames(const Document& doc)
{
    std::vector<QString> names;
    names.reserve(doc.operations.size());
    for (const Operation& op : doc.operations) names.push_back(op.name);
    return names;
}

// ── CAM plumbing ────────────────────────────────────────────────────────

// Stages 1-4 exactly as MachineController::buildPlannedToolpath() runs
// them, including the optimization sub-steps -- a preview of some other
// ordering would be a preview of a different job, so the test has to go
// through the same stages a Burn does.
cam::Toolpath plan(const Document& doc)
{
    cam::Toolpath toolpath = cam::buildToolpath(cam::resolveJobSnapshot(doc));
    cam::computeInnerFirst(toolpath);
    cam::optimizeTravel(toolpath, geometry::PointUm{0, 0});
    return toolpath;
}

// The operations the segments visit, in order, each one collapsed to a
// single entry. Longer than the operation count means the segments of two
// operations were INTERLEAVED, which is the failure this file is about.
std::vector<OperationId> operationRuns(const cam::Toolpath& toolpath)
{
    std::vector<OperationId> runs;
    for (const cam::SegmentRecord& rec : toolpath.segments) {
        const OperationId id = toolpath.groups[rec.groupIndex].sourceOperation;
        if (runs.empty() || runs.back() != id) runs.push_back(id);
    }
    return runs;
}

// The same reading taken from the SETTINGS each segment resolves to, which
// is the half the compiler actually emits.
std::vector<double> powerRuns(const cam::Toolpath& toolpath)
{
    std::vector<double> runs;
    for (const cam::SegmentRecord& rec : toolpath.segments) {
        const double power = toolpath.settings[rec.settings.value].power01;
        if (runs.empty() || std::abs(runs.back() - power) > 1e-9) runs.push_back(power);
    }
    return runs;
}

MachineProfile testProfile()
{
    MachineProfile profile;
    profile.hardware.bed.widthUm = 300000;
    profile.hardware.bed.heightUm = 300000;
    profile.hardware.origin = machine::OriginCorner::TopLeft;
    profile.controllerSettings.maxSpindleSpeed.value = 1000.0;
    profile.controllerSettings.maxSpindleSpeed.provenance = SettingProvenance::Manual;
    return profile;
}

QByteArray compileGcode(const cam::Toolpath& toolpath)
{
    GrblCompiler compiler;
    const CompileResult result = compiler.compile(toolpath, testProfile());
    BOOST_REQUIRE(result.ok());
    QByteArray out;
    while (result.job->stream->hasNext()) out += result.job->stream->next();
    return out;
}

// Every S word in the emitted G-code, in order, collapsed the same way
// powerRuns() collapses the IR: GrblCompiler is modal and only re-emits S
// when the value changes, so this is the spindle-power sequence the machine
// is actually told to run.
std::vector<double> spindleRuns(const QByteArray& gcode)
{
    std::vector<double> runs;
    static const QRegularExpression pattern(QStringLiteral("S([0-9]+\\.?[0-9]*)"));
    auto it = pattern.globalMatch(QString::fromLatin1(gcode));
    while (it.hasNext()) {
        const double value = it.next().captured(1).toDouble();
        // S0 is the laser OFF, not a power the job asked for: GrblCompiler
        // emits one around every travel move, and a hatch travels once per
        // scan line -- so counting them would turn one Fill operation into
        // hundreds of alternating runs and bury the sequence this measures.
        if (value <= 1e-6) continue;
        if (runs.empty() || std::abs(runs.back() - value) > 1e-6) runs.push_back(value);
    }
    return runs;
}

} // namespace

// ─────────────────────────────────────────────────────────────────────────
// Model — Document::operations is the one sequence, and a reorder is a
// Command like every other destructive edit (architecture invariant 5).
// ─────────────────────────────────────────────────────────────────────────

// The destination index is where the moved card LANDS, which is what both
// the drag-and-drop drop handler and the move earlier/later actions ask
// for. The command used to swap the two indices and move in the swapped
// direction, i.e. it moved the OTHER operation -- the same result for two
// neighbours (the only caller it ever had) and wrong for every longer drag.
BOOST_AUTO_TEST_CASE(a_reorder_puts_the_operation_at_the_index_asked_for)
{
    auto doc = makeDocument();
    CommandHistory history;
    addOperation(*doc, OperationProcess::Cut, OperationMode::Line, QStringLiteral("A"), 0.1, {});
    addOperation(*doc, OperationProcess::Score, OperationMode::Line, QStringLiteral("B"), 0.2, {});
    addOperation(*doc, OperationProcess::Engrave, OperationMode::Fill, QStringLiteral("C"), 0.3, {});
    addOperation(*doc, OperationProcess::Cut, OperationMode::Line, QStringLiteral("D"), 0.4, {});

    reorderOperation(*doc, history, 0, 2);
    BOOST_TEST(operationNames(*doc)
               == std::vector<QString>({QStringLiteral("B"), QStringLiteral("C"),
                                        QStringLiteral("A"), QStringLiteral("D")}));

    reorderOperation(*doc, history, 3, 0);
    BOOST_TEST(operationNames(*doc)
               == std::vector<QString>({QStringLiteral("D"), QStringLiteral("B"),
                                        QStringLiteral("C"), QStringLiteral("A")}));
}

// One step either way, the gesture the card buttons and the context menu
// emit, still behaves as it did.
BOOST_AUTO_TEST_CASE(a_one_step_reorder_swaps_two_neighbours)
{
    auto doc = makeDocument();
    CommandHistory history;
    addOperation(*doc, OperationProcess::Cut, OperationMode::Line, QStringLiteral("A"), 0.1, {});
    addOperation(*doc, OperationProcess::Score, OperationMode::Line, QStringLiteral("B"), 0.2, {});
    addOperation(*doc, OperationProcess::Engrave, OperationMode::Fill, QStringLiteral("C"), 0.3, {});

    reorderOperation(*doc, history, 2, 1);
    BOOST_TEST(operationNames(*doc)
               == std::vector<QString>({QStringLiteral("A"), QStringLiteral("C"),
                                        QStringLiteral("B")}));
}

// Reordering moves operations, never their contents: the ids objects are
// referenced by (invariant 11) and every parameter travel with the card.
BOOST_AUTO_TEST_CASE(a_reorder_preserves_ids_links_and_parameters)
{
    auto doc = makeDocument();
    CommandHistory history;
    auto* first = addSquare(*doc, -0.9, 0.9, 0.3);
    auto* second = addSquare(*doc, 0.5, -0.5, 0.3);

    const OperationId cut = addOperation(*doc, OperationProcess::Cut, OperationMode::Line, QStringLiteral("A"), 0.1,
                                         {first->id, second->id});
    const OperationId fill = addOperation(*doc, OperationProcess::Engrave, OperationMode::Fill, QStringLiteral("B"), 0.7,
                                          {second->id});
    doc->operations[1].enabled = false;

    reorderOperation(*doc, history, 1, 0);

    BOOST_TEST(doc->operations[0].id == fill);
    BOOST_TEST(doc->operations[1].id == cut);
    BOOST_TEST(doc->operations[0].enabled == false);
    BOOST_TEST(doc->operations[0].params.power01 == 0.7);
    BOOST_TEST(doc->operations[0].objects.size() == 1u);
    BOOST_TEST(doc->operations[0].objects[0].id == second->id);
    BOOST_TEST(doc->operations[1].objects.size() == 2u);
    BOOST_TEST(doc->operations[1].objects[0].id == first->id);
    BOOST_TEST(doc->operations[1].objects[1].id == second->id);
    BOOST_TEST((doc->operations[1].process == OperationProcess::Cut));
}

// Undo of a LONG move has to put the operation back where it came from,
// not merely swap something back. Moving to->from is the exact inverse of
// moving from->to under erase-then-insert, which is what makes this hold
// for any distance.
BOOST_AUTO_TEST_CASE(undo_and_redo_restore_the_sequence)
{
    auto doc = makeDocument();
    CommandHistory history;
    for (const auto& name : {QStringLiteral("A"), QStringLiteral("B"),
                             QStringLiteral("C"), QStringLiteral("D")}) {
        addOperation(*doc, OperationProcess::Cut, OperationMode::Line, name, 0.1, {});
    }
    const std::vector<QString> original = operationNames(*doc);

    reorderOperation(*doc, history, 0, 3);
    const std::vector<QString> moved = operationNames(*doc);
    BOOST_TEST(moved == std::vector<QString>({QStringLiteral("B"), QStringLiteral("C"),
                                              QStringLiteral("D"), QStringLiteral("A")}));

    history.undo();
    BOOST_TEST(operationNames(*doc) == original);
    history.redo();
    BOOST_TEST(operationNames(*doc) == moved);

    // And a second, different move undoes back through the first.
    reorderOperation(*doc, history, 2, 0);
    BOOST_TEST(operationNames(*doc)
               == std::vector<QString>({QStringLiteral("D"), QStringLiteral("B"),
                                        QStringLiteral("C"), QStringLiteral("A")}));
    history.undo();
    BOOST_TEST(operationNames(*doc) == moved);
    history.undo();
    BOOST_TEST(operationNames(*doc) == original);
}

// §A.5.1 / invariant 4: a reorder changes no pixel, so it bumps
// camGeneration (which is what invalidates the toolpath and the CAM view)
// and never the composition generation of a document in Original mode.
BOOST_AUTO_TEST_CASE(a_reorder_bumps_the_cam_generation)
{
    auto doc = makeDocument();
    doc->displayMode = CanvasDisplayMode::Original;
    CommandHistory history;
    addOperation(*doc, OperationProcess::Cut, OperationMode::Line, QStringLiteral("A"), 0.1, {});
    addOperation(*doc, OperationProcess::Score, OperationMode::Line, QStringLiteral("B"), 0.2, {});

    const uint64_t cam = doc->camGeneration;
    const uint64_t composition = doc->compositionGeneration;
    reorderOperation(*doc, history, 0, 1);

    BOOST_TEST(doc->camGeneration > cam);
    BOOST_TEST(doc->compositionGeneration == composition);
}

// A new operation goes to the END of the sequence, which is still true
// after the user has rearranged the ones already there.
BOOST_AUTO_TEST_CASE(a_new_operation_lands_at_the_end_after_a_reorder)
{
    auto doc = makeDocument();
    CommandHistory history;
    addOperation(*doc, OperationProcess::Cut, OperationMode::Line, QStringLiteral("A"), 0.1, {});
    addOperation(*doc, OperationProcess::Score, OperationMode::Line, QStringLiteral("B"), 0.2, {});
    addOperation(*doc, OperationProcess::Engrave, OperationMode::Fill, QStringLiteral("C"), 0.3, {});

    reorderOperation(*doc, history, 2, 0);
    addOperation(*doc, OperationProcess::Cut, OperationMode::Line, QStringLiteral("D"), 0.4, {});

    BOOST_TEST(operationNames(*doc)
               == std::vector<QString>({QStringLiteral("C"), QStringLiteral("A"),
                                        QStringLiteral("B"), QStringLiteral("D")}));
}

BOOST_AUTO_TEST_CASE(removing_an_operation_leaves_the_rest_in_order)
{
    auto doc = makeDocument();
    CommandHistory history;
    addOperation(*doc, OperationProcess::Cut, OperationMode::Line, QStringLiteral("A"), 0.1, {});
    addOperation(*doc, OperationProcess::Score, OperationMode::Line, QStringLiteral("B"), 0.2, {});
    addOperation(*doc, OperationProcess::Engrave, OperationMode::Fill, QStringLiteral("C"), 0.3, {});
    addOperation(*doc, OperationProcess::Cut, OperationMode::Line, QStringLiteral("D"), 0.4, {});

    reorderOperation(*doc, history, 0, 3); // B C D A
    const Operation removed = doc->operations[1];
    doc->operations.erase(doc->operations.begin() + 1);
    auto cmd = std::make_unique<DeleteOperationCommand>(
        doc.get(), 1, removed, QStringLiteral("Delete Operation"));
    history.push(std::move(cmd));

    BOOST_TEST(operationNames(*doc)
               == std::vector<QString>({QStringLiteral("B"), QStringLiteral("D"),
                                        QStringLiteral("A")}));
    history.undo();
    BOOST_TEST(operationNames(*doc)
               == std::vector<QString>({QStringLiteral("B"), QStringLiteral("C"),
                                        QStringLiteral("D"), QStringLiteral("A")}));
}

// Disabling keeps the position; re-enabling runs it again from the same
// place. Both halves matter: a disabled card that silently moved to the end
// would change the job the moment it came back.
BOOST_AUTO_TEST_CASE(a_disabled_operation_keeps_its_position)
{
    auto doc = makeDocument();
    CommandHistory history;
    addOperation(*doc, OperationProcess::Cut, OperationMode::Line, QStringLiteral("A"), 0.1, {});
    addOperation(*doc, OperationProcess::Score, OperationMode::Line, QStringLiteral("B"), 0.2, {});
    addOperation(*doc, OperationProcess::Engrave, OperationMode::Fill, QStringLiteral("C"), 0.3, {});

    auto disable = std::make_unique<SetOperationEnabledCommand>(
        doc.get(), doc->operations[1].id, false, QStringLiteral("Toggle Operation"));
    disable->execute();
    history.push(std::move(disable));

    BOOST_TEST(operationNames(*doc)
               == std::vector<QString>({QStringLiteral("A"), QStringLiteral("B"),
                                        QStringLiteral("C")}));
    BOOST_TEST(doc->operations[1].enabled == false);

    reorderOperation(*doc, history, 0, 2); // B C A, B still disabled and still first
    BOOST_TEST(operationNames(*doc)
               == std::vector<QString>({QStringLiteral("B"), QStringLiteral("C"),
                                        QStringLiteral("A")}));
    BOOST_TEST(doc->operations[0].enabled == false);

    auto enable = std::make_unique<SetOperationEnabledCommand>(
        doc.get(), doc->operations[0].id, true, QStringLiteral("Toggle Operation"));
    enable->execute();
    BOOST_TEST(doc->operations[0].enabled == true);
    BOOST_TEST(operationNames(*doc)
               == std::vector<QString>({QStringLiteral("B"), QStringLiteral("C"),
                                        QStringLiteral("A")}));
}

// The sequence is persisted, not re-derived: a .hburn round trip has to
// bring the cards back in the order they were left in.
BOOST_AUTO_TEST_CASE(the_sequence_survives_save_and_reopen)
{
    QTemporaryDir dir;
    BOOST_REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("order.hburn"));

    std::vector<OperationId> expectedIds;
    {
        auto doc = makeDocument();
        CommandHistory history;
        auto* square = addSquare(*doc, -0.5, 0.5, 0.5);
        bakeRaster(square);
        addOperation(*doc, OperationProcess::Cut, OperationMode::Line, QStringLiteral("A"), 0.1, {square->id});
        addOperation(*doc, OperationProcess::Score, OperationMode::Line, QStringLiteral("B"), 0.2, {square->id});
        addOperation(*doc, OperationProcess::Engrave, OperationMode::Fill, QStringLiteral("C"), 0.3, {square->id});

        reorderOperation(*doc, history, 2, 0); // C A B
        doc->operations[1].enabled = false;
        for (const Operation& op : doc->operations) expectedIds.push_back(op.id);

        QString error;
        BOOST_REQUIRE(ProjectFileService::saveProject(*doc, path, &error));
    }

    const ContainerLoadResult loaded = ProjectFileService::loadContainer(path);
    BOOST_REQUIRE_MESSAGE(loaded.ok, loaded.error.toStdString());
    const auto reopened = loaded.container->rootDocument();
    BOOST_REQUIRE(reopened != nullptr);

    BOOST_TEST(reopened->operations.size() == 3u);
    BOOST_TEST(operationNames(*reopened)
               == std::vector<QString>({QStringLiteral("C"), QStringLiteral("A"),
                                        QStringLiteral("B")}));
    std::vector<OperationId> reopenedIds;
    for (const Operation& op : reopened->operations) reopenedIds.push_back(op.id);
    BOOST_TEST(reopenedIds == expectedIds);
    // The disabled card came back disabled AND in place.
    BOOST_TEST(reopened->operations[1].enabled == false);
}

// ─────────────────────────────────────────────────────────────────────────
// CAM — the sequence reaching the machine. These read the Toolpath and the
// G-code, never Document::operations.
// ─────────────────────────────────────────────────────────────────────────

// The headline claim, for three permutations of the same three
// operations: whatever the cards say, in that order, is what the toolpath
// runs -- even when it is not the recommended manufacturing order.
BOOST_AUTO_TEST_CASE(the_toolpath_follows_the_card_order_for_every_permutation)
{
    auto doc = makeDocument();
    auto* a = addSquare(*doc, -0.9, 0.9, 0.3);
    auto* b = addSquare(*doc, -0.1, 0.1, 0.3);
    auto* c = addSquare(*doc, 0.5, -0.5, 0.3);

    const OperationId fill = addOperation(*doc, OperationProcess::Engrave, OperationMode::Fill, QStringLiteral("Fill"),
                                          0.1, {a->id});
    const OperationId score = addOperation(*doc, OperationProcess::Score, OperationMode::Line, QStringLiteral("Score"),
                                           0.2, {b->id});
    const OperationId cut = addOperation(*doc, OperationProcess::Cut, OperationMode::Line, QStringLiteral("Cut"),
                                         0.3, {c->id});
    const std::vector<Operation> base = doc->operations;
    const auto byId = [&base](OperationId id) {
        return *std::find_if(base.begin(), base.end(),
                             [id](const Operation& op) { return op.id == id; });
    };

    const std::vector<std::vector<OperationId>> permutations = {
        {fill, score, cut},
        {cut, fill, score},
        {score, cut, fill},
    };
    for (const std::vector<OperationId>& sequence : permutations) {
        doc->operations.clear();
        for (OperationId id : sequence) doc->operations.push_back(byId(id));

        const cam::Toolpath toolpath = plan(*doc);
        BOOST_TEST(operationRuns(toolpath) == sequence);

        std::vector<double> expectedPowers;
        for (OperationId id : sequence) expectedPowers.push_back(byId(id).params.power01);
        BOOST_TEST(powerRuns(toolpath) == expectedPowers);

        // ...and the same sequence survives the compiler, as the S words
        // the controller is told to burn at.
        std::vector<double> expectedSpindle;
        for (double power : expectedPowers) expectedSpindle.push_back(power * 1000.0);
        BOOST_TEST(spindleRuns(compileGcode(toolpath)) == expectedSpindle);
    }
}

// The one that used to fail. optimizeTravel() sequenced every group in the
// job against every other by distance, so a Cut whose artwork happened to
// sit nearest the head jumped ahead of the Fill the user had put first --
// the card order was honoured all the way to stage 4 and then thrown away.
// Here the LAST operation's square is the one closest to the origin, and it
// still goes last.
BOOST_AUTO_TEST_CASE(travel_optimization_never_moves_geometry_across_an_operation)
{
    auto doc = makeDocument();
    auto* far = addSquare(*doc, 0.5, -0.5, 0.3);   // bottom-right, away from the head
    auto* near = addSquare(*doc, -0.95, 0.95, 0.2); // top-left, right at work (0,0)

    const OperationId first = addOperation(*doc, OperationProcess::Engrave, OperationMode::Fill,
                                           QStringLiteral("Fill"), 0.1, {far->id});
    const OperationId second = addOperation(*doc, OperationProcess::Cut, OperationMode::Line,
                                            QStringLiteral("Cut"), 0.2, {near->id});

    const cam::Toolpath toolpath = plan(*doc);
    BOOST_TEST(operationRuns(toolpath) == std::vector<OperationId>({first, second}));

    // The negative control: the SAME two squares in ONE operation do get
    // sequenced by distance, so it is the operation boundary doing the work
    // here and not an accident of how the groups were built.
    auto single = makeDocument();
    auto* singleFar = addSquare(*single, 0.5, -0.5, 0.3);
    auto* singleNear = addSquare(*single, -0.95, 0.95, 0.2);
    addOperation(*single, OperationProcess::Cut, OperationMode::Line, QStringLiteral("Both"), 0.1,
                 {singleFar->id, singleNear->id});

    const cam::Toolpath merged = plan(*single);
    BOOST_REQUIRE(!merged.segments.empty());
    const geometry::PointUm firstPoint =
        std::get<cam::LineSeg>(merged.segments.front().geom).a;
    const cam::Toolpath unsequenced =
        cam::buildToolpath(cam::resolveJobSnapshot(*single));
    const geometry::PointUm asBuilt =
        std::get<cam::LineSeg>(unsequenced.segments.front().geom).a;
    BOOST_TEST(firstPoint.x != asBuilt.x); // the near square was promoted
    (void)singleNear;
}

// A disabled card stays in the strip and is simply not executed: the
// operations around it keep both their order and their boundaries.
BOOST_AUTO_TEST_CASE(a_disabled_operation_is_skipped_without_moving_the_others)
{
    auto doc = makeDocument();
    // Laid out back to front: the LAST card's square is the one nearest the
    // head, so a sequencer that went by distance would run them backwards.
    auto* a = addSquare(*doc, 0.5, -0.5, 0.3);
    auto* b = addSquare(*doc, -0.1, 0.1, 0.3);
    auto* c = addSquare(*doc, -0.95, 0.95, 0.2);

    const OperationId first = addOperation(*doc, OperationProcess::Cut, OperationMode::Line, QStringLiteral("A"),
                                           0.1, {a->id});
    addOperation(*doc, OperationProcess::Score, OperationMode::Line, QStringLiteral("B"), 0.2, {b->id});
    const OperationId third = addOperation(*doc, OperationProcess::Engrave, OperationMode::Fill, QStringLiteral("C"),
                                           0.3, {c->id});
    doc->operations[1].enabled = false;

    const cam::Toolpath toolpath = plan(*doc);
    BOOST_TEST(operationRuns(toolpath) == std::vector<OperationId>({first, third}));

    // Re-enabled, it runs again from exactly its old place.
    doc->operations[1].enabled = true;
    const cam::Toolpath again = plan(*doc);
    BOOST_TEST(again.groups.size() == 3u);
    BOOST_TEST(operationRuns(again)
               == std::vector<OperationId>({first, doc->operations[1].id, third}));
}

// An operation that yields nothing -- no objects at all, or a reference
// that resolves to no geometry -- must not shift the ones around it.
BOOST_AUTO_TEST_CASE(an_empty_operation_does_not_disturb_the_sequence)
{
    auto doc = makeDocument();
    auto* a = addSquare(*doc, 0.5, -0.5, 0.3);
    auto* b = addSquare(*doc, -0.95, 0.95, 0.2);

    const OperationId first = addOperation(*doc, OperationProcess::Cut, OperationMode::Line, QStringLiteral("A"),
                                           0.1, {a->id});
    addOperation(*doc, OperationProcess::Score, OperationMode::Line, QStringLiteral("Empty"), 0.2, {});
    const OperationId third = addOperation(*doc, OperationProcess::Engrave, OperationMode::Fill, QStringLiteral("C"),
                                           0.3, {b->id});

    const cam::Toolpath toolpath = plan(*doc);
    BOOST_TEST(operationRuns(toolpath) == std::vector<OperationId>({first, third}));
}

// Several objects in one operation stay together inside it, and the
// operation that follows still waits its turn -- "do not interleave paths
// of different operations" is the same claim as the run count.
BOOST_AUTO_TEST_CASE(an_operation_with_several_paths_keeps_them_together)
{
    auto doc = makeDocument();
    auto* left = addSquare(*doc, -0.95, 0.95, 0.2);
    auto* right = addSquare(*doc, 0.6, -0.6, 0.2);
    auto* middle = addSquare(*doc, -0.1, 0.1, 0.2);

    // The first operation's two squares straddle the second's, so any
    // nearest-neighbour pass that ignored the boundary would slot the
    // middle square between them.
    const OperationId spread = addOperation(*doc, OperationProcess::Cut, OperationMode::Line, QStringLiteral("Spread"),
                                            0.1, {left->id, right->id});
    const OperationId single = addOperation(*doc, OperationProcess::Score, OperationMode::Line, QStringLiteral("Middle"),
                                            0.2, {middle->id});

    const cam::Toolpath toolpath = plan(*doc);
    BOOST_TEST(toolpath.groups.size() == 3u);
    BOOST_TEST(operationRuns(toolpath) == std::vector<OperationId>({spread, single}));
}

// Multiple passes are unchanged by this work; what it guarantees is that
// they stay inside the operation they belong to instead of being spread
// across the job.
BOOST_AUTO_TEST_CASE(every_pass_stays_inside_its_own_operation)
{
    auto doc = makeDocument();
    auto* a = addSquare(*doc, 0.5, -0.5, 0.3);
    auto* b = addSquare(*doc, -0.95, 0.95, 0.2);

    const OperationId first = addOperation(*doc, OperationProcess::Cut, OperationMode::Line, QStringLiteral("A"),
                                           0.1, {a->id});
    const OperationId second = addOperation(*doc, OperationProcess::Cut, OperationMode::Line, QStringLiteral("B"),
                                            0.2, {b->id});
    doc->operations[0].params.passes = 3;
    doc->operations[1].params.passes = 2;

    const cam::Toolpath toolpath = plan(*doc);
    BOOST_TEST(operationRuns(toolpath) == std::vector<OperationId>({first, second}));
    BOOST_TEST(toolpath.segments.size() == (3u + 2u) * 4u);

    int passesSeen[2] = {0, 0};
    for (const cam::SegmentRecord& rec : toolpath.segments) {
        const OperationId id = toolpath.groups[rec.groupIndex].sourceOperation;
        passesSeen[id == first ? 0 : 1] =
            std::max<int>(passesSeen[id == first ? 0 : 1], rec.passIndex + 1);
    }
    BOOST_TEST(passesSeen[0] == 3);
    BOOST_TEST(passesSeen[1] == 2);
}

// Operations of different TYPES, with different power and speed, in an
// order no optimizer would choose: cutting the part free before engraving
// it. The job is the user's to get wrong, and the G-code says so.
BOOST_AUTO_TEST_CASE(the_gcode_keeps_a_deliberately_bad_order)
{
    auto doc = makeDocument();
    auto* a = addSquare(*doc, 0.4, -0.4, 0.3);
    auto* b = addSquare(*doc, -0.95, 0.95, 0.2);

    addOperation(*doc, OperationProcess::Cut, OperationMode::Line, QStringLiteral("Cut"), 0.9, {a->id});
    addOperation(*doc, OperationProcess::Engrave, OperationMode::Fill, QStringLiteral("Fill"), 0.25, {b->id});
    doc->operations[0].params.speedMmPerSec = 8.0;
    doc->operations[1].params.speedMmPerSec = 120.0;

    const QByteArray gcode = compileGcode(plan(*doc));
    BOOST_TEST(spindleRuns(gcode) == std::vector<double>({900.0, 250.0}));

    // The feed rate follows the same order, so the boundary carries the
    // whole parameter set and not only the power.
    const int cutFeed = gcode.indexOf("F480");   // 8 mm/s
    const int fillFeed = gcode.indexOf("F7200"); // 120 mm/s
    BOOST_TEST(cutFeed > 0);
    BOOST_TEST(fillFeed > 0);
    BOOST_TEST(cutFeed < fillFeed);
}
