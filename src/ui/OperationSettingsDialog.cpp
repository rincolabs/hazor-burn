#include "ui/OperationSettingsDialog.hpp"

#include "operations/OperationLabels.hpp"
#include "operations/OperationParamsIO.hpp"
#include "ui/rmlui/RmlUiDialog.hpp"

#include <RmlUi/Core/DataModelHandle.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/Variant.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>
#include <vector>

namespace opui {
namespace {

String text(const QString& value) { return value.toUtf8().constData(); }
QString qstr(const String& value) { return QString::fromUtf8(value.c_str()); }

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
    if (s == "dynamic")  return PowerMode::Dynamic;
    return PowerMode::Default;
}

const std::vector<ScanMethod>& scanMethods()
{
    static const std::vector<ScanMethod> methods = {
        ScanMethod::HorizontalBidirectional,
        ScanMethod::HorizontalUnidirectional,
        ScanMethod::VerticalBidirectional,
        ScanMethod::VerticalUnidirectional,
    };
    return methods;
}

bool usesLine(OperationMode mode) { return mode == OperationMode::Line; }
bool usesInterval(OperationMode mode)
{
    return mode == OperationMode::Fill
        || mode == OperationMode::FillOffset
        || mode == OperationMode::ImageRaster;
}
bool usesHatch(OperationMode mode) { return mode == OperationMode::Fill; }
bool usesScan(OperationMode mode) { return mode == OperationMode::ImageRaster; }

std::vector<OperationMode> availableModesFor(const Operation& operation)
{
    const std::vector<OperationMode>& all = selectableOperationModes(operation.process);
    if (operation.objects.empty())
        return all;
    const bool isRaster = (operation.mode == OperationMode::ImageRaster);
    std::vector<OperationMode> filtered;
    filtered.reserve(all.size());
    for (OperationMode candidate : all) {
        if ((candidate == OperationMode::ImageRaster) == isRaster)
            filtered.push_back(candidate);
    }
    return filtered;
}

} // namespace

OperationSettingsScreen::OperationSettingsScreen(const Operation& operation, QObject* parent)
    : RmlUiScreen(parent)
    , m_operation(operation)
    , m_mode(operation.mode)
{
    const OperationParams& p = operation.params;
    m_draft.speedMmPerSec = fromNumTrim(p.speedMmPerSec, 2);
    m_draft.powerPct = fromNumTrim(p.power01 * 100.0, 2);
    m_draft.minPowerPct = fromNumTrim(p.minPower01 * 100.0, 2);
    m_draft.passes = text(QString::number(p.passes));
    m_draft.powerMode = powerModeToUi(p.powerMode);
    m_draft.kerfMm = fromNumTrim(p.kerfMm, 3);
    m_draft.kerfDirection = text(operations::io::kerfDirectionToString(p.kerfDirection));
    m_draft.cutDirection = text(operations::io::cutDirectionToString(p.cutDirection));
    m_draft.airAssist = p.airAssist;
    m_draft.perforation = p.perforationEnabled;
    m_draft.perforationCutMm = fromNumTrim(p.perforationCutMm, 2);
    m_draft.perforationSkipMm = fromNumTrim(p.perforationSkipMm, 2);
    m_draft.overcutMm = fromNumTrim(p.overcutMm, 2);
    m_draft.startPauseMs = fromNumTrim(p.startPauseMs, 0);
    m_draft.endPauseMs = fromNumTrim(p.endPauseMs, 0);
    m_draft.intervalMm = p.dpi > 0.0 ? fromNumTrim(25.4 / p.dpi, 3) : String("0.1");
    const int scanIdx = static_cast<int>(p.scan);
    m_draft.scan = text(QString::number(
        scanIdx >= 0 && scanIdx < int(scanMethods().size()) ? scanIdx : 0));
    m_draft.overscanMm = fromNumTrim(p.overscanMm, 2);
    m_draft.scanAngleDeg = fromNumTrim(p.scanAngleDeg, 1);
    m_draft.crossHatch = p.crossHatch;
    m_draft.onEdited = [this]() { refresh(); };

    rebuild();
}

QString OperationSettingsScreen::documentPath() const
{
    return QStringLiteral(":/rmlui/operation/settings-dialog.rml");
}

QString OperationSettingsScreen::modelName() const
{
    return QStringLiteral("operation_settings");
}

QString OperationSettingsScreen::windowTitle() const
{
    return tr("Operation Settings");
}

QSize OperationSettingsScreen::preferredSize() const
{
    // ~30% wider than the original 560 so wrapped option rows and longer
    // mode labels have room without the dialog feeling cramped.
    return QSize(728, 560);
}

void OperationSettingsScreen::documentLoaded(Rml::ElementDocument*)
{
    refresh();
}

void OperationSettingsScreen::bindModel(Rml::DataModelConstructor& constructor)
{
    if (auto h = constructor.RegisterStruct<OptionRow>()) {
        h.RegisterMember("value", &OptionRow::value);
        h.RegisterMember("label", &OptionRow::label);
        h.RegisterMember("selected", &OptionRow::selected);
    }
    constructor.RegisterArray<Rml::Vector<OptionRow>>();
    constructor.RegisterArray<Rml::Vector<String>>();

    if (auto h = constructor.RegisterStruct<SettingsDraft>()) {
        h.RegisterMember("speed", &SettingsDraft::getSpeedMmPerSec, &SettingsDraft::setSpeedMmPerSec);
        h.RegisterMember("power", &SettingsDraft::getPowerPct, &SettingsDraft::setPowerPct);
        h.RegisterMember("min_power", &SettingsDraft::getMinPowerPct, &SettingsDraft::setMinPowerPct);
        h.RegisterMember("passes", &SettingsDraft::getPasses, &SettingsDraft::setPasses);
        h.RegisterMember("kerf", &SettingsDraft::getKerfMm, &SettingsDraft::setKerfMm);
        h.RegisterMember("kerf_dir", &SettingsDraft::getKerfDirection, &SettingsDraft::setKerfDirection);
        h.RegisterMember("cut_dir", &SettingsDraft::getCutDirection, &SettingsDraft::setCutDirection);
        h.RegisterMember("air", &SettingsDraft::getAirAssist, &SettingsDraft::setAirAssist);
        h.RegisterMember("perf", &SettingsDraft::getPerforation, &SettingsDraft::setPerforation);
        h.RegisterMember("perf_cut", &SettingsDraft::getPerforationCutMm, &SettingsDraft::setPerforationCutMm);
        h.RegisterMember("perf_skip", &SettingsDraft::getPerforationSkipMm, &SettingsDraft::setPerforationSkipMm);
        h.RegisterMember("overcut", &SettingsDraft::getOvercutMm, &SettingsDraft::setOvercutMm);
        h.RegisterMember("start_pause", &SettingsDraft::getStartPauseMs, &SettingsDraft::setStartPauseMs);
        h.RegisterMember("end_pause", &SettingsDraft::getEndPauseMs, &SettingsDraft::setEndPauseMs);
        h.RegisterMember("interval", &SettingsDraft::getIntervalMm, &SettingsDraft::setIntervalMm);
        h.RegisterMember("scan", &SettingsDraft::getScan, &SettingsDraft::setScan);
        h.RegisterMember("overscan", &SettingsDraft::getOverscanMm, &SettingsDraft::setOverscanMm);
        h.RegisterMember("scan_angle", &SettingsDraft::getScanAngleDeg, &SettingsDraft::setScanAngleDeg);
        h.RegisterMember("cross_hatch", &SettingsDraft::getCrossHatch, &SettingsDraft::setCrossHatch);
    }

    constructor.Bind("title", &m_title);
    constructor.Bind("subtitle", &m_subtitle);
    constructor.Bind("show_mode", &m_showMode);
    constructor.Bind("mode_options", &m_modeOptions);
    constructor.Bind("power_mode_options", &m_powerModeOptions);
    constructor.Bind("show_line", &m_showLine);
    constructor.Bind("show_fill", &m_showFill);
    constructor.Bind("show_hatch", &m_showHatch);
    constructor.Bind("show_raster", &m_showRaster);
    constructor.Bind("op", &m_draft);
    constructor.Bind("errors", &m_errors);
    constructor.Bind("apply_disabled", &m_applyDisabled);

    constructor.BindEventCallback("pick_mode", &OperationSettingsScreen::evPickMode, this);
    constructor.BindEventCallback("pick_power_mode", &OperationSettingsScreen::evPickPowerMode, this);
    constructor.BindEventCallback("apply", &OperationSettingsScreen::evApply, this);
    constructor.BindEventCallback("cancel", &OperationSettingsScreen::evCancel, this);
}

void OperationSettingsScreen::rebuild()
{
    const QString processLabel = operations::processLabel(m_operation.process);
    const QString name = m_operation.name.isEmpty() ? processLabel : m_operation.name;
    m_title = text(name);
    m_subtitle = text(QString::fromUtf8("%1 \xC2\xB7 %2")
        .arg(operations::identityLabel(m_operation.process, m_mode),
             tr("%n object(s)", nullptr, static_cast<int>(m_operation.objects.size()))));

    const std::vector<OperationMode> modes = availableModesFor(m_operation);
    m_showMode = modes.size() > 1;
    m_modeOptions.clear();
    if (m_showMode) {
        for (OperationMode candidate : modes) {
            OptionRow o;
            o.value = text(operations::io::operationModeToString(candidate));
            o.label = text(operations::modeLabel(candidate));
            o.selected = candidate == m_mode;
            m_modeOptions.push_back(std::move(o));
        }
    }

    static const std::vector<std::pair<const char*, const char*>> kPowerModes = {
        {"default", "Default (M4)"}, {"constant", "Constant (M3)"}, {"dynamic", "Dynamic (M4)"}};
    m_powerModeOptions.clear();
    for (const auto& [value, label] : kPowerModes) {
        OptionRow o;
        o.value = value;
        o.label = label;
        o.selected = m_draft.powerMode == value;
        m_powerModeOptions.push_back(std::move(o));
    }

    m_showLine = usesLine(m_mode);
    m_showFill = usesInterval(m_mode) && !usesScan(m_mode);
    m_showHatch = usesHatch(m_mode);
    m_showRaster = usesScan(m_mode);

    m_errors.clear();
    const auto speed = num(m_draft.speedMmPerSec);
    const bool speedOk = speed && *speed > 0.0;
    if (!speedOk) m_errors.push_back(text(tr("Speed must be greater than 0 mm/s.")));

    const auto power = num(m_draft.powerPct);
    const bool powerOk = power && *power >= 0.0 && *power <= 100.0;
    if (!powerOk) m_errors.push_back(text(tr("Laser power must be 0-100%.")));

    const auto passes = num(m_draft.passes);
    const bool passesOk = passes && std::floor(*passes) == *passes
        && *passes >= 1.0 && *passes <= static_cast<double>(kMaxPasses);
    if (!passesOk) {
        m_errors.push_back(text(tr("Passes must be a whole number between 1 and %1.").arg(kMaxPasses)));
    }

    bool lineOk = true;
    if (m_showLine) {
        const auto kerf = num(m_draft.kerfMm);
        if (!kerf || *kerf < 0.0) { lineOk = false; m_errors.push_back(text(tr("Kerf must be 0 or greater."))); }
        const auto overcut = num(m_draft.overcutMm);
        if (!overcut || *overcut < 0.0) { lineOk = false; m_errors.push_back(text(tr("Overcut must be 0 or greater."))); }
        const auto startPause = num(m_draft.startPauseMs);
        if (!startPause || *startPause < 0.0) { lineOk = false; m_errors.push_back(text(tr("Start pause must be 0 or greater."))); }
        const auto endPause = num(m_draft.endPauseMs);
        if (!endPause || *endPause < 0.0) { lineOk = false; m_errors.push_back(text(tr("End pause must be 0 or greater."))); }
        const auto perfCut = num(m_draft.perforationCutMm);
        if (!perfCut || *perfCut < 0.0) { lineOk = false; m_errors.push_back(text(tr("Perforation cut length must be 0 or greater."))); }
        const auto perfSkip = num(m_draft.perforationSkipMm);
        if (!perfSkip || *perfSkip < 0.0) { lineOk = false; m_errors.push_back(text(tr("Perforation skip length must be 0 or greater."))); }
    }

    bool fillOk = true;
    if (m_showFill) {
        const auto interval = num(m_draft.intervalMm);
        if (!interval || *interval <= 0.0) {
            fillOk = false;
            m_errors.push_back(text(tr("Fill interval must be greater than 0 mm.")));
        }
        if (m_showHatch && !num(m_draft.scanAngleDeg)) {
            fillOk = false;
            m_errors.push_back(text(tr("Scan angle must be a number.")));
        }
    }

    bool rasterOk = true;
    if (m_showRaster) {
        const auto interval = num(m_draft.intervalMm);
        if (!interval || *interval <= 0.0) {
            rasterOk = false;
            m_errors.push_back(text(tr("Fill interval must be greater than 0 mm.")));
        }
        const auto overscan = num(m_draft.overscanMm);
        if (!overscan || *overscan < 0.0) {
            rasterOk = false;
            m_errors.push_back(text(tr("Overscan must be 0 or greater.")));
        }
        const auto minPower = num(m_draft.minPowerPct);
        const bool minPowerOk = minPower && *minPower >= 0.0 && *minPower <= 100.0
            && (!power || *minPower <= *power);
        if (!minPowerOk) {
            rasterOk = false;
            m_errors.push_back(text(tr("Min power must be 0-100%, and not above max power.")));
        }
    }

    m_applyDisabled = !(speedOk && powerOk && passesOk && lineOk && fillOk && rasterOk);
}

void OperationSettingsScreen::refresh()
{
    rebuild();
    refreshModel();
}

void OperationSettingsScreen::evPickMode(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    const std::vector<OperationMode> modes = availableModesFor(m_operation);
    if (index < 0 || index >= int(modes.size())) return;
    m_mode = modes[std::size_t(index)];
    refresh();
}

void OperationSettingsScreen::evPickPowerMode(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_powerModeOptions.size())) return;
    m_draft.powerMode = m_powerModeOptions[std::size_t(index)].value;
    refresh();
}

void OperationSettingsScreen::evApply(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (m_applyDisabled)
        return;

    OperationParams params = m_operation.params;
    params.speedMmPerSec = num(m_draft.speedMmPerSec).value_or(0.0);
    params.power01 = std::clamp(num(m_draft.powerPct).value_or(0.0) / 100.0, 0.0, 1.0);
    params.passes = std::clamp(
        static_cast<int>(num(m_draft.passes).value_or(1.0)), 1, kMaxPasses);
    params.powerMode = powerModeFromUi(m_draft.powerMode);
    params.airAssist = m_draft.airAssist;

    if (usesLine(m_mode)) {
        params.kerfMm = std::max(0.0, num(m_draft.kerfMm).value_or(0.0));
        params.kerfDirection = operations::io::kerfDirectionFromString(qstr(m_draft.kerfDirection));
        params.cutDirection = operations::io::cutDirectionFromString(qstr(m_draft.cutDirection));
        params.perforationEnabled = m_draft.perforation;
        params.perforationCutMm = std::max(0.0, num(m_draft.perforationCutMm).value_or(0.0));
        params.perforationSkipMm = std::max(0.0, num(m_draft.perforationSkipMm).value_or(0.0));
        params.overcutMm = std::max(0.0, num(m_draft.overcutMm).value_or(0.0));
        params.startPauseMs = std::max(0.0, num(m_draft.startPauseMs).value_or(0.0));
        params.endPauseMs = std::max(0.0, num(m_draft.endPauseMs).value_or(0.0));
    }
    if (usesInterval(m_mode)) {
        const double interval = num(m_draft.intervalMm).value_or(0.1);
        params.dpi = interval > 0.0 ? 25.4 / interval : 254.0;
    }
    if (usesHatch(m_mode)) {
        params.scanAngleDeg = num(m_draft.scanAngleDeg).value_or(0.0);
        params.crossHatch = m_draft.crossHatch;
    }
    if (usesScan(m_mode)) {
        const int scanIdx = qstr(m_draft.scan).toInt();
        params.scan = scanIdx >= 0 && scanIdx < int(scanMethods().size())
            ? scanMethods()[std::size_t(scanIdx)] : ScanMethod::HorizontalBidirectional;
        params.overscanMm = std::max(0.0, num(m_draft.overscanMm).value_or(0.0));
        params.minPower01 = std::clamp(num(m_draft.minPowerPct).value_or(0.0) / 100.0,
                                       0.0, params.power01);
    }

    emit applied(m_mode, params);
}

void OperationSettingsScreen::evCancel(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    emit closeRequested();
}

} // namespace opui

namespace OperationSettingsDialog {

OperationSettingsResult edit(QWidget* parent, const Operation& operation)
{
    auto* screen = new opui::OperationSettingsScreen(operation);
    OperationSettingsResult result;
    result.mode = operation.mode;
    result.params = operation.params;

    QObject::connect(screen, &opui::OperationSettingsScreen::applied, screen,
        [&result](OperationMode mode, OperationParams params) {
            result.accepted = true;
            result.mode = mode;
            result.params = std::move(params);
        });

    RmlUiDialog dialog(screen, parent);
    QObject::connect(screen, &opui::OperationSettingsScreen::applied,
                     &dialog, &QDialog::accept);
    dialog.exec();
    return result;
}

} // namespace OperationSettingsDialog
