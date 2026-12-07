#pragma once

#include "machine/controller/IDeviceSession.hpp"
#include "machine/profile/MachineProfile.hpp"
#include "ui/rmlui/RmlUiScreen.hpp"

#include <RmlUi/Core/DataModelHandle.h>

#include <vector>

class MachineController;

namespace Rml {
class Event;
}

namespace machineui {

using Rml::String;

// One row of the registered-profiles list.
struct ManageMachineRow {
    String name;
    String detail;
    String badge;
    String badgeCls;
    bool isActive = false;
    bool isVirtual = false;
    bool uncalibrated = false;
    String toggleLabel; // "Connect" / "Disconnect" -- only shown when isActive
};

} // namespace machineui

// Manage Machines: the registered-profiles list the MachinePanel's "Manage
// Machines" action opens. The view model behind
// src/resources/rmlui/machine/manage.rml. Add and Reassociate open the wizard
// (MachineWizardScreen), Edit opens the Edit Machine screen
// (MachineEditScreen) -- two screens over the same panels, never a second
// registration form; Connect/Disconnect/Set Active drive the SAME
// MachineController the MachinePanel already uses, through signals
// MainWindow wires exactly like MachinePanel's own.
class ManageMachinesScreen final : public RmlUiScreen {
    Q_OBJECT

public:
    // `controller` is handed straight to MachineEditScreen so its Firmware
    // tab can write to whichever machine is actually live right now;
    // nullptr is fine, it just leaves "Write to EEPROM" unavailable.
    explicit ManageMachinesScreen(MachineController* controller, QObject* parent = nullptr);

    QString documentPath() const override;
    QString modelName() const override;
    QString windowTitle() const override;
    QSize preferredSize() const override;
    void bindModel(Rml::DataModelConstructor& constructor) override;
    void documentLoaded(Rml::ElementDocument* document) override;

    // Called by MainWindow before/while shown, mirroring MachinePanel's own
    // setProfiles()/setConnectionState() -- there is exactly one live
    // MachineController connection at a time, so only the active profile's
    // row ever shows a real connection state.
    void setActiveMachine(MachineId id, ConnectionState state);

signals:
    void machineSelected(MachineId id);   // "Set Active"
    // An existing profile was saved from Edit/Reassociate. The active
    // controller/canvas must refresh even though the selected id did not change.
    void machineUpdated(MachineId id);
    void connectRequested();
    void disconnectRequested();

private:
    void refresh();
    void rebuild();
    void openAdd();
    void openEdit(MachineId id);
    void openCalibrate(MachineId id);
    void openReassociate(MachineId id);
    void removeMachine(MachineId id);

    void evAdd(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evToggleConnection(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evSetActive(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evEdit(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evCalibrate(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evReassociate(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evRemove(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evClose(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);

    MachineController* m_controller = nullptr;
    MachineId m_activeId = kInvalidMachineId;
    ConnectionState m_activeState = ConnectionState::Disconnected;

    // --- bound model (derived; rebuilt by rebuild())
    Rml::Vector<machineui::ManageMachineRow> m_rows;
    std::vector<MachineId> m_rowIds; // parallel to m_rows -- what evSetActive/evEdit/evReassociate/evRemove read
    machineui::String m_machineCount;
};
