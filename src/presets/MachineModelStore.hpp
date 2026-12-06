#pragma once

#include "PresetTypes.hpp"

#include <QObject>
#include <vector>

// The global catalog of machine MODELS (CLAUDE.md: "cadastro de maquinas...
// nao eh o mesmo que o machine" -- a model is "Two Trees TS2-10", a
// MachineProfile is one registered, physical machine that points at one).
// Built-ins come from BuiltinPresetCatalog; user models are persisted here,
// in the same singleton + load-in-constructor shape as MachineStore.
class MachineModelStore : public QObject {
    Q_OBJECT

public:
    static MachineModelStore& instance();

    // Built-ins first, then user models, both in catalog/insertion order.
    const std::vector<MachineModel>& models() const { return m_models; }
    const MachineModel* byId(MachineModelId id) const;

    // Allocates an id when model.id is kInvalidMachineModelId; always
    // stored as PresetOrigin::User regardless of what the caller passed in
    // -- a built-in is only ever the catalog's own.
    MachineModelId addUserModel(MachineModel model);
    // No-op (returns false) for a built-in id, or one addUserModel never saw.
    bool updateUserModel(const MachineModel& model);
    bool removeUserModel(MachineModelId id);

signals:
    void changed();

private:
    MachineModelStore();
    void rebuild();
    void load();
    void save() const;
    MachineModelId allocateId();

    std::vector<MachineModel> m_models;    // built-ins + user, merged for reads
    std::vector<MachineModel> m_userModels; // what actually gets persisted
    MachineModelId m_lastId = 0;
};
