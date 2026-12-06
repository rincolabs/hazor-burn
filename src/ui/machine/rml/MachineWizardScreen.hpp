#pragma once

#include "controller/backends/grbl/GrblIdentifier.hpp"
#include "machine/discovery/MachineDiscovery.hpp"
#include "machine/profile/MachineProfile.hpp"
#include "machine/transport/DeviceDiscovery.hpp"
#include "ui/machine/rml/MachineFormModels.hpp"
#include "ui/rmlui/RmlUiScreen.hpp"

#include <RmlUi/Core/DataModelHandle.h>

#include <QHash>
#include <QString>
#include <optional>
#include <vector>

namespace machineui {

// One row of the wizard's step column.
struct StepRow {
    String n;
    String label;
    String sub;
    bool current = false;
    bool done = false;
    bool locked = false;
};

// One port the Connect step offers as a card: a recognized controller, or a
// port that answered with a reason the user can act on (busy, no permission).
struct DeviceRow {
    String title;
    String sub;
    String badge;
    String badgeCls;
    String detail;
    String detailCls;
    bool selected = false;
    bool locked = false;
    bool showDetail = false;
};

struct SummaryRow {
    String k;
    String v;
};

struct SummaryGroup {
    String title;
    String mr; // trailing gap, so the last group does not get one
    Rml::Vector<SummaryRow> rows;
};

struct PendingRow {
    String text;
};

} // namespace machineui

// The Add Machine wizard: Connect, Workspace, Laser, Name & Save.
//
// The view model behind src/resources/rmlui/machine/wizard.rml, ported from the
// design canvas' Wizard.dc.html -- four steps instead of the five the Qt
// wizard had, because discovery and identification are one act from the user's
// point of view: a port is probed and its controller identified without being
// asked to, and the manual connection is the fallback inside that same step.
//
// This object is the single source of truth for everything the four steps
// collect, which is what keeps navigating between them from losing what was
// already filled in: the panels' models live here for as long as the dialog
// does, and a step is a filter over them rather than a widget with state of its
// own.
class MachineWizardScreen final : public RmlUiScreen {
    Q_OBJECT

public:
    explicit MachineWizardScreen(QObject* parent = nullptr);
    ~MachineWizardScreen() override;

    // Re-runs the Connect step against an existing profile (the "swap the
    // controller" flow): the physical profile -- name, work area, laser, user
    // config -- is carried over untouched, and saving updates that same
    // profile id instead of creating a second one.
    void setReassociateProfile(const MachineProfile& profile);

    QString documentPath() const override;
    QString modelName() const override;
    QString windowTitle() const override;
    QSize preferredSize() const override;
    void bindModel(Rml::DataModelConstructor& constructor) override;
    void documentLoaded(Rml::ElementDocument* document) override;

signals:
    // The profile is persisted; the caller selects/reconnects it.
    void machineSaved(MachineId id);

private:
    // What a card stands for: everything a recognized controller told us, or
    // the reason a port could not be probed at all.
    struct Candidate {
        QString location;
        QString firmwareName;
        QString maker;
        QString build;
        int baudRate = 0;
        bool usable = true;      // false for a busy port or one we may not open
        bool laserEvidence = false;
        bool manual = false;     // identified from the manual connection panel
        FirmwareInfo firmware;
        ControllerSettingsSnapshot settings;
        GrblSettings rawSettings;
        DiscoveredPort port;
    };

    // --- discovery
    void onScanStarted();
    void onScanFinished();
    void onProbing(const QString& location);
    void rebuildCandidates();
    void onPortRejected(const QString& location, GrblIdentifyFailureReason reason, const QString& detail);
    const Candidate* selectedCandidate() const;

    // --- manual identification
    void startManualIdentify();
    void onIdentifySucceeded(GrblIdentifyResult result);
    void onIdentifyFailed(GrblIdentifyResult result);

    // --- model
    void resetForm(); // a blank machine: the panels' models and their wiring
    void rebuild();
    void refresh(); // rebuild() + push the whole model to the document
    void selectCandidate(int index);
    bool canContinue() const;
    bool finish();

    // --- event callbacks (data-event-click)
    void evRefresh(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evPick(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evToggleManual(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evIdentify(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evNextPort(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evNextBaud(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evPickPort(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evPickBaud(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evCloseCombos(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evToggleModelPicker(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evPickModel(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evGoStep(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evGoNext(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evGoBack(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evCancel(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evToggleFirmware(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evSetOrigin(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evRefreshFirmware(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);

    // --- state
    bool m_reassociate = false;
    MachineProfile m_profile; // seeded in reassociate mode, built on save
    int m_step = 1;
    int m_maxStep = 1;
    bool m_scanning = false;
    bool m_manualOpen = false;
    bool m_showFirmware = false;
    bool m_saved = false;
    bool m_saving = false;
    QString m_probingLocation;
    std::vector<Candidate> m_candidates;
    // A port that answered with something the user can act on (busy, no
    // permission), kept by location so a rescan does not forget what it said.
    QHash<QString, QString> m_rejections;
    // The controller the manual connection panel identified, which is not part
    // of any scan's results.
    std::optional<Candidate> m_manual;
    // The selection follows the device, not its row: the list is rebuilt on
    // every hotplug and a stored index would end up pointing at a neighbour.
    QString m_selectedLocation;
    int m_selected = -1;
    GrblIdentifier m_identifier;

    // --- bound model
    machineui::String m_headerTitle;
    machineui::String m_stepCounter;
    machineui::String m_name;
    machineui::String m_nameInputCls;
    machineui::String m_scanLabel;
    machineui::String m_manualPrompt;
    machineui::String m_manualButtonCls;
    machineui::String m_firmwareName;
    machineui::String m_savedName;
    machineui::String m_firmwareToggleLabel;
    machineui::String m_footerNote;
    machineui::String m_continueLabel;
    machineui::String m_cancelLabel;
    bool m_isStep1 = true;
    bool m_isStep2 = false;
    bool m_isStep3 = false;
    bool m_isStep4 = false;
    bool m_showEmpty = false;
    bool m_hasPending = false;
    bool m_continueDisabled = true;
    bool m_backDisabled = true;
    Rml::Vector<machineui::StepRow> m_steps;
    Rml::Vector<machineui::DeviceRow> m_devices;
    Rml::Vector<machineui::SummaryGroup> m_summary;
    Rml::Vector<machineui::PendingRow> m_pending;
    machineui::ModelPickerModel m_model;
    machineui::WorkspaceModel m_ws;
    machineui::LaserModel m_laser;
    machineui::ConnectionModel m_conn;
    machineui::FirmwareModel m_fw;
};
