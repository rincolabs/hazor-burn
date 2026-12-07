#include "MachineStore.hpp"

#include "VirtualMachine.hpp"
#include "geometry/Units.hpp"
#include <QSettings>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>

namespace {
constexpr char kSettingsKey[] = "machine/profiles";
constexpr char kLastIdKey[] = "machine/lastProfileId";

template <typename T>
QJsonObject toJson(const TrackedValue<T>& tracked)
{
    QJsonObject o;
    o["hasValue"] = tracked.value.has_value();
    if (tracked.value) o["value"] = *tracked.value;
    o["provenance"] = static_cast<int>(tracked.provenance);
    return o;
}

template <typename T>
TrackedValue<T> trackedValueFromJson(const QJsonObject& o)
{
    TrackedValue<T> tracked;
    if (o.value("hasValue").toBool(false))
        tracked.value = static_cast<T>(o.value("value").toDouble());
    tracked.provenance = static_cast<SettingProvenance>(o.value("provenance").toInt(0));
    return tracked;
}

QJsonObject toJson(const ControllerSettingsSnapshot& s)
{
    QJsonObject o;
    o["maxSpindleSpeed"] = toJson(s.maxSpindleSpeed);
    o["minSpindleSpeed"] = toJson(s.minSpindleSpeed);
    o["laserMode"] = toJson(s.laserMode);
    o["maxTravelXMm"] = toJson(s.maxTravelXMm);
    o["maxTravelYMm"] = toJson(s.maxTravelYMm);
    o["maxFeedXMmPerMin"] = toJson(s.maxFeedXMmPerMin);
    o["maxFeedYMmPerMin"] = toJson(s.maxFeedYMmPerMin);
    o["homingDirectionMask"] = toJson(s.homingDirectionMask);
    o["bedWidthProvenance"] = static_cast<int>(s.bedWidthProvenance);
    o["bedHeightProvenance"] = static_cast<int>(s.bedHeightProvenance);
    return o;
}

// QHash<int,double> -- the Firmware tab's offline copy / initial backup --
// keyed by the `$n` number as a string, since QJsonObject keys are strings.
QJsonObject toJson(const QHash<int, double>& values)
{
    QJsonObject o;
    for (auto it = values.constBegin(); it != values.constEnd(); ++it)
        o[QString::number(it.key())] = it.value();
    return o;
}

QHash<int, double> hashFromJson(const QJsonObject& o)
{
    QHash<int, double> values;
    for (auto it = o.constBegin(); it != o.constEnd(); ++it)
        values.insert(it.key().toInt(), it.value().toDouble());
    return values;
}

QJsonObject toJson(const QHash<int, QString>& values)
{
    QJsonObject o;
    for (auto it = values.constBegin(); it != values.constEnd(); ++it)
        o[QString::number(it.key())] = it.value();
    return o;
}

QHash<int, QString> stringHashFromJson(const QJsonObject& o)
{
    QHash<int, QString> values;
    for (auto it = o.constBegin(); it != o.constEnd(); ++it)
        values.insert(it.key().toInt(), it.value().toString());
    return values;
}

ControllerSettingsSnapshot controllerSettingsFromJson(const QJsonObject& o)
{
    ControllerSettingsSnapshot s;
    s.maxSpindleSpeed = trackedValueFromJson<double>(o.value("maxSpindleSpeed").toObject());
    s.minSpindleSpeed = trackedValueFromJson<double>(o.value("minSpindleSpeed").toObject());
    s.laserMode = trackedValueFromJson<bool>(o.value("laserMode").toObject());
    s.maxTravelXMm = trackedValueFromJson<double>(o.value("maxTravelXMm").toObject());
    s.maxTravelYMm = trackedValueFromJson<double>(o.value("maxTravelYMm").toObject());
    s.maxFeedXMmPerMin = trackedValueFromJson<double>(o.value("maxFeedXMmPerMin").toObject());
    s.maxFeedYMmPerMin = trackedValueFromJson<double>(o.value("maxFeedYMmPerMin").toObject());
    s.homingDirectionMask = trackedValueFromJson<double>(o.value("homingDirectionMask").toObject());
    s.bedWidthProvenance = static_cast<SettingProvenance>(o.value("bedWidthProvenance").toInt(0));
    s.bedHeightProvenance = static_cast<SettingProvenance>(o.value("bedHeightProvenance").toInt(0));
    return s;
}

QJsonObject toJson(const MachineProfile& p)
{
    QJsonObject o;
    o["id"] = QString::number(p.id);
    o["name"] = p.name;
    o["backendId"] = p.backendId;
    o["backendModel"] = p.backendModel;
    o["modelId"] = QString::number(p.modelId);

    QJsonObject hw;
    hw["model"] = p.hardware.model;
    hw["bedWidthUm"] = QString::number(p.hardware.bed.widthUm);
    hw["bedHeightUm"] = QString::number(p.hardware.bed.heightUm);
    hw["origin"] = static_cast<int>(p.hardware.origin);
    hw["invertX"] = p.hardware.invertX;
    hw["invertY"] = p.hardware.invertY;
    hw["swapXY"] = p.hardware.swapXY;
    hw["maxSpeedMmPerSec"] = p.hardware.maxSpeedMmPerSec;
    hw["maxTravelMmPerSec"] = p.hardware.maxTravelMmPerSec;
    hw["accelerationMmPerSec2"] = p.hardware.accelerationMmPerSec2;
    hw["axisCount"] = p.hardware.axisCount;
    QJsonObject src;
    src["type"] = static_cast<int>(p.hardware.source.type);
    src["watts"] = p.hardware.source.watts;
    src["spotDiameterUm"] = QString::number(p.hardware.source.spotDiameterUm);
    src["freqMinKHz"] = p.hardware.source.freqMinKHz;
    src["freqMaxKHz"] = p.hardware.source.freqMaxKHz;
    hw["source"] = src;
    o["hardware"] = hw;

    QJsonObject transport;
    transport["kind"] = static_cast<int>(p.transport.kind);
    transport["serialPort"] = p.transport.serialPort;
    transport["baudRate"] = p.transport.baudRate;
    transport["host"] = p.transport.host;
    transport["port"] = p.transport.port;
    transport["usbVendorId"] = p.transport.usbVendorId;
    transport["usbProductId"] = p.transport.usbProductId;
    o["transport"] = transport;

    QJsonObject user;
    user["marginXMm"] = p.user.marginXMm;
    user["marginYMm"] = p.user.marginYMm;
    user["homeOnConnect"] = p.user.homeOnConnect;
    user["lineEnding"] = p.user.lineEnding;
    user["startFrom"] = static_cast<int>(p.user.startFrom);
    user["jobOrigin"] = static_cast<int>(p.user.jobOrigin);
    o["user"] = user;

    QJsonObject cal;
    cal["verified"] = p.calibration.verified;
    cal["scaleTrimX"] = p.calibration.scaleTrimX;
    cal["scaleTrimY"] = p.calibration.scaleTrimY;
    cal["backlashXMm"] = p.calibration.backlashXMm;
    cal["backlashYMm"] = p.calibration.backlashYMm;
    o["calibration"] = cal;

    QJsonObject device;
    device["vendorId"] = p.device.vendorId;
    device["productId"] = p.device.productId;
    device["serialNumber"] = p.device.serialNumber;
    device["portPathHint"] = p.device.portPathHint;
    device["manufacturer"] = p.device.manufacturer;
    device["description"] = p.device.description;
    o["device"] = device;

    o["controllerSettings"] = toJson(p.controllerSettings);
    o["firmwareValues"] = toJson(p.firmwareValues);
    o["firmwareBackup"] = toJson(p.firmwareBackup);
    if (!p.firmwareTextValues.isEmpty())
        o["firmwareTextValues"] = toJson(p.firmwareTextValues);
    if (!p.firmwareTextBackup.isEmpty())
        o["firmwareTextBackup"] = toJson(p.firmwareTextBackup);

    return o;
}

MachineProfile fromJson(const QJsonObject& o)
{
    MachineProfile p;
    p.id = o.value("id").toString().toULongLong();
    p.name = o.value("name").toString();
    p.backendId = o.value("backendId").toString();
    p.backendModel = o.value("backendModel").toString();
    p.modelId = o.value("modelId").toString().toULongLong();

    const QJsonObject hw = o.value("hardware").toObject();
    p.hardware.model = hw.value("model").toString();
    p.hardware.bed.widthUm = hw.value("bedWidthUm").toString().toLongLong();
    p.hardware.bed.heightUm = hw.value("bedHeightUm").toString().toLongLong();
    // Range-checked rather than cast blind: the enum is persisted as a raw
    // int, and an out-of-range one (a hand-edited file, a profile written by
    // a future version with a fifth corner) would make every
    // origin == OriginCorner::X comparison false -- i.e. silently behave
    // like TopLeft while the review summary printed nothing at all. An
    // unreadable value falls back to the struct's own default instead.
    const int originValue = hw.value("origin").toInt(static_cast<int>(p.hardware.origin));
    if (originValue >= static_cast<int>(machine::OriginCorner::TopLeft)
        && originValue <= static_cast<int>(machine::OriginCorner::BottomRight)) {
        p.hardware.origin = static_cast<machine::OriginCorner>(originValue);
    }
    p.hardware.invertX = hw.value("invertX").toBool(false);
    p.hardware.invertY = hw.value("invertY").toBool(false);
    p.hardware.swapXY = hw.value("swapXY").toBool(false);
    p.hardware.maxSpeedMmPerSec = hw.value("maxSpeedMmPerSec").toDouble(0.0);
    p.hardware.maxTravelMmPerSec = hw.value("maxTravelMmPerSec").toDouble(0.0);
    p.hardware.accelerationMmPerSec2 = hw.value("accelerationMmPerSec2").toDouble(0.0);
    p.hardware.axisCount = hw.value("axisCount").toInt(2);
    const QJsonObject src = hw.value("source").toObject();
    p.hardware.source.type = static_cast<LaserSource::Type>(src.value("type").toInt(0));
    p.hardware.source.watts = src.value("watts").toDouble(0.0);
    p.hardware.source.spotDiameterUm = src.value("spotDiameterUm").toString().toLongLong();
    p.hardware.source.freqMinKHz = src.value("freqMinKHz").toDouble(0.0);
    p.hardware.source.freqMaxKHz = src.value("freqMaxKHz").toDouble(0.0);

    const QJsonObject transport = o.value("transport").toObject();
    p.transport.kind = static_cast<TransportKind>(transport.value("kind").toInt(0));
    p.transport.serialPort = transport.value("serialPort").toString();
    p.transport.baudRate = transport.value("baudRate").toInt(115200);
    p.transport.host = transport.value("host").toString();
    p.transport.port = static_cast<std::uint16_t>(transport.value("port").toInt(0));
    p.transport.usbVendorId = static_cast<std::uint16_t>(transport.value("usbVendorId").toInt(0));
    p.transport.usbProductId = static_cast<std::uint16_t>(transport.value("usbProductId").toInt(0));

    const QJsonObject user = o.value("user").toObject();
    p.user.marginXMm = user.value("marginXMm").toDouble(0.0);
    p.user.marginYMm = user.value("marginYMm").toDouble(0.0);
    p.user.homeOnConnect = user.value("homeOnConnect").toBool(false);
    p.user.lineEnding = user.value("lineEnding").toString(QStringLiteral("\n"));
    // Range-checked like `origin` above: an out-of-range int would otherwise
    // become an enum value no switch handles, i.e. a job placed nowhere.
    const int startFrom = user.value("startFrom").toInt(static_cast<int>(p.user.startFrom));
    if (startFrom >= static_cast<int>(StartFrom::AbsoluteCoords)
        && startFrom <= static_cast<int>(StartFrom::CurrentPosition)) {
        p.user.startFrom = static_cast<StartFrom>(startFrom);
    }
    const int jobOrigin = user.value("jobOrigin").toInt(static_cast<int>(p.user.jobOrigin));
    if (jobOrigin >= static_cast<int>(cam::JobOrigin::TopLeft)
        && jobOrigin <= static_cast<int>(cam::JobOrigin::BottomRight)) {
        p.user.jobOrigin = static_cast<cam::JobOrigin>(jobOrigin);
    }

    const QJsonObject cal = o.value("calibration").toObject();
    p.calibration.verified = cal.value("verified").toBool(false);
    p.calibration.scaleTrimX = cal.value("scaleTrimX").toDouble(1.0);
    p.calibration.scaleTrimY = cal.value("scaleTrimY").toDouble(1.0);
    p.calibration.backlashXMm = cal.value("backlashXMm").toDouble(0.0);
    p.calibration.backlashYMm = cal.value("backlashYMm").toDouble(0.0);

    const QJsonObject device = o.value("device").toObject();
    p.device.vendorId = static_cast<std::uint16_t>(device.value("vendorId").toInt(0));
    p.device.productId = static_cast<std::uint16_t>(device.value("productId").toInt(0));
    p.device.serialNumber = device.value("serialNumber").toString();
    p.device.portPathHint = device.value("portPathHint").toString();
    p.device.manufacturer = device.value("manufacturer").toString();
    p.device.description = device.value("description").toString();

    p.controllerSettings = controllerSettingsFromJson(o.value("controllerSettings").toObject());
    p.firmwareValues = hashFromJson(o.value("firmwareValues").toObject());
    p.firmwareBackup = hashFromJson(o.value("firmwareBackup").toObject());
    p.firmwareTextValues = stringHashFromJson(o.value("firmwareTextValues").toObject());
    p.firmwareTextBackup = stringHashFromJson(o.value("firmwareTextBackup").toObject());

    return p;
}
} // namespace

MachineStore& MachineStore::instance()
{
    static MachineStore inst;
    return inst;
}

MachineStore::MachineStore()
{
    load();
}

const MachineProfile* MachineStore::profileById(MachineId id) const
{
    for (const auto& p : m_profiles)
        if (p.id == id) return &p;
    return nullptr;
}

MachineId MachineStore::addProfile(MachineProfile profile)
{
    // The virtual machine is supplied by the application, not stored. Letting
    // one in here would also push m_lastId to the reserved id and leave
    // allocateId() with nowhere to go.
    if (machine::isVirtualMachine(profile.id))
        return profile.id;

    if (profile.id == kInvalidMachineId)
        profile.id = allocateId();
    else if (profile.id > m_lastId)
        m_lastId = profile.id;
    const MachineId id = profile.id;
    m_profiles.push_back(std::move(profile));
    save();
    return id;
}

void MachineStore::updateProfile(const MachineProfile& profile)
{
    // Fixed by construction: it describes the firmware shipped inside this
    // build, and a stored edit could only make the two disagree.
    if (machine::isVirtualMachine(profile.id))
        return;

    for (auto& p : m_profiles) {
        if (p.id == profile.id) {
            p = profile;
            save();
            return;
        }
    }
}

void MachineStore::removeProfile(MachineId id)
{
    if (machine::isVirtualMachine(id))
        return; // permanently available, by definition

    const auto before = m_profiles.size();
    m_profiles.erase(std::remove_if(m_profiles.begin(), m_profiles.end(),
        [id](const MachineProfile& p) { return p.id == id; }), m_profiles.end());
    if (m_profiles.size() != before)
        save();
}

void MachineStore::load()
{
    QSettings settings;
    m_lastId = settings.value(kLastIdKey, 0).toULongLong();
    const QByteArray json = settings.value(kSettingsKey).toByteArray();
    m_profiles.clear();
    if (!json.isEmpty()) {
        const QJsonArray array = QJsonDocument::fromJson(json).array();
        for (const auto v : array) {
            if (v.isObject())
                m_profiles.push_back(fromJson(v.toObject()));
        }
    }

    // A project can always be created even before any user-defined profile
    // exists (CAM-ARCHITECTURE.md §A.3.4) — the old NewDocumentDialog
    // catalog's one hardcoded entry, now a real (and from here on editable)
    // profile instead of a dialog-local literal. Seeded once, on first
    // empty load, not re-added if the user later deletes it.
    if (m_profiles.empty() && m_lastId == 0) {
        MachineProfile def;
        def.name = QStringLiteral("Default Machine");
        def.hardware.bed.widthUm = units::mmToUm(300.0);
        def.hardware.bed.heightUm = units::mmToUm(300.0);
        // GRBL is the only backend this plan ships (CAM-ARCHITECTURE.md §F);
        // this field predates GrblBackend's existence (it was left blank "until
        // a backend exists to set it" — see MachineProfile.hpp) and now should not be.
        def.backendId = QStringLiteral("grbl");
        addProfile(std::move(def));
    }

    // Added LAST so the seeding rule above still sees only stored profiles:
    // deciding "the user has no machines yet" must not be answered by a
    // machine the application supplies. First in the list because it is the
    // one entry guaranteed to be selectable.
    m_profiles.insert(m_profiles.begin(), machine::virtualMachineProfile());
}

void MachineStore::save() const
{
    QJsonArray array;
    for (const auto& p : m_profiles) {
        // Never persisted: it is reconstructed on every load, so a future
        // build changing its bed or its dialect takes effect instead of being
        // shadowed by a stale copy in QSettings.
        if (machine::isVirtualMachine(p.id))
            continue;
        array.push_back(toJson(p));
    }
    QSettings settings;
    settings.setValue(kSettingsKey, QJsonDocument(array).toJson(QJsonDocument::Compact));
    settings.setValue(kLastIdKey, QString::number(m_lastId));
}
