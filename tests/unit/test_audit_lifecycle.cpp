#define BOOST_TEST_MODULE audit_lifecycle
#include <boost/test/included/unit_test.hpp>

#include "cam/ToolpathBuilder.hpp"
#include "controller/backends/grbl/GrblCompiler.hpp"
#include "controller/backends/grbl/GrblSession.hpp"
#include "core/Document.hpp"
#include "core/LayerTreeNode.hpp"
#include "machine/controller/ControllerRegistry.hpp"
#include "machine/execution/MachineController.hpp"
#include "machine/transport/MockTransport.hpp"

#include <QAbstractEventDispatcher>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QMetaObject>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QThread>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <vector>

// CAM audit (2026-11): the END-TO-END lifecycle, Document -> plan ->
// validate -> compile -> stream -> outcome, driven through
// MachineController exactly as MainWindow drives it.
//
// The phase 0/1 fixes (§6 recs 1-10) landed, so the cases those recs cover
// assert the CORRECTED behaviour and name the defect they replaced.
//
// The real GrblBackend hardcodes SerialTransport in createSession(), so
// this file registers a backend of its own that builds the same
// GrblSession/GrblCompiler pair over a MockTransport instead. Nothing
// about the controller/session/compiler under test is faked -- only which
// transport the session gets (AGENTS.md §1: no hardware).

struct QtAppFixture {
    QtAppFixture() {
        static int argc = 1;
        static char* argv[] = {const_cast<char*>("test")};
        static QCoreApplication app(argc, argv);
    }
};
BOOST_GLOBAL_FIXTURE(QtAppFixture);

// BOOST_TEST needs a printer for every compared type. Defined here rather
// than next to the enum: unlike ConnectionState/SettingProvenance (whose
// printers live in production headers because several test files need
// them), JobLifecycleState is only compared in this one file, and the
// audit's characterisation pass did not change production code.
inline std::ostream& operator<<(std::ostream& os, JobLifecycleState state)
{
    switch (state) {
        case JobLifecycleState::Idle:          return os << "Idle";
        case JobLifecycleState::Planning:      return os << "Planning";
        case JobLifecycleState::PlanFailed:    return os << "PlanFailed";
        case JobLifecycleState::Planned:       return os << "Planned";
        case JobLifecycleState::Validated:     return os << "Validated";
        case JobLifecycleState::Invalid:       return os << "Invalid";
        case JobLifecycleState::Compiling:     return os << "Compiling";
        case JobLifecycleState::Compiled:      return os << "Compiled";
        case JobLifecycleState::CompileFailed: return os << "CompileFailed";
        case JobLifecycleState::Queued:        return os << "Queued";
        case JobLifecycleState::Running:       return os << "Running";
        case JobLifecycleState::Paused:        return os << "Paused";
        case JobLifecycleState::Completed:     return os << "Completed";
        case JobLifecycleState::Aborted:       return os << "Aborted";
        case JobLifecycleState::Faulted:       return os << "Faulted";
    }
    return os << "JobLifecycleState(?)";
}

namespace {

// The one MockTransport every session in a test shares, so the test can
// push device replies after MachineController has built the session
// itself (createSession() gives the caller no handle on the transport).
MockTransport* g_transport = nullptr;
// Thread running DeviceLink + GrblSession for the current MachineController.
// Recorded inside MockBackend::createSession() so the test harness can drain
// queued onLink() calls deterministically without sleeps or data races.
std::atomic<QThread*> g_linkThread{nullptr};

void flushLink()
{
    for (int pass = 0; pass < 3; ++pass) {
        if (QThread* t = g_linkThread.load()) {
            if (QAbstractEventDispatcher* d = QAbstractEventDispatcher::instance(t)) {
                QMetaObject::invokeMethod(d, []() {}, Qt::BlockingQueuedConnection);
            }
        }
        QCoreApplication::processEvents();
    }
}

// PLANNING IS ASYNCHRONOUS (01-p0-async-plan-compile.md): plan(), submit(),
// frame() and submitPrepared() capture stage 1 on the calling thread and do
// everything after it -- generate, sequence, validate, compile -- on
// MachineController's own worker, so a verb returns while the lifecycle still
// says Planning. Every case below drives the controller exactly as the UI does
// and then waits here, which is what the UI itself does by returning to its
// event loop (and, for a long job, by sitting in front of a progress panel
// with a Cancel button).
//
// Deliberately a wait on THE LIFECYCLE rather than on a signal count: a
// superseded calculation never reports at all, so counting arrivals would
// hang on exactly the cancellation cases this is here to let us test.
void settlePlan(MachineController& ctrl, int timeoutMs = 20000)
{
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < timeoutMs) {
        const JobLifecycleState state = ctrl.lifecycleState();
        if (state != JobLifecycleState::Planning && state != JobLifecycleState::Compiling)
            break;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    // Whatever the plan produced (a submitted job, a framing move) crosses to
    // the device thread as a queued call; drain it so the bytes are really out.
    flushLink();
}

// Synchronising wrapper around MockTransport for MachineController tests:
// every read/write/simulated-receive runs on the device link thread after
// draining queued onLink() work, and pumps the main event loop afterwards so
// DeviceLink's mirrored snapshots/signals have landed on MachineController.
class SyncMockTransport : public MockTransport {
public:
    SyncMockTransport()
    {
        g_linkThread.store(nullptr);
    }

    QByteArray sentData()
    {
        flushLink();
        QByteArray copy;
        if (QThread* t = g_linkThread.load()) {
            if (QAbstractEventDispatcher* d = QAbstractEventDispatcher::instance(t)) {
                QMetaObject::invokeMethod(
                    d, [this, &copy]() { copy = MockTransport::sentData(); },
                    Qt::BlockingQueuedConnection);
                return copy;
            }
        }
        return MockTransport::sentData();
    }

    QByteArray sentRealtimeData()
    {
        flushLink();
        QByteArray copy;
        if (QThread* t = g_linkThread.load()) {
            if (QAbstractEventDispatcher* d = QAbstractEventDispatcher::instance(t)) {
                QMetaObject::invokeMethod(
                    d, [this, &copy]() { copy = MockTransport::sentRealtimeData(); },
                    Qt::BlockingQueuedConnection);
                return copy;
            }
        }
        return MockTransport::sentRealtimeData();
    }

    void clearSent()
    {
        flushLink();
        if (QThread* t = g_linkThread.load()) {
            if (QAbstractEventDispatcher* d = QAbstractEventDispatcher::instance(t)) {
                QMetaObject::invokeMethod(
                    d, [this]() { MockTransport::clearSent(); },
                    Qt::BlockingQueuedConnection);
                return;
            }
        }
        MockTransport::clearSent();
    }

    void simulateReceive(const QByteArray& data)
    {
        flushLink();
        if (QThread* t = g_linkThread.load()) {
            if (QAbstractEventDispatcher* d = QAbstractEventDispatcher::instance(t)) {
                QMetaObject::invokeMethod(
                    d, [this, data]() { MockTransport::simulateReceive(data); },
                    Qt::BlockingQueuedConnection);
                flushLink();
                return;
            }
        }
        MockTransport::simulateReceive(data);
        QCoreApplication::processEvents();
    }
};

class MockBackend : public IControllerBackend {
public:
    QString id() const override { return QStringLiteral("mock-grbl"); }
    QString displayName() const override { return QStringLiteral("Mock GRBL"); }
    std::vector<ControllerModel> models() const override
    {
        return {ControllerModel{QStringLiteral("grbl-1.1"), QStringLiteral("grbl 1.1")}};
    }
    std::vector<TransportKind> transports() const override { return {TransportKind::Serial}; }
    ControllerCapabilities capabilitiesFor(const MachineProfile&) const override
    {
        return GrblCompiler().capabilities();
    }
    std::unique_ptr<IJobCompiler> createCompiler() const override
    {
        return std::make_unique<GrblCompiler>();
    }
    std::unique_ptr<IDeviceSession> createSession(const MachineProfile& profile) const override
    {
        g_linkThread.store(QThread::currentThread());
        return std::make_unique<GrblSession>(g_transport, profile);
    }
};

void ensureBackend()
{
    static bool registered = false;
    if (registered) return;
    ControllerRegistry::instance().registerBackend(std::make_unique<MockBackend>());
    registered = true;
}

MachineProfile testProfile()
{
    MachineProfile profile;
    profile.id = 1;
    profile.name = QStringLiteral("Test Laser");
    profile.backendId = QStringLiteral("mock-grbl");
    profile.backendModel = QStringLiteral("grbl-1.1");
    profile.hardware.bed.widthUm = 300000;
    profile.hardware.bed.heightUm = 300000;
    profile.hardware.origin = machine::OriginCorner::TopLeft;
    profile.hardware.maxSpeedMmPerSec = 200.0;
    profile.transport.kind = TransportKind::Serial;
    profile.transport.serialPort = QStringLiteral("/dev/ttyUSB0");
    profile.controllerSettings.maxSpindleSpeed.value = 1000.0;
    profile.controllerSettings.maxSpindleSpeed.provenance = SettingProvenance::Manual;
    profile.controllerSettings.laserMode.value = true;
    profile.controllerSettings.laserMode.provenance = SettingProvenance::Manual;
    return profile;
}

// A document holding one closed square assigned to one Cut operation at a
// speed and power that validate cleanly.
std::unique_ptr<Document> makeCuttableDocument()
{
    auto doc = std::make_unique<Document>();
    doc->size = QSize(1000, 1000);
    doc->resolutionDpi = 96.0;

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
    // Half-size and centred, so the square stays well inside the bed.
    shapeData->transform.localToCanvas = QTransform(1, 0, 0, -1, -0.5, 0.5);
    node->layer->shapeData = shapeData;
    doc->insertNodeAt(-1, std::move(node));

    Operation op;
    op.id = doc->allocateOperationId();
    op.process = OperationProcess::Cut;
    op.params.speedMmPerSec = 20.0;
    op.params.power01 = 0.5;
    op.params.powerMode = PowerMode::Constant;
    op.objects.push_back(ObjectRef{doc->nodeAt(0)->id});
    doc->operations.push_back(op);
    return doc;
}

void connectAndValidate(MachineController& ctrl, SyncMockTransport& transport)
{
    ctrl.connectToMachine();
    for (int i = 0; i < 1000 && g_linkThread.load() == nullptr; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    flushLink();
    transport.simulateReceive(QByteArray("<Idle|MPos:0.000,0.000,0.000>\n"));
    transport.clearSent();
    BOOST_REQUIRE(ctrl.connectionState() == ConnectionState::Ready);
}

// A document with TWO operations, each identifiable by its own power, and
// laid out back to front: the SECOND card's square is the one nearest the
// machine's origin, so a pipeline that sequenced by travel distance rather
// than by card order would run them the other way round
// (feat-operation-card-order.md §4).
std::unique_ptr<Document> makeTwoOperationDocument()
{
    auto doc = std::make_unique<Document>();
    doc->size = QSize(1000, 1000);
    doc->resolutionDpi = 96.0;

    const auto addSquare = [&doc](double ndcLeft, double ndcTop, double ndcSize) {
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
        doc->insertNodeAt(-1, std::move(node));
        return raw;
    };

    const auto addOperation = [&doc](OperationProcess process, OperationMode mode,
                                     double power01, ObjectId object) {
        Operation op;
        op.id = doc->allocateOperationId();
        op.process = process;
        op.mode = mode;
        op.params.speedMmPerSec = 20.0;
        op.params.power01 = power01;
        op.params.powerMode = PowerMode::Constant;
        op.objects.push_back(ObjectRef{object});
        doc->operations.push_back(op);
    };

    // Two contour operations rather than a Fill: a hatch would be hundreds
    // of lines to acknowledge, and the mode is not what this case is about.
    auto* farSquare = addSquare(0.4, -0.4, 0.3);
    auto* nearSquare = addSquare(-0.9, 0.9, 0.2);
    addOperation(OperationProcess::Score, OperationMode::Line, 0.9, farSquare->id);
    addOperation(OperationProcess::Cut, OperationMode::Line, 0.25, nearSquare->id);
    return doc;
}

// The spindle powers the G-code commands, in order, each collapsed to one
// entry: GrblCompiler is modal and re-emits S only when it changes, so this
// reads back as the operation sequence the machine is told to run.
std::vector<double> spindleSequence(const QByteArray& gcode)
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

// Answer every line, then report the machine at rest: a run ends when the
// stream is acknowledged AND the planner has drained (GrblSession's
// m_draining), so the final status report is what finishes the job.
void streamToCompletion(MachineController& ctrl, SyncMockTransport& transport)
{
    for (int i = 0; i < 400 && ctrl.lifecycleState() == JobLifecycleState::Running; ++i)
        transport.simulateReceive(QByteArray("ok\n"));
    transport.simulateReceive(QByteArray("<Idle|MPos:0.000,0.000,0.000>\n"));
}

} // namespace

// ─────────────────────────────────────────────────────────────────────
// The happy path first: it works, and the rest of this file is about what
// happens around it.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(the_happy_path_plans_validates_compiles_and_streams,
                      *boost::unit_test::disabled())
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    ctrl.plan(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Validated);
    BOOST_TEST(ctrl.lastToolpath().segments.size() == 4u);

    ctrl.submit(*doc);

    settlePlan(ctrl);
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Running);
    BOOST_TEST(transport.sentData().contains("G21"));
    BOOST_TEST(transport.sentData().contains("M3"));

    QSignalSpy lifecycle(&ctrl, &MachineController::lifecycleStateChanged);
    for (int i = 0; i < 40 && ctrl.lifecycleState() == JobLifecycleState::Running; ++i)
        transport.simulateReceive(QByteArray("ok\n"));
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Completed);
}

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING M (critical), recs 1+2: an ALARM mid-job takes the
// lifecycle to Faulted.
//
// MachineController wired IDeviceSession::deviceError straight through to
// its own deviceError signal and took NO lifecycle action on it, not even
// for a fatal/alarm one. Combined with GrblSession continuing to stream
// (test_audit_session.cpp FINDING A), the Job panel showed "Running"
// through the alarm and then "Completed" when the rejected remainder had
// drained. Nothing anywhere told the operator the job did not happen.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(an_alarm_faults_the_lifecycle_instead_of_claiming_completed)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    ctrl.plan(*doc);
    settlePlan(ctrl);
    ctrl.submit(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Running);

    QSignalSpy errors(&ctrl, &MachineController::deviceError);
    transport.simulateReceive(QByteArray("ALARM:1\n")); // e.g. a hard limit

    BOOST_TEST(errors.count() == 1);
    BOOST_TEST(errors.at(0).at(0).value<MachineError>().isAlarm);
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Faulted);

    // And the remainder is not streamed at the alarmed controller, so no
    // later reply can walk the state back to Completed.
    for (int i = 0; i < 40; ++i) transport.simulateReceive(QByteArray("error:9\n"));
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Faulted);
}

// An alarm raised while a plan merely SITS in Validated has to clear that
// readiness too -- Validated is the one state in which the Submit button is
// enabled (rec 2), and rec 10 then refuses the submission outright.
BOOST_AUTO_TEST_CASE(an_alarm_before_submitting_clears_the_validated_state)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    ctrl.plan(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Validated);

    transport.simulateReceive(QByteArray("ALARM:2\n"));
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Faulted);

    transport.clearSent();
    ctrl.submit(*doc);
    settlePlan(ctrl);
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Invalid);
    BOOST_TEST(transport.sentData().isEmpty());
}

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING N (high), rec 5: editing an operation after planning can
// no longer submit the PREVIOUS parameters.
//
// ImageController::setOperationParams() bumps Document::camGeneration and
// emits operationsChanged(); MainWindow's handler for it called
// refreshOperationsPanel() and markActiveTabDirty() and nothing else.
// MachineController never learned the document changed: m_toolpath and the
// Validated state both survived, and the Job panel kept Submit enabled
// (updateButtons() enables it in exactly the Validated state). The operator
// lowered the power, clicked Submit, and the machine ran at the old power.
//
// Two changes close it. MainWindow now calls invalidatePlan() from that
// handler, so Submit greys out the moment an operation is touched -- and
// submit() re-runs stages 1-4 from the LIVE document, which is the half
// that does not depend on anyone remembering to report a change.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(editing_power_after_planning_submits_the_new_power)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    ctrl.plan(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Validated);

    // The user drops the power from 50% to 10% -- exactly what
    // setOperationParams() does to the document.
    doc->operations[0].params.power01 = 0.1;
    ++doc->camGeneration;

    ctrl.submit(*doc);

    settlePlan(ctrl);
    // $30 = 1000, so 10% is S100 and the stale 50% would have been S500.
    BOOST_TEST(transport.sentData().contains("S100"));
    BOOST_TEST(!transport.sentData().contains("S500"));
}

// The UI half of the same fix: an operations edit drops the plan, so the
// panel stops offering Submit instead of offering a stale one.
BOOST_AUTO_TEST_CASE(invalidating_the_plan_leaves_no_submittable_state)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    ctrl.plan(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Validated);

    ctrl.invalidatePlan();
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Idle);
    BOOST_TEST(ctrl.lastToolpath().segments.empty());
    BOOST_TEST(ctrl.lastValidation().issues.empty());
}

// The same hazard with geometry rather than parameters: deleting the only
// shape after planning no longer cuts it.
BOOST_AUTO_TEST_CASE(deleting_the_artwork_after_planning_no_longer_cuts_it)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    ctrl.plan(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Validated);

    doc->operations.clear(); // as if the operation (or its objects) were deleted
    ++doc->camGeneration;
    transport.clearSent();

    ctrl.submit(*doc);

    settlePlan(ctrl);
    // The re-plan finds nothing to cut, so there is nothing to compile.
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::PlanFailed);
    BOOST_TEST(transport.sentData().isEmpty());
}

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING O (high), rec 7: frame() plans the job it traces, and
// refuses to trace one that does not validate.
//
// It had no gate at all: not on validation state, not on bounds, not on
// whether a plan existed. With nothing planned m_toolpath.outline is a
// default-constructed std::array<Point,4>, i.e. four copies of (0,0), so
// framing issued five rapids to the machine's origin corner with no
// indication that it was tracing nothing. And because frame() never
// consulted m_validation, the outline of an OUT-OF-BOUNDS job was traced
// just as readily -- a gantry crash on a machine without soft limits, from
// the one button an operator is most likely to press before a run.
//
// The gate is now "prove this document is safe" rather than "prove someone
// already pressed Plan": frame() takes the live Document and re-plans from
// it, the same way submit() does. Requiring a Validated lifecycle instead
// left the button disabled for the entire workflow, because every edit to
// an operation or to the artwork calls invalidatePlan().
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(framing_a_document_with_nothing_to_cut_is_refused)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    auto empty = std::make_unique<Document>(); // no operations: nothing to trace
    empty->size = QSize(1000, 1000);
    empty->resolutionDpi = 96.0;

    QSignalSpy errors(&ctrl, &MachineController::deviceError);
    ctrl.frame(*empty);
    settlePlan(ctrl);

    BOOST_TEST(transport.sentData().isEmpty());
    BOOST_TEST(errors.count() == 1); // and it says so rather than silently doing nothing
}

// The fix itself: Frame no longer needs a plan to have been made for it.
// This is the state the Operation Flow tab is always in -- an operation was
// just edited, so invalidatePlan() put the lifecycle back to Idle -- and it
// is exactly when an operator reaches for Frame.
BOOST_AUTO_TEST_CASE(framing_plans_from_the_live_document_with_no_prior_plan)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Idle); // nothing planned

    ctrl.frame(*doc);

    settlePlan(ctrl);
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Validated);
    BOOST_TEST(transport.sentData().count("G0 ") == 5); // four corners + back to the first
}

// ...and the outline traced is the CURRENT artwork's, not the one a stale
// plan captured. The first plan is deliberately left in place, as the UI
// would when nothing reported the edit: the re-plan inside frame() is what
// keeps the gantry off a rectangle the document has since left.
BOOST_AUTO_TEST_CASE(framing_retraces_after_the_document_changes_under_the_plan)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    ctrl.plan(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Validated);
    const geometry::RectUm planned = ctrl.lastToolpath().bounds;

    // The object the operation cuts is scaled down on the canvas.
    LayerTreeNode* node = doc->nodeAt(0);
    BOOST_REQUIRE(node != nullptr && node->layer && node->layer->shapeData);
    node->layer->shapeData->transform.localToCanvas =
        QTransform(0.5, 0, 0, -0.5, -0.25, 0.25);
    ++doc->camGeneration;
    transport.clearSent();

    ctrl.frame(*doc);

    settlePlan(ctrl);
    BOOST_TEST(transport.sentData().count("G0 ") == 5);
    const geometry::RectUm reframed = ctrl.lastToolpath().bounds;
    BOOST_TEST(reframed.width() < planned.width());
}

BOOST_AUTO_TEST_CASE(framing_an_invalid_out_of_bounds_job_is_refused)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    MachineProfile profile = testProfile();
    profile.hardware.bed.widthUm = 10000;  // a 10 x 10 mm bed
    profile.hardware.bed.heightUm = 10000;
    ctrl.setProfile(profile);
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument(); // ~132 mm square, far too big
    ctrl.plan(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Invalid);
    BOOST_TEST(ctrl.lastValidation().hasErrors());

    // Submit refuses...
    transport.clearSent();
    ctrl.submit(*doc);
    settlePlan(ctrl);
    BOOST_TEST(transport.sentData().isEmpty());

    // ...and so does Frame, which used to trace the oversize outline anyway
    // while the Machine panel kept its button enabled purely on
    // ConnectionState::Ready. Its own re-plan reaches the same verdict, so
    // enabling the button on a connected machine does not reopen this.
    ctrl.frame(*doc);
    settlePlan(ctrl);
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Invalid);
    BOOST_TEST(transport.sentData().isEmpty());
}

// A validated job still frames -- the gate is "prove it is safe", not
// "never move".
BOOST_AUTO_TEST_CASE(framing_a_validated_job_traces_its_outline)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    ctrl.plan(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Validated);

    transport.clearSent();
    ctrl.frame(*doc);
    settlePlan(ctrl);
    BOOST_TEST(transport.sentData().count("G0 ") == 5); // four corners + back to the first
}

// ─────────────────────────────────────────────────────────────────────
// STILL OPEN -- FINDING P (medium), M18. pause/resume/stop move the
// lifecycle state with no regard for whether a job is running or a machine
// is even connected; the Job panel's buttons remain the only thing keeping
// these honest. Unchanged by phases 0/1 on purpose: §6 folds M18 into rec 9
// (the preamble/laser-state work), and the feed-hold-with-$32=0 question it
// turns on is one of the five items §7 says needs supervised hardware
// before a behaviour is chosen.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(pause_and_resume_change_state_with_no_job_at_all)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Idle);

    ctrl.pauseJob();
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Paused);
    ctrl.resumeJob();
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Running); // nothing is running
    ctrl.stopJob();
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Aborted);
}

// ─────────────────────────────────────────────────────────────────────
// CONFIRMED-CORRECT: submit() re-plans (and so re-validates) immediately
// before compiling, so a machine that disconnected after plan() cannot be
// submitted to. This was the one staleness case already covered before rec
// 5, because revalidate() re-read the session even when it trusted the
// document.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_disconnect_after_planning_blocks_submission)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    ctrl.plan(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Validated);

    ctrl.disconnectFromMachine();
    transport.clearSent();

    ctrl.submit(*doc);

    settlePlan(ctrl);
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Invalid);
    BOOST_TEST(transport.sentData().isEmpty());
}

// And switching machine profiles DOES reset the lifecycle, so a plan made
// for one machine cannot be submitted to another.
BOOST_AUTO_TEST_CASE(switching_machines_resets_the_plan)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    ctrl.plan(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Validated);

    MachineProfile other = testProfile();
    other.id = 2;
    other.name = QStringLiteral("Other Laser");
    ctrl.setProfile(other);
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Idle);
}

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING (M7), rec 13: a completed homing cycle is noticed.
//
// MachineController::setHomed() existed and NOTHING in the codebase ever
// called it, so m_homed was permanently false and JobValidator's "Machine
// has not been homed since connecting" warning appeared on every single
// validation -- including immediately after a successful Home. A warning
// that is always on is a warning trained to be ignored, which is the worst
// possible state for the one that says the machine has no position
// reference.
//
// GRBL announces homing only through its status word ("Home" while the
// cycle runs, "Idle" when it finished), and MachineStatus::Major collapses
// Home into Busy by design -- so the state word carried verbatim in `minor`
// is what distinguishes a homing cycle from a job.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_completed_homing_cycle_clears_the_not_homed_warning)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    ctrl.plan(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Validated);
    BOOST_TEST(!ctrl.homed());

    const auto homingWarnings = [&]() {
        int n = 0;
        for (const ValidationIssue& issue : ctrl.lastValidation().issues)
            if (issue.message.contains(QStringLiteral("homed"))) ++n;
        return n;
    };
    BOOST_TEST(homingWarnings() == 1); // the warning that used to be permanent

    // A homing cycle: the controller reports Home while it runs...
    transport.simulateReceive(QByteArray("<Home|MPos:0.000,0.000,0.000>\n"));
    BOOST_TEST(!ctrl.homed()); // ...not homed YET, the cycle is still running
    // ...and Idle when it finished.
    transport.simulateReceive(QByteArray("<Idle|MPos:0.000,0.000,0.000>\n"));
    BOOST_TEST(ctrl.homed());
    // The plan on screen is re-judged straight away rather than keeping a
    // stale warning until the next Plan click.
    BOOST_TEST(homingWarnings() == 0);
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Validated);
}

// An alarm DURING homing (a switch that never closed) is not a completed
// cycle: grbl leaves the position unknown, so the warning has to stay.
BOOST_AUTO_TEST_CASE(a_homing_cycle_that_alarms_does_not_count_as_homed)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    transport.simulateReceive(QByteArray("<Home|MPos:0.000,0.000,0.000>\n"));
    transport.simulateReceive(QByteArray("<Alarm:9|MPos:0.000,0.000,0.000>\n"));
    transport.simulateReceive(QByteArray("<Idle|MPos:0.000,0.000,0.000>\n"));
    BOOST_TEST(!ctrl.homed());
}

// Losing the connection loses the homed fact with it: a reconnect (or a
// board that rebooted under us) has no position reference any more.
BOOST_AUTO_TEST_CASE(disconnecting_forgets_that_the_machine_was_homed)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    transport.simulateReceive(QByteArray("<Home|MPos:0.000,0.000,0.000>\n"));
    transport.simulateReceive(QByteArray("<Idle|MPos:0.000,0.000,0.000>\n"));
    BOOST_REQUIRE(ctrl.homed());

    ctrl.disconnectFromMachine();
    BOOST_TEST(!ctrl.homed());
}

// ─────────────────────────────────────────────────────────────────────
// FIXED -- rec 13 (second half): capabilities come from the LIVE session.
//
// MachineController read ControllerCapabilities once, from
// IControllerBackend::capabilitiesFor(profile), which answers from the
// dialect table alone. Every refinement GrblSession makes from the
// controller's own settings reply -- $20 soft limits, $22 homing -- was
// therefore dead code as far as validation was concerned: the homing
// warning fired even on a machine whose firmware says it has no homing
// switches at all, and `caps.physicalHoming` was not even refined by $22
// in the session.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_machine_with_homing_disabled_is_not_warned_about_homing)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    // $22=0: this controller has no homing cycle to run.
    transport.simulateReceive(QByteArray("$22=0\n"));

    const auto doc = makeCuttableDocument();
    ctrl.plan(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Validated);
    BOOST_TEST(!ctrl.capabilities().physicalHoming);
    for (const ValidationIssue& issue : ctrl.lastValidation().issues)
        BOOST_TEST(!issue.message.contains(QStringLiteral("homed")));
}

// ─────────────────────────────────────────────────────────────────────
// The origin chain's one unverifiable link, end to end: the canvas marker
// and every coordinate the compiler emits assume the frame the controller
// executes has its zero AT the configured origin corner. GrblCompiler
// asserts G54 but cannot zero it, so a work offset is the only evidence
// there is -- and GRBL reports WCO only every so often, so it can arrive
// after a plan was already judged clean.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_late_work_offset_report_re_judges_the_plan_on_screen)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineProfile profile = testProfile();
    // The controller's own travel, so checkWorkOffset() has a limit to
    // compare the offset bed against.
    profile.controllerSettings.maxTravelXMm.value = 300.0;
    profile.controllerSettings.maxTravelXMm.provenance = SettingProvenance::Manual;
    profile.controllerSettings.maxTravelYMm.value = 300.0;
    profile.controllerSettings.maxTravelYMm.provenance = SettingProvenance::Manual;

    MachineController ctrl;
    ctrl.setProfile(profile);
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    ctrl.plan(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Validated);

    const auto originWarnings = [&]() {
        int n = 0;
        for (const ValidationIssue& issue : ctrl.lastValidation().issues)
            if (issue.message.contains(QStringLiteral("G54/G92"))) ++n;
        return n;
    };
    BOOST_TEST(originWarnings() == 0);

    // A G92 half way across the bed, learned from a later status report:
    // the plan is re-judged rather than left showing the verdict it got
    // against an offset nobody had reported yet.
    transport.simulateReceive(
        QByteArray("<Idle|WPos:0.000,0.000,0.000|WCO:200.000,200.000,0.000>\n"));
    BOOST_TEST(originWarnings() == 2);
    // Still submittable: the absolute convention is the operator's to
    // confirm, so this never becomes a block.
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Validated);

    // And back to clean when the operator re-zeroes at the origin corner.
    transport.simulateReceive(
        QByteArray("<Idle|WPos:0.000,0.000,0.000|WCO:0.000,0.000,0.000>\n"));
    BOOST_TEST(originWarnings() == 0);
}

// ─────────────────────────────────────────────────────────────────────
// feat-operation-card-order.md §6: Preview, Virtual Machine and a
// physical Burn must share ONE sequence -- the Operation Flow's card
// order. They do by construction (all three go through
// machine::planJob with the placement MachineController resolved), and
// this is what pins it end to end: the G-code the device is actually
// streamed, read back as the order of the powers it is told to burn at.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(the_burn_and_the_preview_both_follow_the_card_order)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeTwoOperationDocument();
    const std::vector<double> asCarded = {900.0, 250.0};

    // Preview: the offline request, planned and compiled exactly as
    // SimulationBuilder does it for the pre-calculated timeline.
    MachineController::OfflineRequest offline = ctrl.prepareOffline(*doc);
    BOOST_REQUIRE(offline.ok());
    const cam::Toolpath planned =
        machine::planJob(offline.snapshot, offline.profile, offline.placement);
    const CompileResult compiled = offline.compiler->compile(planned, offline.profile);
    BOOST_REQUIRE(compiled.ok());
    QByteArray previewGcode;
    while (compiled.job->stream->hasNext()) previewGcode += compiled.job->stream->next();
    BOOST_TEST(spindleSequence(previewGcode) == asCarded);

    // Burn: the same sequence, in the bytes that reach the device.
    ctrl.submit(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Running);
    streamToCompletion(ctrl, transport);
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Completed);
    BOOST_TEST(spindleSequence(transport.sentData()) == asCarded);
}

// ...and dragging the cards into a new order changes that sequence, with
// nothing else about the document touched. This is the whole feature in
// one case: the model moved, so the machine runs it the other way round.
BOOST_AUTO_TEST_CASE(reordering_the_cards_reorders_the_streamed_gcode)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeTwoOperationDocument();

    // Exactly what ReorderOperationsCommand does to the document, plus the
    // camGeneration bump that goes with it.
    Operation moved = doc->operations[1];
    doc->operations.erase(doc->operations.begin() + 1);
    doc->operations.insert(doc->operations.begin(), std::move(moved));
    ++doc->camGeneration;

    transport.clearSent();
    ctrl.submit(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Running);
    streamToCompletion(ctrl, transport);
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Completed);
    BOOST_TEST(spindleSequence(transport.sentData()) == std::vector<double>({250.0, 900.0}));
}

// ─────────────────────────────────────────────────────────────────────
// Job placement (feat-audid-origin.md §1-3), end to end through the
// controller: the user origin is captured from the reported position and
// kept in the application, a User Origin plan lands its anchor on it, a
// Current Position plan follows the head, and nothing about it reaches the
// controller as G10/G92.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(set_origin_captures_the_reported_position_without_touching_the_controller)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);
    BOOST_TEST(!ctrl.userOrigin().has_value());

    // The report that validated the connection carried MPos 0,0 -- a
    // position, so an origin can be captured from it -- but jog first.
    transport.simulateReceive(QByteArray("<Idle|MPos:40.000,60.000,0.000>\n"));
    transport.clearSent();
    BOOST_REQUIRE(ctrl.setWorkOrigin());
    BOOST_REQUIRE(ctrl.userOrigin().has_value());
    BOOST_TEST(ctrl.userOrigin()->x == 40000);
    BOOST_TEST(ctrl.userOrigin()->y == 60000);
    BOOST_TEST(!ctrl.userOriginStale());
    // Nothing went to the controller: its G54 is its own.
    BOOST_TEST(transport.sentData().isEmpty());

    // "Go to origin" is a rapid to that point, mapped through the profile
    // (TopLeft here, so work == device).
    ctrl.moveToWorkOrigin();
    BOOST_TEST(transport.sentData().contains("G90 G0 X40.0000 Y60.0000"));
    BOOST_TEST(!transport.sentData().contains("G10"));

    // A disconnect keeps the origin but can no longer vouch for it; a
    // completed homing cycle on the next connection can.
    ctrl.disconnectFromMachine();
    BOOST_REQUIRE(ctrl.userOrigin().has_value());
    BOOST_TEST(ctrl.userOriginStale());
    connectAndValidate(ctrl, transport);
    transport.simulateReceive(QByteArray("<Home|MPos:0.000,0.000,0.000>\n"));
    transport.simulateReceive(QByteArray("<Idle|MPos:0.000,0.000,0.000>\n"));
    BOOST_TEST(!ctrl.userOriginStale());

    ctrl.clearWorkOrigin();
    BOOST_TEST(!ctrl.userOrigin().has_value());

    // Negative / out-of-bed controller coordinates must never be captured as a
    // user origin: CommandGuard enforces [0, bed] in device coordinates, so a
    // negative origin would break subsequent jobs and moves.
    transport.simulateReceive(QByteArray("<Idle|MPos:-25.000,-10.000,0.000>\n"));
    BOOST_TEST(!ctrl.setWorkOrigin());
    BOOST_TEST(!ctrl.userOrigin().has_value());
}

BOOST_AUTO_TEST_CASE(a_user_origin_plan_lands_its_job_origin_point_on_the_origin)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineProfile profile = testProfile();
    profile.user.startFrom = StartFrom::UserOrigin;
    profile.user.jobOrigin = cam::JobOrigin::Center;

    MachineController ctrl;
    ctrl.setProfile(profile);
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();

    // No origin yet: blocked (Error), never silently burning at the home corner.
    ctrl.plan(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Invalid);
    int missingOriginErrors = 0;
    for (const ValidationIssue& issue : ctrl.lastValidation().issues)
        if (issue.severity == ValidationSeverity::Error
            && issue.message.contains(QStringLiteral("no origin has been set"))) ++missingOriginErrors;
    BOOST_TEST(missingOriginErrors == 1);

    transport.simulateReceive(QByteArray("<Idle|MPos:100.000,120.000,0.000>\n"));
    BOOST_REQUIRE(ctrl.setWorkOrigin());

    // The plan on screen is re-placed rather than dropped: its centre is now
    // the origin, Frame would trace it there, and the error is gone.
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Validated);
    const geometry::RectUm bounds = ctrl.lastToolpath().bounds;
    BOOST_TEST((bounds.left + bounds.right) / 2 == 100000);
    BOOST_TEST((bounds.top + bounds.bottom) / 2 == 120000);
    missingOriginErrors = 0;
    for (const ValidationIssue& issue : ctrl.lastValidation().issues)
        if (issue.message.contains(QStringLiteral("no origin has been set"))) ++missingOriginErrors;
    BOOST_TEST(missingOriginErrors == 0);

    // A fresh plan agrees with the re-placed one.
    ctrl.plan(*doc);
    settlePlan(ctrl);
    BOOST_TEST(ctrl.lastToolpath().bounds.left == bounds.left);
    BOOST_TEST(ctrl.lastToolpath().bounds.top == bounds.top);

    // Switching to Absolute Coords puts the design back where it is drawn:
    // the re-placed plan is the plan a fresh Absolute Coords plan produces.
    ctrl.setPlacement(StartFrom::AbsoluteCoords, cam::JobOrigin::Center);
    const geometry::RectUm replaced = ctrl.lastToolpath().bounds;
    BOOST_TEST(((replaced.left + replaced.right) / 2 != 100000));
    ctrl.plan(*doc);
    settlePlan(ctrl);
    BOOST_TEST(ctrl.lastToolpath().bounds.left == replaced.left);
    BOOST_TEST(ctrl.lastToolpath().bounds.top == replaced.top);

    // The G-code streamed is the placed job: compile what a submit would.
    ctrl.setPlacement(StartFrom::UserOrigin, cam::JobOrigin::TopLeft);
    transport.clearSent();
    ctrl.submit(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Running);
    const QByteArray sent = transport.sentData();
    BOOST_TEST(sent.contains("X100Y120"));
    BOOST_TEST(!sent.contains("G10"));
    BOOST_TEST(!sent.contains("G92"));
}

BOOST_AUTO_TEST_CASE(a_current_position_plan_follows_the_head)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineProfile profile = testProfile();
    profile.user.startFrom = StartFrom::CurrentPosition;
    profile.user.jobOrigin = cam::JobOrigin::TopLeft;

    MachineController ctrl;
    ctrl.setProfile(profile);
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    transport.simulateReceive(QByteArray("<Idle|MPos:50.000,50.000,0.000>\n"));
    ctrl.plan(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Validated);
    BOOST_TEST(ctrl.lastToolpath().bounds.left == 50000);
    BOOST_TEST(ctrl.lastToolpath().bounds.top == 50000);

    // The head moves: the plan moves with it, still validated.
    transport.simulateReceive(QByteArray("<Idle|MPos:80.000,30.000,0.000>\n"));
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Validated);
    BOOST_TEST(ctrl.lastToolpath().bounds.left == 80000);
    BOOST_TEST(ctrl.lastToolpath().bounds.top == 30000);

    // Placed past the bed it is refused, where the same job in Absolute
    // Coords would have passed.
    transport.simulateReceive(QByteArray("<Idle|MPos:280.000,280.000,0.000>\n"));
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Invalid);
}

// On a BottomLeft machine (the GRBL diode default), `home` is (0, bedH) in
// work space. Falling back to TopLeft there threw the entire job off the
// bottom of the bed; the corner anchor has to match `home` (BottomLeft).
BOOST_AUTO_TEST_CASE(bottom_left_origin_fallback_keeps_job_inside_bed)
{
    ensureBackend();
    MachineProfile profile = testProfile();
    profile.id = 77;
    profile.hardware.origin = machine::OriginCorner::BottomLeft;
    profile.user.startFrom = StartFrom::UserOrigin;
    profile.user.jobOrigin = cam::JobOrigin::Center;

    MachineController ctrl;
    ctrl.setProfile(profile);

    const machine::JobPlacement placement = ctrl.resolvePlacement();
    BOOST_TEST(placement.referenceAssumed);
    BOOST_TEST(!placement.headPositionKnown);
    BOOST_TEST((placement.jobOrigin == cam::JobOrigin::BottomLeft));

    const auto doc = makeCuttableDocument();
    const MachineController::OfflineRequest offline = ctrl.prepareOffline(*doc);
    BOOST_REQUIRE(offline.ok());
    const cam::Toolpath planned =
        machine::planJob(offline.snapshot, offline.profile, offline.placement);
    BOOST_REQUIRE(!planned.bounds.isEmpty());
    const geometry::RectUm usable =
        makeMachineView(profile.hardware, profile.user).usableWorkArea();
    BOOST_TEST(planned.bounds.left >= usable.left);
    BOOST_TEST(planned.bounds.top >= usable.top);
    BOOST_TEST(planned.bounds.right <= usable.right);
    BOOST_TEST(planned.bounds.bottom <= usable.bottom);
}

// prepareOffline() for a connected physical machine must carry the controller's
// live `$n` motion/power settings and live carriage state into the offline
// request so Preview simulates the selected machine faithfully.
BOOST_AUTO_TEST_CASE(prepare_offline_merges_live_firmware_settings_for_physical_machine)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineProfile profile = testProfile();
    profile.id = 78;
    profile.controllerSettings.maxSpindleSpeed = {1000.0, SettingProvenance::Manual};

    MachineController ctrl;
    ctrl.setProfile(profile);
    connectAndValidate(ctrl, transport);

    transport.simulateReceive(QByteArray(
        "$11=0.025\n"
        "$30=255\n"
        "$110=4500.000\n"
        "$111=3600.000\n"
        "$120=350.000\n"
        "$121=250.000\n"
        "ok\n"));
    transport.simulateReceive(QByteArray("<Idle|MPos:42.500,31.250,0.000>\n"));

    const auto doc = makeCuttableDocument();
    const MachineController::OfflineRequest offline = ctrl.prepareOffline(*doc);
    BOOST_REQUIRE(offline.ok());
    BOOST_TEST(offline.machineConnected);
    BOOST_TEST(offline.placement.headPositionKnown);
    BOOST_TEST(offline.placement.headStart.x == 42500);
    BOOST_TEST(offline.placement.headStart.y == 31250);
    BOOST_REQUIRE(offline.profile.controllerSettings.maxSpindleSpeed.value.has_value());
    BOOST_TEST(*offline.profile.controllerSettings.maxSpindleSpeed.value == 255.0);
    BOOST_REQUIRE(offline.profile.controllerSettings.maxFeedXMmPerMin.value.has_value());
    BOOST_TEST(*offline.profile.controllerSettings.maxFeedXMmPerMin.value == 4500.0);
    BOOST_TEST(offline.profile.firmwareValues.value(120) == 350.0);
    BOOST_TEST(offline.profile.firmwareValues.value(121) == 250.0);
    BOOST_TEST(offline.profile.firmwareValues.value(11) == 0.025);
}

// Framing in Current Position mode with a non-TopLeft JobOrigin (e.g. Center)
// must return the head to the starting reference point so that clicking Frame
// and then Start burns at the EXACT framed location instead of drifting by
// (TopLeft - JobOrigin). Also verifies BottomLeft mapping end-to-end.
BOOST_AUTO_TEST_CASE(frame_in_current_position_returns_head_to_reference_and_preserves_placement)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineProfile profile = testProfile(); // 300 x 300 mm
    profile.hardware.origin = machine::OriginCorner::BottomLeft;
    profile.user.startFrom = StartFrom::CurrentPosition;
    profile.user.jobOrigin = cam::JobOrigin::Center;

    MachineController ctrl;
    ctrl.setProfile(profile);
    connectAndValidate(ctrl, transport);

    // Put head at device (150, 150) == work (150, 150) on a 300x300 BottomLeft bed.
    transport.simulateReceive(QByteArray("<Idle|MPos:150.000,150.000,0.000>\n"));
    const auto doc = makeCuttableDocument();

    transport.clearSent();
    BOOST_REQUIRE(ctrl.frame(*doc));
    settlePlan(ctrl);
    const QByteArray framed = transport.sentData();
    BOOST_TEST(framed.contains("M5"));
    BOOST_TEST(framed.contains("G21"));
    BOOST_TEST(framed.contains("G90"));
    BOOST_TEST(framed.contains("G54"));
    // 4 corners + close + return to reference (150, 150) = 6 rapids.
    BOOST_TEST(framed.count("G0 X") == 6);
    BOOST_TEST(framed.trimmed().endsWith("G0 X150.0000 Y150.0000"));

    // Simulate GRBL finishing the frame at (150, 150) and then submitting the job.
    transport.simulateReceive(QByteArray("<Idle|MPos:150.000,150.000,0.000>\n"));
    transport.clearSent();
    ctrl.submit(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Running);
    const geometry::RectUm bounds = ctrl.lastToolpath().bounds;
    BOOST_TEST((bounds.left + bounds.right) / 2 == 150000);
    BOOST_TEST((bounds.top + bounds.bottom) / 2 == 150000);
    // The compiled job in Current Position mode also ends by returning to (150, 150)
    // so a repeat pass lands on the exact same spot.
    const auto* ret = std::get_if<cam::ControlOp>(&ctrl.lastToolpath().segments.back().geom);
    BOOST_REQUIRE(ret != nullptr);
    BOOST_TEST(ret->kind == cam::ControlOp::Goto);
    BOOST_TEST((ret->at == geometry::PointUm{150000, 150000}));
}

// Nothing may be framed when validation blocks the job (e.g. UserOrigin
// unset), and BurnWorkspaceScreen must not mark Framed=Yes for it.
//
// frame()'s own bool stopped being able to say that when planning moved off
// the UI thread -- it now means "accepted for preparation", and the refusal
// happens a worker hop later. frameDispatched() is what the screen keys
// Framed=Yes off instead, so that is what this asserts on.
BOOST_AUTO_TEST_CASE(frame_dispatches_nothing_when_user_origin_is_unset)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineProfile profile = testProfile();
    profile.user.startFrom = StartFrom::UserOrigin;
    profile.user.jobOrigin = cam::JobOrigin::Center;

    MachineController ctrl;
    ctrl.setProfile(profile);
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    transport.clearSent();
    QSignalSpy dispatched(&ctrl, &MachineController::frameDispatched);
    QSignalSpy errors(&ctrl, &MachineController::deviceError);
    ctrl.frame(*doc);
    settlePlan(ctrl);

    BOOST_TEST(dispatched.count() == 0);
    BOOST_TEST(errors.count() == 1); // and it says why
    BOOST_TEST(transport.sentData().isEmpty());
}

// Soft reset (Stop / Reset -> 0x18) and unexpected controller reboots lose
// step position without dropping the transport: homing and lastPosition must
// be cleared and any captured UserOrigin marked stale.
BOOST_AUTO_TEST_CASE(soft_reset_and_unexpected_reboot_invalidate_homing_position_and_user_origin)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    // Home the machine, move, and capture a user origin.
    transport.simulateReceive(QByteArray("<Home|MPos:0.000,0.000,0.000>\n"));
    transport.simulateReceive(QByteArray("<Idle|MPos:40.000,60.000,0.000>\n"));
    BOOST_REQUIRE(ctrl.homed());
    BOOST_REQUIRE(ctrl.setWorkOrigin());
    BOOST_REQUIRE(!ctrl.userOriginStale());
    BOOST_REQUIRE(ctrl.lastPosition().has_value());

    // Stop / Reset sends 0x18: position & homing are lost immediately.
    ctrl.stopJob();
    BOOST_TEST(!ctrl.homed());
    BOOST_TEST(!ctrl.lastPosition().has_value());
    BOOST_TEST(ctrl.userOriginStale());

    // Re-home clears staleness, then an unexpected reboot invalidates again.
    transport.simulateReceive(QByteArray("<Home|MPos:0.000,0.000,0.000>\n"));
    transport.simulateReceive(QByteArray("<Idle|MPos:40.000,60.000,0.000>\n"));
    BOOST_REQUIRE(ctrl.homed());
    BOOST_REQUIRE(!ctrl.userOriginStale());
    BOOST_REQUIRE(ctrl.lastPosition().has_value());

    transport.simulateReceive(QByteArray("Grbl 1.1h ['$' for help]\n"));
    QCoreApplication::processEvents();
    BOOST_TEST(!ctrl.homed());
    BOOST_TEST(!ctrl.lastPosition().has_value());
    BOOST_TEST(ctrl.userOriginStale());
}

// When margins are configured on a BottomLeft machine, the offline preview
// fallback corner must land inside usableWorkArea(), not at raw device (0,0).
BOOST_AUTO_TEST_CASE(bottom_left_origin_fallback_with_margins_stays_inside_usable_area)
{
    ensureBackend();
    MachineProfile profile = testProfile();
    profile.id = 79;
    profile.hardware.origin = machine::OriginCorner::BottomLeft;
    profile.user.marginXMm = 15.0;
    profile.user.marginYMm = 10.0;
    profile.user.startFrom = StartFrom::UserOrigin;
    profile.user.jobOrigin = cam::JobOrigin::Center;

    MachineController ctrl;
    ctrl.setProfile(profile);

    const auto doc = makeCuttableDocument();
    const MachineController::OfflineRequest offline = ctrl.prepareOffline(*doc);
    BOOST_REQUIRE(offline.ok());
    const cam::Toolpath planned =
        machine::planJob(offline.snapshot, offline.profile, offline.placement);
    BOOST_REQUIRE(!planned.bounds.isEmpty());
    const geometry::RectUm usable =
        makeMachineView(profile.hardware, profile.user).usableWorkArea();
    BOOST_TEST(planned.bounds.left >= usable.left);
    BOOST_TEST(planned.bounds.top >= usable.top);
    BOOST_TEST(planned.bounds.right <= usable.right);
    BOOST_TEST(planned.bounds.bottom <= usable.bottom);
}

// Recovering from an Alarm via Home (`$H`) when a plan is already Invalid:
// `$H`'s `ok` arrives before the post-homing `<Idle>` status report, so
// completeHoming() revalidates while m_alarmed is still true. The subsequent
// `<Idle>` that clears m_alarmed must revalidate again so the plan moves to
// Validated instead of staying stuck in Invalid.
BOOST_AUTO_TEST_CASE(homing_out_of_alarm_revalidates_plan_when_idle_arrives)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    // Put the controller in Alarm, then plan: validation must block (Invalid).
    transport.simulateReceive(QByteArray("<Alarm|MPos:0.000,0.000,0.000>\n"));
    const auto doc = makeCuttableDocument();
    ctrl.plan(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Invalid);

    // Home succeeds: `ok` lands first (sets m_homed, while m_alarmed is still
    // true), then `<Idle>` arrives and clears m_alarmed -> plan becomes Validated.
    transport.clearSent();
    ctrl.home();
    BOOST_REQUIRE(transport.sentData().contains("$H"));
    transport.simulateReceive(QByteArray("ok\n"));
    BOOST_TEST(ctrl.homed());
    transport.simulateReceive(QByteArray("<Idle|MPos:0.000,0.000,0.000>\n"));
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Validated);
}

// ─────────────────────────────────────────────────────────────────────
// 01-p0-async-plan-compile.md: THE PLANNING PIPELINE IS ASYNCHRONOUS.
//
// plan(), frame() and submit() used to run cam stages 1-5 inside the click
// -- buildToolpath, inner-first, overlap removal, travel sequencing,
// JobValidator and GrblCompiler, all on the UI thread. On a raster document
// that is seconds of a frozen window with no way to call it off. They now
// capture stage 1 and hand the rest to MachineController's own worker, which
// makes three things testable that were not even expressible before: that a
// verb returns before its outcome exists, that a superseded calculation can
// never land on the state that replaced it, and that a plan somebody else
// already made can be burned without being made again.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(planning_is_announced_before_it_has_an_answer)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    QSignalSpy lifecycle(&ctrl, &MachineController::lifecycleStateChanged);

    ctrl.plan(*doc);
    // The verb has returned and NOTHING has been calculated yet: this is the
    // state the UI paints "Planning…" from.
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Planning);
    BOOST_TEST(ctrl.lastToolpath().segments.empty());

    settlePlan(ctrl);
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Validated);
    BOOST_TEST(ctrl.lastToolpath().segments.size() == 4u);
    // Planning -> Planned -> Validated, in that order, so a panel that only
    // listens to this signal sees the whole episode.
    BOOST_REQUIRE(lifecycle.count() >= 3);
    BOOST_TEST(lifecycle.at(0).at(0).value<JobLifecycleState>() == JobLifecycleState::Planning);
}

// A submit goes through Compiling on its way out, reported while the compile
// is still running rather than after it: the operator is told which of the
// two waits they are in.
BOOST_AUTO_TEST_CASE(submitting_reports_compiling_before_the_job_goes_out)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    QSignalSpy lifecycle(&ctrl, &MachineController::lifecycleStateChanged);

    ctrl.submit(*doc);
    // The verb has returned and the job has not been planned, let alone
    // compiled or sent. Asserted on the lifecycle rather than on the
    // transport, because reading sentData() pumps the event loop and would
    // therefore let the very pipeline it is checking run to completion --
    // cancelling_a_pending_submit_never_starts_the_laser is where "nothing
    // went out" is pinned down.
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Planning);

    settlePlan(ctrl);
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Running);
    BOOST_TEST(transport.sentData().contains("G21"));

    std::vector<JobLifecycleState> states;
    for (int i = 0; i < lifecycle.count(); ++i)
        states.push_back(lifecycle.at(i).at(0).value<JobLifecycleState>());
    const auto saw = [&states](JobLifecycleState state) {
        return std::find(states.begin(), states.end(), state) != states.end();
    };
    BOOST_TEST(saw(JobLifecycleState::Planning));
    BOOST_TEST(saw(JobLifecycleState::Compiling));
    BOOST_TEST(saw(JobLifecycleState::Queued));
    BOOST_TEST(saw(JobLifecycleState::Running));
    // ...and NOT backwards through Planned on the way: a panel reading this
    // would blink "Planned" between "Compiling" and "Queued".
    BOOST_TEST(!saw(JobLifecycleState::Planned));
}

// A second plan supersedes the first, and the first can never land on it.
// Both documents are planned from the same controller; only the second
// document's job may survive.
BOOST_AUTO_TEST_CASE(a_superseded_plan_never_overwrites_the_one_that_replaced_it)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto big = makeCuttableDocument();            // ~132 mm square
    const auto small = makeCuttableDocument();
    LayerTreeNode* node = small->nodeAt(0);
    BOOST_REQUIRE(node != nullptr && node->layer && node->layer->shapeData);
    node->layer->shapeData->transform.localToCanvas = QTransform(0.25, 0, 0, -0.25, -0.125, 0.125);

    ctrl.plan(*big);
    ctrl.plan(*small); // the operator changed their mind before the first landed
    settlePlan(ctrl);

    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Validated);
    // The SMALL document's job, whichever calculation finished first.
    const geometry::RectUm bounds = ctrl.lastToolpath().bounds;
    BOOST_TEST(bounds.width() < 70000);
}

// invalidatePlan() while the worker is still planning: the document changed
// under the calculation, so its result is exactly the stale snapshot
// invalidatePlan() exists to refuse.
BOOST_AUTO_TEST_CASE(invalidating_a_plan_in_flight_leaves_nothing_behind)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    ctrl.plan(*doc);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Planning);

    ctrl.invalidatePlan();
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Idle);

    // ...and it stays Idle: the calculation that was running cannot arm
    // Submit behind the edit that dropped it.
    settlePlan(ctrl);
    for (int i = 0; i < 50; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Idle);
    BOOST_TEST(ctrl.lastToolpath().segments.empty());
}

// Cancel during preparation: the operator closed the Burn workspace, or
// pressed Cancel on it, while the job was being planned or compiled. Nothing
// may reach the machine afterwards.
BOOST_AUTO_TEST_CASE(cancelling_a_pending_submit_never_starts_the_laser)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    transport.clearSent();
    ctrl.submit(*doc);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Planning);

    ctrl.cancelPendingPlan();
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Idle);

    settlePlan(ctrl);
    for (int i = 0; i < 50; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Idle);
    BOOST_TEST(transport.sentData().isEmpty());
}

// cancelPendingPlan() with nothing being prepared is a no-op rather than a
// way to drop a plan that is sitting there validated.
BOOST_AUTO_TEST_CASE(cancelling_with_nothing_pending_keeps_the_plan_on_screen)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    ctrl.plan(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Validated);

    ctrl.cancelPendingPlan();
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Validated);
    BOOST_TEST(ctrl.lastToolpath().segments.size() == 4u);
}

// plan() during a run is ignored. It had no guard of its own -- every caller
// had to remember one, and MainWindow did not -- so a Plan click during a
// burn overwrote the toolpath the Spooler was streaming and knocked the
// lifecycle out of Running from under it.
BOOST_AUTO_TEST_CASE(planning_during_a_run_is_ignored)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    ctrl.submit(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Running);
    const geometry::RectUm running = ctrl.lastToolpath().bounds;

    const auto other = makeCuttableDocument();
    LayerTreeNode* node = other->nodeAt(0);
    BOOST_REQUIRE(node != nullptr && node->layer && node->layer->shapeData);
    node->layer->shapeData->transform.localToCanvas = QTransform(0.25, 0, 0, -0.25, -0.125, 0.125);

    ctrl.plan(*other);
    settlePlan(ctrl);
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Running);
    BOOST_TEST(ctrl.lastToolpath().bounds.width() == running.width());

    streamToCompletion(ctrl, transport);
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Completed);
}

// submitPrepared(): the Burn workspace's whole reason for existing. The run
// it draws is calculated by the Preview's pipeline (planJob + compile, off
// the UI thread) and then handed over -- so the controller validates and
// compiles it, and resolves/generates/sequences NOTHING a second time. The
// bytes that reach the device have to be the same ones submit() would send.
BOOST_AUTO_TEST_CASE(submitting_a_prepared_plan_streams_it_without_replanning)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeTwoOperationDocument();

    // Exactly what BurnWorkspaceDialog gets from PreviewController: stage 1
    // on this thread, planJob on a worker, and the placement/delta it used.
    MachineController::OfflineRequest offline = ctrl.prepareOffline(*doc);
    BOOST_REQUIRE(offline.ok());
    geometry::PointUm placementDelta;
    auto prepared = std::make_shared<cam::Toolpath>(
        machine::planJob(offline.snapshot, offline.profile, offline.placement,
                         offline.overlapRemoval, nullptr, &placementDelta));
    BOOST_REQUIRE(!prepared->segments.empty());

    // The reference the handed-over plan is compared against: nothing about
    // the document or the machine moved, so it must be burned as it stands.
    const geometry::RectUm handedOver = prepared->bounds;

    transport.clearSent();
    ctrl.submitPrepared(prepared, offline.placement, placementDelta);
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Planning);
    settlePlan(ctrl);

    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Running);
    // The controller's plan IS the one it was given, not a rebuild of it.
    BOOST_TEST(ctrl.lastToolpath().bounds.left == handedOver.left);
    BOOST_TEST(ctrl.lastToolpath().bounds.right == handedOver.right);

    // ...and it streams in the card order, same as a plain submit does. Read
    // after the run rather than during it: GrblSession only has the first
    // flow-control window's worth of lines out until the acks come back.
    streamToCompletion(ctrl, transport);
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Completed);
    BOOST_TEST(spindleSequence(transport.sentData()) == std::vector<double>({900.0, 250.0}));
}

// A prepared plan is validated against the facts as they are NOW, not as they
// were when it was built: a machine that disconnected while the run was being
// calculated must refuse it exactly as submit() does.
BOOST_AUTO_TEST_CASE(a_prepared_plan_is_revalidated_before_it_is_sent)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    MachineController::OfflineRequest offline = ctrl.prepareOffline(*doc);
    BOOST_REQUIRE(offline.ok());
    geometry::PointUm placementDelta;
    auto prepared = std::make_shared<cam::Toolpath>(
        machine::planJob(offline.snapshot, offline.profile, offline.placement,
                         offline.overlapRemoval, nullptr, &placementDelta));
    BOOST_REQUIRE(!prepared->segments.empty());

    ctrl.disconnectFromMachine();
    transport.clearSent();

    ctrl.submitPrepared(prepared, offline.placement, placementDelta);
    settlePlan(ctrl);
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Invalid);
    BOOST_TEST(transport.sentData().isEmpty());
}

// ...and it is re-PLACED before it is sent. In Current Position mode the head
// can move between the moment the run was calculated and the moment it is
// handed over (one status report is all it takes), and burning a job anchored
// where the head used to be is the one failure this verb could introduce that
// submit()'s own re-plan cannot.
BOOST_AUTO_TEST_CASE(a_prepared_plan_follows_the_head_that_moved_while_it_was_built)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineProfile profile = testProfile();
    profile.user.startFrom = StartFrom::CurrentPosition;
    profile.user.jobOrigin = cam::JobOrigin::TopLeft;

    MachineController ctrl;
    ctrl.setProfile(profile);
    connectAndValidate(ctrl, transport);

    transport.simulateReceive(QByteArray("<Idle|MPos:50.000,50.000,0.000>\n"));
    const auto doc = makeCuttableDocument();
    MachineController::OfflineRequest offline = ctrl.prepareOffline(*doc);
    BOOST_REQUIRE(offline.ok());
    geometry::PointUm placementDelta;
    auto prepared = std::make_shared<cam::Toolpath>(
        machine::planJob(offline.snapshot, offline.profile, offline.placement,
                         offline.overlapRemoval, nullptr, &placementDelta));
    BOOST_REQUIRE(!prepared->segments.empty());
    BOOST_REQUIRE(prepared->bounds.left == 50000);

    // The head moves while the run is being calculated.
    transport.simulateReceive(QByteArray("<Idle|MPos:80.000,30.000,0.000>\n"));

    ctrl.submitPrepared(prepared, offline.placement, placementDelta);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Running);
    // Moved with the head rather than burned 30 mm away from it.
    BOOST_TEST(ctrl.lastToolpath().bounds.left == 80000);
    BOOST_TEST(ctrl.lastToolpath().bounds.top == 30000);
}

// A job being PREPARED is a job in flight. Frame, Plan and a second Start all
// supersede whatever the worker is calculating -- which for a submit means the
// run the operator asked for is silently dropped and the laser never fires.
BOOST_AUTO_TEST_CASE(a_submit_being_prepared_is_not_superseded_by_frame_or_plan)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    transport.clearSent();
    ctrl.submit(*doc);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Planning);

    QSignalSpy dispatched(&ctrl, &MachineController::frameDispatched);
    BOOST_TEST(!ctrl.frame(*doc)); // refused, with a reason
    ctrl.plan(*doc);               // ignored
    ctrl.submit(*doc);             // ignored -- a double click on Start

    settlePlan(ctrl);
    // The job the operator asked for still started, and nothing traced an
    // outline on the way.
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Running);
    BOOST_TEST(dispatched.count() == 0);
    BOOST_TEST(transport.sentData().contains("G21"));

    streamToCompletion(ctrl, transport);
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Completed);
}


// Closing the Burn workspace while a job is being compiled is a stand-down,
// not a pause: BurnWorkspaceDialog::done() calls this, and without it the
// calculation ran on and the laser started seconds after the window the
// operator had just dismissed. Asserted here on the controller, which is
// where the guarantee actually lives.
//
// Cancelled from INSIDE the Compiling transition rather than from a polling
// loop: the two reports the worker posts (the stage, then the result) are
// separate queued events, so a handler for the first is guaranteed to run
// before the second is dispatched -- which is the only way to be certainly
// inside that stage for a job small enough to compile in microseconds.
BOOST_AUTO_TEST_CASE(cancelling_during_compiling_never_reaches_the_device)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    bool sawCompiling = false;
    QObject::connect(&ctrl, &MachineController::lifecycleStateChanged, &ctrl,
                     [&ctrl, &sawCompiling](JobLifecycleState state) {
        if (state != JobLifecycleState::Compiling) return;
        sawCompiling = true;
        ctrl.cancelPendingPlan();
    });

    const auto doc = makeCuttableDocument();
    transport.clearSent();
    ctrl.submit(*doc);
    settlePlan(ctrl);
    for (int i = 0; i < 50; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }

    BOOST_TEST(sawCompiling); // the stage really was announced
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Idle);
    BOOST_TEST(transport.sentData().isEmpty());
}

// Pressing Stop (MachineBottomPanel's stop button stays enabled while
// connected) during Planning or Compiling must cancel the pending submit too,
// otherwise the worker finishes compiling seconds later and fires the laser
// after the operator pressed Stop.
BOOST_AUTO_TEST_CASE(stopping_during_compiling_never_starts_the_laser)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    bool sawCompiling = false;
    QObject::connect(&ctrl, &MachineController::lifecycleStateChanged, &ctrl,
                     [&ctrl, &sawCompiling](JobLifecycleState state) {
        if (state != JobLifecycleState::Compiling) return;
        sawCompiling = true;
        ctrl.stopJob();
    });

    const auto doc = makeCuttableDocument();
    transport.clearSent();
    ctrl.submit(*doc);
    settlePlan(ctrl);
    for (int i = 0; i < 50; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }

    BOOST_TEST(sawCompiling);
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Aborted);
    // Soft reset (0x18) is fine; no job G-code may have gone out.
    BOOST_TEST(!transport.sentData().contains("G21"));
    BOOST_TEST(!transport.sentData().contains("M3"));
}

// Disconnecting during Compiling must stand down the pending submit rather
// than letting dispatchSubmit() skip the Ready check and transition through
// Compiled -> Queued -> Running against a dropped connection.
BOOST_AUTO_TEST_CASE(disconnecting_during_compiling_never_starts_the_laser)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    bool sawCompiling = false;
    QSignalSpy errors(&ctrl, &MachineController::deviceError);
    QObject::connect(&ctrl, &MachineController::lifecycleStateChanged, &ctrl,
                     [&ctrl, &sawCompiling](JobLifecycleState state) {
        if (state != JobLifecycleState::Compiling) return;
        sawCompiling = true;
        ctrl.disconnectFromMachine();
    });

    const auto doc = makeCuttableDocument();
    transport.clearSent();
    ctrl.submit(*doc);
    settlePlan(ctrl);
    for (int i = 0; i < 50; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }

    BOOST_TEST(sawCompiling);
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Idle);
    BOOST_TEST(errors.count() >= 1);
    BOOST_TEST(transport.sentData().isEmpty());
}

// Changing placement while Compiling invalidates the compiled coordinates:
// dispatchSubmit() must refuse to send the stale G-code and re-place the
// plan on screen instead.
BOOST_AUTO_TEST_CASE(placement_change_during_compiling_blocks_stale_submit)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineProfile profile = testProfile();
    profile.user.startFrom = StartFrom::CurrentPosition;
    profile.user.jobOrigin = cam::JobOrigin::TopLeft;

    MachineController ctrl;
    ctrl.setProfile(profile);
    connectAndValidate(ctrl, transport);
    transport.simulateReceive(QByteArray("<Idle|MPos:100.000,100.000,0.000>\n"));

    bool sawCompiling = false;
    QSignalSpy errors(&ctrl, &MachineController::deviceError);
    QObject::connect(&ctrl, &MachineController::lifecycleStateChanged, &ctrl,
                     [&ctrl, &sawCompiling](JobLifecycleState state) {
        if (state != JobLifecycleState::Compiling) return;
        sawCompiling = true;
        ctrl.setPlacement(StartFrom::CurrentPosition, cam::JobOrigin::Center);
    });

    const auto doc = makeCuttableDocument();
    transport.clearSent();
    ctrl.submit(*doc);
    settlePlan(ctrl);

    BOOST_TEST(sawCompiling);
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Validated);
    BOOST_TEST(errors.count() >= 1);
    BOOST_TEST(transport.sentData().isEmpty());
    // Re-placed to Center around (100, 100) rather than staying at TopLeft.
    const geometry::RectUm bounds = ctrl.lastToolpath().bounds;
    BOOST_TEST((bounds.left + bounds.right) / 2 == 100000);
    BOOST_TEST((bounds.top + bounds.bottom) / 2 == 100000);
}

// plan() during Paused must also be ignored without corrupting the paused run.
BOOST_AUTO_TEST_CASE(planning_during_paused_is_ignored)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    ctrl.submit(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Running);
    const geometry::RectUm running = ctrl.lastToolpath().bounds;

    ctrl.pauseJob();
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Paused);

    const auto other = makeCuttableDocument();
    LayerTreeNode* node = other->nodeAt(0);
    BOOST_REQUIRE(node != nullptr && node->layer && node->layer->shapeData);
    node->layer->shapeData->transform.localToCanvas = QTransform(0.25, 0, 0, -0.25, -0.125, 0.125);

    ctrl.plan(*other);
    settlePlan(ctrl);
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Paused);
    BOOST_TEST(ctrl.lastToolpath().bounds.width() == running.width());
}

// A plan whose placement or validation context changed while the worker was
// calculating (e.g. the operator set a User Origin during Planning) must
// reconcile against the live state on arrival rather than landing stale.
BOOST_AUTO_TEST_CASE(plan_reconciles_origin_set_while_planning)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineProfile profile = testProfile();
    profile.user.startFrom = StartFrom::UserOrigin;
    profile.user.jobOrigin = cam::JobOrigin::Center;

    MachineController ctrl;
    ctrl.setProfile(profile);
    connectAndValidate(ctrl, transport);
    transport.simulateReceive(QByteArray("<Idle|MPos:100.000,120.000,0.000>\n"));

    const auto doc = makeCuttableDocument();
    // UserOrigin is still unset when plan() starts.
    ctrl.plan(*doc);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Planning);

    // Set the origin synchronously while the worker is calculating.
    BOOST_REQUIRE(ctrl.setWorkOrigin());

    settlePlan(ctrl);
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Validated);
    const geometry::RectUm bounds = ctrl.lastToolpath().bounds;
    BOOST_TEST((bounds.left + bounds.right) / 2 == 100000);
    BOOST_TEST((bounds.top + bounds.bottom) / 2 == 120000);
}

// Builds a cuttable document with more than kAsyncValidateSegments (10,000)
// segments so revalidate() delegates JobValidator::validate to the worker
// thread (PlanIntent::Revalidate) without flapping the lifecycle through
// Planning. Also exercises ALARM arriving mid-submit on a larger job.
BOOST_AUTO_TEST_CASE(large_plan_revalidates_asynchronously_without_planning_flap)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineProfile profile = testProfile();
    profile.user.startFrom = StartFrom::CurrentPosition;
    profile.user.jobOrigin = cam::JobOrigin::TopLeft;

    MachineController ctrl;
    ctrl.setProfile(profile);
    connectAndValidate(ctrl, transport);
    transport.simulateReceive(QByteArray("<Idle|MPos:20.000,20.000,0.000>\n"));

    // One polyline with 10,500 short segments inside a 10x10 mm box.
    auto doc = std::make_unique<Document>();
    doc->size = QSize(1000, 1000);
    doc->resolutionDpi = 96.0;
    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Layer;
    node->layer = std::make_shared<Layer>();
    node->layer->owner = node.get();
    auto shapeData = std::make_shared<ShapeData>();
    VectorPath& path = shapeData->path;
    path.commands.reserve(10501);
    path.commands.push_back({PathCommandType::MoveTo, {0.0, 0.0}, {}, {}});
    for (int i = 1; i <= 10500; ++i) {
        const double x = (i % 100) * 0.001;
        const double y = (i / 100) * 0.001;
        path.commands.push_back({PathCommandType::LineTo, {x, y}, {}, {}});
    }
    shapeData->transform.localToCanvas = QTransform(1, 0, 0, -1, 0.0, 0.0);
    node->layer->shapeData = shapeData;
    doc->insertNodeAt(-1, std::move(node));

    Operation op;
    op.id = doc->allocateOperationId();
    op.process = OperationProcess::Cut;
    op.params.speedMmPerSec = 20.0;
    op.params.power01 = 0.5;
    op.params.powerMode = PowerMode::Constant;
    op.objects.push_back(ObjectRef{doc->nodeAt(0)->id});
    doc->operations.push_back(op);

    ctrl.plan(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Validated);
    BOOST_REQUIRE(ctrl.lastToolpath().segments.size() > 10000u);

    QSignalSpy lifecycle(&ctrl, &MachineController::lifecycleStateChanged);
    // Move head past the bed: triggers replacePlan() -> async Revalidate.
    transport.simulateReceive(QByteArray("<Idle|MPos:298.000,298.000,0.000>\n"));

    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < 10000 && ctrl.lifecycleState() != JobLifecycleState::Invalid) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Invalid);
    // Revalidation must NEVER flap the lifecycle through Planning.
    for (int i = 0; i < lifecycle.count(); ++i)
        BOOST_TEST(lifecycle.at(i).at(0).value<JobLifecycleState>() != JobLifecycleState::Planning);

    // Move head back inside the bed: async Revalidate returns to Validated.
    transport.simulateReceive(QByteArray("<Idle|MPos:20.000,20.000,0.000>\n"));
    clock.restart();
    while (clock.elapsed() < 10000 && ctrl.lifecycleState() != JobLifecycleState::Validated) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Validated);

    // An ALARM arriving while a submit of this job is in flight must fault the
    // lifecycle and prevent any G-code from reaching the transport.
    transport.clearSent();
    ctrl.submit(*doc);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Planning);
    transport.simulateReceive(QByteArray("ALARM:2\n"));
    settlePlan(ctrl);
    for (int i = 0; i < 50; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Faulted);
    BOOST_TEST(transport.sentData().isEmpty());
}

// cam::buildToolpath() polls the abort flag per operation and per object.
BOOST_AUTO_TEST_CASE(build_toolpath_honours_cancel_flag)
{
    const auto doc = makeTwoOperationDocument();
    const cam::JobSnapshot snapshot =
        cam::resolveJobSnapshot(*doc, 50, cam::documentWorkAreaUm(*doc));
    BOOST_REQUIRE(snapshot.operations.size() == 2u);

    std::atomic<bool> cancel{true};
    const cam::Toolpath cancelled = cam::buildToolpath(snapshot, &cancel);
    BOOST_TEST(cancelled.segments.empty());

    cancel.store(false);
    const cam::Toolpath full = cam::buildToolpath(snapshot, &cancel);
    BOOST_TEST(!full.segments.empty());
}

// ─────────────────────────────────────────────────────────────────────
// 02-p0-execution-contracts.md §2-§3: the session epoch.
//
// Every fact from the device crosses a thread boundary, so it arrives LATE
// -- and late is only harmless while it is still about the session that
// produced it. Nothing used to say which session a queued statusChanged,
// positionChanged or jobFinished belonged to, so picking a different machine
// in the combo left the NEW, disconnected profile holding the old board's
// position, its state, and an outcome for a run on a machine nobody was
// talking to any more.
//
// The feeder below is the whole point of the case: it pushes device bytes on
// the link thread and deliberately does NOT drain this one, so the facts are
// still sitting in MachineController's event queue when setProfile() runs --
// which is exactly the race, and the one thing SyncMockTransport's own
// simulateReceive() is built to avoid.
// ─────────────────────────────────────────────────────────────────────
namespace {

void feedWithoutDrainingTheFacade(MockTransport& transport, const QByteArray& data)
{
    QThread* thread = g_linkThread.load();
    BOOST_REQUIRE(thread != nullptr);
    QAbstractEventDispatcher* dispatcher = QAbstractEventDispatcher::instance(thread);
    BOOST_REQUIRE(dispatcher != nullptr);
    QMetaObject::invokeMethod(
        dispatcher, [&transport, data]() { transport.simulateReceive(data); },
        Qt::BlockingQueuedConnection);
}

} // namespace

BOOST_AUTO_TEST_CASE(a_profile_change_drops_the_old_sessions_queued_facts)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    // A board reporting a position and an alarm. Delivered to the session,
    // never to the facade.
    feedWithoutDrainingTheFacade(transport, QByteArray("<Alarm|MPos:50.000,60.000,0.000>\n"));
    feedWithoutDrainingTheFacade(transport, QByteArray("ALARM:2\n"));

    // The operator picks a different machine while all of that is in flight.
    MachineProfile other = testProfile();
    other.id = 2;
    other.name = QStringLiteral("Another Laser");
    ctrl.setProfile(other);

    // Now let everything land.
    for (int i = 0; i < 20; ++i) {
        flushLink();
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }

    BOOST_TEST(ctrl.profile().id == 2);
    BOOST_TEST(ctrl.connectionState() == ConnectionState::Disconnected);
    // The three things the stale facts used to write into the new machine's
    // state: where its head is, what it is doing, and whether a plan may be
    // submitted to it at all.
    BOOST_TEST(!ctrl.lastPosition().has_value());
    BOOST_TEST(!(ctrl.lastStatus().major == MachineStatus::Major::Alarm));
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Idle);
}

// The same race on the signal that moves the LIFECYCLE. A job outcome for a
// machine that has been swapped out turned the new profile's Idle into
// Aborted -- a run it never had, reported as stopped, with the Job panel's
// buttons following that lie.
BOOST_AUTO_TEST_CASE(a_profile_change_drops_the_old_sessions_job_outcome)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    ctrl.submit(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Running);

    // The controller alarms mid-run: the session faults the job and reports
    // it. None of that reaches the facade before the machine is swapped.
    feedWithoutDrainingTheFacade(transport, QByteArray("ALARM:2\n"));

    MachineProfile other = testProfile();
    other.id = 3;
    ctrl.setProfile(other);

    for (int i = 0; i < 20; ++i) {
        flushLink();
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }

    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Idle);
}

// Swapping profiles WHILE A JOB IS ACTIVELY RUNNING (without a prior alarm):
// DeviceLink::close(newEpoch) must tear down the outgoing session STILL under
// the old epoch, so disconnectDevice()'s own jobFinished(Aborted) and
// controllerReset() do not arrive stamped with the new epoch and turn the new
// profile's Idle into Aborted.
BOOST_AUTO_TEST_CASE(a_profile_change_mid_run_does_not_leak_teardown_abort)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);

    const auto doc = makeCuttableDocument();
    ctrl.submit(*doc);
    settlePlan(ctrl);
    BOOST_REQUIRE(ctrl.lifecycleState() == JobLifecycleState::Running);

    MachineProfile other = testProfile();
    other.id = 4;
    ctrl.setProfile(other);

    for (int i = 0; i < 20; ++i) {
        flushLink();
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }

    BOOST_TEST(ctrl.profile().id == 4);
    BOOST_TEST(ctrl.connectionState() == ConnectionState::Disconnected);
    BOOST_TEST(ctrl.lifecycleState() == JobLifecycleState::Idle);
    BOOST_TEST((ctrl.lastStatus().major == MachineStatus::Major::Disconnected));
}

// MachineController must refresh capabilities (and announce capabilitiesChanged)
// as soon as the controller reports $22=0/1, even with no plan on screen, so
// MachinePanel / MachineBottomPanel disable the Home button on machines that
// have no homing function, and MachineController::home() refuses to send `$H`.
BOOST_AUTO_TEST_CASE(capabilities_update_on_homing_setting_and_gate_home)
{
    ensureBackend();
    SyncMockTransport transport;
    g_transport = &transport;

    MachineController ctrl;
    int capSignals = 0;
    bool lastHomingCap = true;
    QObject::connect(&ctrl, &MachineController::capabilitiesChanged,
                     [&](const ControllerCapabilities& caps) {
                         ++capSignals;
                         lastHomingCap = caps.homing;
                     });

    ctrl.setProfile(testProfile());
    connectAndValidate(ctrl, transport);
    BOOST_TEST(ctrl.capabilities().homing);

    // Controller reports $22=0 (homing disabled) with no plan on screen.
    capSignals = 0;
    transport.simulateReceive(QByteArray("$22=0\nok\n"));
    for (int i = 0; i < 10 && ctrl.capabilities().homing; ++i) {
        flushLink();
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    BOOST_TEST(!ctrl.capabilities().homing);
    BOOST_TEST(capSignals >= 1);
    BOOST_TEST(!lastHomingCap);

    transport.clearSent();
    ctrl.home();
    flushLink();
    BOOST_TEST(!transport.sentData().contains("$H"));

    // Enabling $22=1 re-enables homing capability and allows home() again.
    capSignals = 0;
    transport.simulateReceive(QByteArray("$22=1\nok\n"));
    for (int i = 0; i < 10 && !ctrl.capabilities().homing; ++i) {
        flushLink();
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    BOOST_TEST(ctrl.capabilities().homing);
    BOOST_TEST(capSignals >= 1);
    BOOST_TEST(lastHomingCap);

    transport.clearSent();
    ctrl.home();
    flushLink();
    BOOST_TEST(transport.sentData().contains("$H"));
}
