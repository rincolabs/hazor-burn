#pragma once

#include "PresetTypes.hpp"

#include <QObject>
#include <vector>

// The global material library -- cadastrada uma única vez, never per
// machine (the user's own correction to the first draft of this feature).
// Every machine's Preset Manager lists all of them; what differs per
// machine is which OperationPresets name a given material, which
// PresetStore::operationsForMaterial() derives on demand.
class MaterialStore : public QObject {
    Q_OBJECT

public:
    static MaterialStore& instance();

    const std::vector<Material>& materials() const { return m_materials; }
    const Material* byId(MaterialId id) const;

    MaterialId addUserMaterial(Material material);
    bool updateUserMaterial(const Material& material);
    bool removeUserMaterial(MaterialId id);

    // Copies `sourcePath` into AppPaths::subDir("materials") under a name
    // derived from the material's id (never the original path: a moved or
    // deleted source file must not orphan the reference), updates the
    // material's imageFile and persists it. Empty sourcePath clears the
    // image. False on an unreadable source or a built-in id.
    bool setMaterialImage(MaterialId id, const QString& sourcePath);
    // Absolute path to a material's image file, or empty when it has none.
    QString imagePath(const Material& material) const;

signals:
    void changed();

private:
    MaterialStore();
    void rebuild();
    void load();
    void save() const;
    MaterialId allocateId();

    std::vector<Material> m_materials;     // built-ins + user, merged for reads
    std::vector<Material> m_userMaterials; // what actually gets persisted
    MaterialId m_lastId = 0;
};
