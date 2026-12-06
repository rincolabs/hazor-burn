#include "BuiltinPresetCatalog.hpp"

#include "BuiltinPresetData.hpp"

BuiltinPresetCatalog::BuiltinPresetCatalog()
{
    builtin_preset_data::load(m_models, m_materials, m_operationPresets);
}

const BuiltinPresetCatalog& BuiltinPresetCatalog::instance()
{
    static BuiltinPresetCatalog catalog;
    return catalog;
}

const MachineModel* BuiltinPresetCatalog::modelById(MachineModelId id) const
{
    for (const MachineModel& m : m_models)
        if (m.id == id) return &m;
    return nullptr;
}

const Material* BuiltinPresetCatalog::materialById(MaterialId id) const
{
    for (const Material& m : m_materials)
        if (m.id == id) return &m;
    return nullptr;
}
