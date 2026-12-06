#pragma once

#include "machine/profile/MachineProfile.hpp"
#include "operations/Operation.hpp"
#include "presets/PresetTypes.hpp"
#include "ui/presets/PanelMaterial.hpp"
#include "ui/rmlui/RmlUiScreen.hpp"

#include <RmlUi/Core/DataModelHandle.h>
#include <RmlUi/Core/Types.h>

#include <vector>

class QWidget;

namespace Rml {
class Event;
}

namespace presetui {

struct MaterialImpactRow {
    String name;
    String effect;
    String color;
};

// The view model behind src/resources/rmlui/material/material-dialog.rml,
// ported from MaterialDialog.dc.html. Hosts PanelMaterial as an independent
// component.
class MaterialDialogScreen final : public RmlUiScreen {
    Q_OBJECT

public:
    explicit MaterialDialogScreen(MachineId machineId,
                                  MaterialId currentMaterialId,
                                  std::vector<Operation> existingOperations = {},
                                  QObject* parent = nullptr);

    QString documentPath() const override;
    QString modelName() const override;
    QString windowTitle() const override;
    QSize preferredSize() const override;
    void bindModel(Rml::DataModelConstructor& constructor) override;
    void documentLoaded(Rml::ElementDocument* document) override;

signals:
    void applied(MaterialId materialId, bool updateExistingOperations);

private:
    void rebuild();
    void refresh();
    void setUpdateOps(bool value);

    void evClearMaterial(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evApply(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evCancel(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);

    MachineId m_machineId = kInvalidMachineId;
    MaterialId m_currentMaterialId = kInvalidMaterialId;
    std::vector<Operation> m_operations;
    bool m_updateOps = false;

    PanelMaterial m_panelMaterial;

    // --- bound model fields ---
    String m_machineLine;
    String m_curLabel;
    String m_curSwatch;
    bool m_hasCurrent = false;
    bool m_showImpact = false;
    String m_opsCount;
    String m_updateHelp;
    Rml::Vector<MaterialImpactRow> m_impact;
    String m_footerNote;
    bool m_applyDisabled = true;
    String m_applyLabel;
};

} // namespace presetui

struct MaterialDialogResult {
    bool accepted = false;
    MaterialId materialId = kInvalidMaterialId;
    bool updateExistingOperations = false;
};

namespace MaterialDialog {

MaterialDialogResult pick(QWidget* parent,
                          MachineId machineId,
                          MaterialId currentMaterialId,
                          const std::vector<Operation>& existingOperations = {});

} // namespace MaterialDialog
