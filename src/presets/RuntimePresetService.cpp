#include "RuntimePresetService.hpp"

#include "MachineModelStore.hpp"
#include "MaterialStore.hpp"
#include "PresetStore.hpp"
#include "machine/profile/MachineStore.hpp"

#include <QByteArray>
#include <QCryptographicHash>

RuntimePresetService& RuntimePresetService::instance()
{
    static RuntimePresetService service;
    return service;
}

runtime_presets::MachineCalc RuntimePresetService::calcFor(const MachineProfile& profile)
{
    runtime_presets::MachineCalc calc;
    calc.laserType = profile.hardware.source.type;
    calc.opticalWatts = profile.hardware.source.watts;
    if (calc.opticalWatts <= 0.0) {
        // The registered machine does not state its own laser, so fall back
        // to the catalogued model it points at -- which is where the Add
        // Machine wizard gets the number from in the first place, and the
        // only other place in the app that knows a machine's optical power.
        if (const MachineModel* model = MachineModelStore::instance().byId(profile.modelId))
            calc.opticalWatts = model->opticalWatts;
    }
    calc.maxSpeedMmPerSec = profile.hardware.maxSpeedMmPerSec;
    return calc;
}

std::uint64_t RuntimePresetService::fingerprintFor(const MachineProfile& profile)
{
    // The calculation has exactly two inputs, so the validity test has
    // exactly two halves (§5). The material half hashes the FIELDS the
    // generator reads -- not a count, not a revision number: renaming a
    // material changes its presets' names and recategorising it changes
    // their numbers, and neither moves an id or a count.
    QCryptographicHash hash(QCryptographicHash::Sha1);
    const std::uint64_t machineFingerprint = runtime_presets::fingerprint(calcFor(profile));
    hash.addData(QByteArray::number(qulonglong(machineFingerprint)));
    for (const Material& m : MaterialStore::instance().materials()) {
        hash.addData(QByteArray::number(qulonglong(m.id)));
        hash.addData(m.name.toUtf8());
        hash.addData(m.category.toUtf8());
        hash.addData(QByteArray::number(m.thicknessMm, 'g', 17));
    }
    const QByteArray digest = hash.result();
    std::uint64_t out = 0;
    for (int i = 0; i < 8 && i < digest.size(); ++i)
        out = (out << 8) | static_cast<unsigned char>(digest.at(i));
    return out;
}

const RuntimePresetService::Entry& RuntimePresetService::entryFor(MachineId machineId) const
{
    static const Entry missing;
    const MachineProfile* profile = MachineStore::instance().profileById(machineId);
    if (!profile) return missing;

    const std::uint64_t fingerprint = fingerprintFor(*profile);
    auto it = m_cache.find(machineId);
    if (it != m_cache.end() && it->fingerprint == fingerprint)
        return *it;

    Entry fresh;
    fresh.fingerprint = fingerprint;
    fresh.presets = runtime_presets::presetsForAll(
        calcFor(*profile), MaterialStore::instance().materials(), machineId);
    it = m_cache.insert(machineId, std::move(fresh));
    return *it;
}

void RuntimePresetService::machineActivated(MachineId machineId)
{
    entryFor(machineId);
}

const std::vector<OperationPreset>& RuntimePresetService::presetsFor(MachineId machineId) const
{
    return entryFor(machineId).presets;
}

const OperationPreset* RuntimePresetService::presetById(OperationPresetId id) const
{
    if (!isCalculatedPresetId(id)) return nullptr;
    // Whichever machine it was calculated for is already in the cache: the
    // only way to come by one of these ids is to have read that machine's
    // presets. Nothing is recalculated here -- an id is deterministic
    // (machine, material, slot), so a recalculation would mint the same one
    // and there is nothing to chase.
    for (auto it = m_cache.cbegin(); it != m_cache.cend(); ++it) {
        for (const OperationPreset& p : it->presets)
            if (p.id == id) return &p;
    }
    return nullptr;
}

std::optional<OperationPreset> RuntimePresetService::startingPresetFor(
    MachineId machineId, MaterialId materialId, OperationProcess process) const
{
    if (machineId == kInvalidMachineId || materialId == kInvalidMaterialId)
        return std::nullopt;

    for (const OperationPreset& p : presetsFor(machineId)) {
        if (p.materialId == materialId && p.process == process)
            return p;
    }

    const MachineProfile* profile = MachineStore::instance().profileById(machineId);
    const MachineModelId modelId = profile
        ? static_cast<MachineModelId>(profile->modelId) : kInvalidMachineModelId;
    const std::vector<OperationPreset> stored =
        PresetStore::instance().operationsForMaterial(machineId, modelId, materialId);
    for (const OperationPreset& p : stored) {
        if (p.process == process && p.origin == PresetOrigin::Builtin)
            return p;
    }
    for (const OperationPreset& p : stored) {
        if (p.process == process)
            return p;
    }
    return std::nullopt;
}

std::vector<OperationProcess> RuntimePresetService::availableProcessesFor(
    MachineId machineId, MaterialId materialId) const
{
    static constexpr std::array<OperationProcess, 3> kOrder{
        OperationProcess::Engrave, OperationProcess::Score, OperationProcess::Cut};
    std::vector<OperationProcess> result;
    for (OperationProcess process : kOrder) {
        if (startingPresetFor(machineId, materialId, process).has_value())
            result.push_back(process);
    }
    return result;
}

QString RuntimePresetService::unavailableReason(MachineId machineId) const
{
    const MachineProfile* profile = MachineStore::instance().profileById(machineId);
    if (!profile)
        return tr("No machine is selected.");
    if (!runtime_presets::canCalculate(calcFor(*profile))) {
        // Two ways to supply the one missing number, and only one of them is
        // still open to this machine -- telling someone to point it at a
        // model when it already is sends them looking for a setting that is
        // already set.
        return profile->modelId == kInvalidMachineModelId
            ? tr("This machine's profile does not state its laser's optical power, which is what "
                 "every calculated setting is derived from. Point the machine at a catalogued "
                 "model in Machine Edit \xE2\x86\x92 General, or set the power under Hardware.")
            : tr("This machine's catalogued model does not state an optical power, which is what "
                 "every calculated setting is derived from. Set it in "
                 "Machine Edit \xE2\x86\x92 Hardware.");
    }
    if (MaterialStore::instance().materials().empty())
        return tr("There are no materials to calculate for.");
    return {};
}
