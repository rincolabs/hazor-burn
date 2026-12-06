#pragma once

#include "machine/profile/MachineProfile.hpp"
#include "presets/PresetTypes.hpp"

#include <RmlUi/Core/DataModelHandle.h>
#include <RmlUi/Core/Types.h>

#include <QColor>
#include <QString>

#include <functional>
#include <vector>

namespace Rml {
class DataModelConstructor;
class Event;
}

namespace presetui {

using Rml::String;

struct MaterialVisual {
    QString code;
    QColor swatchColor;
    QColor textColor;
};

// Derives the 3-letter badge code and swatch/text colours for a catalogue or
// user material. Shared by PanelMaterial, MaterialDialog and the Operation
// Flow header so a material reads with the same swatch everywhere.
MaterialVisual materialVisualFor(const Material& material);
QString formatMaterialThickness(double thicknessMm, const QString& thicknessNote = {});
QString formatMaterialLabel(const Material& material);

struct MaterialCardRow {
    String name;
    String code;
    String swatch;
    String swatchText;
    String sub;
    bool current = false;
    bool selected = false;
};

struct MaterialThicknessRow {
    String label;
    bool selected = false;
};

// Reusable RmlUi view-model component behind
// src/resources/rmlui/material/panel-material.rml (ported from
// PanelMaterial.dc.html). Independent of MaterialDialog and
// OperationFlowPanel so any screen or wizard can include the partial and
// bind an instance of this struct.
class PanelMaterial {
public:
    std::function<void()> onChanged;

    void bind(Rml::DataModelConstructor& constructor);

    void setMachine(MachineId machineId);
    void setCurrentMaterial(MaterialId currentMaterialId);
    void selectMaterial(MaterialId materialId);
    void clearSelection();

    void rebuild();

    MachineId machineId() const { return m_machineId; }
    MaterialId currentMaterialId() const { return m_currentMaterialId; }
    // The chosen MaterialId once both a material card and a thickness button
    // are selected; kInvalidMaterialId while either half is unset.
    MaterialId selectedMaterialId() const { return m_selectedMaterialId; }
    bool hasSelectedMaterialFamily() const { return !m_selectedGroupKey.isEmpty(); }
    bool hasCompleteSelection() const { return m_selectedMaterialId != kInvalidMaterialId; }

    // --- bound fields (read by panel-material.rml via `mat_panel.*`) ---
    Rml::Vector<MaterialCardRow> materials;
    Rml::Vector<MaterialThicknessRow> thicknesses;
    String machineName;
    bool noMaterial = true;
    bool hasMaterial = false;
    bool hasThickness = false;
    String recipeTitle;
    String recipeText;

private:
    struct ThicknessEntry {
        MaterialId materialId = kInvalidMaterialId;
        double thicknessMm = 0.0;
        QString label;
        std::vector<MaterialId> allMaterialIds;

        bool matches(MaterialId id) const;
    };

    struct MaterialGroup {
        QString key;
        QString displayName;
        MaterialVisual visual;
        std::vector<ThicknessEntry> thicknesses;

        bool contains(MaterialId id) const;
    };

    void rebuildGroups();
    const MaterialGroup* findGroup(const QString& key) const;
    const MaterialGroup* findGroupForMaterial(MaterialId id) const;

    void evPickMaterial(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evPickThickness(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);

    MachineId m_machineId = kInvalidMachineId;
    MaterialId m_currentMaterialId = kInvalidMaterialId;
    QString m_selectedGroupKey;
    MaterialId m_selectedMaterialId = kInvalidMaterialId;
    std::vector<MaterialGroup> m_groups;
};

} // namespace presetui
