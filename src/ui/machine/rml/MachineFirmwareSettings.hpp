#pragma once

#include "controller/backends/grbl/GrblSettingsCatalog.hpp"
#include "machine/profile/MachineProfile.hpp"

#include <RmlUi/Core/Types.h>

#include <functional>
#include <map>

namespace Rml {
class DataModelConstructor;
}

// The view model behind src/resources/rmlui/machine/panel-firmware-settings.rml
// -- the Edit dialog's Firmware tab, ported from the design canvas'
// GrblSettings.dc.html (everything from its search bar down; the dialog
// supplies its own header). Edit-dialog-only, unlike the other machine
// panels: the wizard's own Name & Save step keeps the small read-only
// machineui::FirmwareModel/panel-firmware.rml it already had, because it
// wants a summary, not an editor.
//
// Three snapshots, all keyed by the `$n` number:
//   values  -- the draft text every row shows/edits. In-memory only: closing
//              the dialog without writing drops it, same as every other tab.
//   eeprom  -- the last snapshot actually confirmed by the controller (a
//              real `$$` read or a real `ok` to a write). THIS is persisted
//              on MachineProfile::firmwareValues -- the "offline copy" the
//              tab shows even with nothing connected.
//   backup  -- `eeprom` the FIRST time this profile ever got one, frozen
//              from then on. Persisted on MachineProfile::firmwareBackup for
//              a future "restore to default" to read; this screen does not
//              add that button itself.
// MachineEditScreen owns the actual read/write I/O (GrblIdentifier,
// MachineController); this struct only tracks what the tab shows and asks
// for, through onEdited below -- the same split WorkspaceModel/LaserModel/
// ConnectionModel use for their own onEdited.
namespace machineui {

using Rml::String;

enum class FirmwareWriteState { None, Pending, Ok, Err };

// One row of the Firmware tab's list -- either a group header or one `$n`.
// Flattened into FirmwareSettingsModel::rows rather than nested groups of
// rows: RmlUi's data-for diffs one level of array cleanly (see corners/ports/
// bauds elsewhere in this directory), and a second nested level has no
// precedent here to lean on.
//
// Plain data, read-only from the markup's side, same as TabRow/OriginHandle/
// ComboOption elsewhere in this directory: every edit (typing a value,
// flipping a toggle or a mask bit, reverting) is a click/change EVENT the
// Screen handles by `it_index`, not a two-way getter/setter on the row
// itself. RmlUi's own `data-value`/`data-checked` controllers DO support
// binding straight to an array element (confirmed against RmlUi's own
// DataVariable/ArrayDefinition source: Child() returns a pointer into the
// live container, not a copy) -- the reason this screen avoids it anyway is
// what the setter would have to do with that pointer: every edit here has to
// recompute the whole row list (filters, badges, the write button), and that
// rebuild() clears and repopulates `rows` SYNCHRONOUSLY, from inside the
// setter call the two-way binding is still executing on the object `rows`
// just destroyed. Routing the write through a named Screen callback instead
// means the index is read out as a plain int (and the typed/checked value
// off the Change event's own "value"/"data-binding-override-value"
// parameter -- see DataControllerValue::ProcessEvent) BEFORE rebuild() ever
// runs, so nothing is still "inside" the old row when it goes away.
struct FirmwareRow {
    bool isHeader = false;
    // --- header fields
    String title;
    String count;
    // --- value fields
    int settingCode = 0; // the `n` in `$n` -- C++-side only, not bound
    String code;          // "$110"
    String name;
    String desc;
    String unit;
    String value; // display text for a num row; "= N" suffix for a mask row
    bool isNum = false;
    bool isText = false;
    bool isBool = false;
    bool isMask = false;
    bool on = false; // bool row's checked state
    String boolText;
    bool bitX = false;
    bool bitY = false;
    bool bitZ = false;
    bool invalid = false; // adds/removes "invalid" on the num row's <input>
    String bg;
    String codeColor;
    bool canRevert = false;
    bool hasBadge = false;
    String badge;
    String badgeCls;
    bool showError = false;
    String error;
};

struct FirmwareChip {
    String id; // "all", "laser", ...
    String label;
    bool selected = false;
};

struct FirmwareSettingsModel {
    // --- raw state
    std::map<int, String> values; // draft, always seeded for every catalog code
    std::map<int, String> eeprom; // last confirmed snapshot
    std::map<int, String> backup; // initial backup, frozen after first capture
    std::map<int, FirmwareWriteState> status;
    std::map<int, String> errors;

    String query;
    String group = "all";
    bool onlyModified = false;
    bool confirming = false;
    bool writing = false;
    bool reading = false;
    String note;

    // Set by the screen each rebuild(): whether a live, Ready session for
    // THIS profile is available to actually send `$n=v` -- Read shares this
    // gate with Write, not just `locked`, since reading this tab's way
    // (`$$` over the live session) needs exactly the same session Write
    // does; the Connection tab's own Identify is a separate, temporary
    // connection and unaffected by any of this.
    bool canWriteLive = false;
    String liveBlockedReason;
    // The Connect/Disconnect button next to "Read from controller": whether
    // there is a MachineController to ask at all, and what the button
    // should currently say (Connect / Disconnect).
    bool connectDisabled = true;
    String connectLabel;

    // --- derived (rebuild())
    Rml::Vector<FirmwareRow> rows;
    Rml::Vector<FirmwareChip> chips;
    bool noResults = false;
    bool locked = false;
    bool readDisabled = true;
    String footerNote;
    bool discardDisabled = true;
    bool writeDisabled = true;
    String writeLabel;
    String changeCount;
    String confirmList;

    // Rebuild/re-render -- every tab's model uses this same hook. Actually
    // writing to the controller is MachineEditScreen's own job (it is the
    // one holding the live session), driven by its "fw_do_write" callback
    // rather than a second hook here.
    std::function<void()> onEdited;

    void rebuild();

    // Seeds every catalog code's `values`/`eeprom`/`backup` from the
    // profile's persisted snapshots (falling back to the catalog's own
    // factory default for a code that was never read), so the tab always
    // shows something even before any real handshake this session.
    void loadFromProfile(const MachineProfile& profile);

    // A real `$$` read landed (`raw`/`rawText`, keyed by `$n`). Replaces
    // `eeprom` AND `values` for every code it covers -- a fresh hardware
    // read outranks whatever was being typed -- and leaves codes it does not
    // cover alone. A String-typed code (GrblSettingsCatalog.hpp) reads its
    // value from `rawText`, since `raw`'s double is just 0 for those (an
    // SSID, a password, ...); it is left alone if `rawText` has nothing for
    // it either. Captures `backup` from the result the first time this
    // model has ever had one.
    void applyReadResult(const QHash<int, double>& raw, const QHash<int, QString>& rawText);

    // One write resolved: `ok` promotes the draft into `eeprom`; a failure
    // leaves `eeprom` alone (so the row still reads Modified) and records
    // why.
    void resolveWrite(int code, bool ok, const String& errorMessage);

    // For MachineEditScreen to persist back onto MachineProfile.
    QHash<int, double> eepromHash() const;
    QHash<int, double> backupHash() const;
    QHash<int, QString> eepromTextHash() const;
    QHash<int, QString> backupTextHash() const;

    // The codes currently drafted differently from `eeprom`, in catalog
    // order -- what "Write"/"Discard" act on.
    std::vector<int> modifiedCodes() const;
    bool hasInvalid() const;

    // Mutators the Screen calls from its `it_index`-addressed event
    // callbacks (see FirmwareRow's comment for why). Each one calls
    // onEdited() itself, like Workspace/Laser/Connection's own setters.
    void setValueText(int code, const String& text);
    void setBoolValue(int code, bool checked);
    void setGroup(const String& id);
    void discard();
    void revert(int code);
    void flipMaskBit(int code, int bitIndex);

    // --- bindings
    String getQuery() { return query; }
    void setQuery(const String& v);
    bool getOnlyModified() { return onlyModified; }
    void setOnlyModified(bool v);
};

void registerFirmwareSettingsTypes(Rml::DataModelConstructor& constructor);

} // namespace machineui
