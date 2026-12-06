#include "PresetStore.hpp"

#include "BuiltinPresetCatalog.hpp"
#include "core/AppPaths.hpp"
#include "operations/OperationParamsIO.hpp"

#include <QDateTime>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>

using operations::io::operationParamsFromJson;
using operations::io::operationParamsToJson;
using operations::io::operationIdentityFromLegacyType;
using operations::io::operationModeFromString;
using operations::io::operationModeToString;
using operations::io::operationProcessFromString;
using operations::io::operationProcessToString;

namespace {

QString storeFilePath() { return AppPaths::dataFile(QStringLiteral("machine-presets.json")); }

QString positionTypeToString(PositionType t)
{
    switch (t) {
        case PositionType::Parking: return QStringLiteral("parking");
        case PositionType::Loading: return QStringLiteral("loading");
        case PositionType::Focus:   return QStringLiteral("focus");
        case PositionType::Custom:  return QStringLiteral("custom");
    }
    return QStringLiteral("custom");
}

PositionType positionTypeFromString(const QString& s)
{
    if (s == QLatin1String("parking")) return PositionType::Parking;
    if (s == QLatin1String("loading")) return PositionType::Loading;
    if (s == QLatin1String("focus"))   return PositionType::Focus;
    return PositionType::Custom;
}

QString macroStepTypeToString(MacroStepType t)
{
    switch (t) {
        case MacroStepType::Move:  return QStringLiteral("move");
        case MacroStepType::GoTo:  return QStringLiteral("goto");
        case MacroStepType::Power: return QStringLiteral("power");
        case MacroStepType::Dwell: return QStringLiteral("dwell");
        case MacroStepType::Send:  return QStringLiteral("send");
        case MacroStepType::Wait:  return QStringLiteral("wait");
    }
    return QStringLiteral("move");
}

MacroStepType macroStepTypeFromString(const QString& s)
{
    if (s == QLatin1String("goto"))  return MacroStepType::GoTo;
    if (s == QLatin1String("power")) return MacroStepType::Power;
    if (s == QLatin1String("dwell")) return MacroStepType::Dwell;
    if (s == QLatin1String("send"))  return MacroStepType::Send;
    if (s == QLatin1String("wait"))  return MacroStepType::Wait;
    return MacroStepType::Move;
}

QJsonObject toJson(const OperationPreset& p)
{
    QJsonObject o;
    o["id"] = QString::number(p.id);
    o["machineId"] = QString::number(p.machineId);
    o["process"] = operationProcessToString(p.process);
    // Absent, not null or "any": a generic preset has no mode, and the key
    // being missing is what every reader already treats as "not specified".
    if (p.mode)
        o["mode"] = operationModeToString(*p.mode);
    // The legacy single-field name as well, so a build that predates the
    // process/mode split still reads this library correctly. A generic
    // preset maps back to the flat enum's own generic entry ("cut", "score",
    // "engrave"), which is where it came from.
    o["type"] = operations::io::legacyOperationTypeString(
        p.process, p.mode.value_or(OperationMode::Line));
    o["params"] = operationParamsToJson(p.params);
    o["materialId"] = QString::number(p.materialId);
    o["name"] = p.name;
    o["description"] = p.description;
    o["notes"] = p.notes;
    o["tags"] = p.tags;
    o["createdAtMs"] = p.createdAtMs;
    o["updatedAtMs"] = p.updatedAtMs;
    return o;
}

OperationPreset operationPresetFromJson(const QJsonObject& o)
{
    OperationPreset p;
    p.id = o.value("id").toString().toULongLong();
    p.machineId = o.value("machineId").toString().toULongLong();
    if (o.contains("process")) {
        p.process = operationProcessFromString(o.value("process").toString());
        if (o.contains("mode")) {
            const OperationMode mode = operationModeFromString(o.value("mode").toString());
            if (isOperationModeSelectable(p.process, mode))
                p.mode = mode;
        }
    } else {
        // Written before the split. A legacy "cut"/"score"/"engrave" was the
        // generic recipe for its process, so it stays generic here; the three
        // strategy names ("fill", "offset_fill", "image") carried a mode and
        // keep it.
        const auto identity = operationIdentityFromLegacyType(o.value("type").toString());
        p.process = identity.process;
        if (identity.mode != OperationMode::Line
            && isOperationModeSelectable(identity.process, identity.mode))
            p.mode = identity.mode;
    }
    p.params = operationParamsFromJson(o.value("params").toObject());
    p.materialId = o.value("materialId").toString().toULongLong();
    p.name = o.value("name").toString();
    p.description = o.value("description").toString();
    p.notes = o.value("notes").toString();
    p.tags = o.value("tags").toString();
    p.createdAtMs = o.value("createdAtMs").toVariant().toLongLong();
    p.updatedAtMs = o.value("updatedAtMs").toVariant().toLongLong();
    p.origin = PresetOrigin::User;
    return p;
}

QJsonObject toJson(const OperationFlowPreset& f)
{
    QJsonObject o;
    o["id"] = QString::number(f.id);
    o["machineId"] = QString::number(f.machineId);
    o["name"] = f.name;
    o["description"] = f.description;
    o["notes"] = f.notes;
    QJsonArray steps;
    for (const OperationFlowStep& s : f.steps) {
        QJsonObject so;
        so["presetId"] = QString::number(s.presetId);
        so["enabled"] = s.enabled;
        steps.push_back(so);
    }
    o["steps"] = steps;
    o["createdAtMs"] = f.createdAtMs;
    o["updatedAtMs"] = f.updatedAtMs;
    return o;
}

OperationFlowPreset flowPresetFromJson(const QJsonObject& o)
{
    OperationFlowPreset f;
    f.id = o.value("id").toString().toULongLong();
    f.machineId = o.value("machineId").toString().toULongLong();
    f.name = o.value("name").toString();
    f.description = o.value("description").toString();
    f.notes = o.value("notes").toString();
    for (const auto v : o.value("steps").toArray()) {
        const QJsonObject so = v.toObject();
        f.steps.push_back(OperationFlowStep{
            so.value("presetId").toString().toULongLong(), so.value("enabled").toBool(true)});
    }
    f.createdAtMs = o.value("createdAtMs").toVariant().toLongLong();
    f.updatedAtMs = o.value("updatedAtMs").toVariant().toLongLong();
    f.origin = PresetOrigin::User;
    return f;
}

QJsonObject toJson(const MachinePosition& p)
{
    QJsonObject o;
    o["id"] = QString::number(p.id);
    o["machineId"] = QString::number(p.machineId);
    o["name"] = p.name;
    o["description"] = p.description;
    o["type"] = positionTypeToString(p.type);
    o["xUm"] = QString::number(p.point.x);
    o["yUm"] = QString::number(p.point.y);
    o["notes"] = p.notes;
    o["createdAtMs"] = p.createdAtMs;
    o["updatedAtMs"] = p.updatedAtMs;
    return o;
}

MachinePosition positionFromJson(const QJsonObject& o)
{
    MachinePosition p;
    p.id = o.value("id").toString().toULongLong();
    p.machineId = o.value("machineId").toString().toULongLong();
    p.name = o.value("name").toString();
    p.description = o.value("description").toString();
    p.type = positionTypeFromString(o.value("type").toString());
    p.point.x = o.value("xUm").toString().toLongLong();
    p.point.y = o.value("yUm").toString().toLongLong();
    p.notes = o.value("notes").toString();
    p.createdAtMs = o.value("createdAtMs").toVariant().toLongLong();
    p.updatedAtMs = o.value("updatedAtMs").toVariant().toLongLong();
    p.origin = PresetOrigin::User;
    return p;
}

QJsonObject toJson(const MachineMacro& m)
{
    QJsonObject o;
    o["id"] = QString::number(m.id);
    o["machineId"] = QString::number(m.machineId);
    o["name"] = m.name;
    o["description"] = m.description;
    o["notes"] = m.notes;
    QJsonArray steps;
    for (const MacroStep& s : m.steps) {
        QJsonObject so;
        so["type"] = macroStepTypeToString(s.type);
        so["enabled"] = s.enabled;
        so["params"] = QJsonObject::fromVariantMap(s.params);
        steps.push_back(so);
    }
    o["steps"] = steps;
    o["createdAtMs"] = m.createdAtMs;
    o["updatedAtMs"] = m.updatedAtMs;
    return o;
}

MachineMacro macroFromJson(const QJsonObject& o)
{
    MachineMacro m;
    m.id = o.value("id").toString().toULongLong();
    m.machineId = o.value("machineId").toString().toULongLong();
    m.name = o.value("name").toString();
    m.description = o.value("description").toString();
    m.notes = o.value("notes").toString();
    for (const auto v : o.value("steps").toArray()) {
        const QJsonObject so = v.toObject();
        MacroStep step;
        step.type = macroStepTypeFromString(so.value("type").toString());
        step.enabled = so.value("enabled").toBool(true);
        step.params = so.value("params").toObject().toVariantMap();
        m.steps.push_back(std::move(step));
    }
    m.createdAtMs = o.value("createdAtMs").toVariant().toLongLong();
    m.updatedAtMs = o.value("updatedAtMs").toVariant().toLongLong();
    m.origin = PresetOrigin::User;
    return m;
}

} // namespace

PresetStore::PresetStore()
{
    load();
}

PresetStore& PresetStore::instance()
{
    static PresetStore store;
    return store;
}

std::uint64_t PresetStore::allocateId()
{
    std::uint64_t id = ++m_lastId;
    return id & ~kBuiltinIdBit;
}

// ── Operation presets ───────────────────────────────────────────────────

std::vector<OperationPreset> PresetStore::operationPresets(MachineId machineId, MachineModelId modelId) const
{
    std::vector<OperationPreset> result;
    if (modelId != kInvalidMachineModelId) {
        for (const OperationPreset& p : BuiltinPresetCatalog::instance().operationPresets())
            if (p.modelId == modelId) result.push_back(p);
    }
    for (const OperationPreset& p : m_operations)
        if (p.machineId == machineId) result.push_back(p);
    return result;
}

std::vector<OperationPreset> PresetStore::operationsForMaterial(
    MachineId machineId, MachineModelId modelId, MaterialId materialId) const
{
    std::vector<OperationPreset> all = operationPresets(machineId, modelId);
    all.erase(std::remove_if(all.begin(), all.end(),
        [materialId](const OperationPreset& p) { return p.materialId != materialId; }), all.end());
    return all;
}

std::vector<OperationPreset> PresetStore::genericOperations(MachineId machineId, MachineModelId modelId) const
{
    return operationsForMaterial(machineId, modelId, kInvalidMaterialId);
}

const OperationPreset* PresetStore::operationById(OperationPresetId id) const
{
    if (isBuiltinPresetId(id)) {
        for (const OperationPreset& p : BuiltinPresetCatalog::instance().operationPresets())
            if (p.id == id) return &p;
        return nullptr;
    }
    for (const OperationPreset& p : m_operations)
        if (p.id == id) return &p;
    return nullptr;
}

OperationPresetId PresetStore::addOperationPreset(OperationPreset preset)
{
    preset.origin = PresetOrigin::User;
    preset.modelId = kInvalidMachineModelId;
    // A library-owned id (a catalogued built-in, or one of
    // RuntimePresetGenerator's calculated ids) never becomes a persisted
    // preset's: saving a duplicate of either mints a fresh user id.
    if (preset.id == kInvalidOperationPresetId || isLibraryOwnedPresetId(preset.id))
        preset.id = allocateId();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (preset.createdAtMs == 0) preset.createdAtMs = now;
    preset.updatedAtMs = now;
    m_operations.push_back(preset);
    save();
    emit changed();
    return preset.id;
}

bool PresetStore::updateOperationPreset(const OperationPreset& preset)
{
    if (isLibraryOwnedPresetId(preset.id))
        return false;
    for (OperationPreset& p : m_operations) {
        if (p.id == preset.id) {
            p = preset;
            p.origin = PresetOrigin::User;
            p.modelId = kInvalidMachineModelId;
            p.updatedAtMs = QDateTime::currentMSecsSinceEpoch();
            save();
            emit changed();
            return true;
        }
    }
    return false;
}

bool PresetStore::removeOperationPreset(OperationPresetId id)
{
    if (isLibraryOwnedPresetId(id))
        return false;
    const auto before = m_operations.size();
    m_operations.erase(std::remove_if(m_operations.begin(), m_operations.end(),
        [id](const OperationPreset& p) { return p.id == id; }), m_operations.end());
    if (m_operations.size() == before)
        return false;
    // A flow step pointing at a deleted preset would resolve to nothing;
    // dropping the step (not the whole flow) mirrors the design's own
    // "update the reference" rule for a deleted Operation.
    for (OperationFlowPreset& f : m_flows) {
        f.steps.erase(std::remove_if(f.steps.begin(), f.steps.end(),
            [id](const OperationFlowStep& s) { return s.presetId == id; }), f.steps.end());
    }
    save();
    emit changed();
    return true;
}

std::vector<OperationFlowPreset> PresetStore::flowsReferencingOperation(OperationPresetId id) const
{
    std::vector<OperationFlowPreset> result;
    for (const OperationFlowPreset& f : m_flows) {
        const bool used = std::any_of(f.steps.begin(), f.steps.end(),
            [id](const OperationFlowStep& s) { return s.presetId == id; });
        if (used) result.push_back(f);
    }
    return result;
}

std::vector<OperationPreset> PresetStore::operationsForMaterialAnyMachine(MaterialId materialId) const
{
    std::vector<OperationPreset> result;
    for (const OperationPreset& p : m_operations)
        if (p.materialId == materialId) result.push_back(p);
    return result;
}

void PresetStore::detachMaterialFromOperations(MaterialId materialId)
{
    bool any = false;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (OperationPreset& p : m_operations) {
        if (p.materialId == materialId) {
            p.materialId = kInvalidMaterialId;
            p.updatedAtMs = now;
            any = true;
        }
    }
    if (!any)
        return;
    save();
    emit changed();
}

std::vector<OperationPresetId> PresetStore::deleteOperationsForMaterial(MaterialId materialId)
{
    std::vector<OperationPresetId> removed;
    for (const OperationPreset& p : m_operations)
        if (p.materialId == materialId) removed.push_back(p.id);
    if (removed.empty())
        return removed;
    m_operations.erase(std::remove_if(m_operations.begin(), m_operations.end(),
        [materialId](const OperationPreset& p) { return p.materialId == materialId; }), m_operations.end());
    for (OperationFlowPreset& f : m_flows) {
        f.steps.erase(std::remove_if(f.steps.begin(), f.steps.end(),
            [&removed](const OperationFlowStep& s) {
                return std::find(removed.begin(), removed.end(), s.presetId) != removed.end();
            }), f.steps.end());
    }
    save();
    emit changed();
    return removed;
}

// ── Flow presets ─────────────────────────────────────────────────────────

std::vector<OperationFlowPreset> PresetStore::flowPresets(MachineId machineId) const
{
    std::vector<OperationFlowPreset> result;
    for (const OperationFlowPreset& f : m_flows)
        if (f.machineId == machineId) result.push_back(f);
    return result;
}

const OperationFlowPreset* PresetStore::flowById(FlowPresetId id) const
{
    for (const OperationFlowPreset& f : m_flows)
        if (f.id == id) return &f;
    return nullptr;
}

FlowPresetId PresetStore::addFlowPreset(OperationFlowPreset preset)
{
    preset.origin = PresetOrigin::User;
    if (preset.id == kInvalidFlowPresetId || isBuiltinPresetId(preset.id))
        preset.id = allocateId();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (preset.createdAtMs == 0) preset.createdAtMs = now;
    preset.updatedAtMs = now;
    m_flows.push_back(preset);
    save();
    emit changed();
    return preset.id;
}

bool PresetStore::updateFlowPreset(const OperationFlowPreset& preset)
{
    for (OperationFlowPreset& f : m_flows) {
        if (f.id == preset.id) {
            f = preset;
            f.origin = PresetOrigin::User;
            f.updatedAtMs = QDateTime::currentMSecsSinceEpoch();
            save();
            emit changed();
            return true;
        }
    }
    return false;
}

bool PresetStore::removeFlowPreset(FlowPresetId id)
{
    const auto before = m_flows.size();
    m_flows.erase(std::remove_if(m_flows.begin(), m_flows.end(),
        [id](const OperationFlowPreset& f) { return f.id == id; }), m_flows.end());
    if (m_flows.size() == before)
        return false;
    save();
    emit changed();
    return true;
}

// ── Positions ─────────────────────────────────────────────────────────────

std::vector<MachinePosition> PresetStore::positions(MachineId machineId) const
{
    std::vector<MachinePosition> result;
    for (const MachinePosition& p : m_positions)
        if (p.machineId == machineId) result.push_back(p);
    return result;
}

const MachinePosition* PresetStore::positionById(PositionId id) const
{
    for (const MachinePosition& p : m_positions)
        if (p.id == id) return &p;
    return nullptr;
}

PositionId PresetStore::addPosition(MachinePosition position)
{
    position.origin = PresetOrigin::User;
    if (position.id == kInvalidPositionId || isBuiltinPresetId(position.id))
        position.id = allocateId();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (position.createdAtMs == 0) position.createdAtMs = now;
    position.updatedAtMs = now;
    m_positions.push_back(position);
    save();
    emit changed();
    return position.id;
}

bool PresetStore::updatePosition(const MachinePosition& position)
{
    for (MachinePosition& p : m_positions) {
        if (p.id == position.id) {
            p = position;
            p.origin = PresetOrigin::User;
            p.updatedAtMs = QDateTime::currentMSecsSinceEpoch();
            save();
            emit changed();
            return true;
        }
    }
    return false;
}

bool PresetStore::removePosition(PositionId id)
{
    const auto before = m_positions.size();
    m_positions.erase(std::remove_if(m_positions.begin(), m_positions.end(),
        [id](const MachinePosition& p) { return p.id == id; }), m_positions.end());
    if (m_positions.size() == before)
        return false;
    // A macro's GoTo step pointing at a deleted position is disabled, not
    // silently repointed at nothing -- mirrors the design's own "Macro will
    // be disabled and marked as missing" reference-check text.
    for (MachineMacro& m : m_macros) {
        for (MacroStep& s : m.steps) {
            if (s.type == MacroStepType::GoTo
                && s.params.value(QStringLiteral("positionId")).toULongLong() == id) {
                s.enabled = false;
            }
        }
    }
    save();
    emit changed();
    return true;
}

std::vector<MachineMacro> PresetStore::macrosReferencingPosition(PositionId id) const
{
    std::vector<MachineMacro> result;
    for (const MachineMacro& m : m_macros) {
        const bool used = std::any_of(m.steps.begin(), m.steps.end(), [id](const MacroStep& s) {
            return s.type == MacroStepType::GoTo
                && s.params.value(QStringLiteral("positionId")).toULongLong() == id;
        });
        if (used) result.push_back(m);
    }
    return result;
}

// ── Macros ────────────────────────────────────────────────────────────────

std::vector<MachineMacro> PresetStore::macros(MachineId machineId) const
{
    std::vector<MachineMacro> result;
    for (const MachineMacro& m : m_macros)
        if (m.machineId == machineId) result.push_back(m);
    return result;
}

const MachineMacro* PresetStore::macroById(MacroId id) const
{
    for (const MachineMacro& m : m_macros)
        if (m.id == id) return &m;
    return nullptr;
}

MacroId PresetStore::addMacro(MachineMacro macro)
{
    macro.origin = PresetOrigin::User;
    if (macro.id == kInvalidMacroId || isBuiltinPresetId(macro.id))
        macro.id = allocateId();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (macro.createdAtMs == 0) macro.createdAtMs = now;
    macro.updatedAtMs = now;
    m_macros.push_back(macro);
    save();
    emit changed();
    return macro.id;
}

bool PresetStore::updateMacro(const MachineMacro& macro)
{
    for (MachineMacro& m : m_macros) {
        if (m.id == macro.id) {
            m = macro;
            m.origin = PresetOrigin::User;
            m.updatedAtMs = QDateTime::currentMSecsSinceEpoch();
            save();
            emit changed();
            return true;
        }
    }
    return false;
}

bool PresetStore::removeMacro(MacroId id)
{
    const auto before = m_macros.size();
    m_macros.erase(std::remove_if(m_macros.begin(), m_macros.end(),
        [id](const MachineMacro& m) { return m.id == id; }), m_macros.end());
    if (m_macros.size() == before)
        return false;
    save();
    emit changed();
    return true;
}

// ── Persistence ───────────────────────────────────────────────────────────

void PresetStore::load()
{
    QFile file(storeFilePath());
    if (!file.open(QIODevice::ReadOnly))
        return;
    const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
    m_lastId = root.value("lastId").toVariant().toULongLong();

    for (const auto v : root.value("operations").toArray())
        if (v.isObject()) m_operations.push_back(operationPresetFromJson(v.toObject()));
    for (const auto v : root.value("flows").toArray())
        if (v.isObject()) m_flows.push_back(flowPresetFromJson(v.toObject()));
    for (const auto v : root.value("positions").toArray())
        if (v.isObject()) m_positions.push_back(positionFromJson(v.toObject()));
    for (const auto v : root.value("macros").toArray())
        if (v.isObject()) m_macros.push_back(macroFromJson(v.toObject()));
}

void PresetStore::save() const
{
    QJsonObject root;
    root["lastId"] = QString::number(m_lastId);

    QJsonArray operations;
    for (const OperationPreset& p : m_operations) operations.push_back(toJson(p));
    root["operations"] = operations;

    QJsonArray flows;
    for (const OperationFlowPreset& f : m_flows) flows.push_back(toJson(f));
    root["flows"] = flows;

    QJsonArray positions;
    for (const MachinePosition& p : m_positions) positions.push_back(toJson(p));
    root["positions"] = positions;

    QJsonArray macros;
    for (const MachineMacro& m : m_macros) macros.push_back(toJson(m));
    root["macros"] = macros;

    QFile file(storeFilePath());
    if (file.open(QIODevice::WriteOnly))
        file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
}
