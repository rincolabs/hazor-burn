#define BOOST_TEST_MODULE audit_resolve
#include <boost/test/included/unit_test.hpp>

#include "cam/JobSnapshot.hpp"
#include "cam/ToolpathBuilder.hpp"
#include "controller/backends/grbl/GrblCompiler.hpp"
#include "core/Document.hpp"
#include "core/LayerTreeNode.hpp"
#include "machine/jobs/JobValidator.hpp"

// CAM audit (2026-11): the RESOLVE stage against a live Document --
// specifically the object-kind cases the Operations panel lets a user
// create. Companion to test_audit_gcode.cpp (pure stages) and
// test_audit_session.cpp (execute).
//
// The phase 0/1 fixes (§6 recs 1-10) landed, so the cases recs 6 and 8
// cover assert the CORRECTED behaviour and name the defect they replaced.
//
// Same Document-construction idiom as tests/unit/test_toolpath.cpp.

namespace {

// A unit square in local shape space, placed to fill the canvas's NDC box
// (the localToCanvas convention test_toolpath.cpp establishes).
std::unique_ptr<LayerTreeNode> makeSquareShapeNode()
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
    shapeData->transform.localToCanvas = QTransform(2, 0, 0, -2, -1, 1);
    node->layer->shapeData = shapeData;
    return node;
}

MachineProfile wizardProfile()
{
    // Exactly what the Add Machine wizard produces: name, bed, origin,
    // flips, $30/$32. It sets NO speed/acceleration field -- there is no
    // widget for any of them anywhere in src/ui/.
    MachineProfile profile;
    profile.name = QStringLiteral("GRBL Laser");
    profile.backendId = QStringLiteral("grbl");
    profile.backendModel = QStringLiteral("grbl-1.1");
    profile.hardware.bed.widthUm = 300000;
    profile.hardware.bed.heightUm = 300000;
    profile.hardware.origin = machine::OriginCorner::TopLeft;
    profile.controllerSettings.maxSpindleSpeed.value = 1000.0;
    profile.controllerSettings.maxSpindleSpeed.provenance = SettingProvenance::Detected;
    profile.controllerSettings.laserMode.value = true;
    profile.controllerSettings.laserMode.provenance = SettingProvenance::Detected;
    return profile;
}

ValidationContext readyContext()
{
    ValidationContext ctx;
    ctx.connected = true;
    ctx.firmwareValidated = true;
    ctx.homed = true;
    ctx.detectedMaxSpindleSpeed = 1000.0;
    ctx.laserModeEnabled = true;
    return ctx;
}

} // namespace

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING I (high), rec 8: assigning a GROUP to an operation now
// resolves its children.
//
// OperationsPanel's "Assign Selected Objects" forwards
// Document::selectedFlatIndices verbatim, and a Group node is selectable in
// the layer panel like anything else, so its ObjectId lands in
// Operation::objects. resolveJobSnapshot() then did
// `if (!node || !node->layer) continue;` -- a Group has no `layer`, so the
// reference was dropped and the group's CHILDREN were never visited. The
// operation kept showing "(1 objects)" in the panel while contributing zero
// geometry to the job.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(assigning_a_group_to_an_operation_resolves_its_children)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    doc.resolutionDpi = 96.0;

    auto group = std::make_unique<LayerTreeNode>();
    group->type = LayerTreeNode::Type::Group;
    auto child = makeSquareShapeNode();
    child->parent = group.get();
    group->children.push_back(std::move(child));
    doc.insertNodeAt(-1, std::move(group));

    LayerTreeNode* groupNode = doc.nodeAt(0);
    BOOST_REQUIRE(groupNode->type == LayerTreeNode::Type::Group);
    BOOST_REQUIRE(groupNode->id != kInvalidObjectId); // selectable, assignable

    Operation op;
    op.id = doc.allocateOperationId();
    op.process = OperationProcess::Cut;
    op.params.speedMmPerSec = 20.0;
    op.params.power01 = 0.5;
    op.objects.push_back(ObjectRef{groupNode->id}); // the group, not the child
    doc.operations.push_back(op);

    const cam::JobSnapshot snapshot = cam::resolveJobSnapshot(doc);
    BOOST_REQUIRE(snapshot.operations.size() == 1u);
    BOOST_TEST(snapshot.operations[0].objects.size() == 1u);
    BOOST_TEST(snapshot.unresolvedObjects.empty());

    const cam::Toolpath toolpath = cam::buildToolpath(snapshot);
    BOOST_TEST(!toolpath.segments.empty());
    BOOST_TEST(JobValidator::validate(toolpath, wizardProfile(),
                                      GrblCompiler().capabilities(), readyContext()).isValid());
}

// Recursion reaches through nesting, and a group selected together with one
// of its own children must not cut that child twice -- an easy accident in
// the layer panel once groups resolve at all.
BOOST_AUTO_TEST_CASE(nested_groups_resolve_once_per_object)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    doc.resolutionDpi = 96.0;

    auto outer = std::make_unique<LayerTreeNode>();
    outer->type = LayerTreeNode::Type::Group;
    auto inner = std::make_unique<LayerTreeNode>();
    inner->type = LayerTreeNode::Type::Group;
    auto child = makeSquareShapeNode();
    child->parent = inner.get();
    inner->children.push_back(std::move(child));
    inner->parent = outer.get();
    outer->children.push_back(std::move(inner));
    doc.insertNodeAt(-1, std::move(outer));

    LayerTreeNode* outerNode = doc.nodeAt(0);
    LayerTreeNode* leaf = nullptr;
    for (LayerTreeNode* n : doc.flatten())
        if (n->type == LayerTreeNode::Type::Layer) leaf = n;
    BOOST_REQUIRE(leaf);

    Operation op;
    op.id = doc.allocateOperationId();
    op.process = OperationProcess::Cut;
    op.params.speedMmPerSec = 20.0;
    op.params.power01 = 0.5;
    op.objects.push_back(ObjectRef{outerNode->id});
    op.objects.push_back(ObjectRef{leaf->id}); // the same shape, reached twice
    doc.operations.push_back(op);

    const cam::JobSnapshot snapshot = cam::resolveJobSnapshot(doc);
    BOOST_REQUIRE(snapshot.operations.size() == 1u);
    BOOST_TEST(snapshot.operations[0].objects.size() == 1u); // not 2
    // The second reference added nothing, which is exactly what the
    // unresolved list is for -- the user is told their selection was
    // redundant rather than silently double-burned.
    BOOST_TEST(snapshot.unresolvedObjects.size() == 1u);
}

// An EMPTY group still contributes nothing -- but now says so, which is
// what makes the dangerous version of this bug visible: a group beside a
// real shape produced a non-empty job that validated clean while missing
// half its artwork.
BOOST_AUTO_TEST_CASE(an_empty_group_beside_a_real_shape_produces_a_warning)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    doc.resolutionDpi = 96.0;

    auto group = std::make_unique<LayerTreeNode>();
    group->type = LayerTreeNode::Type::Group;
    doc.insertNodeAt(-1, std::move(group));
    doc.insertNodeAt(-1, makeSquareShapeNode());

    LayerTreeNode* groupNode = nullptr;
    LayerTreeNode* loneShape = nullptr;
    for (LayerTreeNode* n : doc.flatten()) {
        if (n->type == LayerTreeNode::Type::Group) groupNode = n;
        if (n->type == LayerTreeNode::Type::Layer && n->parent == nullptr) loneShape = n;
    }
    BOOST_REQUIRE(groupNode);
    BOOST_REQUIRE(loneShape);

    Operation op;
    op.id = doc.allocateOperationId();
    op.process = OperationProcess::Cut;
    op.params.speedMmPerSec = 20.0;
    op.params.power01 = 0.5;
    op.objects.push_back(ObjectRef{groupNode->id});
    op.objects.push_back(ObjectRef{loneShape->id});
    doc.operations.push_back(op);

    const cam::JobSnapshot snapshot = cam::resolveJobSnapshot(doc);
    BOOST_TEST(snapshot.operations[0].objects.size() == 1u);
    BOOST_REQUIRE(snapshot.unresolvedObjects.size() == 1u);
    BOOST_TEST(snapshot.unresolvedObjects[0] == groupNode->id);

    const cam::Toolpath toolpath = cam::buildToolpath(snapshot);
    BOOST_TEST(!toolpath.segments.empty());
    BOOST_TEST(toolpath.unresolvedObjects.size() == 1u); // carried to validation

    const ValidationResult validation = JobValidator::validate(
        toolpath, wizardProfile(), GrblCompiler().capabilities(), readyContext());
    BOOST_TEST(validation.isValid()); // a warning, not a block
    bool sawWarning = false;
    for (const ValidationIssue& issue : validation.issues)
        sawWarning = sawWarning || issue.severity == ValidationSeverity::Warning;
    BOOST_TEST(sawWarning);
}

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING J (high), rec 6: speed validation is no longer switched
// off on the profile the Add Machine wizard actually produces.
//
// MachineHardware::maxSpeedMmPerSec defaults to 0.0 and NO widget in src/ui/
// ever sets it (it appears only in MachineStore's serialisation and in
// JobValidator). checkSpeedAndPower() guarded its only speed test with
// `maxSpeed > 0.0`, so on every wizard-created profile the test was skipped
// and any speed whatsoever was accepted -- including a 9000 mm/s that no
// diode gantry can reach, which grbl silently clamps to $110/$111 and thus
// burns at a completely different energy density than the operation asked
// for. $110/$111 WERE read off the controller and never consulted.
//
// They are consulted now, as the fallback ceiling, and there is a lower
// bound as well: speed 0 (the default of a freshly created operation)
// compiled to F0, which grbl rejects with error:22 on every line.
// ─────────────────────────────────────────────────────────────────────
namespace {

cam::Toolpath oneLineAtSpeed(double speedMmPerSec)
{
    cam::Toolpath tp;
    OperationParams params;
    params.speedMmPerSec = speedMmPerSec;
    params.power01 = 1.0;
    tp.settings.push_back(params);
    cam::SegmentRecord rec;
    rec.geom = cam::LineSeg{{0, 0}, {10000, 0}};
    rec.settings = cam::SettingsIndex{0};
    tp.segments.push_back(rec);
    tp.bounds = geometry::RectUm::fromPoints({0, 0}, {10000, 0});
    return tp;
}

} // namespace

BOOST_AUTO_TEST_CASE(a_wizard_profile_bounds_speed_by_the_detected_feed_rate)
{
    const MachineProfile profile = wizardProfile();
    BOOST_REQUIRE(profile.hardware.maxSpeedMmPerSec == 0.0); // nothing can set it

    ValidationContext ctx = readyContext();
    // $110 = $111 = 6000 mm/min, i.e. 100 mm/s -- what MachineController
    // resolves off a live session (or the profile's last snapshot).
    ctx.detectedMaxSpeedMmPerSec = 100.0;

    BOOST_TEST(JobValidator::validate(oneLineAtSpeed(9000.0), profile,
                                      GrblCompiler().capabilities(), ctx).hasErrors());
    BOOST_TEST(JobValidator::validate(oneLineAtSpeed(50.0), profile,
                                      GrblCompiler().capabilities(), ctx).isValid());
}

// With neither a profile figure nor a detected $110/$111 there is still no
// upper bound -- deliberately: §5/§11's rule is never to invent a device
// number. The LOWER bound holds regardless, which is the half that was
// reachable from the UI with no configuration at all.
BOOST_AUTO_TEST_CASE(zero_speed_is_rejected_even_with_no_known_ceiling)
{
    const MachineProfile profile = wizardProfile();
    const ValidationContext ctx = readyContext(); // detectedMaxSpeedMmPerSec unset

    BOOST_TEST(JobValidator::validate(oneLineAtSpeed(0.0), profile,
                                      GrblCompiler().capabilities(), ctx).hasErrors());
    BOOST_TEST(JobValidator::validate(oneLineAtSpeed(-50.0), profile,
                                      GrblCompiler().capabilities(), ctx).hasErrors());
}

// The profile's own figure still wins where a user typed one.
BOOST_AUTO_TEST_CASE(the_speed_check_works_once_the_field_is_populated)
{
    MachineProfile profile = wizardProfile();
    profile.hardware.maxSpeedMmPerSec = 200.0;

    BOOST_TEST(JobValidator::validate(oneLineAtSpeed(9000.0), profile,
                                      GrblCompiler().capabilities(), readyContext()).hasErrors());
}

// ─────────────────────────────────────────────────────────────────────
// FIXED (diagnostic half) -- FINDING K (medium), rec 8: a Cut/Engrave/Fill
// operation pointed at a RASTER layer still resolves to no geometry, which
// is correct -- there is no vector path to read -- but it is now REPORTED
// rather than silently dropped. The panel's Add menu offers all six types
// against any selection, and the only thing deciding whether a layer's
// pixels or its vector path are read is the OPERATION's type, so the
// mismatch is easy to create and used to be invisible once created.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_cut_operation_on_a_raster_layer_is_reported_unresolved)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    doc.resolutionDpi = 96.0;

    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Layer;
    node->layer = std::make_shared<Layer>();
    node->layer->owner = node.get();
    node->layer->cpuImage = QImage(16, 16, QImage::Format_RGBA8888);
    node->layer->cpuImage.fill(Qt::black);
    // No shapeData at all -- an ordinary imported image.
    doc.insertNodeAt(-1, std::move(node));

    Operation op;
    op.id = doc.allocateOperationId();
    op.process = OperationProcess::Cut; // user picked the wrong operation kind
    op.params.speedMmPerSec = 20.0;
    op.params.power01 = 0.5;
    op.objects.push_back(ObjectRef{doc.nodeAt(0)->id});
    doc.operations.push_back(op);

    const cam::JobSnapshot snapshot = cam::resolveJobSnapshot(doc);
    BOOST_REQUIRE(snapshot.operations.size() == 1u);
    BOOST_TEST(snapshot.operations[0].objects.empty());
    BOOST_REQUIRE(snapshot.unresolvedObjects.size() == 1u);
    BOOST_TEST(snapshot.unresolvedObjects[0] == doc.nodeAt(0)->id);
}

// The matching Raster operation over the same layer DOES resolve -- the
// pixel path itself works, which is what makes the mismatch above purely a
// missing-diagnostic problem.
BOOST_AUTO_TEST_CASE(a_raster_operation_on_the_same_layer_resolves_correctly)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    doc.resolutionDpi = 96.0;

    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Layer;
    node->layer = std::make_shared<Layer>();
    node->layer->owner = node.get();
    node->layer->cpuImage = QImage(16, 16, QImage::Format_RGBA8888);
    node->layer->cpuImage.fill(Qt::black);
    doc.insertNodeAt(-1, std::move(node));

    Operation op;
    op.id = doc.allocateOperationId();
    op.process = OperationProcess::Engrave;
    op.mode = OperationMode::ImageRaster;
    op.params.speedMmPerSec = 20.0;
    op.params.power01 = 0.5;
    op.objects.push_back(ObjectRef{doc.nodeAt(0)->id});
    doc.operations.push_back(op);

    const cam::JobSnapshot snapshot = cam::resolveJobSnapshot(doc);
    BOOST_REQUIRE(snapshot.operations.size() == 1u);
    BOOST_REQUIRE(snapshot.operations[0].objects.size() == 1u);
    BOOST_REQUIRE(snapshot.operations[0].objects[0].raster.has_value());
    // The buffer is the OPERATION's grid, not the source file's 16x16:
    // feat-image-raster-flow.md B2 resamples to 25.4mm/dpi, so a
    // 1000px-at-96dpi canvas (264.58mm) at the default 254 dpi is one pixel
    // per 100µm. This case used to assert 16, which was the gap -- the line
    // spacing was dictated by the image file instead of by the operation.
    BOOST_TEST(snapshot.operations[0].objects[0].raster->stepXUm == 100);
    BOOST_TEST(snapshot.operations[0].objects[0].raster->width == 2646);
    BOOST_TEST(snapshot.operations[0].objects[0].path.isEmpty());
}

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING L (M15), rec 18: only the settings a segment uses are
// validated.
//
// A disabled operation still allocates a settings index and an empty one
// still allocates one, so Toolpath::settings accumulates entries no segment
// references. Harmless for execution (segments carry their own index) but
// JobValidator::checkSpeedAndPower() iterated ALL of them: an operation
// with an illegal speed or an unsupported power mode blocked a job whose
// actual geometry never used it -- a failure the operator could not even
// locate, since the offending operation cuts nothing.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(an_objectless_operation_cannot_block_a_job_it_contributes_nothing_to)
{
    cam::JobSnapshot snapshot;

    // A real, cuttable operation at a legal speed.
    cam::JobOperationSnapshot good;
    good.process = OperationProcess::Cut;
    good.params.speedMmPerSec = 20.0;
    good.params.power01 = 0.5;
    cam::JobObjectSnapshot obj;
    obj.path.moveTo({0, 0});
    obj.path.lineTo({10000, 0});
    good.objects.push_back(obj);
    snapshot.operations.push_back(good);

    // An operation with NO objects -- it cuts nothing at all...
    cam::JobOperationSnapshot empty;
    empty.process = OperationProcess::Cut;
    empty.params.speedMmPerSec = 9000.0; // ...but at an illegal speed
    empty.params.power01 = 0.5;
    snapshot.operations.push_back(empty);

    const cam::Toolpath tp = cam::buildToolpath(snapshot);
    BOOST_TEST(tp.settings.size() == 2u); // both operations still get an entry
    BOOST_TEST(tp.groups.size() == 1u);   // only one produced geometry

    MachineProfile profile = wizardProfile();
    profile.hardware.maxSpeedMmPerSec = 200.0;
    // The job runs: the illegal speed belongs to an operation that
    // contributes no motion.
    BOOST_TEST(JobValidator::validate(tp, profile,
                                      GrblCompiler().capabilities(), readyContext()).isValid());

    // The control: put geometry on that same operation and the speed does
    // block the job, so the check is still live -- it is the reachability
    // that changed, not the rule.
    snapshot.operations[1].objects.push_back(obj);
    const cam::Toolpath reachable = cam::buildToolpath(snapshot);
    BOOST_TEST(JobValidator::validate(reachable, profile,
                                      GrblCompiler().capabilities(), readyContext()).hasErrors());
}

// ─────────────────────────────────────────────────────────────────────
// Work-area filtering: only objects inside the canvas/work area are
// calculated in CAM; assigned objects sitting outside (completely or
// partially) are excluded and reported via outOfWorkAreaObjects rather
// than unresolvedObjects.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(objects_outside_work_area_are_excluded_and_warned)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    doc.resolutionDpi = 96.0;
    doc.syncPhysicalSizeFromPixels();

    auto makeBoxAt = [](double ndcX0, double ndcY0, double ndcW, double ndcH) {
        auto node = makeSquareShapeNode();
        node->layer->shapeData->transform.localToCanvas =
            QTransform(ndcW, 0, 0, -ndcH, ndcX0, ndcY0);
        return node;
    };

    // Inside: NDC [-0.5, 0.5] x [-0.5, 0.5]
    doc.insertNodeAt(-1, makeBoxAt(-0.5, 0.5, 1.0, 1.0));
    const ObjectId insideId = doc.nodeAt(0)->id;

    // Completely outside (to the right of canvas): NDC [1.5, 2.0]
    doc.insertNodeAt(-1, makeBoxAt(1.5, 0.5, 0.5, 0.5));
    const ObjectId farOutsideId = doc.nodeAt(1)->id;

    // Partially outside (straddling right edge): NDC [0.5, 1.5]
    doc.insertNodeAt(-1, makeBoxAt(0.5, 0.5, 1.0, 0.5));
    const ObjectId straddlingId = doc.nodeAt(2)->id;

    // Off-canvas raster image
    auto rasterNode = std::make_unique<LayerTreeNode>();
    rasterNode->type = LayerTreeNode::Type::Layer;
    rasterNode->layer = std::make_shared<Layer>();
    rasterNode->layer->owner = rasterNode.get();
    rasterNode->layer->cpuImage = QImage(16, 16, QImage::Format_RGBA8888);
    rasterNode->layer->cpuImage.fill(Qt::black);
    rasterNode->transform = QTransform::fromTranslate(3.0, 0.0);
    doc.insertNodeAt(-1, std::move(rasterNode));
    const ObjectId rasterOutsideId = doc.nodeAt(3)->id;

    Operation cutOp;
    cutOp.id = doc.allocateOperationId();
    cutOp.process = OperationProcess::Cut;
    cutOp.params.speedMmPerSec = 20.0;
    cutOp.params.power01 = 0.5;
    cutOp.objects = {ObjectRef{insideId}, ObjectRef{farOutsideId}, ObjectRef{straddlingId}};
    doc.operations.push_back(cutOp);

    Operation rasterOp;
    rasterOp.id = doc.allocateOperationId();
    rasterOp.process = OperationProcess::Engrave;
    rasterOp.mode = OperationMode::ImageRaster;
    rasterOp.params.speedMmPerSec = 50.0;
    rasterOp.params.power01 = 0.4;
    rasterOp.objects = {ObjectRef{rasterOutsideId}};
    doc.operations.push_back(rasterOp);

    const geometry::RectUm workArea = cam::documentWorkAreaUm(doc);
    BOOST_REQUIRE(!workArea.isEmpty());

    const cam::JobSnapshot snapshot = cam::resolveJobSnapshot(doc, 50, workArea);
    BOOST_REQUIRE(snapshot.operations.size() == 2u);
    BOOST_REQUIRE(snapshot.operations[0].objects.size() == 1u);
    BOOST_TEST(snapshot.operations[0].objects[0].sourceObject == insideId);
    BOOST_TEST(snapshot.operations[1].objects.empty());
    BOOST_TEST(snapshot.unresolvedObjects.empty());
    BOOST_TEST(snapshot.outOfWorkAreaObjects.size() == 3u);

    const cam::Toolpath tp = cam::buildToolpath(snapshot);
    BOOST_TEST(tp.outOfWorkAreaObjects.size() == 3u);
    BOOST_TEST(!tp.segments.empty());

    const ValidationResult validation =
        JobValidator::validate(tp, wizardProfile(), GrblCompiler().capabilities(), readyContext());
    BOOST_TEST(validation.isValid());
    bool foundWarning = false;
    for (const ValidationIssue& issue : validation.issues) {
        if (issue.severity == ValidationSeverity::Warning
            && issue.message.contains(QStringLiteral("outside the work area"))) {
            foundWarning = true;
        }
    }
    BOOST_TEST(foundWarning);
}

BOOST_AUTO_TEST_CASE(all_objects_outside_work_area_deduplicates_and_errors)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    doc.resolutionDpi = 96.0;
    doc.syncPhysicalSizeFromPixels();

    auto node = makeSquareShapeNode();
    node->layer->shapeData->transform.localToCanvas = QTransform(0.5, 0, 0, -0.5, 2.0, 0.5);
    doc.insertNodeAt(-1, std::move(node));
    const ObjectId outsideId = doc.nodeAt(0)->id;

    // Assign the same outside object to two enabled operations; it must be
    // reported once in outOfWorkAreaObjects, not twice.
    Operation cutOp;
    cutOp.id = doc.allocateOperationId();
    cutOp.process = OperationProcess::Cut;
    cutOp.params.speedMmPerSec = 20.0;
    cutOp.params.power01 = 0.5;
    cutOp.objects.push_back(ObjectRef{outsideId});
    doc.operations.push_back(cutOp);

    Operation scoreOp;
    scoreOp.id = doc.allocateOperationId();
    scoreOp.process = OperationProcess::Score;
    scoreOp.params.speedMmPerSec = 30.0;
    scoreOp.params.power01 = 0.2;
    scoreOp.objects.push_back(ObjectRef{outsideId});
    doc.operations.push_back(scoreOp);

    const cam::JobSnapshot snapshot =
        cam::resolveJobSnapshot(doc, 50, cam::documentWorkAreaUm(doc));
    BOOST_TEST(snapshot.unresolvedObjects.empty());
    BOOST_REQUIRE(snapshot.outOfWorkAreaObjects.size() == 1u);
    BOOST_TEST(snapshot.outOfWorkAreaObjects[0] == outsideId);

    const cam::Toolpath tp = cam::buildToolpath(snapshot);
    BOOST_TEST(tp.segments.empty());

    const ValidationResult validation =
        JobValidator::validate(tp, wizardProfile(), GrblCompiler().capabilities(), readyContext());
    BOOST_TEST(validation.hasErrors());
    bool foundError = false;
    for (const ValidationIssue& issue : validation.issues) {
        if (issue.severity == ValidationSeverity::Error
            && issue.message.contains(QStringLiteral("outside the work area"))) {
            foundError = true;
        }
    }
    BOOST_TEST(foundError);
}
