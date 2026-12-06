#include "MachineModelStore.hpp"

#include "BuiltinPresetCatalog.hpp"
#include "core/AppPaths.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>

namespace {

QString storeFilePath() { return AppPaths::dataFile(QStringLiteral("machine-models.json")); }

QJsonObject toJson(const MachineModel& m)
{
    QJsonObject o;
    o["id"] = QString::number(m.id);
    o["name"] = m.name;
    o["manufacturer"] = m.manufacturer;
    o["opticalWatts"] = m.opticalWatts;
    o["notes"] = m.notes;
    return o;
}

MachineModel fromJson(const QJsonObject& o)
{
    MachineModel m;
    m.id = o.value("id").toString().toULongLong();
    m.name = o.value("name").toString();
    m.manufacturer = o.value("manufacturer").toString();
    m.opticalWatts = o.value("opticalWatts").toDouble(0.0);
    m.notes = o.value("notes").toString();
    m.origin = PresetOrigin::User;
    return m;
}

} // namespace

MachineModelStore::MachineModelStore()
{
    load();
    rebuild();
}

MachineModelStore& MachineModelStore::instance()
{
    static MachineModelStore store;
    return store;
}

void MachineModelStore::rebuild()
{
    m_models = BuiltinPresetCatalog::instance().models();
    m_models.insert(m_models.end(), m_userModels.begin(), m_userModels.end());
}

const MachineModel* MachineModelStore::byId(MachineModelId id) const
{
    for (const MachineModel& m : m_models)
        if (m.id == id) return &m;
    return nullptr;
}

MachineModelId MachineModelStore::allocateId()
{
    MachineModelId id = ++m_lastId;
    return id & ~kBuiltinIdBit; // defensive; m_lastId cannot realistically reach this bit
}

MachineModelId MachineModelStore::addUserModel(MachineModel model)
{
    model.origin = PresetOrigin::User;
    if (model.id == kInvalidMachineModelId || isBuiltinPresetId(model.id))
        model.id = allocateId();
    m_userModels.push_back(model);
    rebuild();
    save();
    emit changed();
    return model.id;
}

bool MachineModelStore::updateUserModel(const MachineModel& model)
{
    if (isBuiltinPresetId(model.id))
        return false;
    for (MachineModel& m : m_userModels) {
        if (m.id == model.id) {
            m = model;
            m.origin = PresetOrigin::User;
            rebuild();
            save();
            emit changed();
            return true;
        }
    }
    return false;
}

bool MachineModelStore::removeUserModel(MachineModelId id)
{
    if (isBuiltinPresetId(id))
        return false;
    const auto before = m_userModels.size();
    m_userModels.erase(std::remove_if(m_userModels.begin(), m_userModels.end(),
        [id](const MachineModel& m) { return m.id == id; }), m_userModels.end());
    if (m_userModels.size() == before)
        return false;
    rebuild();
    save();
    emit changed();
    return true;
}

void MachineModelStore::load()
{
    QFile file(storeFilePath());
    if (!file.open(QIODevice::ReadOnly))
        return;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    m_lastId = 0;
    for (const auto v : doc.array()) {
        if (!v.isObject())
            continue;
        MachineModel m = fromJson(v.toObject());
        // A built-in id reaching the user file would mean an old build once
        // let one leak into it; skip it rather than let it shadow the
        // catalog entry at a different (and now editable) identity.
        if (isBuiltinPresetId(m.id))
            continue;
        m_lastId = std::max(m_lastId, m.id);
        m_userModels.push_back(std::move(m));
    }
}

void MachineModelStore::save() const
{
    QJsonArray array;
    for (const MachineModel& m : m_userModels)
        array.push_back(toJson(m));
    QFile file(storeFilePath());
    if (file.open(QIODevice::WriteOnly))
        file.write(QJsonDocument(array).toJson(QJsonDocument::Indented));
}
