#pragma once

#include "controller/backends/grbl/GrblIdentifier.hpp"
#include "controller/backends/grbl/GrblSettings.hpp"
#include "machine/controller/IDeviceSession.hpp"
#include "machine/profile/MachineProfile.hpp"
#include "ui/machine/rml/MachineFirmwareSettings.hpp"
#include "ui/machine/rml/MachineFormModels.hpp"
#include "ui/rmlui/RmlUiScreen.hpp"

#include <RmlUi/Core/DataModelHandle.h>

#include <QHash>
#include <QString>
#include <QTimer>

#include <vector>

class MachineController;

namespace machineui {

// One of the Edit dialog's five tabs. `dot` is the attention marker: a section
// that has something the user should look at (laser mode off, a connection
// that failed).
struct TabRow {
    String label;
    bool current = false;
    bool dot = false;
    String dotCls;
};

} // namespace machineui

// Edit Machine: General, Workspace, Laser, Connection, Firmware.
//
// The view model behind src/resources/rmlui/machine/edit.rml, ported from the
// design canvas' EditDialog.dc.html. It shares every panel with the wizard
// (same partials, same models) and differs in exactly the way the two tasks
// differ: setting a machine up is a sequence, changing one is direct access to
// the section you came for. So there are tabs instead of steps, no gating
// between them, and the only thing this screen tracks of its own is whether the
// editable state still matches what was saved.
class MachineEditScreen final : public RmlUiScreen {
    Q_OBJECT

public:
    // `controller` is the app's one live MachineController (MainWindow owns
    // it, outliving this screen); nullptr in a context with no live machine
    // at all. Needed only by the Firmware tab's "Write to EEPROM", which can
    // send `$n=v` for real exactly when `controller` is connected and Ready
    // for THIS profile -- see canWriteFirmwareLive().
    explicit MachineEditScreen(
        const MachineProfile& profile, MachineController* controller = nullptr, QObject* parent = nullptr);
    ~MachineEditScreen() override;

    QString documentPath() const override;
    QString modelName() const override;
    QString windowTitle() const override;
    QSize preferredSize() const override;
    void bindModel(Rml::DataModelConstructor& constructor) override;
    void documentLoaded(Rml::ElementDocument* document) override;

signals:
    void machineSaved(MachineId id);
    // The Firmware tab's own Connect/Disconnect button asking the app to do
    // it: MachineEditScreen never drives MachineController's connection
    // itself, so the resync every other "Connect"/"Set Active" action
    // already does (MachinePanel, the bottom panel, this dialog's own rows)
    // stays in one place. ManageMachinesScreen forwards these to the SAME
    // machineSelected/connectRequested/disconnectRequested signals its own
    // per-row buttons already use.
    void requestSetActive(MachineId id);
    void requestConnect();
    void requestDisconnect();

private:
    void loadFromProfile();
    void rebuild();
    void refresh();
    bool isDirty() const;
    void save();

    void startIdentify();
    void onIdentifySucceeded(GrblIdentifyResult result);
    void onIdentifyFailed(GrblIdentifyResult result);

    // Whether MachineController currently holds a Ready session for THIS
    // profile with no job in flight -- the one condition under which the
    // Firmware tab's Read/Write may actually talk to the controller.
    bool canWriteFirmwareLive() const;
    void persistFirmwareSnapshot();
    void beginFirmwareWrite();
    void sendNextFirmwareWrite();
    void resolveFirmwarePending(bool ok, const QString& message);
    // Reads `$$` off the live session -- the ONLY way this tab reads now
    // that Read/Write both require canWriteFirmwareLive(), so there is no
    // second, temporary-connection path competing for the same port.
    void startFirmwareReadLive();
    void finishFirmwareReadLive(bool ok);
    void onFirmwareReadTimeout();
    void onFirmwareConsoleMessage(DeviceConsoleMessageKind kind, QString message);
    void onFirmwareWriteTimeout();
    void importFirmwareFile();
    void exportFirmwareFile();
    // 0 if `index` is out of range -- every Firmware row event callback below
    // resolves `it_index` through this before touching the model, so a
    // stale index from a row the last rebuild() already dropped is a no-op
    // instead of undefined behaviour.
    int fwRowCodeAt(int index) const;

    void evSelectTab(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evSave(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evCancel(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evIdentify(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evNextPort(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evNextBaud(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evPickPort(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evPickBaud(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evCloseCombos(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evSetOrigin(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evRefreshFirmware(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evToggleModelPicker(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evPickModel(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);

    void evFwSetValue(Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList& arguments);
    void evFwToggleBool(Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList& arguments);
    void evFwFlipBitX(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evFwFlipBitY(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evFwFlipBitZ(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evFwRevert(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evFwSetGroup(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evFwDiscard(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evFwAskWrite(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evFwCancelWrite(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evFwDoWrite(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evFwImport(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evFwExport(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evFwToggleConnect(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);

    MachineProfile m_profile;
    GrblSettings m_firmwareSettings; // the `$n` values the last handshake read
    GrblIdentifier m_identifier;
    MachineController* m_controller = nullptr;
    int m_tab = 0;
    machineui::MachineFormValues m_savedValues;

    // --- Firmware tab's write queue (see beginFirmwareWrite())
    std::vector<int> m_fwWriteQueue;
    int m_fwPendingCode = -1;
    QTimer m_fwWriteTimeoutTimer;

    // --- Firmware tab's live `$$` read (see startFirmwareReadLive())
    bool m_fwReadingLive = false;
    QHash<int, double> m_fwReadBuffer;
    QHash<int, QString> m_fwReadTextBuffer; // same reply lines' original text -- see GrblSettings::rawText
    QTimer m_fwReadTimeoutTimer;

    // --- bound model
    machineui::String m_title;
    machineui::String m_subtitle;
    machineui::String m_connBadge;
    machineui::String m_connBadgeCls;
    machineui::String m_name;
    machineui::String m_nameInputCls;
    machineui::String m_footerNote;
    machineui::String m_cancelLabel;
    bool m_isGeneral = true;
    bool m_isWorkspace = false;
    bool m_isLaser = false;
    bool m_isConnection = false;
    bool m_isFirmware = false;
    bool m_saveDisabled = true;
    Rml::Vector<machineui::TabRow> m_tabs;
    machineui::ModelPickerModel m_model;
    machineui::WorkspaceModel m_ws;
    machineui::LaserModel m_laser;
    machineui::ConnectionModel m_conn;
    machineui::FirmwareSettingsModel m_fwSettings;
};
