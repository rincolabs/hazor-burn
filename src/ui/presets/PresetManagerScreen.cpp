#include "ui/presets/PresetManagerScreen.hpp"

#include "ui/rmlui/RmlUiTheme.hpp"

#include "core/AppPaths.hpp"
#include "machine/execution/MachineController.hpp"
#include "machine/profile/MachineHardware.hpp"
#include "machine/profile/MachineStore.hpp"
#include "operations/OperationLabels.hpp"
#include "operations/OperationParamsIO.hpp"
#include "presets/BuiltinPresetCatalog.hpp"
#include "ui/AppMessageDialog.hpp"
#include "presets/MachineModelStore.hpp"
#include "presets/MaterialStore.hpp"
#include "presets/PresetStore.hpp"
#include "presets/RuntimePresetService.hpp"

#include <RmlUi/Core/DataModelHandle.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/Variant.h>

#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

using operations::io::operationModeToString;
using operations::io::operationProcessToString;

namespace presetui {
namespace {

String text(const QString& value) { return value.toUtf8().constData(); }
QString qstr(const String& value) { return QString::fromUtf8(value.c_str()); }

// Any literal below that carries a non-ASCII character (the "\xC2\xB7"
// separator, "\xC3\x97", "\xE2\x86\x92") goes through QString::fromUtf8, never
// QStringLiteral: QStringLiteral is UTF-16, so it would read those UTF-8
// bytes as one QChar each and the dialog would render "\xC3\x82\xC2\xB7".

std::optional<double> num(const QString& s)
{
    QString t = s.trimmed();
    t.replace(QLatin1Char(','), QLatin1Char('.'));
    if (t.isEmpty()) return std::nullopt;
    bool ok = false;
    const double v = t.toDouble(&ok);
    return ok ? std::optional<double>(v) : std::nullopt;
}
std::optional<double> num(const String& s) { return num(qstr(s)); }

String fromNum(double v, int decimals = 2)
{
    return text(QString::number(v, 'f', decimals));
}

QString stripTrailingZeros(const QString& s)
{
    QString r = s;
    if (r.contains(QLatin1Char('.'))) {
        while (r.endsWith(QLatin1Char('0'))) r.chop(1);
        if (r.endsWith(QLatin1Char('.'))) r.chop(1);
    }
    return r;
}

String fromNumTrim(double v, int decimals = 3)
{
    return text(stripTrailingZeros(QString::number(v, 'f', decimals)));
}

const QStringList& materialCategories()
{
    static const QStringList list = {
        QStringLiteral("Wood"), QStringLiteral("Plywood"), QStringLiteral("MDF"),
        QStringLiteral("Acrylic"), QStringLiteral("Leather"), QStringLiteral("Paper"),
        QStringLiteral("Cardboard"), QStringLiteral("Fabric"), QStringLiteral("Metal"),
        QStringLiteral("Other")};
    return list;
}

// A preset names its process, and its mode only when it pins one: a generic
// Engrave recipe reads as "Engrave", not as "Engrave / Any".
QString opIdentityLabel(const OperationPreset& p)
{
    return p.mode ? operations::identityLabel(p.process, *p.mode)
                  : operations::processLabel(p.process);
}

// The filter value for a preset's category -- the three keys the Source
// combo offers (feat-preset-calc.md §6).
QString sourceKey(PresetOrigin origin)
{
    switch (origin) {
        case PresetOrigin::Builtin:    return QStringLiteral("builtin");
        case PresetOrigin::Calculated: return QStringLiteral("calculated");
        case PresetOrigin::User:       return QStringLiteral("user");
    }
    return QStringLiteral("user");
}

QString opBadgeCls(OperationProcess process)
{
    switch (process) {
        case OperationProcess::Cut:     return QStringLiteral("hz-badge err");
        case OperationProcess::Score:   return QStringLiteral("hz-badge warn");
        case OperationProcess::Engrave: return QStringLiteral("hz-badge info");
    }
    return QStringLiteral("hz-badge");
}

// The draft's mode as a real value, with the "any" entry resolved to the
// mode the created operation would actually run (defaultOperationMode), so
// the Raster group below shows the fields that recipe will be read for.
OperationMode opDraftMode(const String& process, const String& mode)
{
    const OperationProcess p = operations::io::operationProcessFromString(qstr(process));
    if (mode.empty()) return defaultOperationMode(p);
    const OperationMode m = operations::io::operationModeFromString(qstr(mode));
    return isOperationModeSelectable(p, m) ? m : defaultOperationMode(p);
}

bool opUsesInterval(OperationMode mode)
{
    return mode == OperationMode::Fill || mode == OperationMode::FillOffset
        || mode == OperationMode::ImageRaster;
}
bool opUsesScan(OperationMode mode) { return mode == OperationMode::ImageRaster; }
// Cut direction, kerf direction, perforation, overcut and the pauses are
// treatments of a traced CONTOUR -- cam/vector/ContourGen is the stage that
// honours them, and ToolpathBuilder only runs it on the Line branch.
bool opUsesLine(OperationMode mode) { return mode == OperationMode::Line; }
// Angle and cross-hatch belong to the scanline hatch and to nothing else:
// Fill Offset's concentric contours have no direction to set, and a raster's
// is ScanMethod's to state.
bool opUsesHatch(OperationMode mode) { return mode == OperationMode::Fill; }

String powerModeToUi(PowerMode m)
{
    switch (m) {
        case PowerMode::Constant: return "constant";
        case PowerMode::Dynamic:  return "dynamic";
        case PowerMode::Default:  return "default";
    }
    return "default";
}
PowerMode powerModeFromUi(const String& s)
{
    if (s == "constant") return PowerMode::Constant;
    if (s == "dynamic") return PowerMode::Dynamic;
    return PowerMode::Default;
}

// Crosshatch/Diagonal/Spiral have no traversal yet (RasterScan's phase-5
// boundary) and are not offered -- same restriction OperationFlowPanel/
// OperationCard already apply.
const std::vector<ScanMethod>& scanMethods()
{
    static const std::vector<ScanMethod> methods = {
        ScanMethod::HorizontalBidirectional, ScanMethod::HorizontalUnidirectional,
        ScanMethod::VerticalBidirectional, ScanMethod::VerticalUnidirectional};
    return methods;
}

QString positionTypeLabel(const QString& t)
{
    if (t == QLatin1String("parking")) return QStringLiteral("Parking");
    if (t == QLatin1String("loading")) return QStringLiteral("Loading");
    if (t == QLatin1String("focus")) return QStringLiteral("Focus");
    return QStringLiteral("Custom");
}

QString macroStepKindLabel(MacroStepType t)
{
    switch (t) {
        case MacroStepType::Move:  return QStringLiteral("Movement");
        case MacroStepType::GoTo:  return QStringLiteral("Go To Position");
        case MacroStepType::Power: return QStringLiteral("Set Laser Power");
        case MacroStepType::Dwell: return QStringLiteral("Dwell");
        case MacroStepType::Send:  return QStringLiteral("Send Command");
        case MacroStepType::Wait:  return QStringLiteral("Wait for Condition");
    }
    return {};
}
QString macroStepKindCls(MacroStepType t)
{
    switch (t) {
        case MacroStepType::Power: return QStringLiteral("hz-badge err");
        case MacroStepType::Send:  return QStringLiteral("hz-badge info");
        default: return QStringLiteral("hz-badge");
    }
}
QVariantMap macroStepBlankParams(MacroStepType t)
{
    QVariantMap p;
    switch (t) {
        case MacroStepType::Move:
            p[QStringLiteral("axis")] = QStringLiteral("X");
            p[QStringLiteral("distanceMm")] = QStringLiteral("10");
            p[QStringLiteral("feedMmPerMin")] = QStringLiteral("1000");
            p[QStringLiteral("moveMode")] = QStringLiteral("relative");
            break;
        case MacroStepType::GoTo:
            p[QStringLiteral("positionId")] = QStringLiteral("0");
            break;
        case MacroStepType::Power:
            p[QStringLiteral("powerPct")] = QStringLiteral("0");
            break;
        case MacroStepType::Dwell:
            p[QStringLiteral("ms")] = QStringLiteral("500");
            break;
        case MacroStepType::Send:
            p[QStringLiteral("command")] = QString();
            p[QStringLiteral("expect")] = QString();
            break;
        case MacroStepType::Wait:
            p[QStringLiteral("condition")] = QStringLiteral("idle");
            p[QStringLiteral("timeoutMs")] = QStringLiteral("5000");
            break;
    }
    return p;
}

QString cmdClass(const QString& raw)
{
    const QString c = raw.trimmed().toUpper();
    if (c.isEmpty()) return {};
    static const QRegularExpression moveRe(QStringLiteral("^G[0-3](\\s|$|[XYF])"));
    if (c.startsWith(QStringLiteral("$J")) || moveRe.match(c).hasMatch()
        || c.startsWith(QStringLiteral("G28")) || c.startsWith(QStringLiteral("G90"))
        || c.startsWith(QStringLiteral("G91")))
        return QStringLiteral("Movement");
    if (c.startsWith(QLatin1Char('$'))) return QStringLiteral("Configuration");
    static const QRegularExpression laserRe(QStringLiteral("^(M[345]\\b|S\\d)"));
    if (laserRe.match(c).hasMatch()) return QStringLiteral("Laser");
    return {};
}

QString macroStepSummary(const MacroStep& step, const std::vector<MachinePosition>& positions)
{
    const QVariantMap& p = step.params;
    switch (step.type) {
    case MacroStepType::Move: {
        const double d = p.value(QStringLiteral("distanceMm")).toDouble();
        return QStringLiteral("%1 %2%3 mm at %4 mm/min (%5)")
            .arg(p.value(QStringLiteral("axis")).toString())
            .arg(d >= 0 ? QStringLiteral("+") : QString())
            .arg(p.value(QStringLiteral("distanceMm")).toString())
            .arg(p.value(QStringLiteral("feedMmPerMin")).toString())
            .arg(p.value(QStringLiteral("moveMode")).toString());
    }
    case MacroStepType::GoTo: {
        const quint64 id = p.value(QStringLiteral("positionId")).toULongLong();
        for (const MachinePosition& pos : positions)
            if (pos.id == id)
                return QStringLiteral("%1  (X %2, Y %3)").arg(pos.name)
                    .arg(units::umToMm(pos.point.x)).arg(units::umToMm(pos.point.y));
        return QStringLiteral("Missing position");
    }
    case MacroStepType::Power: {
        const double pct = p.value(QStringLiteral("powerPct")).toDouble();
        return QStringLiteral("%1%%2").arg(p.value(QStringLiteral("powerPct")).toString())
            .arg(pct == 0.0 ? QStringLiteral(" (laser off)") : QString());
    }
    case MacroStepType::Dwell:
        return QStringLiteral("%1 ms").arg(p.value(QStringLiteral("ms")).toString());
    case MacroStepType::Send: {
        const QString cmd = p.value(QStringLiteral("command")).toString();
        const QString expect = p.value(QStringLiteral("expect")).toString();
        return (cmd.isEmpty() ? QStringLiteral("(empty)") : cmd)
            + (expect.isEmpty() ? QString() : QString::fromUtf8("  \xE2\x86\x92  expect %1").arg(expect));
    }
    case MacroStepType::Wait:
        return QStringLiteral("%1, timeout %2 ms")
            .arg(p.value(QStringLiteral("condition")).toString() == QLatin1String("idle")
                ? QStringLiteral("Controller is Idle") : QStringLiteral("Planner buffer empty"))
            .arg(p.value(QStringLiteral("timeoutMs")).toString());
    }
    return {};
}

// Mirrors the design's own per-step validation (PresetManager.dc.html's
// stepError()); kept here rather than in PresetStore because it is UI
// policy (what a step must look like to be worth saving), not a storage
// invariant.
QString macroStepError(const MacroStep& step, const std::vector<MachinePosition>& positions)
{
    const QVariantMap& p = step.params;
    switch (step.type) {
    case MacroStepType::Move: {
        if (!num(p.value(QStringLiteral("distanceMm")).toString()))
            return QStringLiteral("Distance must be a number.");
        const auto feed = num(p.value(QStringLiteral("feedMmPerMin")).toString());
        if (!feed || *feed <= 0.0)
            return QStringLiteral("Feed rate must be greater than 0 mm/min.");
        break;
    }
    case MacroStepType::GoTo: {
        const quint64 id = p.value(QStringLiteral("positionId")).toULongLong();
        const bool found = std::any_of(positions.begin(), positions.end(),
            [id](const MachinePosition& pos) { return pos.id == id; });
        if (!found) return QStringLiteral("This step points to a position that does not exist on this machine.");
        break;
    }
    case MacroStepType::Power: {
        const auto pct = num(p.value(QStringLiteral("powerPct")).toString());
        if (!pct || *pct < 0.0 || *pct > 100.0) return QStringLiteral("Power must be 0-100%.");
        break;
    }
    case MacroStepType::Dwell: {
        static const QRegularExpression intRe(QStringLiteral("^\\d+$"));
        if (!intRe.match(p.value(QStringLiteral("ms")).toString()).hasMatch())
            return QStringLiteral("Duration must be a whole number of milliseconds.");
        break;
    }
    case MacroStepType::Send: {
        if (cmdClass(p.value(QStringLiteral("command")).toString()).isEmpty())
            return QStringLiteral(
                "Unknown or unsupported command. Use a $ setting, a G0-G3/$J move or M3/M4/M5/S.");
        break;
    }
    case MacroStepType::Wait: {
        static const QRegularExpression intRe(QStringLiteral("^\\d+$"));
        const QString t = p.value(QStringLiteral("timeoutMs")).toString();
        if (!intRe.match(t).hasMatch() || t.toLongLong() <= 0)
            return QStringLiteral("Timeout must be a positive whole number.");
        break;
    }
    }
    return {};
}

} // namespace

// =========================================================================

PresetManagerScreen::PresetManagerScreen(PresetManagerMode mode, MachineId initialMachineId,
                                         MaterialId jobMaterialId, MachineController* controller, QObject* parent)
    : RmlUiScreen(parent)
    , m_mode(mode)
    , m_jobMaterialId(jobMaterialId)
    , m_controller(controller)
{
    m_selectMode = mode != PresetManagerMode::Manage;
    m_showLibrary = !m_selectMode;

    m_modelDraft.onEdited = [this]() { markEdited(PresetCategory::Models); };
    m_matDraft.onEdited = [this]() { markEdited(PresetCategory::Materials); };
    m_opDraft.onEdited = [this]() { markEdited(PresetCategory::Operations); };
    m_flowDraft.onEdited = [this]() { markEdited(PresetCategory::Flows); };
    m_posDraft.onEdited = [this]() { markEdited(PresetCategory::Positions); };
    m_macDraft.onEdited = [this]() { markEdited(PresetCategory::Macros); };
    // The step draft is the selected MacroStep's editable copy, so an edit
    // has to land back in m_macSteps -- that list, not the draft, is what
    // saveCurrent() writes.
    m_macStepDraft.onEdited = [this]() {
        applyMacroStepDraftToSelection();
        markEdited(PresetCategory::Macros);
    };
    // The step editor's three <select>s resolve to their first option on the
    // document's first update and write it back; starting the draft on those
    // same values makes that write-back a no-op (see the drafts' comment).
    m_macStepDraft.axis = "X";
    m_macStepDraft.moveMode = "relative";
    m_macStepDraft.condition = "idle";

    connect(&MachineModelStore::instance(), &MachineModelStore::changed, this, [this]() { refresh(); });
    connect(&MaterialStore::instance(), &MaterialStore::changed, this, [this]() { refresh(); });
    connect(&PresetStore::instance(), &PresetStore::changed, this, [this]() { refresh(); });

    m_category = mode == PresetManagerMode::SelectOperation ? PresetCategory::Operations
               : mode == PresetManagerMode::SelectPosition ? PresetCategory::Positions
               : mode == PresetManagerMode::SelectFlow ? PresetCategory::Flows
               : PresetCategory::Materials;
    selectMachine(initialMachineId);
}

QString PresetManagerScreen::documentPath() const { return QStringLiteral(":/rmlui/presets/manager.rml"); }
QString PresetManagerScreen::modelName() const { return QStringLiteral("preset_manager"); }

QString PresetManagerScreen::windowTitle() const
{
    switch (m_mode) {
        case PresetManagerMode::SelectOperation: return tr("Select Operation Preset");
        case PresetManagerMode::SelectPosition:  return tr("Select Position");
        case PresetManagerMode::SelectFlow:       return tr("Select Operation Flow Preset");
        case PresetManagerMode::Manage:          return tr("Preset Manager");
    }
    return tr("Preset Manager");
}

QSize PresetManagerScreen::preferredSize() const { return QSize(1180, 660); }

void PresetManagerScreen::documentLoaded(Rml::ElementDocument*) { refresh(); }

// ---------------------------------------------------------------- bindModel

void PresetManagerScreen::bindModel(Rml::DataModelConstructor& constructor)
{
    if (auto h = constructor.RegisterStruct<CategoryNavRow>()) {
        h.RegisterMember("label", &CategoryNavRow::label);
        h.RegisterMember("sub", &CategoryNavRow::sub);
        h.RegisterMember("count", &CategoryNavRow::count);
        h.RegisterMember("current", &CategoryNavRow::current);
        h.RegisterMember("locked", &CategoryNavRow::locked);
    }
    // op_errors / op_used_by are plain string lists. An array type has to be
    // registered even when its element is a scalar, or `data-for` finds no
    // variable, never creates the iterator alias, and the row renders its
    // own "{{e}}" as literal text.
    constructor.RegisterArray<Rml::Vector<String>>();
    constructor.RegisterArray<Rml::Vector<CategoryNavRow>>();

    if (auto h = constructor.RegisterStruct<ListRow>()) {
        h.RegisterMember("name", &ListRow::name);
        h.RegisterMember("sub", &ListRow::sub);
        h.RegisterMember("tag", &ListRow::tag);
        h.RegisterMember("has_tag", &ListRow::hasTag);
        h.RegisterMember("tag_cls", &ListRow::tagCls);
        h.RegisterMember("selected", &ListRow::selected);
        h.RegisterMember("locked", &ListRow::locked);
    }
    constructor.RegisterArray<Rml::Vector<ListRow>>();

    if (auto h = constructor.RegisterStruct<PickerOption>()) {
        h.RegisterMember("value", &PickerOption::value);
        h.RegisterMember("label", &PickerOption::label);
        h.RegisterMember("selected", &PickerOption::selected);
    }
    constructor.RegisterArray<Rml::Vector<PickerOption>>();

    if (auto h = constructor.RegisterStruct<FilterChip>()) {
        h.RegisterMember("label", &FilterChip::label);
        h.RegisterMember("on", &FilterChip::on);
    }
    constructor.RegisterArray<Rml::Vector<FilterChip>>();

    if (auto h = constructor.RegisterStruct<RefRow>()) {
        h.RegisterMember("text", &RefRow::text);
    }
    constructor.RegisterArray<Rml::Vector<RefRow>>();

    if (auto h = constructor.RegisterStruct<MaterialOpRow>()) {
        h.RegisterMember("type", &MaterialOpRow::type);
        h.RegisterMember("type_cls", &MaterialOpRow::typeCls);
        h.RegisterMember("name", &MaterialOpRow::name);
        h.RegisterMember("summary", &MaterialOpRow::summary);
    }
    constructor.RegisterArray<Rml::Vector<MaterialOpRow>>();

    if (auto h = constructor.RegisterStruct<FlowStepRow>()) {
        h.RegisterMember("name", &FlowStepRow::name);
        h.RegisterMember("type_badge", &FlowStepRow::typeBadge);
        h.RegisterMember("type_badge_cls", &FlowStepRow::typeBadgeCls);
        h.RegisterMember("summary", &FlowStepRow::summary);
        h.RegisterMember("enabled", &FlowStepRow::enabled);
        h.RegisterMember("up_off", &FlowStepRow::upOff);
        h.RegisterMember("down_off", &FlowStepRow::downOff);
    }
    constructor.RegisterArray<Rml::Vector<FlowStepRow>>();

    if (auto h = constructor.RegisterStruct<PointDot>()) {
        h.RegisterMember("left", &PointDot::left);
        h.RegisterMember("top", &PointDot::top);
    }
    constructor.RegisterArray<Rml::Vector<PointDot>>();

    if (auto h = constructor.RegisterStruct<MacroStepRow>()) {
        h.RegisterMember("n", &MacroStepRow::n);
        h.RegisterMember("kind", &MacroStepRow::kind);
        h.RegisterMember("kind_cls", &MacroStepRow::kindCls);
        h.RegisterMember("summary", &MacroStepRow::summary);
        h.RegisterMember("enabled", &MacroStepRow::enabled);
        h.RegisterMember("color", &MacroStepRow::color);
        h.RegisterMember("border", &MacroStepRow::border);
        h.RegisterMember("background", &MacroStepRow::background);
        h.RegisterMember("up_off", &MacroStepRow::upOff);
        h.RegisterMember("down_off", &MacroStepRow::downOff);
    }
    constructor.RegisterArray<Rml::Vector<MacroStepRow>>();

    if (auto h = constructor.RegisterStruct<ModelDraft>()) {
        h.RegisterMember("name", &ModelDraft::getName, &ModelDraft::setName);
        h.RegisterMember("manufacturer", &ModelDraft::getManufacturer, &ModelDraft::setManufacturer);
        h.RegisterMember("optical_watts", &ModelDraft::getOpticalWatts, &ModelDraft::setOpticalWatts);
        h.RegisterMember("notes", &ModelDraft::getNotes, &ModelDraft::setNotes);
    }
    if (auto h = constructor.RegisterStruct<MaterialDraft>()) {
        h.RegisterMember("name", &MaterialDraft::getName, &MaterialDraft::setName);
        h.RegisterMember("category", &MaterialDraft::getCategory, &MaterialDraft::setCategory);
        h.RegisterMember("type", &MaterialDraft::getType, &MaterialDraft::setType);
        h.RegisterMember("thickness_mm", &MaterialDraft::getThicknessMm, &MaterialDraft::setThicknessMm);
        h.RegisterMember("width_mm", &MaterialDraft::getWidthMm, &MaterialDraft::setWidthMm);
        h.RegisterMember("height_mm", &MaterialDraft::getHeightMm, &MaterialDraft::setHeightMm);
        h.RegisterMember("notes", &MaterialDraft::getNotes, &MaterialDraft::setNotes);
        h.RegisterMember("tags", &MaterialDraft::getTags, &MaterialDraft::setTags);
    }
    if (auto h = constructor.RegisterStruct<OperationDraft>()) {
        h.RegisterMember("name", &OperationDraft::getName, &OperationDraft::setName);
        h.RegisterMember("speed", &OperationDraft::getSpeedMmPerSec, &OperationDraft::setSpeedMmPerSec);
        h.RegisterMember("power", &OperationDraft::getPowerPct, &OperationDraft::setPowerPct);
        h.RegisterMember("min_power", &OperationDraft::getMinPowerPct, &OperationDraft::setMinPowerPct);
        h.RegisterMember("passes", &OperationDraft::getPasses, &OperationDraft::setPasses);
        h.RegisterMember("kerf", &OperationDraft::getKerfMm, &OperationDraft::setKerfMm);
        h.RegisterMember("kerf_dir", &OperationDraft::getKerfDirection, &OperationDraft::setKerfDirection);
        h.RegisterMember("cut_dir", &OperationDraft::getCutDirection, &OperationDraft::setCutDirection);
        h.RegisterMember("air", &OperationDraft::getAirAssist, &OperationDraft::setAirAssist);
        h.RegisterMember("perf", &OperationDraft::getPerforation, &OperationDraft::setPerforation);
        h.RegisterMember("perf_cut", &OperationDraft::getPerforationCutMm, &OperationDraft::setPerforationCutMm);
        h.RegisterMember("perf_skip", &OperationDraft::getPerforationSkipMm, &OperationDraft::setPerforationSkipMm);
        h.RegisterMember("overcut", &OperationDraft::getOvercutMm, &OperationDraft::setOvercutMm);
        h.RegisterMember("start_pause", &OperationDraft::getStartPauseMs, &OperationDraft::setStartPauseMs);
        h.RegisterMember("end_pause", &OperationDraft::getEndPauseMs, &OperationDraft::setEndPauseMs);
        h.RegisterMember("interval", &OperationDraft::getIntervalMm, &OperationDraft::setIntervalMm);
        h.RegisterMember("scan", &OperationDraft::getScan, &OperationDraft::setScan);
        h.RegisterMember("overscan", &OperationDraft::getOverscanMm, &OperationDraft::setOverscanMm);
        h.RegisterMember("scan_angle", &OperationDraft::getScanAngleDeg, &OperationDraft::setScanAngleDeg);
        h.RegisterMember("cross_hatch", &OperationDraft::getCrossHatch, &OperationDraft::setCrossHatch);
        h.RegisterMember("description", &OperationDraft::getDescription, &OperationDraft::setDescription);
        h.RegisterMember("notes", &OperationDraft::getNotes, &OperationDraft::setNotes);
        h.RegisterMember("tags", &OperationDraft::getTags, &OperationDraft::setTags);
    }
    if (auto h = constructor.RegisterStruct<FlowDraft>()) {
        h.RegisterMember("name", &FlowDraft::getName, &FlowDraft::setName);
        h.RegisterMember("description", &FlowDraft::getDescription, &FlowDraft::setDescription);
        h.RegisterMember("notes", &FlowDraft::getNotes, &FlowDraft::setNotes);
    }
    if (auto h = constructor.RegisterStruct<PositionDraft>()) {
        h.RegisterMember("name", &PositionDraft::getName, &PositionDraft::setName);
        h.RegisterMember("description", &PositionDraft::getDescription, &PositionDraft::setDescription);
        h.RegisterMember("ptype", &PositionDraft::getPositionType, &PositionDraft::setPositionType);
        h.RegisterMember("x", &PositionDraft::getXMm, &PositionDraft::setXMm);
        h.RegisterMember("y", &PositionDraft::getYMm, &PositionDraft::setYMm);
        h.RegisterMember("notes", &PositionDraft::getNotes, &PositionDraft::setNotes);
    }
    if (auto h = constructor.RegisterStruct<MacroDraft>()) {
        h.RegisterMember("name", &MacroDraft::getName, &MacroDraft::setName);
        h.RegisterMember("description", &MacroDraft::getDescription, &MacroDraft::setDescription);
        h.RegisterMember("notes", &MacroDraft::getNotes, &MacroDraft::setNotes);
    }
    if (auto h = constructor.RegisterStruct<MacroStepDraft>()) {
        h.RegisterMember("axis", &MacroStepDraft::getAxis, &MacroStepDraft::setAxis);
        h.RegisterMember("distance", &MacroStepDraft::getDistanceMm, &MacroStepDraft::setDistanceMm);
        h.RegisterMember("feed", &MacroStepDraft::getFeedMmPerMin, &MacroStepDraft::setFeedMmPerMin);
        h.RegisterMember("mode", &MacroStepDraft::getMoveMode, &MacroStepDraft::setMoveMode);
        h.RegisterMember("power", &MacroStepDraft::getPowerPct, &MacroStepDraft::setPowerPct);
        h.RegisterMember("ms", &MacroStepDraft::getMs, &MacroStepDraft::setMs);
        h.RegisterMember("command", &MacroStepDraft::getCommand, &MacroStepDraft::setCommand);
        h.RegisterMember("expect", &MacroStepDraft::getExpect, &MacroStepDraft::setExpect);
        h.RegisterMember("condition", &MacroStepDraft::getCondition, &MacroStepDraft::setCondition);
        h.RegisterMember("timeout", &MacroStepDraft::getTimeoutMs, &MacroStepDraft::setTimeoutMs);
    }

    constructor.Bind("dialog_title", &m_dialogTitle);
    constructor.Bind("dialog_sub", &m_dialogSub);
    constructor.Bind("machine_label", &m_machineLabel);
    constructor.Bind("machine_open", &m_machinePickerOpen);
    constructor.Bind("machine_options", &m_machineOptions);
    constructor.Bind("show_no_model_banner", &m_showNoModelBanner);
    constructor.Bind("no_model_note", &m_noModelNote);
    constructor.Bind("show_library", &m_showLibrary);
    constructor.Bind("cats", &m_cats);
    constructor.Bind("search_ph", &m_searchPlaceholder);
    constructor.Bind("query", &m_queryBound);
    constructor.Bind("chips", &m_chips);
    constructor.Bind("show_thk_filter", &m_showThicknessFilter);
    constructor.Bind("thk_label", &m_thicknessLabel);
    constructor.Bind("thk_open", &m_thicknessPickerOpen);
    constructor.Bind("thk_options", &m_thicknessOptions);
    constructor.Bind("show_mat_filter", &m_showMaterialFilter);
    constructor.Bind("mat_filter_label", &m_materialFilterLabel);
    constructor.Bind("mat_filter_open", &m_materialFilterPickerOpen);
    constructor.Bind("mat_filter_options", &m_materialFilterOptions);
    constructor.Bind("show_src_filter", &m_showSourceFilter);
    constructor.Bind("src_filter_label", &m_sourceFilterLabel);
    constructor.Bind("src_filter_open", &m_sourceFilterPickerOpen);
    constructor.Bind("src_filter_options", &m_sourceFilterOptions);
    constructor.Bind("items", &m_items);
    constructor.Bind("empty_list", &m_emptyList);
    constructor.Bind("empty_title", &m_emptyTitle);
    constructor.Bind("empty_text", &m_emptyText);
    constructor.Bind("lock_list", &m_lockList);
    constructor.Bind("show_other_materials_banner", &m_showOtherMaterialsBanner);
    constructor.Bind("other_materials_note", &m_otherMaterialsNote);

    constructor.Bind("no_sel", &m_noSel);
    constructor.Bind("has_sel", &m_hasSel);
    constructor.Bind("detail_title", &m_detailTitle);
    constructor.Bind("detail_id", &m_detailId);
    constructor.Bind("detail_badge", &m_detailBadge);
    constructor.Bind("detail_badge_cls", &m_detailBadgeCls);
    constructor.Bind("lock_actions", &m_lockActions);
    constructor.Bind("read_only", &m_readOnly);

    constructor.Bind("confirming_delete", &m_confirmingDelete);
    constructor.Bind("delete_text", &m_deleteText);
    constructor.Bind("delete_label", &m_deleteLabel);
    constructor.Bind("delete_refs", &m_deleteRefs);
    constructor.Bind("material_has_ops", &m_materialHasOps);

    constructor.Bind("is_model", &m_isModel);
    constructor.Bind("is_mat", &m_isMat);
    constructor.Bind("is_op", &m_isOp);
    constructor.Bind("is_flow", &m_isFlow);
    constructor.Bind("is_pos", &m_isPos);
    constructor.Bind("is_mac", &m_isMac);

    constructor.Bind("mdl", &m_modelDraft);
    constructor.Bind("mat", &m_matDraft);
    constructor.Bind("op", &m_opDraft);
    constructor.Bind("flow", &m_flowDraft);
    constructor.Bind("pos", &m_posDraft);
    constructor.Bind("mac", &m_macDraft);
    constructor.Bind("se", &m_macStepDraft);

    constructor.Bind("mat_ops", &m_matOps);
    constructor.Bind("mat_no_ops", &m_matNoOps);
    constructor.Bind("mat_generic_note", &m_matGenericNote);
    constructor.Bind("mat_image_path", &m_matImagePath);
    constructor.Bind("mat_has_image", &m_matHasImage);

    constructor.Bind("op_process_options", &m_opProcessOptions);
    constructor.Bind("op_mode_options", &m_opModeOptions);
    constructor.Bind("op_show_mode", &m_opShowMode);
    constructor.Bind("op_power_mode_options", &m_opPowerModeOptions);
    constructor.Bind("op_show_line", &m_opShowLine);
    constructor.Bind("op_show_fill", &m_opShowFill);
    constructor.Bind("op_show_hatch", &m_opShowHatch);
    constructor.Bind("op_show_raster", &m_opShowRaster);
    constructor.Bind("op_material_label", &m_opMaterialLabel);
    constructor.Bind("op_material_open", &m_opMaterialPickerOpen);
    constructor.Bind("op_material_options", &m_opMaterialOptions);
    constructor.Bind("op_errors", &m_opErrors);
    constructor.Bind("op_used_by", &m_opUsedBy);
    constructor.Bind("op_not_used", &m_opNotUsed);

    constructor.Bind("origin_name", &m_posOriginName);
    constructor.Bind("bed_left", &m_bedLeft);
    constructor.Bind("bed_top", &m_bedTop);
    constructor.Bind("bed_width", &m_bedWidth);
    constructor.Bind("bed_height", &m_bedHeight);
    constructor.Bind("bed_label", &m_bedLabel);
    constructor.Bind("other_points", &m_otherPoints);
    constructor.Bind("point_left", &m_pointLeft);
    constructor.Bind("point_top", &m_pointTop);
    constructor.Bind("point_color", &m_pointColor);
    constructor.Bind("capture_disabled", &m_captureDisabled);
    constructor.Bind("go_disabled", &m_goDisabled);
    constructor.Bind("go_label", &m_goLabel);
    constructor.Bind("go_hint", &m_goHint);

    constructor.Bind("flow_step_rows", &m_flowStepRows);
    constructor.Bind("flow_no_steps", &m_flowNoSteps);
    constructor.Bind("flow_add_label", &m_flowAddLabel);
    constructor.Bind("flow_add_open", &m_flowAddPickerOpen);
    constructor.Bind("flow_add_options", &m_flowAddOptions);

    constructor.Bind("mac_steps", &m_macStepRows);
    constructor.Bind("mac_no_steps", &m_macNoSteps);
    constructor.Bind("mac_has_step", &m_macHasStep);
    constructor.Bind("mac_step_header", &m_macStepHeader);
    constructor.Bind("mac_step_class_label", &m_macStepClassLabel);
    constructor.Bind("mac_step_class_cls", &m_macStepClassCls);
    constructor.Bind("mac_is_move", &m_macIsMove);
    constructor.Bind("mac_is_goto", &m_macIsGoTo);
    constructor.Bind("mac_is_power", &m_macIsPower);
    constructor.Bind("mac_is_dwell", &m_macIsDwell);
    constructor.Bind("mac_is_send", &m_macIsSend);
    constructor.Bind("mac_is_wait", &m_macIsWait);
    constructor.Bind("mac_step_error", &m_macStepError);
    constructor.Bind("mac_step_has_error", &m_macStepHasError);
    constructor.Bind("mac_position_options", &m_macPositionOptions);
    constructor.Bind("add_type", &m_addStepType);
    constructor.Bind("mac_run_hint", &m_macRunHint);
    constructor.Bind("mac_run_disabled", &m_macRunDisabled);

    constructor.Bind("meta", &m_meta);
    constructor.Bind("revert_disabled", &m_revertDisabled);
    constructor.Bind("save_disabled", &m_saveDisabled);
    constructor.Bind("revert_label", &m_revertLabel);
    constructor.Bind("footer_note", &m_footerNote);
    constructor.Bind("close_label", &m_closeLabel);
    constructor.Bind("select_mode", &m_selectMode);
    constructor.Bind("select_disabled", &m_selectDisabled);
    constructor.Bind("select_label", &m_selectLabel);

    constructor.BindEventCallback("toggle_machine_picker", &PresetManagerScreen::evToggleMachinePicker, this);
    constructor.BindEventCallback("pick_machine", &PresetManagerScreen::evPickMachine, this);
    constructor.BindEventCallback("close_combos", &PresetManagerScreen::evCloseCombos, this);
    constructor.BindEventCallback("select_category", &PresetManagerScreen::evSelectCategory, this);
    constructor.BindEventCallback("select_chip", &PresetManagerScreen::evSelectChip, this);
    constructor.BindEventCallback("toggle_thickness_picker", &PresetManagerScreen::evToggleThicknessPicker, this);
    constructor.BindEventCallback("select_thickness", &PresetManagerScreen::evSelectThickness, this);
    constructor.BindEventCallback("toggle_material_filter", &PresetManagerScreen::evToggleMaterialFilterPicker, this);
    constructor.BindEventCallback("select_material_filter", &PresetManagerScreen::evSelectMaterialFilter, this);
    constructor.BindEventCallback("toggle_source_filter", &PresetManagerScreen::evToggleSourceFilterPicker, this);
    constructor.BindEventCallback("select_source_filter", &PresetManagerScreen::evSelectSourceFilter, this);
    constructor.BindEventCallback("query_changed", &PresetManagerScreen::evQueryChanged, this);
    constructor.BindEventCallback("show_other_materials", &PresetManagerScreen::evShowOtherMaterials, this);
    constructor.BindEventCallback("select_item", &PresetManagerScreen::evSelectItem, this);
    constructor.BindEventCallback("create_new", &PresetManagerScreen::evCreateNew, this);
    constructor.BindEventCallback("duplicate", &PresetManagerScreen::evDuplicate, this);
    constructor.BindEventCallback("save", &PresetManagerScreen::evSave, this);
    constructor.BindEventCallback("revert", &PresetManagerScreen::evRevert, this);
    constructor.BindEventCallback("ask_delete", &PresetManagerScreen::evAskDelete, this);
    constructor.BindEventCallback("cancel_delete", &PresetManagerScreen::evCancelDelete, this);
    constructor.BindEventCallback("confirm_delete", &PresetManagerScreen::evConfirmDelete, this);
    constructor.BindEventCallback("keep_operations", &PresetManagerScreen::evKeepOperations, this);
    constructor.BindEventCallback("close_dialog", &PresetManagerScreen::evClose, this);
    constructor.BindEventCallback("select_preset", &PresetManagerScreen::evSelectPreset, this);

    constructor.BindEventCallback("mat_browse_image", &PresetManagerScreen::evMatBrowseImage, this);
    constructor.BindEventCallback("mat_clear_image", &PresetManagerScreen::evMatClearImage, this);
    constructor.BindEventCallback("mat_new_operation", &PresetManagerScreen::evMatNewOperation, this);

    constructor.BindEventCallback("op_pick_process", &PresetManagerScreen::evOpPickProcess, this);
    constructor.BindEventCallback("op_pick_mode", &PresetManagerScreen::evOpPickMode, this);
    constructor.BindEventCallback("op_pick_power_mode", &PresetManagerScreen::evOpPickPowerMode, this);
    constructor.BindEventCallback("op_toggle_material", &PresetManagerScreen::evOpToggleMaterialPicker, this);
    constructor.BindEventCallback("op_pick_material", &PresetManagerScreen::evOpPickMaterial, this);

    constructor.BindEventCallback("pos_capture", &PresetManagerScreen::evPosCapture, this);
    constructor.BindEventCallback("pos_go_to", &PresetManagerScreen::evPosGoTo, this);

    constructor.BindEventCallback("flow_toggle_add", &PresetManagerScreen::evFlowToggleAddPicker, this);
    constructor.BindEventCallback("flow_add_step", &PresetManagerScreen::evFlowAddStep, this);
    constructor.BindEventCallback("flow_toggle_step", &PresetManagerScreen::evFlowToggleStep, this);
    constructor.BindEventCallback("flow_move_up", &PresetManagerScreen::evFlowMoveUp, this);
    constructor.BindEventCallback("flow_move_down", &PresetManagerScreen::evFlowMoveDown, this);
    constructor.BindEventCallback("flow_remove_step", &PresetManagerScreen::evFlowRemoveStep, this);

    constructor.BindEventCallback("mac_add_type", &PresetManagerScreen::evMacAddType, this);
    constructor.BindEventCallback("mac_add_step", &PresetManagerScreen::evMacAddStep, this);
    constructor.BindEventCallback("mac_select_step", &PresetManagerScreen::evMacSelectStep, this);
    constructor.BindEventCallback("mac_toggle_step", &PresetManagerScreen::evMacToggleStep, this);
    constructor.BindEventCallback("mac_move_up", &PresetManagerScreen::evMacMoveUp, this);
    constructor.BindEventCallback("mac_move_down", &PresetManagerScreen::evMacMoveDown, this);
    constructor.BindEventCallback("mac_duplicate_step", &PresetManagerScreen::evMacDuplicateStep, this);
    constructor.BindEventCallback("mac_remove_step", &PresetManagerScreen::evMacRemoveStep, this);
    constructor.BindEventCallback("mac_pick_step_position", &PresetManagerScreen::evMacPickStepPosition, this);
}

// ------------------------------------------------------------------ helpers

std::vector<MachineModel> PresetManagerScreen::models() const { return MachineModelStore::instance().models(); }
std::vector<Material> PresetManagerScreen::materials() const { return MaterialStore::instance().materials(); }

MachineModelId PresetManagerScreen::activeModelId() const
{
    const MachineProfile* profile = MachineStore::instance().profileById(m_machineId);
    return profile ? static_cast<MachineModelId>(profile->modelId) : kInvalidMachineModelId;
}

std::vector<OperationPreset> PresetManagerScreen::operationPresets() const
{
    // Built-in first, then user (PresetStore merges those two), then
    // calculated: the order the three categories are listed in, so a
    // manufacturer recipe always reads above an estimate for the same
    // material rather than the other way round.
    std::vector<OperationPreset> all =
        PresetStore::instance().operationPresets(m_machineId, activeModelId());
    const std::vector<OperationPreset>& calculated =
        RuntimePresetService::instance().presetsFor(m_machineId);
    all.insert(all.end(), calculated.begin(), calculated.end());
    return all;
}

std::vector<OperationPreset> PresetManagerScreen::operationsForMaterial(MaterialId materialId) const
{
    std::vector<OperationPreset> all = operationPresets();
    all.erase(std::remove_if(all.begin(), all.end(),
        [materialId](const OperationPreset& p) { return p.materialId != materialId; }), all.end());
    return all;
}

const OperationPreset* PresetManagerScreen::operationById(OperationPresetId id) const
{
    if (isCalculatedPresetId(id))
        return RuntimePresetService::instance().presetById(id);
    return PresetStore::instance().operationById(id);
}

bool PresetManagerScreen::isCurrentLibraryOwned() const
{
    return m_hasSel && isLibraryOwnedPresetId(m_selectedId);
}

bool PresetManagerScreen::isCurrentCalculated() const
{
    return m_hasSel && isCalculatedPresetId(m_selectedId);
}

void PresetManagerScreen::markEdited(PresetCategory owner)
{
    // `<include>` inlines all six detail panels into the one document, so
    // the five that are off screen keep their data bindings live. A bound
    // <select> in one of them resolves its options and writes the result
    // back through the binding on the first update, and a draft with nothing
    // selected has no value to resolve against -- neither is a person
    // editing anything, and treating either as an edit would lock the dialog
    // into "unsaved changes" before it is even on screen.
    if (owner != m_category || !m_hasSel)
        return;
    m_dirty = true;
    m_note.clear();
    refresh();
}

QString PresetManagerScreen::draftName() const
{
    switch (m_category) {
    case PresetCategory::Models:     return qstr(m_modelDraft.name);
    case PresetCategory::Materials:  return qstr(m_matDraft.name);
    case PresetCategory::Operations: return qstr(m_opDraft.name);
    case PresetCategory::Flows:      return qstr(m_flowDraft.name);
    case PresetCategory::Positions:  return qstr(m_posDraft.name);
    case PresetCategory::Macros:     return qstr(m_macDraft.name);
    }
    return {};
}

void PresetManagerScreen::discardDraft()
{
    // Not revertCurrent(): for a NEW draft that one re-enters
    // selectCategory(), which would undo the navigation this discard is
    // clearing the way for.
    const bool wasNew = m_isNew;
    m_dirty = false;
    m_isNew = false;
    if (wasNew)
        m_selectedId = 0; // the draft was never a stored preset
    m_note.clear();
    loadDraftFromSelection();
}

bool PresetManagerScreen::confirmDiscardChanges()
{
    if (!isDirty())
        return true;

    const QString name = draftName().trimmed();
    // AppMessageDialog, not a QMessageBox of our own: it is the app's one
    // builder for these, and this is the same Save/Discard/Cancel shape
    // MainWindow already uses for a project with unsaved changes.
    // Parent nullptr, like this screen's QFileDialog below -- an
    // RmlUiScreen is a QObject with no widget of its own.
    const bool canSave = !m_saveDisabled;
    QList<AppMessageDialog::ButtonSpec> buttons;
    if (canSave)
        buttons.append({tr("Save"), QMessageBox::AcceptRole});
    buttons.append({tr("Discard"), QMessageBox::DestructiveRole});
    buttons.append({tr("Cancel"), QMessageBox::RejectRole});

    const int clicked = AppMessageDialog::choice(
        nullptr, tr("Unsaved Changes"),
        tr("The preset \"%1\" has unsaved changes.").arg(name.isEmpty() ? tr("Untitled") : name),
        AppMessageDialog::Icon::Warning, buttons, /*defaultIndex=*/0,
        // A draft that fails validation has no Save button to offer, so the
        // question has to be the one the buttons can actually answer.
        canSave ? tr("Do you want to save your changes?")
                : tr("It cannot be saved as it stands, so leaving means discarding it."));

    const int discardIndex = canSave ? 1 : 0;
    if (canSave && clicked == 0) {
        saveCurrent();
        return !isDirty(); // a save the store refused leaves the user put
    }
    if (clicked == discardIndex) {
        discardDraft();
        refresh(); // m_hasSel / m_selectedId settle before the caller acts
        return true;
    }
    return false;
}

// ------------------------------------------------------------- navigation

void PresetManagerScreen::rebuild()
{
    const std::vector<MachineProfile>& profiles = MachineStore::instance().profiles();
    m_machineOptions.clear();
    m_machineLabel = "No machine";
    for (const MachineProfile& p : profiles) {
        PickerOption opt;
        opt.value = text(QString::number(p.id));
        opt.label = text(p.name);
        opt.selected = p.id == m_machineId;
        if (opt.selected) m_machineLabel = opt.label;
        m_machineOptions.push_back(opt);
    }

    // The machine's catalogued model, and the banner that explains what an
    // unset one costs. Built-in operation presets are keyed by model, so a
    // profile with modelId 0 sees none of them -- which reads as an empty
    // catalogue unless the dialog says otherwise. The model itself can only
    // be changed in Machine Edit → General, not from here.
    const MachineModelId modelId = activeModelId();

    m_showNoModelBanner = modelId == kInvalidMachineModelId
        && (m_category == PresetCategory::Materials || m_category == PresetCategory::Operations);
    m_noModelNote = m_showNoModelBanner
        ? text(tr("This machine is not pointed at a catalogued model, so none of the %1 built-in "
                   "manufacturer operations are available — only the ones calculated for this "
                   "machine. Set the model in Machine Edit → General.")
                   .arg(BuiltinPresetCatalog::instance().operationPresets().size()))
        : String();

    rebuildCategoryNav();
    rebuildList();
    rebuildDetail();

    m_searchPlaceholder = text(tr("Search %1").arg(
        m_category == PresetCategory::Models ? tr("machine models")
        : m_category == PresetCategory::Materials ? tr("materials")
        : m_category == PresetCategory::Operations ? tr("operations")
        : m_category == PresetCategory::Flows ? tr("operation flows")
        : m_category == PresetCategory::Positions ? tr("positions") : tr("macros")));
    m_queryBound = text(m_query);

    const QString activeName = m_category == PresetCategory::Models ? qstr(m_modelDraft.name)
        : m_category == PresetCategory::Materials ? qstr(m_matDraft.name)
        : m_category == PresetCategory::Operations ? qstr(m_opDraft.name)
        : m_category == PresetCategory::Flows ? qstr(m_flowDraft.name)
        : m_category == PresetCategory::Positions ? qstr(m_posDraft.name) : qstr(m_macDraft.name);

    m_dialogTitle = text(m_selectMode ? tr("Select %1").arg(
        m_mode == PresetManagerMode::SelectOperation ? tr("Operation Preset")
        : m_mode == PresetManagerMode::SelectFlow ? tr("Operation Flow Preset") : tr("Position"))
        : tr("Preset Manager"));
    m_dialogSub = text(m_selectMode
        ? tr("Returns a reference to the preset, not a copy.")
        : tr("Machine models, materials, operations, flows and positions."));

    m_closeLabel = text(m_selectMode ? tr("Cancel") : tr("Close"));
    m_selectDisabled = !m_hasSel || m_isNew || isDirty();
    m_selectLabel = text(m_hasSel ? tr("Select \"%1\"").arg(activeName) : tr("Select"));

    m_footerNote = !m_note.isEmpty() ? text(m_note)
        : isDirty() ? text(tr("Unsaved changes in \"%1\".").arg(activeName))
        : text(tr("%1 \xC2\xB7 %2 materials \xC2\xB7 %3 operations \xC2\xB7 %4 positions")
            .arg(qstr(m_machineLabel))
            .arg(materials().size())
            .arg(operationPresets().size())
            .arg(PresetStore::instance().positions(m_machineId).size()));
}

void PresetManagerScreen::refresh()
{
    rebuild();
    refreshModel();
}

void PresetManagerScreen::selectMachine(MachineId id)
{
    m_machineId = id;
    m_selectedId = 0;
    m_isNew = false;
    m_dirty = false;
    selectCategory(m_category);
}

void PresetManagerScreen::selectCategory(PresetCategory category)
{
    if (m_mode == PresetManagerMode::SelectOperation) category = PresetCategory::Operations;
    if (m_mode == PresetManagerMode::SelectPosition) category = PresetCategory::Positions;
    if (m_mode == PresetManagerMode::SelectFlow) category = PresetCategory::Flows;
    m_category = category;
    m_query.clear();
    m_chip = QStringLiteral("All");
    m_thicknessFilter = QStringLiteral("any");
    m_operationMaterialFilter =
        (m_mode == PresetManagerMode::SelectOperation
         && m_jobMaterialId != kInvalidMaterialId
         && MaterialStore::instance().byId(m_jobMaterialId) != nullptr)
        ? QString::number(m_jobMaterialId)
        : QStringLiteral("all");
    m_confirmingDelete = false;
    m_selectedStepIndex = 0;
    m_thicknessPickerOpen = false;
    m_materialFilterPickerOpen = false;
    m_opMaterialPickerOpen = false;
    m_flowAddPickerOpen = false;
    m_showOtherMaterials = false;
    m_selectedId = 0; // rebuildList() will pick the first of the new category
    m_isNew = false;
    m_dirty = false;
    refresh();
}

void PresetManagerScreen::selectItem(std::uint64_t id)
{
    if (!confirmDiscardChanges())
        return;
    m_selectedId = id;
    m_isNew = false;
    m_dirty = false;
    m_confirmingDelete = false;
    m_note.clear();
    loadDraftFromSelection();
    refresh();
}

void PresetManagerScreen::loadDraftFromSelection()
{
    switch (m_category) {
    case PresetCategory::Models: {
        const MachineModel* m = MachineModelStore::instance().byId(m_selectedId);
        if (!m) break;
        m_modelDraft.name = text(m->name);
        m_modelDraft.manufacturer = text(m->manufacturer);
        m_modelDraft.opticalWatts = m->opticalWatts > 0 ? fromNumTrim(m->opticalWatts, 2) : String();
        m_modelDraft.notes = text(m->notes);
        break;
    }
    case PresetCategory::Materials: {
        const Material* m = MaterialStore::instance().byId(m_selectedId);
        if (!m) break;
        m_matDraft.name = text(m->name);
        m_matDraft.category = text(m->category.isEmpty() ? QStringLiteral("Other") : m->category);
        m_matDraft.type = text(m->type);
        m_matDraft.thicknessMm = m->thicknessMm > 0 ? fromNumTrim(m->thicknessMm, 3) : text(m->thicknessNote);
        m_matDraft.widthMm = m->widthMm > 0 ? fromNumTrim(m->widthMm, 2) : String();
        m_matDraft.heightMm = m->heightMm > 0 ? fromNumTrim(m->heightMm, 2) : String();
        m_matDraft.notes = text(m->notes);
        m_matDraft.tags = text(m->tags);
        m_matImageFile = m->imageFile;
        m_matPendingImage.reset();
        break;
    }
    case PresetCategory::Operations: {
        const OperationPreset* p = operationById(m_selectedId);
        if (!p) break;
        m_opDraft.name = text(p->name);
        m_opDraft.process = text(operationProcessToString(p->process));
        m_opDraft.mode = p->mode ? text(operationModeToString(*p->mode)) : String();
        m_opDraft.materialId = text(QString::number(p->materialId));
        m_opDraft.speedMmPerSec = fromNumTrim(p->params.speedMmPerSec, 2);
        m_opDraft.powerPct = fromNumTrim(p->params.power01 * 100.0, 1);
        m_opDraft.minPowerPct = fromNumTrim(p->params.minPower01 * 100.0, 1);
        m_opDraft.passes = text(QString::number(p->params.passes));
        m_opDraft.powerMode = powerModeToUi(p->params.powerMode);
        m_opDraft.kerfMm = fromNumTrim(p->params.kerfMm, 3);
        m_opDraft.kerfDirection = text(operations::io::kerfDirectionToString(p->params.kerfDirection));
        m_opDraft.cutDirection = text(operations::io::cutDirectionToString(p->params.cutDirection));
        m_opDraft.airAssist = p->params.airAssist;
        m_opDraft.perforation = p->params.perforationEnabled;
        m_opDraft.perforationCutMm = fromNumTrim(p->params.perforationCutMm, 2);
        m_opDraft.perforationSkipMm = fromNumTrim(p->params.perforationSkipMm, 2);
        m_opDraft.overcutMm = fromNumTrim(p->params.overcutMm, 2);
        m_opDraft.startPauseMs = fromNumTrim(p->params.startPauseMs, 0);
        m_opDraft.endPauseMs = fromNumTrim(p->params.endPauseMs, 0);
        m_opDraft.intervalMm = p->params.dpi > 0.0 ? fromNumTrim(25.4 / p->params.dpi, 3) : String("0.1");
        m_opDraft.scan = text(QString::number(static_cast<int>(p->params.scan)));
        m_opDraft.overscanMm = fromNumTrim(p->params.overscanMm, 2);
        m_opDraft.scanAngleDeg = fromNumTrim(p->params.scanAngleDeg, 1);
        m_opDraft.crossHatch = p->params.crossHatch;
        m_opDraft.description = text(p->description);
        m_opDraft.notes = text(p->notes);
        m_opDraft.tags = text(p->tags);
        break;
    }
    case PresetCategory::Flows: {
        const OperationFlowPreset* f = PresetStore::instance().flowById(m_selectedId);
        if (!f) break;
        m_flowDraft.name = text(f->name);
        m_flowDraft.description = text(f->description);
        m_flowDraft.notes = text(f->notes);
        m_flowSteps = f->steps;
        break;
    }
    case PresetCategory::Positions: {
        const MachinePosition* p = PresetStore::instance().positionById(m_selectedId);
        if (!p) break;
        m_posDraft.name = text(p->name);
        m_posDraft.description = text(p->description);
        m_posDraft.positionType = [t = p->type] {
            switch (t) {
                case PositionType::Parking: return String("parking");
                case PositionType::Loading: return String("loading");
                case PositionType::Focus:   return String("focus");
                case PositionType::Custom:  return String("custom");
            }
            return String("custom");
        }();
        m_posDraft.xMm = fromNumTrim(units::umToMm(p->point.x), 2);
        m_posDraft.yMm = fromNumTrim(units::umToMm(p->point.y), 2);
        m_posDraft.notes = text(p->notes);
        break;
    }
    case PresetCategory::Macros: {
        const MachineMacro* m = PresetStore::instance().macroById(m_selectedId);
        if (!m) break;
        m_macDraft.name = text(m->name);
        m_macDraft.description = text(m->description);
        m_macDraft.notes = text(m->notes);
        m_macSteps = m->steps;
        m_selectedStepIndex = 0;
        syncMacroStepDraftFromSelection();
        break;
    }
    }
}

void PresetManagerScreen::makeBlankDraft()
{
    // Field-by-field, never `m_xDraft = XDraft{}`: a whole-struct reset would
    // also wipe the onEdited callback the constructor set once, silently
    // breaking dirty-tracking for the rest of the session.
    switch (m_category) {
    case PresetCategory::Models:
        m_modelDraft.name = "New model"; m_modelDraft.manufacturer.clear();
        m_modelDraft.opticalWatts.clear(); m_modelDraft.notes.clear();
        break;
    case PresetCategory::Materials:
        m_matDraft.name = "New material"; m_matDraft.category = "Wood"; m_matDraft.type.clear();
        m_matDraft.thicknessMm = "3"; m_matDraft.widthMm.clear(); m_matDraft.heightMm.clear();
        m_matDraft.notes.clear(); m_matDraft.tags.clear();
        m_matImageFile.clear();
        m_matPendingImage.reset();
        break;
    case PresetCategory::Operations:
        m_opDraft.name = "New operation"; m_opDraft.process = "cut";
        m_opDraft.mode.clear(); m_opDraft.materialId = "0";
        // 10 mm/s (600 mm/min): a realistic starting cut speed inside every
        // gantry's $110/$111 limit (the previous "300" was 18,000 mm/min).
        m_opDraft.speedMmPerSec = "10"; m_opDraft.powerPct = "80";
        // 0, not the max: min power is a FLOOR on a modulated raster's power
        // ramp, and "no floor" is what a recipe that says nothing about it
        // means. Defaulting it to the max described a flat full-power ramp.
        m_opDraft.minPowerPct = "0";
        m_opDraft.passes = "1";
        m_opDraft.powerMode = "default"; m_opDraft.kerfMm = "0";
        m_opDraft.kerfDirection = "auto"; m_opDraft.cutDirection = "auto";
        m_opDraft.airAssist = true;
        m_opDraft.perforation = false;
        m_opDraft.perforationCutMm = "0"; m_opDraft.perforationSkipMm = "0";
        m_opDraft.overcutMm = "0";
        m_opDraft.startPauseMs = "0"; m_opDraft.endPauseMs = "0";
        m_opDraft.intervalMm = "0.1";
        m_opDraft.scan = "0"; m_opDraft.overscanMm = "0";
        m_opDraft.scanAngleDeg = "0"; m_opDraft.crossHatch = false;
        m_opDraft.description.clear(); m_opDraft.notes.clear(); m_opDraft.tags.clear();
        break;
    case PresetCategory::Flows:
        m_flowDraft.name = "New flow"; m_flowDraft.description.clear(); m_flowDraft.notes.clear();
        m_flowSteps.clear();
        break;
    case PresetCategory::Positions: {
        m_posDraft.name = "New position"; m_posDraft.description.clear(); m_posDraft.positionType = "custom";
        m_posDraft.notes.clear();
        const auto last = m_controller ? m_controller->lastPosition() : std::nullopt;
        m_posDraft.xMm = last ? fromNumTrim(units::umToMm(last->x), 2) : String("0");
        m_posDraft.yMm = last ? fromNumTrim(units::umToMm(last->y), 2) : String("0");
        break;
    }
    case PresetCategory::Macros:
        m_macDraft.name = "New macro"; m_macDraft.description.clear(); m_macDraft.notes.clear();
        m_macSteps.clear(); m_selectedStepIndex = 0;
        syncMacroStepDraftFromSelection();
        break;
    }
}

void PresetManagerScreen::createNew()
{
    if (m_selectMode || !confirmDiscardChanges())
        return;
    // Clear the list filters first: a blank draft matches whatever defaults
    // makeBlankDraft() gives it, not whatever chip/thickness/material/search
    // the user happened to be browsing under -- and a new preset the list
    // then filters out reads as a Save that silently failed. (This is what
    // "switch category and come back" was doing by hand.)
    m_query.clear();
    m_chip = QStringLiteral("All");
    m_thicknessFilter = QStringLiteral("any");
    m_operationMaterialFilter = QStringLiteral("all");
    m_confirmingDelete = false;
    makeBlankDraft();
    m_selectedId = 0;
    m_isNew = true;
    m_dirty = false;
    m_note.clear();
    refresh();
    const char* id = nullptr;
    switch (m_category) {
    case PresetCategory::Models:     id = "pm-mdl-name"; break;
    case PresetCategory::Materials:  id = "pm-mat-name"; break;
    case PresetCategory::Operations: id = "pm-op-name"; break;
    case PresetCategory::Flows:      id = "pm-flow-name"; break;
    case PresetCategory::Positions:  id = "pm-pos-name"; break;
    case PresetCategory::Macros:     id = "pm-mac-name"; break;
    }
    if (id)
        focusElement(QLatin1String(id));
}

void PresetManagerScreen::duplicateCurrent()
{
    if (!m_hasSel || !confirmDiscardChanges())
        return;
    if (m_selectedId == 0)
        return; // the draft just discarded was a new one; nothing to copy
    // A copy always starts as a brand-new draft under this machine/model, so
    // a duplicated built-in becomes an editable user preset -- the one path
    // to "editing" a built-in the plan calls for.
    const QString suffix = QStringLiteral(" copy");
    switch (m_category) {
    case PresetCategory::Models: {
        const MachineModel* src = MachineModelStore::instance().byId(m_selectedId);
        if (!src) return;
        m_modelDraft.name = text(src->name + suffix);
        m_modelDraft.manufacturer = text(src->manufacturer);
        m_modelDraft.opticalWatts = src->opticalWatts > 0 ? fromNumTrim(src->opticalWatts, 2) : String();
        m_modelDraft.notes = text(src->notes);
        break;
    }
    case PresetCategory::Materials: {
        const Material* src = MaterialStore::instance().byId(m_selectedId);
        if (!src) return;
        loadDraftFromSelection();
        m_matDraft.name = text(src->name + suffix);
        m_matImageFile.clear(); // the image file is not copied; the duplicate starts without one
        break;
    }
    case PresetCategory::Operations: {
        const OperationPreset* src = operationById(m_selectedId);
        if (!src) return;
        loadDraftFromSelection();
        m_opDraft.name = text(src->name + suffix);
        break;
    }
    case PresetCategory::Flows: {
        const OperationFlowPreset* src = PresetStore::instance().flowById(m_selectedId);
        if (!src) return;
        loadDraftFromSelection();
        m_flowDraft.name = text(src->name + suffix);
        break;
    }
    case PresetCategory::Positions: {
        const MachinePosition* src = PresetStore::instance().positionById(m_selectedId);
        if (!src) return;
        loadDraftFromSelection();
        m_posDraft.name = text(src->name + suffix);
        break;
    }
    case PresetCategory::Macros: {
        const MachineMacro* src = PresetStore::instance().macroById(m_selectedId);
        if (!src) return;
        loadDraftFromSelection();
        m_macDraft.name = text(src->name + suffix);
        break;
    }
    }
    m_selectedId = 0;
    m_isNew = true;
    m_dirty = false;
    m_confirmingDelete = false;
    m_note = tr("Copy created. Save to keep it.");
    refresh();
}

void PresetManagerScreen::saveCurrent()
{
    if (!isDirty() || isCurrentLibraryOwned())
        return;

    switch (m_category) {
    case PresetCategory::Models: {
        MachineModel m;
        if (!m_isNew) { const MachineModel* e = MachineModelStore::instance().byId(m_selectedId); if (e) m = *e; }
        m.name = qstr(m_modelDraft.name);
        m.manufacturer = qstr(m_modelDraft.manufacturer);
        m.opticalWatts = num(m_modelDraft.opticalWatts).value_or(0.0);
        m.notes = qstr(m_modelDraft.notes);
        if (m_isNew) {
            m_selectedId = MachineModelStore::instance().addUserModel(m);
        } else {
            m.id = m_selectedId;
            MachineModelStore::instance().updateUserModel(m);
        }
        break;
    }
    case PresetCategory::Materials: {
        Material m;
        if (!m_isNew) { const Material* e = MaterialStore::instance().byId(m_selectedId); if (e) m = *e; }
        m.name = qstr(m_matDraft.name);
        m.category = qstr(m_matDraft.category);
        m.type = qstr(m_matDraft.type);
        const auto thk = num(m_matDraft.thicknessMm);
        m.thicknessMm = thk.value_or(0.0);
        m.thicknessNote = thk ? QString() : qstr(m_matDraft.thicknessMm);
        m.widthMm = num(m_matDraft.widthMm).value_or(0.0);
        m.heightMm = num(m_matDraft.heightMm).value_or(0.0);
        m.notes = qstr(m_matDraft.notes);
        m.tags = qstr(m_matDraft.tags);
        if (m_isNew) {
            m_selectedId = MaterialStore::instance().addUserMaterial(m);
        } else {
            m.id = m_selectedId;
            m.imageFile = m_matImageFile;
            MaterialStore::instance().updateUserMaterial(m);
        }
        // The image is applied here, atomically with the rest of the save,
        // never eagerly on Browse/Clear -- Revert (which never touches the
        // store) drops a pending choice for free, and a brand-new material
        // can get an image before it has ever been saved.
        if (m_matPendingImage) {
            MaterialStore::instance().setMaterialImage(m_selectedId, *m_matPendingImage);
            m_matPendingImage.reset();
        }
        if (const Material* saved = MaterialStore::instance().byId(m_selectedId))
            m_matImageFile = saved->imageFile;
        break;
    }
    case PresetCategory::Operations: {
        OperationPreset p;
        if (!m_isNew) { const OperationPreset* e = operationById(m_selectedId); if (e) p = *e; }
        p.machineId = m_machineId;
        p.process = operations::io::operationProcessFromString(qstr(m_opDraft.process));
        // An empty Mode is stored as an empty optional, not as a mode: the
        // preset is then a recipe for the process and the operation it
        // creates opens on that process's default strategy.
        p.mode.reset();
        if (!m_opDraft.mode.empty()) {
            const OperationMode mode =
                operations::io::operationModeFromString(qstr(m_opDraft.mode));
            if (isOperationModeSelectable(p.process, mode))
                p.mode = mode;
        }
        p.materialId = qstr(m_opDraft.materialId).toULongLong();
        p.params.speedMmPerSec = num(m_opDraft.speedMmPerSec).value_or(0.0);
        p.params.power01 = std::clamp(num(m_opDraft.powerPct).value_or(0.0) / 100.0, 0.0, 1.0);
        p.params.passes = std::clamp(
            static_cast<int>(num(m_opDraft.passes).value_or(1.0)), 1, kMaxPasses);
        p.params.powerMode = powerModeFromUi(m_opDraft.powerMode);
        p.params.airAssist = m_opDraft.airAssist;
        // The mode-specific numbers are written only for the mode this preset
        // will actually run as, which for a generic one is the process default
        // -- the same resolution rebuildOperationDetail() showed the fields
        // under. A recipe that was never edited under a given group does not
        // acquire that group's defaults.
        const OperationMode mode = opDraftMode(m_opDraft.process, m_opDraft.mode);
        if (opUsesLine(mode)) {
            p.params.kerfMm = std::max(0.0, num(m_opDraft.kerfMm).value_or(0.0));
            p.params.kerfDirection =
                operations::io::kerfDirectionFromString(qstr(m_opDraft.kerfDirection));
            p.params.cutDirection =
                operations::io::cutDirectionFromString(qstr(m_opDraft.cutDirection));
            p.params.perforationEnabled = m_opDraft.perforation;
            p.params.perforationCutMm = std::max(0.0, num(m_opDraft.perforationCutMm).value_or(0.0));
            p.params.perforationSkipMm = std::max(0.0, num(m_opDraft.perforationSkipMm).value_or(0.0));
            p.params.overcutMm = std::max(0.0, num(m_opDraft.overcutMm).value_or(0.0));
            p.params.startPauseMs = std::max(0.0, num(m_opDraft.startPauseMs).value_or(0.0));
            p.params.endPauseMs = std::max(0.0, num(m_opDraft.endPauseMs).value_or(0.0));
        }
        if (opUsesInterval(mode)) {
            const double interval = num(m_opDraft.intervalMm).value_or(0.1);
            p.params.dpi = interval > 0.0 ? 25.4 / interval : 254.0;
        }
        if (opUsesHatch(mode)) {
            p.params.scanAngleDeg = num(m_opDraft.scanAngleDeg).value_or(0.0);
            p.params.crossHatch = m_opDraft.crossHatch;
        }
        if (opUsesScan(mode)) {
            // No dither: the kernel belongs to the IMAGE, not to the preset
            // (feat-image-raster-flow.md D1). A material preset that carried
            // one would re-decide, every time it was applied, something the
            // user set per image in Prepare Image for Engraving.
            const int scanIdx = qstr(m_opDraft.scan).toInt();
            p.params.scan = scanIdx >= 0 && scanIdx < int(scanMethods().size())
                ? scanMethods()[std::size_t(scanIdx)] : ScanMethod::HorizontalBidirectional;
            p.params.overscanMm = std::max(0.0, num(m_opDraft.overscanMm).value_or(0.0));
            // Capped at power01 rather than at 1: min above max is not a range,
            // and the compiler would clamp it to the max anyway.
            p.params.minPower01 = std::clamp(num(m_opDraft.minPowerPct).value_or(0.0) / 100.0,
                                             0.0, p.params.power01);
        }
        p.name = qstr(m_opDraft.name);
        p.description = qstr(m_opDraft.description);
        p.notes = qstr(m_opDraft.notes);
        p.tags = qstr(m_opDraft.tags);
        if (m_isNew) {
            m_selectedId = PresetStore::instance().addOperationPreset(p);
        } else {
            p.id = m_selectedId;
            PresetStore::instance().updateOperationPreset(p);
        }
        break;
    }
    case PresetCategory::Flows: {
        OperationFlowPreset f;
        if (!m_isNew) { const OperationFlowPreset* e = PresetStore::instance().flowById(m_selectedId); if (e) f = *e; }
        f.machineId = m_machineId;
        f.name = qstr(m_flowDraft.name);
        f.description = qstr(m_flowDraft.description);
        f.notes = qstr(m_flowDraft.notes);
        f.steps = m_flowSteps;
        if (m_isNew) {
            m_selectedId = PresetStore::instance().addFlowPreset(f);
        } else {
            f.id = m_selectedId;
            PresetStore::instance().updateFlowPreset(f);
        }
        break;
    }
    case PresetCategory::Positions: {
        MachinePosition p;
        if (!m_isNew) { const MachinePosition* e = PresetStore::instance().positionById(m_selectedId); if (e) p = *e; }
        p.machineId = m_machineId;
        p.name = qstr(m_posDraft.name);
        p.description = qstr(m_posDraft.description);
        const QString t = qstr(m_posDraft.positionType);
        p.type = t == "parking" ? PositionType::Parking : t == "loading" ? PositionType::Loading
               : t == "focus" ? PositionType::Focus : PositionType::Custom;
        p.point.x = units::mmToUm(num(m_posDraft.xMm).value_or(0.0));
        p.point.y = units::mmToUm(num(m_posDraft.yMm).value_or(0.0));
        p.notes = qstr(m_posDraft.notes);
        if (m_isNew) {
            m_selectedId = PresetStore::instance().addPosition(p);
        } else {
            p.id = m_selectedId;
            PresetStore::instance().updatePosition(p);
        }
        break;
    }
    case PresetCategory::Macros: {
        MachineMacro m;
        if (!m_isNew) { const MachineMacro* e = PresetStore::instance().macroById(m_selectedId); if (e) m = *e; }
        m.machineId = m_machineId;
        m.name = qstr(m_macDraft.name);
        m.description = qstr(m_macDraft.description);
        m.notes = qstr(m_macDraft.notes);
        m.steps = m_macSteps;
        if (m_isNew) {
            m_selectedId = PresetStore::instance().addMacro(m);
        } else {
            m.id = m_selectedId;
            PresetStore::instance().updateMacro(m);
        }
        break;
    }
    }

    m_isNew = false;
    m_dirty = false;
    m_note = tr("Saved.");
    loadDraftFromSelection();
    refresh();
}

void PresetManagerScreen::revertCurrent()
{
    if (m_isNew) {
        selectCategory(m_category);
        return;
    }
    m_dirty = false;
    m_note.clear();
    loadDraftFromSelection();
    refresh();
}

void PresetManagerScreen::confirmDelete()
{
    if (!m_hasSel || isCurrentLibraryOwned())
        return;
    const std::uint64_t id = m_selectedId;
    switch (m_category) {
    case PresetCategory::Models:
        MachineModelStore::instance().removeUserModel(id);
        break;
    case PresetCategory::Materials:
        if (m_materialHasOps) {
            // "Keep operations" default: handled by evKeepOperations before
            // this runs. Reaching here with m_materialHasOps means "Delete
            // operations" was chosen.
            PresetStore::instance().deleteOperationsForMaterial(id);
        }
        MaterialStore::instance().removeUserMaterial(id);
        break;
    case PresetCategory::Operations:
        PresetStore::instance().removeOperationPreset(id);
        break;
    case PresetCategory::Flows:
        PresetStore::instance().removeFlowPreset(id);
        break;
    case PresetCategory::Positions:
        PresetStore::instance().removePosition(id);
        break;
    case PresetCategory::Macros:
        PresetStore::instance().removeMacro(id);
        break;
    }
    m_confirmingDelete = false;
    m_selectedId = 0;
    m_isNew = false;
    m_dirty = false;
    m_note = tr("Deleted.");
    refresh();
}

// ---------------------------------------------------------------- rebuild

void PresetManagerScreen::rebuildCategoryNav()
{
    m_cats.clear();
    auto add = [this](PresetCategory cat, const char* label, const char* sub, int count) {
        CategoryNavRow r;
        r.label = label; r.sub = sub; r.count = text(QString::number(count));
        r.current = cat == m_category;
        r.locked = m_selectMode && cat != m_category;
        m_cats.push_back(r);
    };
    add(PresetCategory::Models, "Machines", "Catalogued controller models", int(models().size()));
    add(PresetCategory::Materials, "Materials", "Thickness and derived operations", int(materials().size()));
    add(PresetCategory::Operations, "Operations", "Cut, Score, Fill and Image settings",
        int(operationPresets().size()));
    add(PresetCategory::Flows, "Operation Flows", "Saved operation chains",
        int(PresetStore::instance().flowPresets(m_machineId).size()));
    add(PresetCategory::Positions, "Positions", "Saved machine coordinates",
        int(PresetStore::instance().positions(m_machineId).size()));
    // Macros tab hidden from the UI for now (execution engine not yet shipped);
    // implementation stays intact.
    // add(PresetCategory::Macros, "Macros", "Typed step sequences",
    //     int(PresetStore::instance().macros(m_machineId).size()));
}

void PresetManagerScreen::rebuildList()
{
    const QString q = m_query.trimmed().toLower();
    m_items.clear();
    m_itemIds.clear();
    m_chips.clear();
    m_showThicknessFilter = false;
    m_thicknessLabel.clear();
    m_thicknessOptions.clear();
    m_showMaterialFilter = false;
    m_materialFilterLabel.clear();
    m_materialFilterOptions.clear();
    m_showSourceFilter = false;
    m_sourceFilterLabel.clear();
    m_sourceFilterOptions.clear();
    m_showOtherMaterialsBanner = false;
    m_otherMaterialsNote.clear();
    std::vector<std::uint64_t> rawIds;
    QString emptyLabel;

    auto pushChip = [this](const QString& label) {
        FilterChip c; c.label = text(label); c.on = label == m_chip; m_chips.push_back(c);
    };

    switch (m_category) {
    case PresetCategory::Models: {
        emptyLabel = QStringLiteral("models");
        for (const MachineModel& m : models()) {
            rawIds.push_back(m.id);
            const QString blob = (m.name + QLatin1Char(' ') + m.manufacturer).toLower();
            if (!q.isEmpty() && !blob.contains(q)) continue;
            ListRow r;
            r.name = text(m.name);
            r.sub = text(m.manufacturer
                + (m.opticalWatts > 0 ? QString::fromUtf8(" \xC2\xB7 %1W").arg(m.opticalWatts) : QString()));
            r.hasTag = m.origin == PresetOrigin::Builtin;
            r.tag = r.hasTag ? "Built-in" : ""; r.tagCls = "hz-badge";
            r.selected = m.id == m_selectedId;
            m_items.push_back(r);
            m_itemIds.push_back(m.id);
        }
        break;
    }
    case PresetCategory::Materials: {
        emptyLabel = QStringLiteral("materials");
        const std::vector<Material> all = materials();
        // Counted in ONE pass rather than per row: with the calculated
        // category in the library every material has operations, so the
        // per-row query this used to do would walk the whole merged list
        // once for each of a couple of hundred rows.
        QHash<MaterialId, int> opsPerMaterial;
        for (const OperationPreset& p : operationPresets())
            if (p.materialId != kInvalidMaterialId) ++opsPerMaterial[p.materialId];
        QSet<QString> cats, thks;
        for (const Material& m : all) {
            cats.insert(m.category.isEmpty() ? QStringLiteral("Other") : m.category);
            if (m.thicknessMm > 0.0) thks.insert(QString::number(m.thicknessMm, 'g', 4));
        }
        pushChip(QStringLiteral("All"));
        QStringList sortedCats = cats.values(); sortedCats.sort();
        for (const QString& c : sortedCats) pushChip(c);

        m_showThicknessFilter = true;
        m_thicknessLabel = "Any thickness";
        PickerOption any;
        any.value = "any"; any.label = "Any thickness";
        any.selected = m_thicknessFilter == QStringLiteral("any");
        m_thicknessOptions.push_back(any);
        QStringList sortedThk = thks.values();
        std::sort(sortedThk.begin(), sortedThk.end(),
            [](const QString& a, const QString& b) { return a.toDouble() < b.toDouble(); });
        for (const QString& t : sortedThk) {
            PickerOption o;
            o.value = text(t);
            o.label = text(t + QStringLiteral(" mm"));
            o.selected = m_thicknessFilter == t;
            if (o.selected) m_thicknessLabel = o.label;
            m_thicknessOptions.push_back(o);
        }

        for (const Material& m : all) {
            rawIds.push_back(m.id);
            const QString cat = m.category.isEmpty() ? QStringLiteral("Other") : m.category;
            if (m_chip != QStringLiteral("All") && cat != m_chip) continue;
            if (m_thicknessFilter != QStringLiteral("any")
                && QString::number(m.thicknessMm, 'g', 4) != m_thicknessFilter) continue;
            const QString blob = (m.name + QLatin1Char(' ') + m.type + QLatin1Char(' ') + cat
                + QLatin1Char(' ') + m.tags).toLower();
            if (!q.isEmpty() && !blob.contains(q)) continue;
            const int opsCount = opsPerMaterial.value(m.id);
            ListRow r;
            r.name = text(m.thicknessMm > 0
                ? m.name + QStringLiteral(" (") + QString::number(m.thicknessMm, 'g', 4) + QStringLiteral(" mm)")
                : m.name);
            r.sub = text(cat + QString::fromUtf8(" \xC2\xB7 ")
                + (m.thicknessMm > 0 ? QString::number(m.thicknessMm, 'g', 4) + QStringLiteral(" mm")
                                     : QStringLiteral("unspecified"))
                + QString::fromUtf8(" \xC2\xB7 ") + QString::number(opsCount)
                + (opsCount == 1 ? QStringLiteral(" operation") : QStringLiteral(" operations")));
            r.hasTag = m.origin == PresetOrigin::Builtin;
            r.tag = r.hasTag ? "Built-in" : ""; r.tagCls = "hz-badge";
            r.selected = m.id == m_selectedId;
            m_items.push_back(r);
            m_itemIds.push_back(m.id);
        }
        break;
    }
    case PresetCategory::Operations: {
        emptyLabel = QStringLiteral("operations");
        // One chip per PROCESS: filtering by strategy would hide every
        // generic recipe, which is most of the library.
        QStringList processes{QStringLiteral("All")};
        for (OperationProcess process : allOperationProcesses())
            processes << operations::processLabel(process);
        for (const QString& t : processes) pushChip(t);
        const std::vector<Material> mats = materials();
        auto materialName = [&mats](MaterialId id) -> QString {
            for (const Material& m : mats) if (m.id == id) return m.name;
            return {};
        };
        // Several materials can share a name at different thicknesses, so
        // the filter dropdown needs the thickness to tell them apart.
        auto materialLabel = [&mats](MaterialId id) -> QString {
            for (const Material& m : mats) if (m.id == id)
                return m.thicknessMm > 0.0
                    ? m.name + QStringLiteral(" (") + QString::number(m.thicknessMm, 'g', 4) + QStringLiteral(" mm)")
                    : m.name;
            return {};
        };

        // Revision §5's two cases: a job with a material orders job-material
        // -> generic -> others (that last group hidden until
        // show_other_materials asks); a job with none orders generic ->
        // everything else, grouped by material. Neither applies outside
        // SelectOperation mode (Manage just lists them).
        const bool inPicker = m_mode == PresetManagerMode::SelectOperation;
        const bool hasJobMaterial = inPicker && m_jobMaterialId != kInvalidMaterialId;
        auto rankOf = [this, inPicker, hasJobMaterial](const OperationPreset& p) {
            if (!inPicker) return 0;
            if (hasJobMaterial) {
                if (p.materialId == m_jobMaterialId) return 0;
                if (p.materialId == kInvalidMaterialId) return 1;
                return 2;
            }
            return p.materialId == kInvalidMaterialId ? 0 : 1;
        };
        std::vector<OperationPreset> all = operationPresets();

        // Revision §3's material filter: the materials some operation on
        // this machine actually points at. That used to be a small subset of
        // the catalogue -- it is now most of it, since every material has a
        // calculated pair, and the rule still earns its keep for the ones
        // nothing covers (a material with no thickness, say).
        m_showMaterialFilter = true;
        m_materialFilterLabel = "All materials";
        PickerOption allMats; allMats.value = "all"; allMats.label = "All materials";
        allMats.selected = m_operationMaterialFilter == QStringLiteral("all");
        m_materialFilterOptions.push_back(allMats);
        PickerOption generic; generic.value = "generic"; generic.label = "Generic (any material)";
        generic.selected = m_operationMaterialFilter == QStringLiteral("generic");
        if (generic.selected) m_materialFilterLabel = generic.label;
        m_materialFilterOptions.push_back(generic);
        // The three categories, selectable one at a time (§6). The counts
        // are in the labels because the whole point of the filter is to say
        // how much of this list is a manufacturer recipe and how much is an
        // estimate -- a distinction the badge only makes one row at a time.
        m_showSourceFilter = true;
        int builtinCount = 0, calculatedCount = 0, userCount = 0;
        for (const OperationPreset& p : all) {
            if (p.origin == PresetOrigin::Builtin) ++builtinCount;
            else if (p.origin == PresetOrigin::Calculated) ++calculatedCount;
            else ++userCount;
        }
        const std::vector<std::pair<QString, QString>> sources = {
            {QStringLiteral("all"), tr("All sources (%1)").arg(all.size())},
            {QStringLiteral("builtin"), tr("Built-in \xC2\xB7 manufacturer (%1)").arg(builtinCount)},
            {QStringLiteral("calculated"), tr("Calculated for this machine (%1)").arg(calculatedCount)},
            {QStringLiteral("user"), tr("Custom (%1)").arg(userCount)},
        };
        m_sourceFilterLabel = text(sources.front().second);
        for (const auto& [value, label] : sources) {
            PickerOption o;
            o.value = text(value);
            o.label = text(label);
            o.selected = m_operationSourceFilter == value;
            if (o.selected) m_sourceFilterLabel = o.label;
            m_sourceFilterOptions.push_back(o);
        }

        std::vector<MaterialId> usedMaterials;
        if (hasJobMaterial && MaterialStore::instance().byId(m_jobMaterialId) != nullptr)
            usedMaterials.push_back(m_jobMaterialId);
        for (const OperationPreset& p : all) {
            if (p.materialId == kInvalidMaterialId) continue;
            if (std::find(usedMaterials.begin(), usedMaterials.end(), p.materialId) == usedMaterials.end())
                usedMaterials.push_back(p.materialId);
        }
        std::sort(usedMaterials.begin(), usedMaterials.end(),
            [&materialName](MaterialId a, MaterialId b) { return materialName(a) < materialName(b); });
        for (MaterialId id : usedMaterials) {
            PickerOption o;
            o.value = text(QString::number(id));
            o.label = text(materialLabel(id));
            o.selected = m_operationMaterialFilter == QString::number(id);
            if (o.selected) m_materialFilterLabel = o.label;
            m_materialFilterOptions.push_back(o);
        }

        std::stable_sort(all.begin(), all.end(), [&](const OperationPreset& a, const OperationPreset& b) {
            const int ra = rankOf(a), rb = rankOf(b);
            if (ra != rb) return ra < rb;
            // "agrupadas por material": cluster the ungrouped tail by name
            // once rank alone no longer orders them.
            if (!hasJobMaterial && ra == 1 && a.materialId != b.materialId)
                return materialName(a.materialId) < materialName(b.materialId);
            return false;
        });

        int hiddenOtherCount = 0;
        for (const OperationPreset& p : all) {
            rawIds.push_back(p.id);
            const int rank = rankOf(p);
            if (hasJobMaterial && rank == 2 && !m_showOtherMaterials) { ++hiddenOtherCount; continue; }
            const QString typeLabel = opIdentityLabel(p);
            if (m_chip != QStringLiteral("All")
                && operations::processLabel(p.process) != m_chip) continue;
            if (m_operationMaterialFilter == QStringLiteral("generic")) {
                if (p.materialId != kInvalidMaterialId) continue;
            } else if (m_operationMaterialFilter != QStringLiteral("all")) {
                if (QString::number(p.materialId) != m_operationMaterialFilter) continue;
            }
            if (m_operationSourceFilter != QStringLiteral("all")
                && m_operationSourceFilter != sourceKey(p.origin)) continue;
            const QString blob = (p.name + QLatin1Char(' ') + typeLabel + QLatin1Char(' ') + p.tags).toLower();
            if (!q.isEmpty() && !blob.contains(q)) continue;
            ListRow r;
            r.name = text(p.name);
            const QString matTag = p.materialId != kInvalidMaterialId
                ? QString::fromUtf8(" \xC2\xB7 ") + materialName(p.materialId) : QString::fromUtf8(" \xC2\xB7 Generic");
            r.sub = text(QString::number(p.params.power01 * 100.0, 'f', 0) + QString::fromUtf8("% \xC2\xB7 ")
                + QString::number(p.params.speedMmPerSec, 'f', 0) + QString::fromUtf8(" mm/s \xC2\xB7 ")
                + QString::number(p.params.passes) + (p.params.passes == 1 ? " pass" : " passes") + matTag
                + (p.origin == PresetOrigin::Builtin ? QString::fromUtf8(" \xC2\xB7 Built-in")
                   : p.origin == PresetOrigin::Calculated ? QString::fromUtf8(" \xC2\xB7 Calculated")
                   : QString()));
            r.hasTag = true; r.tag = text(typeLabel); r.tagCls = text(opBadgeCls(p.process));
            r.selected = p.id == m_selectedId;
            m_items.push_back(r);
            m_itemIds.push_back(p.id);
        }
        m_showOtherMaterialsBanner = hasJobMaterial && hiddenOtherCount > 0 && !m_showOtherMaterials;
        m_otherMaterialsNote = text(tr("%1 operation(s) from other materials are hidden.").arg(hiddenOtherCount));
        break;
    }
    case PresetCategory::Flows: {
        emptyLabel = QStringLiteral("operation flows");
        for (const OperationFlowPreset& f : PresetStore::instance().flowPresets(m_machineId)) {
            rawIds.push_back(f.id);
            const QString blob = (f.name + QLatin1Char(' ') + f.description).toLower();
            if (!q.isEmpty() && !blob.contains(q)) continue;
            ListRow r;
            r.name = text(f.name);
            r.sub = text(QString::number(f.steps.size())
                + (f.steps.size() == 1 ? QStringLiteral(" operation") : QStringLiteral(" operations"))
                + (f.description.isEmpty() ? QString() : QString::fromUtf8(" \xC2\xB7 ") + f.description));
            r.selected = f.id == m_selectedId;
            m_items.push_back(r);
            m_itemIds.push_back(f.id);
        }
        break;
    }
    case PresetCategory::Positions: {
        emptyLabel = QStringLiteral("positions");
        static const QStringList types = {"All", "Parking", "Loading", "Focus", "Custom"};
        for (const QString& t : types) pushChip(t);
        for (const MachinePosition& p : PresetStore::instance().positions(m_machineId)) {
            rawIds.push_back(p.id);
            const QString typeLabel = positionTypeLabel(
                p.type == PositionType::Parking ? "parking" : p.type == PositionType::Loading ? "loading"
                : p.type == PositionType::Focus ? "focus" : "custom");
            if (m_chip != QStringLiteral("All") && typeLabel != m_chip) continue;
            const QString blob = (p.name + QLatin1Char(' ') + typeLabel + QLatin1Char(' ') + p.description).toLower();
            if (!q.isEmpty() && !blob.contains(q)) continue;
            ListRow r;
            r.name = text(p.name);
            r.sub = text(QString::fromUtf8("X %1 \xC2\xB7 Y %2 mm")
                .arg(units::umToMm(p.point.x), 0, 'f', 1).arg(units::umToMm(p.point.y), 0, 'f', 1));
            r.hasTag = true; r.tag = text(typeLabel); r.tagCls = "hz-badge";
            r.selected = p.id == m_selectedId;
            m_items.push_back(r);
            m_itemIds.push_back(p.id);
        }
        break;
    }
    case PresetCategory::Macros: {
        emptyLabel = QStringLiteral("macros");
        for (const MachineMacro& m : PresetStore::instance().macros(m_machineId)) {
            rawIds.push_back(m.id);
            const QString blob = (m.name + QLatin1Char(' ') + m.description).toLower();
            if (!q.isEmpty() && !blob.contains(q)) continue;
            const int off = int(std::count_if(m.steps.begin(), m.steps.end(),
                [](const MacroStep& s) { return !s.enabled; }));
            ListRow r;
            r.name = text(m.name);
            r.sub = text(QString::number(m.steps.size())
                + (m.steps.size() == 1 ? QStringLiteral(" step") : QStringLiteral(" steps"))
                + (off ? QString::fromUtf8(" \xC2\xB7 %1 disabled").arg(off) : QString())
                + (m.description.isEmpty() ? QString() : QString::fromUtf8(" \xC2\xB7 ") + m.description));
            r.selected = m.id == m_selectedId;
            m_items.push_back(r);
            m_itemIds.push_back(m.id);
        }
        break;
    }
    }

    if (!m_isNew) {
        const bool stillThere = std::find(m_itemIds.begin(), m_itemIds.end(), m_selectedId) != m_itemIds.end();
        if (!stillThere) {
            m_selectedId = m_itemIds.empty() ? 0 : m_itemIds.front();
            loadDraftFromSelection();
            // Every row's `selected` flag above was computed against the OLD
            // m_selectedId; m_itemIds is the row-for-row parallel that lets
            // this fix them up without re-deriving each row's display text.
            for (std::size_t i = 0; i < m_items.size(); ++i)
                m_items[i].selected = m_itemIds[i] == m_selectedId;
        }
    }

    m_hasSel = m_selectedId != 0 || m_isNew;
    m_noSel = !m_hasSel;
    m_emptyList = m_items.empty();
    m_emptyTitle = text(rawIds.empty() ? QStringLiteral("No %1 yet").arg(emptyLabel) : QStringLiteral("No matches"));
    m_emptyText = text(!rawIds.empty() ? tr("Clear the search or the filter.")
        : m_category == PresetCategory::Operations && activeModelId() == kInvalidMachineModelId
            ? tr("Pick a catalogued model for this machine, or create the first one.")
        : tr("Create the first one."));
    m_lockList = false;
}

namespace {
String formatMeta(qint64 createdMs, qint64 updatedMs)
{
    if (createdMs == 0 && updatedMs == 0) return {};
    auto fmt = [](qint64 ms) { return QDateTime::fromMSecsSinceEpoch(ms).toString(QStringLiteral("MMM d, yyyy")); };
    return text(QObject::tr("Created %1 \xC2\xB7 Updated %2").arg(fmt(createdMs)).arg(fmt(updatedMs)));
}
} // namespace

void PresetManagerScreen::rebuildDetail()
{
    m_isModel = m_category == PresetCategory::Models;
    m_isMat = m_category == PresetCategory::Materials;
    m_isOp = m_category == PresetCategory::Operations;
    m_isFlow = m_category == PresetCategory::Flows;
    m_isPos = m_category == PresetCategory::Positions;
    m_isMac = m_category == PresetCategory::Macros;

    if (!m_hasSel) {
        m_detailTitle.clear(); m_detailId.clear(); m_meta.clear();
        m_saveDisabled = true; m_revertDisabled = true;
        m_confirmingDelete = false;
        m_deleteRefs.clear();
        return;
    }

    const bool libraryOwned = isCurrentLibraryOwned();
    // Selection mode is browse-only (feat-preset-manager.md: "restricted
    // interface... to select an existing preset") -- the Save/Revert footer
    // and the delete confirmation are hidden there (see manager.rml's
    // select_mode gates), so an edit would have no way back were it allowed.
    m_readOnly = libraryOwned || m_selectMode;
    m_lockActions = m_isNew || libraryOwned;

    QString name;
    switch (m_category) {
    case PresetCategory::Models:     rebuildModelDetail();     name = qstr(m_modelDraft.name); break;
    case PresetCategory::Materials:  rebuildMaterialDetail();  name = qstr(m_matDraft.name); break;
    case PresetCategory::Operations: rebuildOperationDetail(); name = qstr(m_opDraft.name); break;
    case PresetCategory::Flows:      rebuildFlowDetail();      name = qstr(m_flowDraft.name); break;
    case PresetCategory::Positions:  rebuildPositionDetail();  name = qstr(m_posDraft.name); break;
    case PresetCategory::Macros:     rebuildMacroDetail();     name = qstr(m_macDraft.name); break;
    }
    // Duplicate is the only edit path for anything the library owns
    if (libraryOwned) m_saveDisabled = true;

    m_detailTitle = text(name.isEmpty() ? tr("Untitled") : name);
    m_detailId = m_isNew ? String() : text(tr("ID %1").arg(m_selectedId));
    // The badge is how the three categories stay told apart (§6: "Os presets
    // devem ser identificaveis como calculados"), which is why Calculated
    // gets its own word and its own colour rather than reading as built-in.
    const bool calculated = isCurrentCalculated();
    m_detailBadge = text(m_isNew ? tr("New")
        : calculated ? tr("Calculated")
        : isBuiltinPresetId(m_selectedId) ? tr("Built-in")
        : (isDirty() ? tr("Edited") : tr("User")));
    m_detailBadgeCls = (m_isNew || isDirty()) ? "hz-badge warn"
        : calculated ? "hz-badge info" : "hz-badge";

    // ── delete confirmation ──
    m_deleteRefs.clear();
    m_materialHasOps = false;
    if (m_category == PresetCategory::Materials && !m_isNew) {
        const auto ops = PresetStore::instance().operationsForMaterialAnyMachine(m_selectedId);
        m_materialHasOps = !ops.empty();
        m_deleteText = text(m_materialHasOps
            ? tr("%1 operation(s) use this material. Choose what happens to them:").arg(ops.size())
            : tr("This cannot be undone."));
    } else if (!m_isNew) {
        std::vector<QString> refs;
        if (m_category == PresetCategory::Operations) {
            for (const OperationFlowPreset& f : PresetStore::instance().flowsReferencingOperation(m_selectedId))
                refs.push_back(tr("Flow \"%1\" will lose this step").arg(f.name));
        } else if (m_category == PresetCategory::Positions) {
            for (const MachineMacro& mm : PresetStore::instance().macrosReferencingPosition(m_selectedId))
                refs.push_back(tr("Macro \"%1\" will have a step disabled").arg(mm.name));
        }
        for (const QString& r : refs) { RefRow rr; rr.text = text(r); m_deleteRefs.push_back(rr); }
        m_deleteText = text(refs.empty() ? tr("This cannot be undone.")
            : tr("This is referenced elsewhere. Deleting it updates those references:"));
    }
    m_deleteLabel = text(m_deleteRefs.empty() ? tr("Delete") : tr("Update %1 and delete").arg(m_deleteRefs.size()));

    m_revertLabel = text(m_isNew ? tr("Discard") : tr("Revert"));
    m_revertDisabled = !isDirty();
}

// ----------------------------------------------------------- Models detail

void PresetManagerScreen::rebuildModelDetail()
{
    m_saveDisabled = !isDirty() || qstr(m_modelDraft.name).trimmed().isEmpty();
    m_meta.clear(); // MachineModel carries no timestamps -- a catalog row, not a working preset
}

// --------------------------------------------------------- Materials detail

void PresetManagerScreen::rebuildMaterialDetail()
{
    const bool nameOk = !qstr(m_matDraft.name).trimmed().isEmpty();
    m_saveDisabled = !isDirty() || !nameOk;

    // A pending Browse/Clear (not yet saved) previews directly from its own
    // source path; otherwise the thumbnail is whatever the material last
    // had saved (MaterialStore::imagePath() resolves the stored filename
    // under AppPaths::subDir("materials")).
    if (m_matPendingImage) {
        m_matImagePath = text(*m_matPendingImage);
        m_matHasImage = !m_matPendingImage->isEmpty();
    } else {
        m_matHasImage = !m_matImageFile.isEmpty();
        m_matImagePath = m_matHasImage
            ? text(QDir(AppPaths::subDir(QStringLiteral("materials"))).filePath(m_matImageFile)) : String();
    }

    m_matOps.clear();
    const std::vector<OperationPreset> ops = m_isNew ? std::vector<OperationPreset>{}
        : operationsForMaterial(m_selectedId);
    for (const OperationPreset& p : ops) {
        MaterialOpRow row;
        row.type = text(opIdentityLabel(p));
        row.typeCls = text(opBadgeCls(p.process));
        row.name = text(p.name);
        // The source belongs in this line as much as the numbers do: a
        // material with both a bench-measured recipe and an estimate shows
        // them side by side here, and which is which is the whole question
        // the operator is asking of this list.
        row.summary = text(QString::fromUtf8("%1% \xC2\xB7 %2 mm/s \xC2\xB7 %3%4 \xC2\xB7 %5")
            .arg(p.params.power01 * 100.0, 0, 'f', 0).arg(p.params.speedMmPerSec, 0, 'f', 0)
            .arg(p.params.passes).arg(p.params.passes == 1 ? " pass" : " passes")
            .arg(p.origin == PresetOrigin::Builtin ? tr("Built-in")
                 : p.origin == PresetOrigin::Calculated ? tr("Calculated") : tr("Custom")));
        m_matOps.push_back(row);
    }
    m_matNoOps = m_matOps.empty();
    const int genericCount = m_isNew ? 0
        : int(PresetStore::instance().genericOperations(m_machineId, activeModelId()).size());
    // The calculated pair is the one thing every material has, whether or
    // not this machine is pointed at a catalogued model -- so when it is
    // not, say what IS available rather than only what is missing.
    const QString calculatedNote = RuntimePresetService::instance().unavailableReason(m_machineId);
    m_matGenericNote = text(!calculatedNote.isEmpty() && activeModelId() == kInvalidMachineModelId
        ? tr("This machine is not pointed at a catalogued model, so it has no built-in operations "
             "for any material yet.")
        : !calculatedNote.isEmpty() ? calculatedNote
        : genericCount == 0 ? tr("Cut and Engrave are calculated for this machine and every material. "
                                 "No generic operations on this machine.")
        : tr("Cut and Engrave are calculated for this machine and every material. "
             "%1 generic operation(s) are also available.").arg(genericCount));

    if (!m_isNew) {
        if (const Material* m = MaterialStore::instance().byId(m_selectedId); m)
            m_meta = formatMeta(m->createdAtMs, m->updatedAtMs);
    } else {
        m_meta.clear();
    }
}

// --------------------------------------------------------- Operations detail

void PresetManagerScreen::rebuildOperationDetail()
{
    const OperationProcess process =
        operations::io::operationProcessFromString(qstr(m_opDraft.process));

    m_opProcessOptions.clear();
    for (OperationProcess candidate : allOperationProcesses()) {
        PickerOption o;
        o.value = text(operationProcessToString(candidate));
        o.label = text(operations::processLabel(candidate));
        o.selected = candidate == process;
        m_opProcessOptions.push_back(o);
    }

    // The mode row only exists where there is a choice to make, and its
    // first entry is the "no mode" one: a recipe that speaks only to the
    // process, which is what every imported catalogue row is.
    const std::vector<OperationMode>& modes = selectableOperationModes(process);
    m_opShowMode = modes.size() > 1;
    m_opModeOptions.clear();
    if (m_opShowMode) {
        PickerOption any;
        any.value = String();
        any.label = "Any";
        any.selected = m_opDraft.mode.empty();
        m_opModeOptions.push_back(any);
        for (OperationMode mode : modes) {
            PickerOption o;
            o.value = text(operationModeToString(mode));
            o.label = text(operations::modeLabel(mode));
            o.selected = o.value == m_opDraft.mode;
            m_opModeOptions.push_back(o);
        }
    } else if (!m_opDraft.mode.empty()) {
        // Switching Engrave -> Cut leaves a mode behind that the new process
        // cannot run. Dropped here rather than at save time, so what the
        // panel shows and what Save writes never disagree.
        m_opDraft.mode.clear();
    }
    static const std::vector<std::pair<const char*, const char*>> kModes = {
        {"default", "Default (M4)"}, {"constant", "Constant (M3)"}, {"dynamic", "Dynamic (M4)"}};
    m_opPowerModeOptions.clear();
    for (const auto& [value, label] : kModes) {
        PickerOption o; o.value = value; o.label = label; o.selected = m_opDraft.powerMode == value;
        m_opPowerModeOptions.push_back(o);
    }

    const OperationMode effectiveMode = opDraftMode(m_opDraft.process, m_opDraft.mode);
    m_opShowLine = opUsesLine(effectiveMode);
    m_opShowFill = opUsesInterval(effectiveMode) && !opUsesScan(effectiveMode);
    m_opShowHatch = opUsesHatch(effectiveMode);
    m_opShowRaster = opUsesScan(effectiveMode);

    m_opMaterialOptions.clear();
    PickerOption anyMat; anyMat.value = "0"; anyMat.label = "Any material (generic)";
    anyMat.selected = m_opDraft.materialId == "0";
    // Default label first so a deleted materialId never leaves the previous
    // preset's material name stuck in the combo header.
    m_opMaterialLabel = anyMat.label;
    m_opMaterialOptions.push_back(anyMat);
    for (const Material& mt : materials()) {
        PickerOption o;
        o.value = text(QString::number(mt.id));
        o.label = text(mt.name);
        o.selected = o.value == m_opDraft.materialId;
        if (o.selected) m_opMaterialLabel = o.label;
        m_opMaterialOptions.push_back(o);
    }

    m_opErrors.clear();
    const bool nameOk = !qstr(m_opDraft.name).trimmed().isEmpty();
    if (!nameOk) m_opErrors.push_back(text(tr("Name is required.")));
    const auto speed = num(m_opDraft.speedMmPerSec);
    const bool speedOk = speed && *speed > 0.0;
    if (!speedOk) m_opErrors.push_back(text(tr("Speed must be greater than 0 mm/s.")));
    const auto power = num(m_opDraft.powerPct);
    const bool powerOk = power && *power >= 0.0 && *power <= 100.0;
    if (!powerOk) m_opErrors.push_back(text(tr("Laser power must be 0-100%.")));
    const auto passes = num(m_opDraft.passes);
    const bool passesOk = passes && std::floor(*passes) == *passes
        && *passes >= 1.0 && *passes <= static_cast<double>(kMaxPasses);
    if (!passesOk) {
        m_opErrors.push_back(text(tr("Passes must be a whole number between 1 and %1.").arg(kMaxPasses)));
    }

    bool lineOk = true;
    if (m_opShowLine) {
        const auto kerf = num(m_opDraft.kerfMm);
        if (!kerf || *kerf < 0.0) {
            lineOk = false;
            m_opErrors.push_back(text(tr("Kerf must be 0 or greater.")));
        }
        const auto overcut = num(m_opDraft.overcutMm);
        if (!overcut || *overcut < 0.0) {
            lineOk = false;
            m_opErrors.push_back(text(tr("Overcut must be 0 or greater.")));
        }
        const auto startPause = num(m_opDraft.startPauseMs);
        if (!startPause || *startPause < 0.0) {
            lineOk = false;
            m_opErrors.push_back(text(tr("Start pause must be 0 or greater.")));
        }
        const auto endPause = num(m_opDraft.endPauseMs);
        if (!endPause || *endPause < 0.0) {
            lineOk = false;
            m_opErrors.push_back(text(tr("End pause must be 0 or greater.")));
        }
        const auto perfCut = num(m_opDraft.perforationCutMm);
        if (!perfCut || *perfCut < 0.0) {
            lineOk = false;
            m_opErrors.push_back(text(tr("Perforation cut length must be 0 or greater.")));
        }
        const auto perfSkip = num(m_opDraft.perforationSkipMm);
        if (!perfSkip || *perfSkip < 0.0) {
            lineOk = false;
            m_opErrors.push_back(text(tr("Perforation skip length must be 0 or greater.")));
        }
    }

    bool fillOk = true;
    if (m_opShowFill) {
        const auto interval = num(m_opDraft.intervalMm);
        if (!interval || *interval <= 0.0) {
            fillOk = false;
            m_opErrors.push_back(text(tr("Fill interval must be greater than 0 mm.")));
        }
        if (m_opShowHatch && !num(m_opDraft.scanAngleDeg)) {
            fillOk = false;
            m_opErrors.push_back(text(tr("Scan angle must be a number.")));
        }
    }

    bool rasterOk = true;
    if (m_opShowRaster) {
        const auto interval = num(m_opDraft.intervalMm);
        if (!interval || *interval <= 0.0) {
            rasterOk = false;
            m_opErrors.push_back(text(tr("Fill interval must be greater than 0 mm.")));
        }
        const auto overscan = num(m_opDraft.overscanMm);
        if (!overscan || *overscan < 0.0) {
            rasterOk = false;
            m_opErrors.push_back(text(tr("Overscan must be 0 or greater.")));
        }
        const auto minPower = num(m_opDraft.minPowerPct);
        const bool minPowerOk = minPower && *minPower >= 0.0 && *minPower <= 100.0
            && (!power || *minPower <= *power);
        if (!minPowerOk) {
            rasterOk = false;
            m_opErrors.push_back(text(tr("Min power must be 0-100%, and not above max power.")));
        }
    }

    m_opUsedBy.clear();
    if (!m_isNew) {
        for (const OperationFlowPreset& f : PresetStore::instance().flowsReferencingOperation(m_selectedId))
            m_opUsedBy.push_back(text(f.name));
    }
    m_opNotUsed = m_opUsedBy.empty();

    m_saveDisabled = !isDirty()
        || !(nameOk && speedOk && powerOk && passesOk && lineOk && fillOk && rasterOk);

    if (!m_isNew) {
        if (const OperationPreset* p = operationById(m_selectedId); p)
            m_meta = formatMeta(p->createdAtMs, p->updatedAtMs);
    } else {
        m_meta.clear();
    }
}

// --------------------------------------------------------------- Flows detail

void PresetManagerScreen::rebuildFlowDetail()
{
    const std::vector<OperationPreset> all = operationPresets();
    auto findPreset = [&all](OperationPresetId id) -> const OperationPreset* {
        for (const OperationPreset& p : all) if (p.id == id) return &p;
        return nullptr;
    };

    m_flowStepRows.clear();
    for (std::size_t i = 0; i < m_flowSteps.size(); ++i) {
        const OperationFlowStep& step = m_flowSteps[i];
        const OperationPreset* p = findPreset(step.presetId);
        FlowStepRow row;
        row.name = text(p ? p->name : tr("Missing operation preset"));
        row.typeBadge = p ? text(opIdentityLabel(*p)) : String("?");
        row.typeBadgeCls = p ? text(opBadgeCls(p->process)) : "hz-badge err";
        row.summary = p ? text(QString::fromUtf8("%1% \xC2\xB7 %2 mm/s").arg(p->params.power01 * 100.0, 0, 'f', 0)
            .arg(p->params.speedMmPerSec, 0, 'f', 0)) : String();
        row.enabled = step.enabled;
        row.upOff = i == 0;
        row.downOff = i + 1 == m_flowSteps.size();
        m_flowStepRows.push_back(row);
    }
    m_flowNoSteps = m_flowStepRows.empty();

    m_flowAddOptions.clear();
    m_flowAddLabel = "Add an operation";
    for (const OperationPreset& p : all) {
        // A step is a persisted REFERENCE to a preset (PresetTypes.hpp), and
        // a calculated preset is not something to hold a reference to: its
        // numbers change with the machine's own and it stops existing the
        // moment the material does. Duplicate turns one into a user preset,
        // which a flow can then step through.
        if (p.origin == PresetOrigin::Calculated) continue;
        PickerOption o;
        o.value = text(QString::number(p.id));
        o.label = text(opIdentityLabel(p) + QString::fromUtf8(" \xC2\xB7 ") + p.name);
        m_flowAddOptions.push_back(o);
    }

    const bool nameOk = !qstr(m_flowDraft.name).trimmed().isEmpty();
    m_saveDisabled = !isDirty() || !nameOk;

    if (!m_isNew) {
        if (const OperationFlowPreset* f = PresetStore::instance().flowById(m_selectedId); f)
            m_meta = formatMeta(f->createdAtMs, f->updatedAtMs);
    } else {
        m_meta.clear();
    }
}

// ----------------------------------------------------------- Positions detail

void PresetManagerScreen::rebuildPositionDetail()
{
    static const std::vector<std::pair<const char*, const char*>> kTypes = {
        {"parking", "Parking"}, {"loading", "Loading"}, {"focus", "Focus"}, {"custom", "Custom"}};
    (void)kTypes; // the <select> in markup lists these literally, same as Connection's dialect

    m_posOriginName = "top-left";

    const MachineProfile* profile = MachineStore::instance().profileById(m_machineId);
    const double bedWmm = profile ? units::umToMm(profile->hardware.bed.widthUm) : 300.0;
    const double bedHmm = profile && profile->hardware.bed.heightUm > 0 ? units::umToMm(profile->hardware.bed.heightUm) : 300.0;
    const int boxW = 160, boxWTotal = 190;
    const int boxH = bedWmm > 0 ? int(boxW * bedHmm / std::max(1.0, bedWmm)) : boxW;
    const int boxTop = 12 + (150 - boxH) / 2;
    // Bound through data-style-* in the markup, so the value needs its own
    // "dp" unit -- RmlUi's {{ }} text interpolation does not run inside a
    // plain style="..." attribute string.
    m_bedLeft = "15dp"; m_bedTop = text(QString::number(boxTop) + "dp"); m_bedWidth = text(QString::number(boxW) + "dp");
    m_bedHeight = text(QString::number(boxH) + "dp");
    m_bedLabel = text(QString::fromUtf8("%1 \xC3\x97 %2 mm workarea").arg(bedWmm, 0, 'f', 0).arg(bedHmm, 0, 'f', 0));

    // Saved positions live in the application's WORK frame (canvas top-left
    // origin, Y downward) — the same frame Capture reads from
    // MachineController::lastPosition() and Go To passes to moveTo().
    auto toPx = [&](double xMm, double yMm) {
        const double px = 15.0 + (std::clamp(xMm, 0.0, bedWmm) / std::max(1.0, bedWmm)) * boxW - 6.0;
        const double py = boxTop + (std::clamp(yMm, 0.0, bedHmm) / std::max(1.0, bedHmm)) * boxH - 6.0;
        return std::pair<double, double>(px, py);
    };

    const auto x = num(m_posDraft.xMm), y = num(m_posDraft.yMm);
    const bool posOk = x.has_value() && y.has_value();
    const auto [px, py] = toPx(x.value_or(0.0), y.value_or(0.0));
    m_pointLeft = text(QString::number(int(std::round(px))) + "dp");
    m_pointTop = text(QString::number(int(std::round(py))) + "dp");
    const rmlui::Theme& theme = rmlui::theme();
    m_pointColor = text(rmlui::hex(posOk ? theme.accent : theme.err));

    m_otherPoints.clear();
    for (const MachinePosition& p : PresetStore::instance().positions(m_machineId)) {
        if (!m_isNew && p.id == m_selectedId) continue;
        const auto [ox, oy] = toPx(units::umToMm(p.point.x), units::umToMm(p.point.y));
        PointDot d; d.left = text(QString::number(int(std::round(ox + 2))) + "dp"); d.top = text(QString::number(int(std::round(oy + 2))) + "dp");
        m_otherPoints.push_back(d);
    }

    // Capture WRITES the draft (and so needs Save/Revert, hidden in
    // selection mode -- see rebuildDetail()'s m_readOnly comment); Go To
    // only moves the machine and is fine to offer while picking, provided the
    // machine is connected, idle, not alarmed and the target lies inside its
    // usable work area (matching MainWindow::onGoToPositionRequested()).
    m_captureDisabled = m_readOnly || m_controller == nullptr || !m_controller->lastPosition().has_value();

    QString goBlockedReason;
    if (m_controller == nullptr) {
        goBlockedReason = tr("No machine controller available.");
    } else if (isDirty()) {
        goBlockedReason = tr("Save the position before moving to it.");
    } else if (!posOk) {
        goBlockedReason = tr("X and Y must be numbers.");
    } else if (m_controller->connectionState() != ConnectionState::Ready) {
        goBlockedReason = tr("Connect the machine before moving to a saved position.");
    } else if (m_controller->lastStatus().major == MachineStatus::Major::Alarm) {
        goBlockedReason = tr("Controller is in an alarm state — unlock or home it first.");
    } else {
        const JobLifecycleState job = m_controller->lifecycleState();
        if (job == JobLifecycleState::Running || job == JobLifecycleState::Paused
            || job == JobLifecycleState::Queued || job == JobLifecycleState::Planning
            || job == JobLifecycleState::Compiling) {
            goBlockedReason = tr("A job owns the machine right now.");
        } else {
            const MachineProfile& activeProfile = m_controller->profile();
            const geometry::RectUm usable =
                makeMachineView(activeProfile.hardware, activeProfile.user).usableWorkArea();
            const geometry::PointUm target{units::mmToUm(*x), units::mmToUm(*y)};
            if (!usable.isEmpty() && !usable.contains(target))
                goBlockedReason = tr("This point lies outside the machine's usable work area.");
        }
    }

    m_goDisabled = !goBlockedReason.isEmpty();
    m_goLabel = "Go to position";
    m_goHint = text(goBlockedReason.isEmpty()
        ? tr("Moves at a safe travel speed with the laser off.")
        : goBlockedReason);

    const bool nameOk = !qstr(m_posDraft.name).trimmed().isEmpty();
    m_saveDisabled = !isDirty() || !nameOk || !posOk;

    if (!m_isNew) {
        if (const MachinePosition* p = PresetStore::instance().positionById(m_selectedId); p)
            m_meta = formatMeta(p->createdAtMs, p->updatedAtMs);
    } else {
        m_meta.clear();
    }
}

// -------------------------------------------------------------- Macros detail

void PresetManagerScreen::rebuildMacroDetail()
{
    rebuildMacroStepRows();
    rebuildMacroStepEditor();

    const bool nameOk = !qstr(m_macDraft.name).trimmed().isEmpty();
    bool stepsOk = true;
    const auto positions = PresetStore::instance().positions(m_machineId);
    for (const MacroStep& s : m_macSteps) {
        if (s.enabled && !macroStepError(s, positions).isEmpty()) { stepsOk = false; break; }
    }
    m_saveDisabled = !isDirty() || !nameOk || !stepsOk;

    const int enabledCount = int(std::count_if(m_macSteps.begin(), m_macSteps.end(),
        [](const MacroStep& s) { return s.enabled; }));
    m_macRunDisabled = true; // the execution engine is a separate, later feature
    m_macRunHint = text(enabledCount == 0 ? tr("Add at least one step.")
        : tr("Running a macro against the machine is not implemented yet."));

    if (!m_isNew) {
        if (const MachineMacro* m = PresetStore::instance().macroById(m_selectedId); m)
            m_meta = formatMeta(m->createdAtMs, m->updatedAtMs);
    } else {
        m_meta.clear();
    }
}

void PresetManagerScreen::rebuildMacroStepRows()
{
    const auto positions = PresetStore::instance().positions(m_machineId);
    m_macStepRows.clear();
    for (std::size_t i = 0; i < m_macSteps.size(); ++i) {
        const MacroStep& s = m_macSteps[i];
        const QString err = macroStepError(s, positions);
        MacroStepRow row;
        row.n = text(QString::number(i + 1));
        row.kind = text(macroStepKindLabel(s.type));
        row.kindCls = text(macroStepKindCls(s.type));
        row.summary = text(macroStepSummary(s, positions));
        row.enabled = s.enabled;
        const rmlui::Theme& theme = rmlui::theme();
        row.color = text(rmlui::hex(s.enabled ? (err.isEmpty() ? theme.text : theme.err) : theme.textDim));
        const bool current = int(i) == m_selectedStepIndex;
        row.border = text(rmlui::hex(current ? theme.accentHi : theme.borderSubtle));
        row.background = text(rmlui::hex(current ? theme.accentTintRow : theme.bgCard));
        row.upOff = i == 0;
        row.downOff = i + 1 == m_macSteps.size();
        m_macStepRows.push_back(row);
    }
    m_macNoSteps = m_macStepRows.empty();
}

void PresetManagerScreen::syncMacroStepDraftFromSelection()
{
    if (m_selectedStepIndex < 0 || m_selectedStepIndex >= int(m_macSteps.size()))
        return;
    const QVariantMap& p = m_macSteps[std::size_t(m_selectedStepIndex)].params;
    m_macStepDraft.axis = text(p.value(QStringLiteral("axis"), "X").toString());
    m_macStepDraft.distanceMm = text(p.value(QStringLiteral("distanceMm")).toString());
    m_macStepDraft.feedMmPerMin = text(p.value(QStringLiteral("feedMmPerMin")).toString());
    m_macStepDraft.moveMode = text(p.value(QStringLiteral("moveMode"), "relative").toString());
    m_macStepDraft.powerPct = text(p.value(QStringLiteral("powerPct")).toString());
    m_macStepDraft.ms = text(p.value(QStringLiteral("ms")).toString());
    m_macStepDraft.command = text(p.value(QStringLiteral("command")).toString());
    m_macStepDraft.expect = text(p.value(QStringLiteral("expect")).toString());
    m_macStepDraft.condition = text(p.value(QStringLiteral("condition"), "idle").toString());
    m_macStepDraft.timeoutMs = text(p.value(QStringLiteral("timeoutMs")).toString());
}

void PresetManagerScreen::applyMacroStepDraftToSelection()
{
    if (m_selectedStepIndex < 0 || m_selectedStepIndex >= int(m_macSteps.size()))
        return;
    MacroStep& step = m_macSteps[std::size_t(m_selectedStepIndex)];
    QVariantMap& p = step.params;
    // Only the keys this step's type owns: a Dwell that also carried an
    // `axis` would survive a round trip through ProjectFileService and then
    // read as a half-migrated step the next time macroStepBlankParams()
    // changes. GoTo's positionId has no text field -- evMacPickStepPosition
    // writes it straight into params.
    switch (step.type) {
    case MacroStepType::Move:
        p[QStringLiteral("axis")] = qstr(m_macStepDraft.axis);
        p[QStringLiteral("distanceMm")] = qstr(m_macStepDraft.distanceMm);
        p[QStringLiteral("feedMmPerMin")] = qstr(m_macStepDraft.feedMmPerMin);
        p[QStringLiteral("moveMode")] = qstr(m_macStepDraft.moveMode);
        break;
    case MacroStepType::GoTo:
        break;
    case MacroStepType::Power:
        p[QStringLiteral("powerPct")] = qstr(m_macStepDraft.powerPct);
        break;
    case MacroStepType::Dwell:
        p[QStringLiteral("ms")] = qstr(m_macStepDraft.ms);
        break;
    case MacroStepType::Send:
        p[QStringLiteral("command")] = qstr(m_macStepDraft.command);
        p[QStringLiteral("expect")] = qstr(m_macStepDraft.expect);
        break;
    case MacroStepType::Wait:
        p[QStringLiteral("condition")] = qstr(m_macStepDraft.condition);
        p[QStringLiteral("timeoutMs")] = qstr(m_macStepDraft.timeoutMs);
        break;
    }
}

void PresetManagerScreen::rebuildMacroStepEditor()
{
    m_macHasStep = m_selectedStepIndex >= 0 && m_selectedStepIndex < int(m_macSteps.size());
    m_macIsMove = m_macIsGoTo = m_macIsPower = m_macIsDwell = m_macIsSend = m_macIsWait = false;
    m_macPositionOptions.clear();
    m_macStepHeader.clear();
    m_macStepClassLabel.clear();
    m_macStepClassCls.clear();
    m_macStepError.clear();
    m_macStepHasError = false;
    if (!m_macHasStep)
        return;

    const MacroStep& s = m_macSteps[std::size_t(m_selectedStepIndex)];
    m_macStepHeader = text(QString::fromUtf8("Step %1 \xC2\xB7 %2")
        .arg(m_selectedStepIndex + 1).arg(macroStepKindLabel(s.type)));
    m_macIsMove = s.type == MacroStepType::Move;
    m_macIsGoTo = s.type == MacroStepType::GoTo;
    m_macIsPower = s.type == MacroStepType::Power;
    m_macIsDwell = s.type == MacroStepType::Dwell;
    m_macIsSend = s.type == MacroStepType::Send;
    m_macIsWait = s.type == MacroStepType::Wait;

    QString klass;
    if (s.type == MacroStepType::Send) klass = cmdClass(qstr(m_macStepDraft.command));
    else if (s.type == MacroStepType::Power) klass = QStringLiteral("Laser");
    else if (s.type == MacroStepType::GoTo || s.type == MacroStepType::Move) klass = QStringLiteral("Movement");
    else klass = QStringLiteral("Control");
    if (s.type == MacroStepType::Send && klass.isEmpty()) klass = QStringLiteral("Unknown");
    m_macStepClassLabel = text(klass);
    m_macStepClassCls = text(klass == "Laser" ? QStringLiteral("hz-badge err")
        : klass == "Configuration" ? QStringLiteral("hz-badge warn")
        : klass == "Unknown" ? QStringLiteral("hz-badge err") : QStringLiteral("hz-badge info"));

    if (m_macIsGoTo) {
        const quint64 selectedPos = s.params.value(QStringLiteral("positionId")).toULongLong();
        for (const MachinePosition& pos : PresetStore::instance().positions(m_machineId)) {
            PickerOption o;
            o.value = text(QString::number(pos.id));
            o.label = text(QString::fromUtf8("%1 \xC2\xB7 X %2, Y %3").arg(pos.name)
                .arg(units::umToMm(pos.point.x), 0, 'f', 1).arg(units::umToMm(pos.point.y), 0, 'f', 1));
            o.selected = pos.id == selectedPos;
            m_macPositionOptions.push_back(o);
        }
    }

    const QString err = macroStepError(s, PresetStore::instance().positions(m_machineId));
    m_macStepError = text(err);
    m_macStepHasError = !err.isEmpty();
}

// ------------------------------------------------------------- event callbacks

void PresetManagerScreen::evToggleMachinePicker(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_machinePickerOpen = !m_machinePickerOpen;
    refresh();
}

void PresetManagerScreen::evPickMachine(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_machineOptions.size())) return;
    m_machinePickerOpen = false;
    if (!confirmDiscardChanges()) { refresh(); return; }
    selectMachine(qstr(m_machineOptions[std::size_t(index)].value).toULongLong());
}

void PresetManagerScreen::evCloseCombos(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (!m_machinePickerOpen && !m_thicknessPickerOpen && !m_materialFilterPickerOpen
        && !m_sourceFilterPickerOpen && !m_opMaterialPickerOpen && !m_flowAddPickerOpen)
        return;
    m_machinePickerOpen = false;
    m_thicknessPickerOpen = false;
    m_materialFilterPickerOpen = false;
    m_sourceFilterPickerOpen = false;
    m_opMaterialPickerOpen = false;
    m_flowAddPickerOpen = false;
    refresh();
}

void PresetManagerScreen::evSelectCategory(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    static const PresetCategory kOrder[] = {PresetCategory::Models, PresetCategory::Materials,
        PresetCategory::Operations, PresetCategory::Flows, PresetCategory::Positions};
    if (index < 0 || index >= int(std::size(kOrder))) return;
    if (!confirmDiscardChanges()) return;
    selectCategory(kOrder[index]);
}

void PresetManagerScreen::evSelectChip(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1 || int(arguments[0].Get<int>(-1)) < 0 || int(arguments[0].Get<int>(-1)) >= int(m_chips.size()))
        return;
    m_chip = qstr(m_chips[std::size_t(arguments[0].Get<int>(-1))].label);
    refresh();
}

void PresetManagerScreen::evToggleThicknessPicker(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_thicknessPickerOpen = !m_thicknessPickerOpen;
    refresh();
}

void PresetManagerScreen::evSelectThickness(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_thicknessOptions.size())) return;
    m_thicknessPickerOpen = false;
    // The option carries the filter token itself ("any", or the thickness
    // formatted exactly as rebuildList() formats a material's own) -- the
    // label is for reading, never for matching.
    m_thicknessFilter = qstr(m_thicknessOptions[std::size_t(index)].value);
    refresh();
}

void PresetManagerScreen::evToggleMaterialFilterPicker(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_materialFilterPickerOpen = !m_materialFilterPickerOpen;
    refresh();
}

void PresetManagerScreen::evSelectMaterialFilter(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_materialFilterOptions.size())) return;
    m_materialFilterPickerOpen = false;
    m_operationMaterialFilter = qstr(m_materialFilterOptions[std::size_t(index)].value);
    if (m_operationMaterialFilter != QString::number(m_jobMaterialId))
        m_showOtherMaterials = true;
    refresh();
}

void PresetManagerScreen::evToggleSourceFilterPicker(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_sourceFilterPickerOpen = !m_sourceFilterPickerOpen;
    refresh();
}

void PresetManagerScreen::evSelectSourceFilter(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_sourceFilterOptions.size())) return;
    m_sourceFilterPickerOpen = false;
    m_operationSourceFilter = qstr(m_sourceFilterOptions[std::size_t(index)].value);
    refresh();
}

void PresetManagerScreen::evQueryChanged(Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList&)
{
    m_query = qstr(event.GetParameter<Rml::String>("value", Rml::String()));
    refresh();
}

void PresetManagerScreen::evShowOtherMaterials(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_showOtherMaterials = true;
    refresh();
}

void PresetManagerScreen::evSelectItem(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_items.size()) || m_items[std::size_t(index)].locked) return;
    // m_itemIds is rebuildList()'s own row-for-row id list -- reading it
    // here (rather than re-deriving ids from a second copy of the category's
    // filter/sort rules) is what keeps this correct as those rules grow
    // (e.g. revision §5's job-material ordering for Operations).
    if (index >= int(m_itemIds.size())) return;
    selectItem(m_itemIds[std::size_t(index)]);
}

void PresetManagerScreen::evCreateNew(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { createNew(); }
void PresetManagerScreen::evDuplicate(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { duplicateCurrent(); }
void PresetManagerScreen::evSave(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { saveCurrent(); }
void PresetManagerScreen::evRevert(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { revertCurrent(); }

void PresetManagerScreen::evAskDelete(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (!m_hasSel || isCurrentLibraryOwned() || m_isNew) return;
    m_confirmingDelete = true;
    refresh();
}

void PresetManagerScreen::evCancelDelete(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_confirmingDelete = false;
    refresh();
}

void PresetManagerScreen::evConfirmDelete(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    confirmDelete();
}

void PresetManagerScreen::evKeepOperations(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    // "Keep operations": detach now, then fall through to the ordinary
    // delete (confirmDelete() only re-deletes when m_materialHasOps, which
    // this just made moot by clearing every reference).
    if (!m_hasSel || m_category != PresetCategory::Materials) return;
    PresetStore::instance().detachMaterialFromOperations(m_selectedId);
    m_materialHasOps = false;
    confirmDelete();
}

void PresetManagerScreen::evClose(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    // Only in Manage mode: selection mode's button is Cancel, and it hides
    // the Save/Revert footer, so there would be nothing to save and no way
    // out of the dialog but to discard anyway.
    if (!m_selectMode && !confirmDiscardChanges())
        return;
    emit closeRequested();
}

void PresetManagerScreen::evSelectPreset(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (!m_hasSel || m_isNew || isDirty()) return;
    if (m_mode == PresetManagerMode::SelectOperation) emit operationPicked(m_selectedId);
    else if (m_mode == PresetManagerMode::SelectPosition) emit positionPicked(m_selectedId);
    else if (m_mode == PresetManagerMode::SelectFlow) emit flowPicked(m_selectedId);
}

// ---- Material ----

void PresetManagerScreen::evMatBrowseImage(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (!m_hasSel || isCurrentLibraryOwned()) return;
    const QString path = QFileDialog::getOpenFileName(nullptr, tr("Choose material image"), QString(),
        tr("Images (*.png *.jpg *.jpeg *.bmp *.webp)"));
    if (path.isEmpty()) return;
    m_matPendingImage = path;
    m_dirty = true;
    refresh();
}

void PresetManagerScreen::evMatClearImage(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (!m_hasSel || isCurrentLibraryOwned()) return;
    m_matPendingImage = QString(); // "clear", distinct from unset ("no change")
    m_dirty = true;
    refresh();
}

void PresetManagerScreen::evMatNewOperation(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (!m_hasSel || !confirmDiscardChanges()) return;
    // Read the id AFTER the confirmation: saving a brand-new material is
    // what mints it, and discarding one clears it back to invalid.
    const MaterialId materialId = m_selectedId;
    if (materialId == kInvalidMaterialId) return;
    selectCategory(PresetCategory::Operations);
    createNew();
    m_opDraft.materialId = text(QString::number(materialId));
    refresh();
}

// ---- Operation ----

void PresetManagerScreen::evOpPickProcess(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_opProcessOptions.size())) return;
    m_opDraft.process = m_opProcessOptions[std::size_t(index)].value;
    m_dirty = true;
    // rebuildOperationDetail() re-derives the mode row from the new process
    // and clears a mode the new one cannot run.
    refresh();
}

void PresetManagerScreen::evOpPickMode(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_opModeOptions.size())) return;
    m_opDraft.mode = m_opModeOptions[std::size_t(index)].value;
    m_dirty = true;
    refresh();
}

void PresetManagerScreen::evOpPickPowerMode(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_opPowerModeOptions.size())) return;
    m_opDraft.powerMode = m_opPowerModeOptions[std::size_t(index)].value;
    m_dirty = true;
    refresh();
}

void PresetManagerScreen::evOpToggleMaterialPicker(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_opMaterialPickerOpen = !m_opMaterialPickerOpen;
    refresh();
}

void PresetManagerScreen::evOpPickMaterial(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_opMaterialOptions.size())) return;
    m_opDraft.materialId = m_opMaterialOptions[std::size_t(index)].value;
    m_opMaterialPickerOpen = false;
    m_dirty = true;
    refresh();
}

// ---- Position ----

void PresetManagerScreen::evPosCapture(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (!m_controller) return;
    const auto p = m_controller->lastPosition();
    if (!p) return;
    m_posDraft.xMm = fromNumTrim(units::umToMm(p->x), 2);
    m_posDraft.yMm = fromNumTrim(units::umToMm(p->y), 2);
    m_dirty = true;
    refresh();
}

void PresetManagerScreen::evPosGoTo(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (!m_controller || isDirty()) return;
    if (m_controller->connectionState() != ConnectionState::Ready) return;
    if (m_controller->lastStatus().major == MachineStatus::Major::Alarm) return;
    const auto x = num(m_posDraft.xMm), y = num(m_posDraft.yMm);
    if (!x || !y) return;
    const geometry::PointUm target{units::mmToUm(*x), units::mmToUm(*y)};
    const MachineProfile& activeProfile = m_controller->profile();
    const geometry::RectUm usable =
        makeMachineView(activeProfile.hardware, activeProfile.user).usableWorkArea();
    if (!usable.isEmpty() && !usable.contains(target)) return;
    m_controller->moveTo(target);
}

// ---- Flow ----

void PresetManagerScreen::evFlowToggleAddPicker(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_flowAddPickerOpen = !m_flowAddPickerOpen;
    refresh();
}

void PresetManagerScreen::evFlowAddStep(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_flowAddOptions.size())) return;
    m_flowSteps.push_back(OperationFlowStep{qstr(m_flowAddOptions[std::size_t(index)].value).toULongLong(), true});
    m_flowAddPickerOpen = false;
    m_dirty = true;
    refresh();
}

void PresetManagerScreen::evFlowToggleStep(Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_flowSteps.size())) return;
    const bool enabled = event.GetParameter<bool>("data-binding-override-value", false);
    // `data-attrif-checked` sets the checked ATTRIBUTE on the first model
    // update, and InputTypeCheckbox dispatches `change` on that attribute
    // changing -- so this handler runs once per step the moment the panel
    // first renders, with the value it already has. Taking that as an edit
    // marked every flow with a step dirty on open. Same equality guard
    // the drafts' setters carry, and the firmware panel's setValueText().
    if (enabled == m_flowSteps[std::size_t(index)].enabled) return;
    m_flowSteps[std::size_t(index)].enabled = enabled;
    markEdited(PresetCategory::Flows);
}

void PresetManagerScreen::evFlowMoveUp(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index <= 0 || index >= int(m_flowSteps.size())) return;
    std::swap(m_flowSteps[std::size_t(index - 1)], m_flowSteps[std::size_t(index)]);
    m_dirty = true;
    refresh();
}

void PresetManagerScreen::evFlowMoveDown(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index + 1 >= int(m_flowSteps.size())) return;
    std::swap(m_flowSteps[std::size_t(index)], m_flowSteps[std::size_t(index + 1)]);
    m_dirty = true;
    refresh();
}

void PresetManagerScreen::evFlowRemoveStep(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_flowSteps.size())) return;
    m_flowSteps.erase(m_flowSteps.begin() + index);
    m_dirty = true;
    refresh();
}

// ---- Macro ----

void PresetManagerScreen::evMacAddType(Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList&)
{
    m_addStepType = event.GetParameter<Rml::String>("value", Rml::String());
}

void PresetManagerScreen::evMacAddStep(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    MacroStepType type = MacroStepType::Move;
    if (m_addStepType == "goto") type = MacroStepType::GoTo;
    else if (m_addStepType == "power") type = MacroStepType::Power;
    else if (m_addStepType == "dwell") type = MacroStepType::Dwell;
    else if (m_addStepType == "send") type = MacroStepType::Send;
    else if (m_addStepType == "wait") type = MacroStepType::Wait;

    MacroStep step;
    step.type = type;
    step.enabled = true;
    step.params = macroStepBlankParams(type);
    const int insertAt = std::min(m_selectedStepIndex + 1, int(m_macSteps.size()));
    m_macSteps.insert(m_macSteps.begin() + insertAt, step);
    m_selectedStepIndex = insertAt;
    syncMacroStepDraftFromSelection();
    m_dirty = true;
    refresh();
}

void PresetManagerScreen::evMacSelectStep(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_macSteps.size())) return;
    m_selectedStepIndex = index;
    syncMacroStepDraftFromSelection();
    refresh();
}

void PresetManagerScreen::evMacToggleStep(Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_macSteps.size())) return;
    const bool enabled = event.GetParameter<bool>("data-binding-override-value", false);
    // `data-attrif-checked` sets the checked ATTRIBUTE on the first model
    // update, and InputTypeCheckbox dispatches `change` on that attribute
    // changing -- so this handler runs once per step the moment the panel
    // first renders, with the value it already has. Taking that as an edit
    // marked every macro with a step dirty on open. Same equality guard
    // the drafts' setters carry, and the firmware panel's setValueText().
    if (enabled == m_macSteps[std::size_t(index)].enabled) return;
    m_macSteps[std::size_t(index)].enabled = enabled;
    markEdited(PresetCategory::Macros);
}

void PresetManagerScreen::evMacMoveUp(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index <= 0 || index >= int(m_macSteps.size())) return;
    std::swap(m_macSteps[std::size_t(index - 1)], m_macSteps[std::size_t(index)]);
    if (m_selectedStepIndex == index) m_selectedStepIndex = index - 1;
    else if (m_selectedStepIndex == index - 1) m_selectedStepIndex = index;
    m_dirty = true;
    refresh();
}

void PresetManagerScreen::evMacMoveDown(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index + 1 >= int(m_macSteps.size())) return;
    std::swap(m_macSteps[std::size_t(index)], m_macSteps[std::size_t(index + 1)]);
    if (m_selectedStepIndex == index) m_selectedStepIndex = index + 1;
    else if (m_selectedStepIndex == index + 1) m_selectedStepIndex = index;
    m_dirty = true;
    refresh();
}

void PresetManagerScreen::evMacDuplicateStep(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_macSteps.size())) return;
    m_macSteps.insert(m_macSteps.begin() + index + 1, m_macSteps[std::size_t(index)]);
    m_selectedStepIndex = index + 1;
    syncMacroStepDraftFromSelection();
    m_dirty = true;
    refresh();
}

void PresetManagerScreen::evMacRemoveStep(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_macSteps.size())) return;
    m_macSteps.erase(m_macSteps.begin() + index);
    m_selectedStepIndex = std::max(0, std::min(m_selectedStepIndex, int(m_macSteps.size()) - 1));
    syncMacroStepDraftFromSelection();
    m_dirty = true;
    refresh();
}

void PresetManagerScreen::evMacPickStepPosition(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1 || m_selectedStepIndex < 0 || m_selectedStepIndex >= int(m_macSteps.size())) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_macPositionOptions.size())) return;
    m_macSteps[std::size_t(m_selectedStepIndex)].params[QStringLiteral("positionId")]
        = m_macPositionOptions[std::size_t(index)].value.c_str();
    syncMacroStepDraftFromSelection();
    m_dirty = true;
    refresh();
}

} // namespace presetui
