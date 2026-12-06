#pragma once

#include "controller/backends/grbl/GrblSettings.hpp"
#include "machine/profile/MachineProfile.hpp"
#include "presets/PresetTypes.hpp"

#include <RmlUi/Core/Types.h>

#include <functional>
#include <vector>

namespace Rml {
class DataModelConstructor;
}

// The view models behind the shared machine panels -- the C++ side of
// src/resources/rmlui/machine/panel-*.rml, which the Add Machine wizard and the
// Edit Machine dialog both include.
//
// Shape follows the design canvas' ViewModel contract
// (tmp/hazor-burn-ui/rmlui/viewmodel-contract.md): the markup reads variables
// and calls callbacks, nothing else. Every value a panel displays -- including
// badge text, help lines and the origin preview's geometry -- is computed here
// by rebuild() and only read by the document, so there is no second place where
// a rule about what the user sees could live.
//
// Editable fields are strings because that is what a text field binds to
// two-way, and they are reached through getters/setters so an edit can carry
// its consequences (typing a width un-confirms the measurement) instead of the
// screen having to poll for changes.
namespace machineui {

using Rml::String;

// ---------------------------------------------------------------- shared rows

// One `$n` the Firmware panel lists: label, the setting number, the value as
// the controller stated it.
struct ParamRow {
    String k;
    String c;
    String v;
};

// ------------------------------------------------------------- origin preview

// One of the four corner handles in the Workspace panel's origin picker. The
// preview is absolutely positioned, so each handle's place is computed as a
// style string rather than expressed in RCSS.
struct OriginHandle {
    String id; // "tl" | "tr" | "bl" | "br"
    String left;
    String top;
    bool selected = false;
};

// ------------------------------------------------------------------ workspace

struct WorkspaceModel {
    // --- editable
    String w = "300";
    String h = "300";
    bool confirmed = false;
    bool invX = false;
    bool invY = false;
    bool swap = false;
    // Picked by clicking a handle, not by a two-way binding.
    String origin = "bl";
    // Whether w/h are still what the controller reported ($130/$131). An edit
    // clears it: a number the user typed is a measurement, not a reading.
    bool fromFirmware = false;

    // --- derived (rebuild())
    String srcBadge;
    String srcBadgeCls;
    String srcHelp;
    String originLabel;
    String wLabel;
    String hLabel;
    // the bed rectangle and its two dimension labels
    String boxLeft, boxTop, boxWidth, boxHeight, wLabelTop, hLabelLeft, hLabelTop;
    // the device's +X axis stub and its caption. Both stubs carry all four
    // measurements because either axis can come out horizontal or vertical
    // once Swap X/Y is on.
    String axLeft, axTop, axWidth, axHeight, axTextLeft, axTextTop, axText;
    // the device's +Y axis stub and its caption
    String ayLeft, ayTop, ayWidth, ayHeight, ayTextLeft, ayTextTop, ayText;
    Rml::Vector<OriginHandle> corners;

    // Not bound, and not edited here: the margin an existing profile carries,
    // so the previewed home point is the same point the canvas marker draws.
    UserMachineConfig user;

    // Called after any edit, so the screen can rebuild everything that depends
    // on these values (its footer, its summary, whether Continue is allowed).
    std::function<void()> onEdited;

    void rebuild();

    // Pre-fills from $130/$131 as an unconfirmed reading.
    void loadFromSettings(const ControllerSettingsSnapshot& settings);
    void loadFromHardware(const MachineHardware& hardware);
    void applyToProfile(MachineProfile& profile) const;

    double widthMm() const;
    double heightMm() const;
    machine::OriginCorner originCorner() const;

    // --- bindings
    String getW() { return w; }
    void setW(const String& value);
    String getH() { return h; }
    void setH(const String& value);
    bool getConfirmed() { return confirmed; }
    void setConfirmed(bool value);
    bool getInvX() { return invX; }
    void setInvX(bool value);
    bool getInvY() { return invY; }
    void setInvY(bool value);
    bool getSwap() { return swap; }
    void setSwap(bool value);
};

// ---------------------------------------------------------------------- laser

struct LaserModel {
    // --- editable
    String max;
    String min = "0";
    bool mode = false;

    // A detected value is a reading the controller gave us ($30/$31/$32); a
    // value that was not reported becomes an editable field instead.
    bool maxDetected = false;
    bool minDetected = false;
    bool modeDetected = false;

    // --- derived (rebuild())
    bool modeOff = true;
    bool maxManual = true;
    bool minManual = true;
    bool modeManual = true;
    // Full class strings rather than flags: the markup carries no logic, so a
    // variant is chosen here and read as the element's class.
    String maxInputCls;
    String maxBadge, maxBadgeCls;
    String minBadge, minBadgeCls;
    String modeBadge, modeBadgeCls;
    String modeText;
    String modeReadCls;

    std::function<void()> onEdited;

    void rebuild();

    void loadFromSettings(const ControllerSettingsSnapshot& settings);
    void applyToProfile(MachineProfile& profile) const;

    double maxPower() const;

    // --- bindings
    String getMax() { return max; }
    void setMax(const String& value);
    String getMin() { return min; }
    void setMin(const String& value);
    bool getMode() { return mode; }
    void setMode(bool value);
};

// ----------------------------------------------------------------- connection

// Where a manual identification attempt stands. Mirrors the prototype's
// conn.state: idle | busy | ok | fail.
enum class ConnState { Idle, Busy, Ok, Fail };

struct ComboOption {
    String value;
    String label;
    bool selected = false;
    bool disabled = false;
};

struct ConnectionModel {
    // --- editable
    String port;
    String baud = "115200";
    String dialect = "auto";

    // --- dropdown popup state
    bool portOpen = false;
    bool baudOpen = false;
    bool anyOpen = false;

    // --- set by the screen as an attempt progresses
    ConnState state = ConnState::Idle;
    String firmware;
    String buildInfo;
    String failureText;

    // --- derived (rebuild())
    String heading;
    String title;
    String details;
    String badge;
    String badgeCls;
    String identifyLabel;
    bool busy = false;
    Rml::Vector<ComboOption> ports;
    Rml::Vector<ComboOption> bauds;

    std::function<void()> onEdited;

    void rebuild();

    void loadFromProfile(const MachineProfile& profile);
    void applyToProfile(MachineProfile& profile) const;

    int baudRate() const;
    // The dialect id a profile stores ("grbl-1.1"); empty while "auto".
    String dialectId() const;

    // --- bindings
    String getPort() { return port; }
    void setPort(const String& value);
    String getBaud() { return baud; }
    void setBaud(const String& value);
    String getDialect() { return dialect; }
    void setDialect(const String& value);
};

// --------------------------------------------------------------- model picker

// Which catalogued MachineModel (e.g. "Two Trees TS2-10" -- MachineModelStore,
// built-in rows from the LaserGRBL import) this profile points at. A list
// picker rather than a `<select>` with data-for options, for the same reason
// Port/Baud are (panel-connection.rml): this app has not exercised a
// data-driven <select> yet, and the combo-popup div list IS exercised, at
// runtime, by those two fields already.
struct ModelPickerModel {
    // --- editable
    MachineModelId selectedId = kInvalidMachineModelId;
    bool open = false;

    // --- derived (rebuild())
    String label; // selected model's name (+ watts), or a prompt to pick one
    String fieldCls; // "hz-combo-field", plus "invalid" while none is picked
    Rml::Vector<ComboOption> options; // value = model id as decimal text

    // `models` is the store's current list (built-ins + user), passed in
    // rather than read from a singleton here so this struct stays a plain
    // view model, like every other one in this file.
    void rebuild(const std::vector<MachineModel>& models);
    void loadFromProfile(const MachineProfile& profile, const std::vector<MachineModel>& models);
    void applyToProfile(MachineProfile& profile) const;
};

// ------------------------------------------------------------------- firmware

struct FirmwareModel {
    bool canRefresh = false;
    bool busy = false;
    bool hasValues = false;
    String refreshLabel;
    Rml::Vector<ParamRow> motion;
    Rml::Vector<ParamRow> travel;

    void rebuild(const GrblSettings& settings);
};

// --------------------------------------------------------------------- values

// The editable state of every panel, flattened and comparable: what "there are
// unsaved changes" means in the Edit dialog.
struct MachineFormValues {
    String name;
    MachineModelId modelId = kInvalidMachineModelId;
    String w, h, origin;
    bool confirmed = false, invX = false, invY = false, swap = false;
    String max, min;
    bool mode = false;
    String port, baud, dialect;

    bool operator==(const MachineFormValues& other) const = default;
};

MachineFormValues captureValues(const String& name, const ModelPickerModel& model,
                                const WorkspaceModel& ws, const LaserModel& laser,
                                const ConnectionModel& conn);

// Registers every struct and array type the panels' markup walks into. Types
// belong to the context, so each screen calls this once while its model is
// being built.
void registerFormTypes(Rml::DataModelConstructor& constructor);

} // namespace machineui
