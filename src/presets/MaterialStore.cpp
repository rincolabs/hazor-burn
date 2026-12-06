#include "MaterialStore.hpp"

#include "BuiltinPresetCatalog.hpp"
#include "core/AppPaths.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>

namespace {

QString storeFilePath() { return AppPaths::dataFile(QStringLiteral("materials.json")); }
QString imagesDir() { return AppPaths::subDir(QStringLiteral("materials")); }

QJsonObject toJson(const Material& m)
{
    QJsonObject o;
    o["id"] = QString::number(m.id);
    o["name"] = m.name;
    o["category"] = m.category;
    o["type"] = m.type;
    o["thicknessMm"] = m.thicknessMm;
    o["thicknessNote"] = m.thicknessNote;
    o["widthMm"] = m.widthMm;
    o["heightMm"] = m.heightMm;
    o["notes"] = m.notes;
    o["tags"] = m.tags;
    o["imageFile"] = m.imageFile;
    o["createdAtMs"] = m.createdAtMs;
    o["updatedAtMs"] = m.updatedAtMs;
    return o;
}

Material fromJson(const QJsonObject& o)
{
    Material m;
    m.id = o.value("id").toString().toULongLong();
    m.name = o.value("name").toString();
    m.category = o.value("category").toString();
    m.type = o.value("type").toString();
    m.thicknessMm = o.value("thicknessMm").toDouble(0.0);
    m.thicknessNote = o.value("thicknessNote").toString();
    m.widthMm = o.value("widthMm").toDouble(0.0);
    m.heightMm = o.value("heightMm").toDouble(0.0);
    m.notes = o.value("notes").toString();
    m.tags = o.value("tags").toString();
    m.imageFile = o.value("imageFile").toString();
    m.createdAtMs = o.value("createdAtMs").toVariant().toLongLong();
    m.updatedAtMs = o.value("updatedAtMs").toVariant().toLongLong();
    m.origin = PresetOrigin::User;
    return m;
}

} // namespace

MaterialStore::MaterialStore()
{
    load();
    rebuild();
}

MaterialStore& MaterialStore::instance()
{
    static MaterialStore store;
    return store;
}

void MaterialStore::rebuild()
{
    m_materials = BuiltinPresetCatalog::instance().materials();
    m_materials.insert(m_materials.end(), m_userMaterials.begin(), m_userMaterials.end());
}

const Material* MaterialStore::byId(MaterialId id) const
{
    for (const Material& m : m_materials)
        if (m.id == id) return &m;
    return nullptr;
}

MaterialId MaterialStore::allocateId()
{
    MaterialId id = ++m_lastId;
    return id & ~kBuiltinIdBit;
}

MaterialId MaterialStore::addUserMaterial(Material material)
{
    material.origin = PresetOrigin::User;
    if (material.id == kInvalidMaterialId || isBuiltinPresetId(material.id))
        material.id = allocateId();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (material.createdAtMs == 0) material.createdAtMs = now;
    material.updatedAtMs = now;
    m_userMaterials.push_back(material);
    rebuild();
    save();
    emit changed();
    return material.id;
}

bool MaterialStore::updateUserMaterial(const Material& material)
{
    if (isBuiltinPresetId(material.id))
        return false;
    for (Material& m : m_userMaterials) {
        if (m.id == material.id) {
            m = material;
            m.origin = PresetOrigin::User;
            m.updatedAtMs = QDateTime::currentMSecsSinceEpoch();
            rebuild();
            save();
            emit changed();
            return true;
        }
    }
    return false;
}

bool MaterialStore::removeUserMaterial(MaterialId id)
{
    if (isBuiltinPresetId(id))
        return false;
    const auto it = std::find_if(m_userMaterials.begin(), m_userMaterials.end(),
        [id](const Material& m) { return m.id == id; });
    if (it == m_userMaterials.end())
        return false;
    if (!it->imageFile.isEmpty())
        QFile::remove(QDir(imagesDir()).filePath(it->imageFile));
    m_userMaterials.erase(it);
    rebuild();
    save();
    emit changed();
    return true;
}

bool MaterialStore::setMaterialImage(MaterialId id, const QString& sourcePath)
{
    if (isBuiltinPresetId(id))
        return false;
    const auto it = std::find_if(m_userMaterials.begin(), m_userMaterials.end(),
        [id](const Material& m) { return m.id == id; });
    if (it == m_userMaterials.end())
        return false;

    const QString oldFile = it->imageFile;
    if (sourcePath.isEmpty()) {
        it->imageFile.clear();
    } else {
        const QFileInfo info(sourcePath);
        if (!info.isFile())
            return false;
        const QString destName = QStringLiteral("%1.%2").arg(id).arg(
            info.suffix().isEmpty() ? QStringLiteral("png") : info.suffix().toLower());
        const QString destPath = QDir(imagesDir()).filePath(destName);
        QFile::remove(destPath); // QFile::copy refuses to overwrite
        if (!QFile::copy(sourcePath, destPath))
            return false;
        it->imageFile = destName;
    }
    if (oldFile != it->imageFile && !oldFile.isEmpty())
        QFile::remove(QDir(imagesDir()).filePath(oldFile));

    it->updatedAtMs = QDateTime::currentMSecsSinceEpoch();
    rebuild();
    save();
    emit changed();
    return true;
}

QString MaterialStore::imagePath(const Material& material) const
{
    if (material.imageFile.isEmpty())
        return {};
    return QDir(imagesDir()).filePath(material.imageFile);
}

void MaterialStore::load()
{
    QFile file(storeFilePath());
    if (!file.open(QIODevice::ReadOnly))
        return;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    m_lastId = 0;
    for (const auto v : doc.array()) {
        if (!v.isObject())
            continue;
        Material m = fromJson(v.toObject());
        if (isBuiltinPresetId(m.id))
            continue;
        m_lastId = std::max(m_lastId, m.id);
        m_userMaterials.push_back(std::move(m));
    }
}

void MaterialStore::save() const
{
    QJsonArray array;
    for (const Material& m : m_userMaterials)
        array.push_back(toJson(m));
    QFile file(storeFilePath());
    if (file.open(QIODevice::WriteOnly))
        file.write(QJsonDocument(array).toJson(QJsonDocument::Indented));
}
