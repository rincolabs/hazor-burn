#include "ui/presets/PanelMaterial.hpp"

#include "ui/rmlui/RmlUiTheme.hpp"

#include "machine/profile/MachineStore.hpp"
#include "operations/OperationLabels.hpp"
#include "presets/MaterialStore.hpp"
#include "presets/RuntimePresetService.hpp"

#include <RmlUi/Core/DataModelHandle.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/Variant.h>

#include <QCoreApplication>
#include <QStringList>

#include <algorithm>
#include <cmath>

namespace presetui {
namespace {

String text(const QString& value)
{
    return value.toUtf8().constData();
}

QString trPanel(const char* sourceText)
{
    return QCoreApplication::translate("PanelMaterial", sourceText);
}

QString normalizeGroupKey(const QString& rawName)
{
    const QString lower = rawName.trimmed().toLower();
    if (lower == QLatin1String("kraftpaper"))
        return QStringLiteral("kraft paper");
    if (lower == QLatin1String("pinewood") || lower == QLatin1String("pine wood")
        || lower == QLatin1String("pine board"))
        return QStringLiteral("pine");
    if (lower == QLatin1String("cork wood"))
        return QStringLiteral("cork");
    if (lower == QLatin1String("paulownia wood") || lower == QLatin1String("paulownia plank"))
        return QStringLiteral("paulownia");
    if (lower == QLatin1String("black acrylic") || lower == QLatin1String("acrylic (black)")
        || lower == QLatin1String("acrylic (dark)") || lower == QLatin1String("acrylic acid"))
        return QStringLiteral("acrylic");
    if (lower == QLatin1String("cardboard (carton)"))
        return QStringLiteral("cardboard");
    if (lower == QLatin1String("stainless steel sheet"))
        return QStringLiteral("stainless steel");
    if (lower == QLatin1String("foam / eva") || lower == QLatin1String("foam sheet"))
        return QStringLiteral("eva foam");
    if (lower == QLatin1String("poly_vinyl_chloride")
        || lower == QLatin1String("polyvinyl chloride (pvc)"))
        return QStringLiteral("pvc");
    if (lower == QLatin1String("non-woven fabrics")
        || lower == QLatin1String("non-woven fabrics (dark color)")
        || lower == QLatin1String("non-woven fabric (dark color)"))
        return QStringLiteral("non-woven fabric");
    return lower;
}

QString preferredDisplayName(const QString& normalizedKey, const QString& rawName)
{
    if (normalizedKey == QLatin1String("mdf")) return QStringLiteral("MDF");
    if (normalizedKey == QLatin1String("plywood")) return QStringLiteral("Plywood");
    if (normalizedKey == QLatin1String("acrylic")) return QStringLiteral("Acrylic");
    if (normalizedKey == QLatin1String("cardboard")) return QStringLiteral("Cardboard");
    if (normalizedKey == QLatin1String("leather")) return QStringLiteral("Leather");
    if (normalizedKey == QLatin1String("cork")) return QStringLiteral("Cork");
    if (normalizedKey == QLatin1String("kraft paper")) return QStringLiteral("Kraft Paper");
    if (normalizedKey == QLatin1String("paulownia")) return QStringLiteral("Paulownia");
    if (normalizedKey == QLatin1String("pine")) return QStringLiteral("Pine");
    if (normalizedKey == QLatin1String("non-woven fabric")) return QStringLiteral("Non-Woven Fabric");
    if (normalizedKey == QLatin1String("eva foam")) return QStringLiteral("EVA Foam");
    if (normalizedKey == QLatin1String("pvc")) return QStringLiteral("PVC");
    if (normalizedKey == QLatin1String("kt board")) return QStringLiteral("KT Board");
    if (normalizedKey == QLatin1String("stainless steel")) return QStringLiteral("Stainless Steel");
    return rawName.trimmed();
}

int featuredGroupRank(const QString& key)
{
    if (key == QLatin1String("mdf")) return 0;
    if (key == QLatin1String("plywood")) return 1;
    if (key == QLatin1String("acrylic") || key == QLatin1String("black acrylic")) return 2;
    if (key == QLatin1String("cardboard")) return 3;
    if (key == QLatin1String("leather")) return 4;
    if (key == QLatin1String("cork") || key == QLatin1String("cork wood")) return 5;
    if (key == QLatin1String("pine") || key == QLatin1String("pine wood")) return 6;
    return 7;
}

QString deriveCode(const QString& name, const QString& category)
{
    const QString lower = name.toLower();
    const QString cat = category.toLower();

    if (lower.contains(QLatin1String("mdf")) || cat == QLatin1String("mdf"))
        return QStringLiteral("MDF");
    if (lower.contains(QLatin1String("plywood")) || cat == QLatin1String("plywood"))
        return QStringLiteral("PLY");
    if (lower.contains(QLatin1String("acrylic")) || cat == QLatin1String("acrylic"))
        return QStringLiteral("ACR");
    if (lower.contains(QLatin1String("cork")))
        return QStringLiteral("CRK");
    if (lower.contains(QLatin1String("cardboard")) || lower.contains(QLatin1String("kt board"))
        || lower.contains(QLatin1String("duplex")) || cat == QLatin1String("cardboard"))
        return QStringLiteral("CRD");
    if (lower.contains(QLatin1String("leather")) || cat == QLatin1String("leather"))
        return QStringLiteral("LTH");
    if (lower.contains(QLatin1String("paper")) || cat == QLatin1String("paper"))
        return QStringLiteral("PPR");
    if (lower.contains(QLatin1String("pvc")) || lower.contains(QLatin1String("polyvinyl")))
        return QStringLiteral("PVC");
    if (lower.contains(QLatin1String("abs")))
        return QStringLiteral("ABS");
    if (lower.contains(QLatin1String("eva")) || lower.contains(QLatin1String("foam")))
        return QStringLiteral("EVA");
    if (lower.contains(QLatin1String("neoprene")))
        return QStringLiteral("NEO");
    if (lower.contains(QLatin1String("rubber")))
        return QStringLiteral("RUB");
    if (lower.contains(QLatin1String("steel")) || lower.contains(QLatin1String("metal"))
        || cat == QLatin1String("metal"))
        return QStringLiteral("MTL");
    if (lower.contains(QLatin1String("denim")) || lower.contains(QLatin1String("cloth"))
        || lower.contains(QLatin1String("fabric")) || cat == QLatin1String("fabric"))
        return QStringLiteral("FAB");
    if (lower.contains(QLatin1String("bamboo")))
        return QStringLiteral("BAM");
    if (lower.contains(QLatin1String("basswood")))
        return QStringLiteral("BAS");
    if (lower.contains(QLatin1String("pine")))
        return QStringLiteral("PIN");
    if (lower.contains(QLatin1String("paulownia")))
        return QStringLiteral("PAU");
    if (lower.contains(QLatin1String("hardwood")))
        return QStringLiteral("HRD");
    if (cat == QLatin1String("wood"))
        return QStringLiteral("WOD");

    QString letters;
    for (QChar ch : name) {
        if (ch.isLetterOrNumber()) {
            letters.append(ch.toUpper());
            if (letters.size() == 3)
                break;
        }
    }
    return letters.isEmpty() ? QStringLiteral("MAT") : letters;
}

} // namespace

MaterialVisual materialVisualFor(const Material& material)
{
    const QString lower = material.name.toLower();
    const QString cat = material.category;
    const QString code = deriveCode(material.name, material.category);

    // Colour keywords in the material name take precedence over the broad
    // family swatch so "Black Acrylic", "Red Acrylic", "White Cardboard", etc.
    // look like their named colour.
    if (lower.contains(QLatin1String("black")) || lower.contains(QLatin1String("dark"))) {
        return {code, QColor(QStringLiteral("#1c1c1e")), QColor(QStringLiteral("#e8e9eb"))};
    }
    if (lower.contains(QLatin1String("red"))) {
        return {code, QColor(QStringLiteral("#8c3030")), QColor(QStringLiteral("#f5e3e3"))};
    }
    if (lower.contains(QLatin1String("green"))) {
        return {code, QColor(QStringLiteral("#2f6b48")), QColor(QStringLiteral("#e3f2e8"))};
    }
    if (lower.contains(QLatin1String("yellow"))) {
        return {code, QColor(QStringLiteral("#c9a63b")), QColor(QStringLiteral("#1a1405"))};
    }
    if (lower.contains(QLatin1String("pink"))) {
        return {code, QColor(QStringLiteral("#b85d7d")), QColor(QStringLiteral("#1f0b12"))};
    }
    if (lower.contains(QLatin1String("white")) || lower.contains(QLatin1String("pearl"))
        || lower.contains(QLatin1String("iridescent"))) {
        return {code, QColor(QStringLiteral("#d8dadf")), QColor(QStringLiteral("#1c1d20"))};
    }
    if (lower.contains(QLatin1String("cork"))) {
        return {code, QColor(QStringLiteral("#a87c50")), QColor(QStringLiteral("#1a1206"))};
    }
    if (cat == QLatin1String("MDF") || lower.contains(QLatin1String("mdf"))) {
        return {code, QColor(QStringLiteral("#9a7650")), QColor(QStringLiteral("#1a1206"))};
    }
    if (cat == QLatin1String("Plywood") || lower.contains(QLatin1String("plywood"))) {
        return {code, QColor(QStringLiteral("#c9a26b")), QColor(QStringLiteral("#1a1206"))};
    }
    if (cat == QLatin1String("Cardboard") || lower.contains(QLatin1String("cardboard"))
        || lower.contains(QLatin1String("kt board"))) {
        return {code, QColor(QStringLiteral("#b08a5a")), QColor(QStringLiteral("#1a1206"))};
    }
    if (cat == QLatin1String("Leather") || lower.contains(QLatin1String("leather"))) {
        return {code, QColor(QStringLiteral("#7a4a2e")), QColor(QStringLiteral("#f3e4d6"))};
    }
    if (cat == QLatin1String("Wood")) {
        return {code, QColor(QStringLiteral("#b88d58")), QColor(QStringLiteral("#1a1206"))};
    }
    if (cat == QLatin1String("Paper")) {
        return {code, QColor(QStringLiteral("#cbb58b")), QColor(QStringLiteral("#1a1206"))};
    }
    if (cat == QLatin1String("Acrylic") || lower.contains(QLatin1String("acrylic"))) {
        return {code, QColor(QStringLiteral("#4a6580")), QColor(QStringLiteral("#e8e9eb"))};
    }
    if (cat == QLatin1String("Fabric")) {
        return {code, QColor(QStringLiteral("#4d5d73")), QColor(QStringLiteral("#e8e9eb"))};
    }
    if (cat == QLatin1String("Metal")) {
        return {code, QColor(QStringLiteral("#7c828a")), QColor(QStringLiteral("#16181b"))};
    }
    return {code, QColor(QStringLiteral("#5c6068")), QColor(QStringLiteral("#e8e9eb"))};
}

QString formatMaterialThickness(double thicknessMm, const QString& thicknessNote)
{
    if (thicknessMm > 0.0)
        return QString::number(thicknessMm, 'g', 4) + QStringLiteral(" mm");
    if (!thicknessNote.trimmed().isEmpty())
        return thicknessNote.trimmed();
    return trPanel("Standard");
}

QString formatMaterialLabel(const Material& material)
{
    if (material.thicknessMm > 0.0) {
        return QStringLiteral("%1, %2").arg(
            material.name, formatMaterialThickness(material.thicknessMm));
    }
    if (!material.thicknessNote.trimmed().isEmpty()) {
        return QStringLiteral("%1, %2").arg(
            material.name, material.thicknessNote.trimmed());
    }
    return material.name;
}

// =========================================================================

bool PanelMaterial::ThicknessEntry::matches(MaterialId id) const
{
    if (id == kInvalidMaterialId)
        return false;
    return materialId == id
        || std::find(allMaterialIds.begin(), allMaterialIds.end(), id) != allMaterialIds.end();
}

bool PanelMaterial::MaterialGroup::contains(MaterialId id) const
{
    if (id == kInvalidMaterialId)
        return false;
    return std::any_of(thicknesses.begin(), thicknesses.end(),
        [id](const ThicknessEntry& entry) { return entry.matches(id); });
}

void PanelMaterial::bind(Rml::DataModelConstructor& constructor)
{
    if (auto h = constructor.RegisterStruct<MaterialCardRow>()) {
        h.RegisterMember("name", &MaterialCardRow::name);
        h.RegisterMember("code", &MaterialCardRow::code);
        h.RegisterMember("swatch", &MaterialCardRow::swatch);
        h.RegisterMember("swatch_text", &MaterialCardRow::swatchText);
        h.RegisterMember("sub", &MaterialCardRow::sub);
        h.RegisterMember("current", &MaterialCardRow::current);
        h.RegisterMember("selected", &MaterialCardRow::selected);
    }
    constructor.RegisterArray<Rml::Vector<MaterialCardRow>>();

    if (auto h = constructor.RegisterStruct<MaterialThicknessRow>()) {
        h.RegisterMember("label", &MaterialThicknessRow::label);
        h.RegisterMember("selected", &MaterialThicknessRow::selected);
    }
    constructor.RegisterArray<Rml::Vector<MaterialThicknessRow>>();

    if (auto h = constructor.RegisterStruct<PanelMaterial>()) {
        h.RegisterMember("materials", &PanelMaterial::materials);
        h.RegisterMember("thicknesses", &PanelMaterial::thicknesses);
        h.RegisterMember("machine_name", &PanelMaterial::machineName);
        h.RegisterMember("no_material", &PanelMaterial::noMaterial);
        h.RegisterMember("has_material", &PanelMaterial::hasMaterial);
        h.RegisterMember("has_thickness", &PanelMaterial::hasThickness);
        h.RegisterMember("recipe_title", &PanelMaterial::recipeTitle);
        h.RegisterMember("recipe_text", &PanelMaterial::recipeText);
    }

    constructor.Bind("mat_panel", this);
    constructor.BindEventCallback("mat_panel_pick_material", &PanelMaterial::evPickMaterial, this);
    constructor.BindEventCallback("mat_panel_pick_thickness", &PanelMaterial::evPickThickness, this);
}

void PanelMaterial::setMachine(MachineId machineId)
{
    m_machineId = machineId;
    rebuild();
}

void PanelMaterial::setCurrentMaterial(MaterialId currentMaterialId)
{
    m_currentMaterialId = currentMaterialId;
    rebuild();
}

void PanelMaterial::selectMaterial(MaterialId materialId)
{
    m_selectedMaterialId = materialId;
    rebuildGroups();
    if (const MaterialGroup* group = findGroupForMaterial(materialId)) {
        m_selectedGroupKey = group->key;
    } else {
        m_selectedGroupKey.clear();
        m_selectedMaterialId = kInvalidMaterialId;
    }
    rebuild();
}

void PanelMaterial::clearSelection()
{
    m_selectedGroupKey.clear();
    m_selectedMaterialId = kInvalidMaterialId;
    rebuild();
}

void PanelMaterial::rebuildGroups()
{
    m_groups.clear();
    const std::vector<Material>& allMaterials = MaterialStore::instance().materials();

    for (const Material& mat : allMaterials) {
        const QString key = normalizeGroupKey(mat.name);
        if (key.isEmpty())
            continue;

        auto groupIt = std::find_if(m_groups.begin(), m_groups.end(),
            [&key](const MaterialGroup& g) { return g.key == key; });
        if (groupIt == m_groups.end()) {
            MaterialGroup group;
            group.key = key;
            group.displayName = preferredDisplayName(key, mat.name);
            group.visual = materialVisualFor(mat);
            m_groups.push_back(std::move(group));
            groupIt = std::prev(m_groups.end());
        }

        const QString thkLabel = formatMaterialThickness(mat.thicknessMm, mat.thicknessNote);
        auto thkIt = std::find_if(groupIt->thicknesses.begin(), groupIt->thicknesses.end(),
            [&mat, &thkLabel](const ThicknessEntry& entry) {
                if (mat.thicknessMm > 0.0 && entry.thicknessMm > 0.0)
                    return std::abs(entry.thicknessMm - mat.thicknessMm) < 1e-4;
                return entry.label == thkLabel;
            });

        if (thkIt == groupIt->thicknesses.end()) {
            ThicknessEntry entry;
            entry.materialId = mat.id;
            entry.thicknessMm = mat.thicknessMm;
            entry.label = thkLabel;
            entry.allMaterialIds.push_back(mat.id);
            groupIt->thicknesses.push_back(std::move(entry));
        } else {
            thkIt->allMaterialIds.push_back(mat.id);
            if (mat.id == m_currentMaterialId || mat.id == m_selectedMaterialId
                || mat.origin == PresetOrigin::User) {
                thkIt->materialId = mat.id;
            }
        }
    }

    for (MaterialGroup& group : m_groups) {
        std::sort(group.thicknesses.begin(), group.thicknesses.end(),
            [](const ThicknessEntry& a, const ThicknessEntry& b) {
                if (a.thicknessMm != b.thicknessMm)
                    return a.thicknessMm < b.thicknessMm;
                return a.label < b.label;
            });
    }

    std::sort(m_groups.begin(), m_groups.end(),
        [](const MaterialGroup& a, const MaterialGroup& b) {
            const int ra = featuredGroupRank(a.key);
            const int rb = featuredGroupRank(b.key);
            if (ra != rb)
                return ra < rb;
            return a.displayName.compare(b.displayName, Qt::CaseInsensitive) < 0;
        });
}

const PanelMaterial::MaterialGroup* PanelMaterial::findGroup(const QString& key) const
{
    if (key.isEmpty())
        return nullptr;
    for (const MaterialGroup& group : m_groups) {
        if (group.key == key)
            return &group;
    }
    return nullptr;
}

const PanelMaterial::MaterialGroup* PanelMaterial::findGroupForMaterial(MaterialId id) const
{
    if (id == kInvalidMaterialId)
        return nullptr;
    for (const MaterialGroup& group : m_groups) {
        if (group.contains(id))
            return &group;
    }
    return nullptr;
}

void PanelMaterial::rebuild()
{
    rebuildGroups();

    if (m_selectedMaterialId != kInvalidMaterialId) {
        if (const MaterialGroup* group = findGroupForMaterial(m_selectedMaterialId))
            m_selectedGroupKey = group->key;
        else
            m_selectedMaterialId = kInvalidMaterialId;
    }
    if (!m_selectedGroupKey.isEmpty() && !findGroup(m_selectedGroupKey))
        m_selectedGroupKey.clear();

    const MachineProfile* profile = MachineStore::instance().profileById(m_machineId);
    machineName = text(profile && !profile->name.isEmpty() ? profile->name : trPanel("this machine"));

    materials.clear();
    for (const MaterialGroup& group : m_groups) {
        MaterialCardRow card;
        card.name = text(group.displayName);
        card.code = text(group.visual.code);
        card.swatch = text(rmlui::hex(group.visual.swatchColor));
        card.swatchText = text(rmlui::hex(group.visual.textColor));
        const int count = static_cast<int>(group.thicknesses.size());
        card.sub = text(count == 1 ? trPanel("1 thickness")
                                   : trPanel("%1 thicknesses").arg(count));
        card.current = group.contains(m_currentMaterialId);
        card.selected = group.key == m_selectedGroupKey;
        materials.push_back(std::move(card));
    }

    const MaterialGroup* selectedGroup = findGroup(m_selectedGroupKey);
    noMaterial = selectedGroup == nullptr;
    hasMaterial = selectedGroup != nullptr;

    thicknesses.clear();
    const ThicknessEntry* selectedThickness = nullptr;
    if (selectedGroup) {
        for (const ThicknessEntry& entry : selectedGroup->thicknesses) {
            MaterialThicknessRow row;
            row.label = text(entry.label);
            row.selected = entry.matches(m_selectedMaterialId);
            if (row.selected)
                selectedThickness = &entry;
            thicknesses.push_back(std::move(row));
        }
    }

    hasThickness = selectedGroup != nullptr && selectedThickness != nullptr;
    recipeTitle.clear();
    recipeText.clear();

    if (hasThickness) {
        const std::vector<OperationProcess> processes =
            RuntimePresetService::instance().availableProcessesFor(m_machineId, m_selectedMaterialId);
        recipeTitle = text(trPanel("Starting values for %1 %2:")
                               .arg(selectedGroup->displayName, selectedThickness->label));
        if (!processes.empty()) {
            QStringList labels;
            for (OperationProcess process : processes)
                labels.append(operations::processLabel(process));
            recipeText = text(trPanel("%1. They are applied when you add an operation and can be changed at any time.")
                                  .arg(labels.join(QStringLiteral(", "))));
        } else {
            recipeText = text(trPanel("No pre-calculated recipes on this machine yet."));
        }
    }
}

void PanelMaterial::evPickMaterial(
    Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1)
        return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= static_cast<int>(m_groups.size()))
        return;

    const MaterialGroup& group = m_groups[static_cast<std::size_t>(index)];
    if (group.key != m_selectedGroupKey) {
        m_selectedGroupKey = group.key;
        m_selectedMaterialId = kInvalidMaterialId;
    }
    rebuild();
    if (onChanged)
        onChanged();
}

void PanelMaterial::evPickThickness(
    Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1)
        return;
    const MaterialGroup* selectedGroup = findGroup(m_selectedGroupKey);
    if (!selectedGroup)
        return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= static_cast<int>(selectedGroup->thicknesses.size()))
        return;

    m_selectedMaterialId = selectedGroup->thicknesses[static_cast<std::size_t>(index)].materialId;
    rebuild();
    if (onChanged)
        onChanged();
}

} // namespace presetui
