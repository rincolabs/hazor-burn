#include "ui/machine/rml/MachineFormModels.hpp"

#include "geometry/Units.hpp"
#include "machine/transport/DeviceDiscovery.hpp"

#include <RmlUi/Core/DataModelHandle.h>

#include <QString>

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

namespace machineui {
namespace {

String text(const QString& value)
{
    return value.toUtf8().constData();
}

QString qstr(const String& value)
{
    return QString::fromUtf8(value.c_str());
}

// "400" for 400.0, "0.5" for 0.5: the panels show what the controller said, not
// a fixed number of decimals.
String numberText(double value)
{
    QString out = QString::number(value, 'f', 3);
    while (out.endsWith(QLatin1Char('0')))
        out.chop(1);
    if (out.endsWith(QLatin1Char('.')))
        out.chop(1);
    return text(out);
}

std::optional<double> parseNumber(const String& value)
{
    QString trimmed = qstr(value).trimmed();
    trimmed.replace(QLatin1Char(','), QLatin1Char('.'));
    bool ok = false;
    const double parsed = trimmed.toDouble(&ok);
    return ok ? std::make_optional(parsed) : std::nullopt;
}

// The prototype's num(): anything that is not a positive number reads as 0, so
// a half-typed field never passes a "> 0" gate.
double positiveNumber(const String& value)
{
    const auto parsed = parseNumber(value);
    return parsed && *parsed > 0.0 ? *parsed : 0.0;
}

String dp(int value)
{
    return text(QString::number(value) + QStringLiteral("dp"));
}

String onOff(std::optional<bool> value)
{
    if (!value)
        return "Not available";
    return *value ? "Enabled" : "Disabled";
}

String unitValue(std::optional<double> value, const char* unit)
{
    if (!value)
        return "Not available";
    return numberText(*value) + " " + unit;
}

const char* originName(const String& origin)
{
    if (origin == "tl") return "Top left";
    if (origin == "tr") return "Top right";
    if (origin == "br") return "Bottom right";
    return "Bottom left";
}

String detectedBadge(bool detected)
{
    return detected ? "Detected" : "Manual";
}

String detectedBadgeCls(bool detected)
{
    return detected ? "hz-badge ok" : "hz-badge warn";
}

} // namespace

// ------------------------------------------------------------------ workspace

void WorkspaceModel::rebuild()
{
    srcBadge = fromFirmware ? "From firmware" : "Manual";
    srcBadgeCls = fromFirmware ? "hz-badge info" : "hz-badge";
    srcHelp = fromFirmware
        ? "Pre-filled from max travel ($130, $131). Click a corner to set the origin."
        : "Enter the usable area. Click a corner to set the origin.";
    originLabel = originName(origin);
    wLabel = (w.empty() ? String("0") : w) + " mm";
    hLabel = (h.empty() ? String("0") : h) + " mm";

    // The origin preview, ported from the design canvas' PanelWorkspace: a
    // 400x220dp box with the bed drawn to scale in it, the home corner marked,
    // and a stub along each device axis pointing where its coordinates grow.
    // Everything is integer dp so the lines land on whole pixels.
    const double widthValue = std::max(1.0, widthMm());
    const double heightValue = std::max(1.0, heightMm());
    constexpr int kSize = 130;
    constexpr int kCenterX = 200;
    constexpr int kCenterY = 108;
    const int bedW = widthValue >= heightValue
        ? kSize
        : int(std::lround(std::max(36.0, kSize * widthValue / heightValue)));
    const int bedH = heightValue >= widthValue
        ? kSize
        : int(std::lround(std::max(36.0, kSize * heightValue / widthValue)));
    const int left = kCenterX - bedW / 2;
    const int top = kCenterY - bedH / 2;

    boxLeft = dp(left);
    boxTop = dp(top);
    boxWidth = dp(bedW);
    boxHeight = dp(bedH);
    wLabelTop = dp(top - 17);
    hLabelLeft = dp(left + bedW + 8);
    hLabelTop = dp(kCenterY - 7);

    // Where the home point sits and which way each device axis grows is NOT
    // re-derived from origin/invert/swap here: that transform has exactly one
    // authority (machineOriginMarker over the hardware this form will save),
    // and working it out a second time is precisely how a preview and the
    // coordinates the job is compiled with drift apart -- see the comment on
    // MachineOriginMarker in MachineHardware.hpp. The canvas origin overlay
    // reads the same function, so the two pictures cannot disagree.
    MachineHardware hardware;
    hardware.bed.widthUm = units::mmToUm(widthValue);
    hardware.bed.heightUm = units::mmToUm(heightValue);
    hardware.origin = originCorner();
    hardware.invertX = invX;
    hardware.invertY = invY;
    hardware.swapXY = swap;
    const MachineOriginMarker marker = machineOriginMarker(hardware, user);

    // Work space is the canvas' own frame: (0,0) at the top left of the bed
    // with y growing downwards, which is how the box above is drawn too.
    const auto toPreview = [&](const geometry::PointUm& point) {
        const double x = double(point.x) / double(hardware.bed.widthUm) * bedW;
        const double y = double(point.y) / double(hardware.bed.heightUm) * bedH;
        return std::pair<int, int>{left + int(std::lround(x)), top + int(std::lround(y))};
    };
    const auto [homeX, homeY] = toPreview(marker.home);
    const auto [xTipX, xTipY] = toPreview(marker.xAxisTip);
    const auto [yTipX, yTipY] = toPreview(marker.yAxisTip);

    constexpr int kInset = 10;
    constexpr int kStub = 46;
    const int stubX = homeX + (homeX <= left + bedW / 2 ? kInset : -kInset);
    const int stubY = homeY + (homeY <= top + bedH / 2 ? kInset : -kInset);

    const auto sign = [](int value) { return value > 0 ? 1 : (value < 0 ? -1 : 0); };
    // One stub: a 2dp line kStub long from the inset home point, plus a caption
    // just past its tip, laid out for whichever of the four directions it runs
    // in. Both device axes go through this, so Swap X/Y needs no special case.
    const auto stub = [&](int dirX, int dirY, const String& name, String& outLeft, String& outTop,
                          String& outWidth, String& outHeight, String& outTextLeft, String& outTextTop,
                          String& outText) {
        const bool horizontal = dirX != 0;
        outWidth = dp(horizontal ? kStub : 2);
        outHeight = dp(horizontal ? 2 : kStub);
        outLeft = dp(horizontal ? (dirX > 0 ? stubX : stubX - kStub) : stubX - 1);
        outTop = dp(horizontal ? stubY - 1 : (dirY > 0 ? stubY : stubY - kStub));
        if (dirX > 0) {
            outTextLeft = dp(stubX + kStub + 4);
            outTextTop = dp(stubY - 8);
            outText = name + " \xE2\x86\x92";
        } else if (dirX < 0) {
            outTextLeft = dp(stubX - kStub - 26);
            outTextTop = dp(stubY - 8);
            outText = "\xE2\x86\x90 " + name;
        } else if (dirY > 0) {
            outTextLeft = dp(stubX - 5);
            outTextTop = dp(stubY + kStub + 2);
            outText = name + "\xE2\x86\x93";
        } else {
            outTextLeft = dp(stubX - 5);
            outTextTop = dp(stubY - kStub - 17);
            outText = name + "\xE2\x86\x91";
        }
    };
    stub(sign(xTipX - homeX), sign(xTipY - homeY), "X", axLeft, axTop, axWidth, axHeight, axTextLeft,
         axTextTop, axText);
    stub(sign(yTipX - homeX), sign(yTipY - homeY), "Y", ayLeft, ayTop, ayWidth, ayHeight, ayTextLeft,
         ayTextTop, ayText);

    const struct {
        const char* id;
        int x;
        int y;
    } points[] = {
        {"tl", left, top},
        {"tr", left + bedW, top},
        {"bl", left, top + bedH},
        {"br", left + bedW, top + bedH},
    };
    corners.clear();
    for (const auto& point : points) {
        OriginHandle handle;
        handle.id = point.id;
        handle.left = dp(point.x - 9);
        handle.top = dp(point.y - 9);
        handle.selected = origin == point.id;
        corners.push_back(handle);
    }
}

void WorkspaceModel::loadFromSettings(const ControllerSettingsSnapshot& settings)
{
    if (!settings.maxTravelXMm.value || !settings.maxTravelYMm.value)
        return;
    w = numberText(*settings.maxTravelXMm.value);
    h = numberText(*settings.maxTravelYMm.value);
    fromFirmware = true;
    confirmed = false;
}

void WorkspaceModel::loadFromHardware(const MachineHardware& hardware)
{
    if (hardware.bed.widthUm > 0)
        w = numberText(units::umToMm(hardware.bed.widthUm));
    if (hardware.bed.heightUm > 0)
        h = numberText(units::umToMm(hardware.bed.heightUm));
    switch (hardware.origin) {
        case machine::OriginCorner::TopLeft: origin = "tl"; break;
        case machine::OriginCorner::TopRight: origin = "tr"; break;
        case machine::OriginCorner::BottomLeft: origin = "bl"; break;
        case machine::OriginCorner::BottomRight: origin = "br"; break;
    }
    invX = hardware.invertX;
    invY = hardware.invertY;
    swap = hardware.swapXY;
    fromFirmware = false;
}

void WorkspaceModel::applyToProfile(MachineProfile& profile) const
{
    MachineHardware& hardware = profile.hardware;
    hardware.bed.widthUm = units::mmToUm(widthMm());
    hardware.bed.heightUm = units::mmToUm(heightMm());
    hardware.origin = originCorner();
    hardware.invertX = invX;
    hardware.invertY = invY;
    hardware.swapXY = swap;
    hardware.source.type = LaserSource::Type::Diode;

    // The controller never reports a cutting area, so these two are only ever
    // Suggested (a $130/$131 prefill) or Manual (the user said so) -- see
    // ControllerSettingsSnapshot.
    const SettingProvenance provenance = confirmed ? SettingProvenance::Manual
        : (fromFirmware ? SettingProvenance::Suggested : SettingProvenance::Manual);
    profile.controllerSettings.bedWidthProvenance = provenance;
    profile.controllerSettings.bedHeightProvenance = provenance;
}

double WorkspaceModel::widthMm() const
{
    return positiveNumber(w);
}

double WorkspaceModel::heightMm() const
{
    return positiveNumber(h);
}

machine::OriginCorner WorkspaceModel::originCorner() const
{
    if (origin == "tl") return machine::OriginCorner::TopLeft;
    if (origin == "tr") return machine::OriginCorner::TopRight;
    if (origin == "br") return machine::OriginCorner::BottomRight;
    return machine::OriginCorner::BottomLeft;
}

void WorkspaceModel::setW(const String& value)
{
    if (value == w)
        return;
    w = value;
    // A typed dimension is a measurement of this bed, not a reading of the
    // controller's travel limit, and it has to be confirmed again.
    fromFirmware = false;
    confirmed = false;
    if (onEdited)
        onEdited();
}

void WorkspaceModel::setH(const String& value)
{
    if (value == h)
        return;
    h = value;
    fromFirmware = false;
    confirmed = false;
    if (onEdited)
        onEdited();
}

void WorkspaceModel::setConfirmed(bool value)
{
    if (value == confirmed)
        return;
    confirmed = value;
    if (onEdited)
        onEdited();
}

void WorkspaceModel::setInvX(bool value)
{
    if (value == invX)
        return;
    invX = value;
    if (onEdited)
        onEdited();
}

void WorkspaceModel::setInvY(bool value)
{
    if (value == invY)
        return;
    invY = value;
    if (onEdited)
        onEdited();
}

void WorkspaceModel::setSwap(bool value)
{
    if (value == swap)
        return;
    swap = value;
    if (onEdited)
        onEdited();
}

// ---------------------------------------------------------------------- laser

void LaserModel::rebuild()
{
    modeOff = !mode;
    maxManual = !maxDetected;
    minManual = !minDetected;
    modeManual = !modeDetected;
    maxInputCls = (!maxDetected && positiveNumber(max) <= 0.0) ? "hz-input num invalid" : "hz-input num";

    maxBadge = detectedBadge(maxDetected);
    maxBadgeCls = detectedBadgeCls(maxDetected);
    minBadge = detectedBadge(minDetected);
    minBadgeCls = detectedBadgeCls(minDetected);
    modeBadge = detectedBadge(modeDetected);
    modeBadgeCls = detectedBadgeCls(modeDetected);

    modeText = mode ? "Enabled" : "Disabled";
    modeReadCls = mode ? "hz-readout hz-fill" : "hz-readout hz-fill off";
}

void LaserModel::loadFromSettings(const ControllerSettingsSnapshot& settings)
{
    maxDetected = settings.maxSpindleSpeed.value.has_value();
    max = maxDetected ? numberText(*settings.maxSpindleSpeed.value) : String();
    minDetected = settings.minSpindleSpeed.value.has_value();
    min = minDetected ? numberText(*settings.minSpindleSpeed.value) : String("0");
    modeDetected = settings.laserMode.value.has_value();
    mode = modeDetected && *settings.laserMode.value;
}

void LaserModel::applyToProfile(MachineProfile& profile) const
{
    auto& settings = profile.controllerSettings;
    const auto assign = [](auto& tracked, std::optional<double> value, bool detected) {
        if (!value)
            return;
        tracked.value = *value;
        tracked.provenance = detected ? SettingProvenance::Detected : SettingProvenance::Manual;
    };
    assign(settings.maxSpindleSpeed, parseNumber(max), maxDetected);
    assign(settings.minSpindleSpeed, parseNumber(min), minDetected);
    settings.laserMode.value = mode;
    settings.laserMode.provenance = modeDetected ? SettingProvenance::Detected : SettingProvenance::Manual;
}

double LaserModel::maxPower() const
{
    return positiveNumber(max);
}

void LaserModel::setMax(const String& value)
{
    if (value == max)
        return;
    max = value;
    if (onEdited)
        onEdited();
}

void LaserModel::setMin(const String& value)
{
    if (value == min)
        return;
    min = value;
    if (onEdited)
        onEdited();
}

void LaserModel::setMode(bool value)
{
    if (value == mode)
        return;
    mode = value;
    if (onEdited)
        onEdited();
}

// ----------------------------------------------------------------- connection

void ConnectionModel::rebuild()
{
    busy = state == ConnState::Busy;
    anyOpen = portOpen || baudOpen;

    const QString currentPort = normalizeSerialPortLocation(qstr(port));
    ports.clear();
    for (const DiscoveredPort& discovered : DeviceDiscovery::instance().ports()) {
        const String loc = text(discovered.systemLocation);
        if (loc.empty())
            continue;
        ports.push_back({loc, loc, discovered.systemLocation == currentPort, false});
    }
    if (ports.empty())
        ports.push_back({String(), "No serial ports detected", false, true});

    static const char* const kBaudRates[] = {"115200", "250000", "57600", "38400", "19200", "9600", "4800"};
    bauds.clear();
    for (const char* rate : kBaudRates)
        bauds.push_back({rate, rate, baud == rate, false});

    const String portText = port.empty() ? String("the selected port") : port;
    switch (state) {
        case ConnState::Idle:
            title = "Not identified";
            details = "Pick the port and baud rate, then press Identify.";
            badge = "Pending";
            badgeCls = "hz-badge";
            break;
        case ConnState::Busy:
            title = "Identifying\xE2\x80\xA6";
            details = "Opening " + portText + " at " + baud + " baud and asking for build info ($I).";
            badge = "Identifying";
            badgeCls = "hz-badge info";
            break;
        case ConnState::Ok:
            title = firmware.empty() ? String("Controller") : firmware;
            details = "Connected on " + portText + " at " + baud + " baud."
                + (buildInfo.empty() ? String() : String(" ") + buildInfo);
            badge = "Recognized";
            badgeCls = "hz-badge ok";
            break;
        case ConnState::Fail:
            title = "Could not connect";
            details = failureText.empty()
                ? "No response on " + portText
                    + ". The port may be in use by another program, or you may lack permission to open it."
                : failureText;
            badge = "Connection Failed";
            badgeCls = "hz-badge err";
            break;
    }

    identifyLabel = state == ConnState::Busy
        ? "Identifying\xE2\x80\xA6"
        : (state == ConnState::Ok ? "Identify again" : "Identify");
}

void ConnectionModel::loadFromProfile(const MachineProfile& profile)
{
    port = text(normalizeSerialPortLocation(profile.transport.serialPort));
    baud = text(QString::number(profile.transport.baudRate > 0 ? profile.transport.baudRate : 115200));
    const bool knownUiDialect = profile.backendModel == QLatin1String("grbl-1.1")
        || profile.backendModel == QLatin1String("grblhal");
    dialect = knownUiDialect ? text(profile.backendModel) : String("auto");
}

void ConnectionModel::applyToProfile(MachineProfile& profile) const
{
    profile.transport.kind = TransportKind::Serial;
    profile.transport.serialPort = normalizeSerialPortLocation(qstr(port));
    if (const int rate = baudRate(); rate > 0)
        profile.transport.baudRate = rate;
    profile.backendId = QStringLiteral("grbl");
    // "auto" is not a dialect a profile can store: leave whatever
    // identification concluded (or an earlier edit chose) in place.
    if (const String id = dialectId(); !id.empty())
        profile.backendModel = qstr(id);
}

int ConnectionModel::baudRate() const
{
    const auto parsed = parseNumber(baud);
    return parsed && *parsed > 0.0 ? int(*parsed) : 0;
}

String ConnectionModel::dialectId() const
{
    return dialect == "auto" ? String() : dialect;
}

void ConnectionModel::setPort(const String& value)
{
    if (value == port)
        return;
    port = value;
    // A different port is a different controller: whatever was identified on
    // the old one says nothing about this one.
    state = ConnState::Idle;
    if (onEdited)
        onEdited();
}

void ConnectionModel::setBaud(const String& value)
{
    if (value == baud)
        return;
    baud = value;
    state = ConnState::Idle;
    if (onEdited)
        onEdited();
}

void ConnectionModel::setDialect(const String& value)
{
    if (value == dialect)
        return;
    dialect = value;
    if (onEdited)
        onEdited();
}

// ------------------------------------------------------------------- firmware

void FirmwareModel::rebuild(const GrblSettings& settings)
{
    refreshLabel = busy ? "Reading\xE2\x80\xA6" : "Read again";
    hasValues = !settings.raw.isEmpty();

    motion = {
        {"Max X feed rate", "$110", unitValue(settings.maxXFeedRate(), "mm/min")},
        {"Max Y feed rate", "$111", unitValue(settings.maxYFeedRate(), "mm/min")},
        {"X acceleration", "$120", unitValue(settings.xAcceleration(), "mm/s\xC2\xB2")},
        {"Y acceleration", "$121", unitValue(settings.yAcceleration(), "mm/s\xC2\xB2")},
    };
    travel = {
        {"Max X travel", "$130", unitValue(settings.maxXTravel(), "mm")},
        {"Max Y travel", "$131", unitValue(settings.maxYTravel(), "mm")},
        {"Soft limits", "$20", onOff(settings.softLimitsEnabled())},
        {"Hard limits", "$21", onOff(settings.hardLimitsEnabled())},
        {"Homing", "$22", onOff(settings.homingEnabled())},
    };
}

// --------------------------------------------------------------- model picker

void ModelPickerModel::rebuild(const std::vector<MachineModel>& models)
{
    options.clear();
    label = "Select a model";
    for (const MachineModel& m : models) {
        ComboOption opt;
        opt.value = text(QString::number(m.id));
        opt.label = text(m.opticalWatts > 0.0
            ? QStringLiteral("%1 (%2W)").arg(m.name).arg(m.opticalWatts) : m.name);
        opt.selected = m.id == selectedId;
        if (opt.selected) label = opt.label;
        options.push_back(opt);
    }
    fieldCls = selectedId == kInvalidMachineModelId ? "hz-combo-field invalid" : "hz-combo-field";
}

void ModelPickerModel::loadFromProfile(const MachineProfile& profile, const std::vector<MachineModel>& models)
{
    selectedId = profile.modelId;
    rebuild(models);
}

void ModelPickerModel::applyToProfile(MachineProfile& profile) const
{
    profile.modelId = selectedId;
}

// --------------------------------------------------------------------- values

MachineFormValues captureValues(const String& name, const ModelPickerModel& model,
                                const WorkspaceModel& ws, const LaserModel& laser,
                                const ConnectionModel& conn)
{
    MachineFormValues values;
    values.name = name;
    values.modelId = model.selectedId;
    values.w = ws.w;
    values.h = ws.h;
    values.origin = ws.origin;
    values.confirmed = ws.confirmed;
    values.invX = ws.invX;
    values.invY = ws.invY;
    values.swap = ws.swap;
    values.max = laser.max;
    values.min = laser.min;
    values.mode = laser.mode;
    values.port = conn.port;
    values.baud = conn.baud;
    values.dialect = conn.dialect;
    return values;
}

// ------------------------------------------------------------------- bindings

void registerFormTypes(Rml::DataModelConstructor& constructor)
{
    // Member types first: a struct can only register a member whose own type
    // the context already knows.
    if (auto handle = constructor.RegisterStruct<OriginHandle>()) {
        handle.RegisterMember("id", &OriginHandle::id);
        handle.RegisterMember("left", &OriginHandle::left);
        handle.RegisterMember("top", &OriginHandle::top);
        handle.RegisterMember("selected", &OriginHandle::selected);
    }
    constructor.RegisterArray<Rml::Vector<OriginHandle>>();

    if (auto handle = constructor.RegisterStruct<ParamRow>()) {
        handle.RegisterMember("k", &ParamRow::k);
        handle.RegisterMember("c", &ParamRow::c);
        handle.RegisterMember("v", &ParamRow::v);
    }
    constructor.RegisterArray<Rml::Vector<ParamRow>>();

    if (auto handle = constructor.RegisterStruct<WorkspaceModel>()) {
        handle.RegisterMember("w", &WorkspaceModel::getW, &WorkspaceModel::setW);
        handle.RegisterMember("h", &WorkspaceModel::getH, &WorkspaceModel::setH);
        handle.RegisterMember("confirmed", &WorkspaceModel::getConfirmed, &WorkspaceModel::setConfirmed);
        handle.RegisterMember("inv_x", &WorkspaceModel::getInvX, &WorkspaceModel::setInvX);
        handle.RegisterMember("inv_y", &WorkspaceModel::getInvY, &WorkspaceModel::setInvY);
        handle.RegisterMember("swap", &WorkspaceModel::getSwap, &WorkspaceModel::setSwap);
        handle.RegisterMember("origin", &WorkspaceModel::origin);
        handle.RegisterMember("from_firmware", &WorkspaceModel::fromFirmware);
        handle.RegisterMember("src_badge", &WorkspaceModel::srcBadge);
        handle.RegisterMember("src_badge_cls", &WorkspaceModel::srcBadgeCls);
        handle.RegisterMember("src_help", &WorkspaceModel::srcHelp);
        handle.RegisterMember("origin_label", &WorkspaceModel::originLabel);
        handle.RegisterMember("w_label", &WorkspaceModel::wLabel);
        handle.RegisterMember("h_label", &WorkspaceModel::hLabel);
        handle.RegisterMember("box_left", &WorkspaceModel::boxLeft);
        handle.RegisterMember("box_top", &WorkspaceModel::boxTop);
        handle.RegisterMember("box_width", &WorkspaceModel::boxWidth);
        handle.RegisterMember("box_height", &WorkspaceModel::boxHeight);
        handle.RegisterMember("w_label_top", &WorkspaceModel::wLabelTop);
        handle.RegisterMember("h_label_left", &WorkspaceModel::hLabelLeft);
        handle.RegisterMember("h_label_top", &WorkspaceModel::hLabelTop);
        handle.RegisterMember("ax_left", &WorkspaceModel::axLeft);
        handle.RegisterMember("ax_top", &WorkspaceModel::axTop);
        handle.RegisterMember("ax_width", &WorkspaceModel::axWidth);
        handle.RegisterMember("ax_height", &WorkspaceModel::axHeight);
        handle.RegisterMember("ax_text_left", &WorkspaceModel::axTextLeft);
        handle.RegisterMember("ax_text_top", &WorkspaceModel::axTextTop);
        handle.RegisterMember("ax_text", &WorkspaceModel::axText);
        handle.RegisterMember("ay_left", &WorkspaceModel::ayLeft);
        handle.RegisterMember("ay_top", &WorkspaceModel::ayTop);
        handle.RegisterMember("ay_width", &WorkspaceModel::ayWidth);
        handle.RegisterMember("ay_height", &WorkspaceModel::ayHeight);
        handle.RegisterMember("ay_text_left", &WorkspaceModel::ayTextLeft);
        handle.RegisterMember("ay_text_top", &WorkspaceModel::ayTextTop);
        handle.RegisterMember("ay_text", &WorkspaceModel::ayText);
        handle.RegisterMember("corners", &WorkspaceModel::corners);
    }

    if (auto handle = constructor.RegisterStruct<LaserModel>()) {
        handle.RegisterMember("max", &LaserModel::getMax, &LaserModel::setMax);
        handle.RegisterMember("min", &LaserModel::getMin, &LaserModel::setMin);
        handle.RegisterMember("mode", &LaserModel::getMode, &LaserModel::setMode);
        handle.RegisterMember("max_detected", &LaserModel::maxDetected);
        handle.RegisterMember("min_detected", &LaserModel::minDetected);
        handle.RegisterMember("mode_detected", &LaserModel::modeDetected);
        handle.RegisterMember("mode_off", &LaserModel::modeOff);
        handle.RegisterMember("max_manual", &LaserModel::maxManual);
        handle.RegisterMember("min_manual", &LaserModel::minManual);
        handle.RegisterMember("mode_manual", &LaserModel::modeManual);
        handle.RegisterMember("max_input_cls", &LaserModel::maxInputCls);
        handle.RegisterMember("max_badge", &LaserModel::maxBadge);
        handle.RegisterMember("max_badge_cls", &LaserModel::maxBadgeCls);
        handle.RegisterMember("min_badge", &LaserModel::minBadge);
        handle.RegisterMember("min_badge_cls", &LaserModel::minBadgeCls);
        handle.RegisterMember("mode_badge", &LaserModel::modeBadge);
        handle.RegisterMember("mode_badge_cls", &LaserModel::modeBadgeCls);
        handle.RegisterMember("mode_text", &LaserModel::modeText);
        handle.RegisterMember("mode_read_cls", &LaserModel::modeReadCls);
    }

    if (auto handle = constructor.RegisterStruct<ComboOption>()) {
        handle.RegisterMember("value", &ComboOption::value);
        handle.RegisterMember("label", &ComboOption::label);
        handle.RegisterMember("selected", &ComboOption::selected);
        handle.RegisterMember("disabled", &ComboOption::disabled);
    }
    constructor.RegisterArray<Rml::Vector<ComboOption>>();

    if (auto handle = constructor.RegisterStruct<ModelPickerModel>()) {
        handle.RegisterMember("open", &ModelPickerModel::open);
        handle.RegisterMember("label", &ModelPickerModel::label);
        handle.RegisterMember("field_cls", &ModelPickerModel::fieldCls);
        handle.RegisterMember("options", &ModelPickerModel::options);
    }

    if (auto handle = constructor.RegisterStruct<ConnectionModel>()) {
        handle.RegisterMember("port", &ConnectionModel::getPort, &ConnectionModel::setPort);
        handle.RegisterMember("baud", &ConnectionModel::getBaud, &ConnectionModel::setBaud);
        handle.RegisterMember("dialect", &ConnectionModel::getDialect, &ConnectionModel::setDialect);
        handle.RegisterMember("port_open", &ConnectionModel::portOpen);
        handle.RegisterMember("baud_open", &ConnectionModel::baudOpen);
        handle.RegisterMember("any_open", &ConnectionModel::anyOpen);
        handle.RegisterMember("ports", &ConnectionModel::ports);
        handle.RegisterMember("bauds", &ConnectionModel::bauds);
        handle.RegisterMember("heading", &ConnectionModel::heading);
        handle.RegisterMember("title", &ConnectionModel::title);
        handle.RegisterMember("details", &ConnectionModel::details);
        handle.RegisterMember("badge", &ConnectionModel::badge);
        handle.RegisterMember("badge_cls", &ConnectionModel::badgeCls);
        handle.RegisterMember("identify_label", &ConnectionModel::identifyLabel);
        handle.RegisterMember("busy", &ConnectionModel::busy);
    }

    if (auto handle = constructor.RegisterStruct<FirmwareModel>()) {
        handle.RegisterMember("can_refresh", &FirmwareModel::canRefresh);
        handle.RegisterMember("busy", &FirmwareModel::busy);
        handle.RegisterMember("has_values", &FirmwareModel::hasValues);
        handle.RegisterMember("refresh_label", &FirmwareModel::refreshLabel);
        handle.RegisterMember("motion", &FirmwareModel::motion);
        handle.RegisterMember("travel", &FirmwareModel::travel);
    }
}

} // namespace machineui
