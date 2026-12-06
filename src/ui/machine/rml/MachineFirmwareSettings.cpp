#include "ui/machine/rml/MachineFirmwareSettings.hpp"

#include "ui/rmlui/RmlUiTheme.hpp"

#include <RmlUi/Core/DataModelHandle.h>

#include <QRegularExpression>
#include <QString>
#include <QStringList>

namespace machineui {
namespace {

String text(const QString& value)
{
    return value.toUtf8().constData();
}

QString qstr(const String& value)
{
    return QString::fromUtf8(value.c_str());
}

// A real controller's own "$n=v" reply never strips trailing zeros --
// Float settings always print with 3 decimals ("80.000"), Int/Bool/Mask
// always as a bare integer ("10") -- see lasergrbl.nc's $100 vs $0. Stripping
// them (an earlier version of this function did, to mirror
// MachineFormModels.cpp's own display-only numberText()) made Hazor's
// export/round-trip of a Float setting disagree with the controller's own.
String formatSettingValue(GrblSettingType type, double value)
{
    const int decimals = type == GrblSettingType::Float ? 3 : 0;
    return text(QString::number(value, 'f', decimals));
}

bool validValue(GrblSettingType type, const String& value)
{
    const QString v = qstr(value).trimmed();
    switch (type) {
        case GrblSettingType::Bool:
            return v == QStringLiteral("0") || v == QStringLiteral("1");
        case GrblSettingType::Mask: {
            bool ok = false;
            const int n = v.toInt(&ok);
            return ok && n >= 0 && n <= 7;
        }
        case GrblSettingType::Int: {
            static const QRegularExpression re(QStringLiteral("^\\d+$"));
            return re.match(v).hasMatch();
        }
        case GrblSettingType::Float: {
            static const QRegularExpression re(QStringLiteral("^\\d+([.,]\\d+)?$"));
            return re.match(v).hasMatch();
        }
        case GrblSettingType::String: return true;
    }
    return false;
}

String invalidMessage(GrblSettingType type)
{
    switch (type) {
        case GrblSettingType::Bool: return "Must be 0 or 1.";
        case GrblSettingType::Mask: return "Must be 0-7.";
        case GrblSettingType::Int: return "Whole number only.";
        case GrblSettingType::Float: return "Number only, for example 500.000.";
        case GrblSettingType::String: return String();
    }
    return String();
}

String valueOr(const std::map<int, String>& values, int code, const String& fallback)
{
    const auto it = values.find(code);
    return it != values.end() ? it->second : fallback;
}

} // namespace

// --------------------------------------------------------------------- model

void FirmwareSettingsModel::loadFromProfile(const MachineProfile& profile)
{
    values.clear();
    eeprom.clear();
    backup.clear();
    status.clear();
    errors.clear();

    for (const GrblSettingDef& def : grblSettingsCatalog()) {
        String baseline;
        if (def.type == GrblSettingType::String) {
            const auto savedText = profile.firmwareTextValues.constFind(def.code);
            baseline = savedText != profile.firmwareTextValues.constEnd()
                ? text(savedText.value())
                : text(def.defaultValue);

            const auto savedBackupText = profile.firmwareTextBackup.constFind(def.code);
            if (savedBackupText != profile.firmwareTextBackup.constEnd())
                backup[def.code] = text(savedBackupText.value());
        } else {
            const auto savedValue = profile.firmwareValues.constFind(def.code);
            baseline = savedValue != profile.firmwareValues.constEnd()
                ? formatSettingValue(def.type, savedValue.value())
                : text(def.defaultValue);

            const auto savedBackup = profile.firmwareBackup.constFind(def.code);
            if (savedBackup != profile.firmwareBackup.constEnd())
                backup[def.code] = formatSettingValue(def.type, savedBackup.value());
        }
        eeprom[def.code] = baseline;
        values[def.code] = baseline;
    }
}

void FirmwareSettingsModel::applyReadResult(const QHash<int, double>& raw, const QHash<int, QString>& rawText)
{
    // `rawText` is the superset (every "$n=v" reply, numeric or not); `raw`
    // only has the ones that parsed as a number. Driving off `rawText`
    // means a String-typed code (never in `raw`, since it never parses)
    // still gets picked up here.
    for (auto it = rawText.constBegin(); it != rawText.constEnd(); ++it) {
        const GrblSettingDef* def = grblSettingByCode(it.key());
        if (!def)
            continue; // not a setting this tab shows -- nothing to update
        String formatted;
        if (def->type == GrblSettingType::String) {
            formatted = text(it.value());
        } else {
            const auto numIt = raw.constFind(it.key());
            if (numIt == raw.constEnd())
                continue; // didn't parse as a number -- leave the draft alone
            formatted = formatSettingValue(def->type, numIt.value());
        }
        eeprom[it.key()] = formatted;
        values[it.key()] = formatted;
        status.erase(it.key());
        errors.erase(it.key());
    }
    // The first real read this profile has ever gotten freezes the restore
    // target. A later read, or one that only covers some codes, never
    // touches it again -- see the header comment on `backup`.
    if (backup.empty() && !eeprom.empty())
        backup = eeprom;
}

void FirmwareSettingsModel::resolveWrite(int code, bool ok, const String& errorMessage)
{
    if (ok) {
        status[code] = FirmwareWriteState::Ok;
        eeprom[code] = valueOr(values, code, valueOr(eeprom, code, String()));
        errors.erase(code);
    } else {
        status[code] = FirmwareWriteState::Err;
        errors[code] = errorMessage;
    }
}

QHash<int, double> FirmwareSettingsModel::eepromHash() const
{
    QHash<int, double> result;
    for (const auto& [code, value] : eeprom) {
        if (const GrblSettingDef* def = grblSettingByCode(code); def && def->type == GrblSettingType::String)
            continue;
        bool ok = false;
        const double parsed = qstr(value).trimmed().replace(QLatin1Char(','), QLatin1Char('.')).toDouble(&ok);
        if (ok) result.insert(code, parsed);
    }
    return result;
}

QHash<int, double> FirmwareSettingsModel::backupHash() const
{
    QHash<int, double> result;
    for (const auto& [code, value] : backup) {
        if (const GrblSettingDef* def = grblSettingByCode(code); def && def->type == GrblSettingType::String)
            continue;
        bool ok = false;
        const double parsed = qstr(value).trimmed().replace(QLatin1Char(','), QLatin1Char('.')).toDouble(&ok);
        if (ok) result.insert(code, parsed);
    }
    return result;
}

QHash<int, QString> FirmwareSettingsModel::eepromTextHash() const
{
    QHash<int, QString> result;
    for (const auto& [code, value] : eeprom) {
        if (const GrblSettingDef* def = grblSettingByCode(code); def && def->type == GrblSettingType::String)
            result.insert(code, qstr(value));
    }
    return result;
}

QHash<int, QString> FirmwareSettingsModel::backupTextHash() const
{
    QHash<int, QString> result;
    for (const auto& [code, value] : backup) {
        if (const GrblSettingDef* def = grblSettingByCode(code); def && def->type == GrblSettingType::String)
            result.insert(code, qstr(value));
    }
    return result;
}

std::vector<int> FirmwareSettingsModel::modifiedCodes() const
{
    std::vector<int> codes;
    for (const GrblSettingDef& def : grblSettingsCatalog()) {
        if (valueOr(values, def.code, String()) != valueOr(eeprom, def.code, String()))
            codes.push_back(def.code);
    }
    return codes;
}

bool FirmwareSettingsModel::hasInvalid() const
{
    for (int code : modifiedCodes()) {
        const GrblSettingDef* def = grblSettingByCode(code);
        if (def && !validValue(def->type, valueOr(values, def->code, String())))
            return true;
    }
    return false;
}

void FirmwareSettingsModel::setValueText(int code, const String& newValue)
{
    if (valueOr(values, code, String()) == newValue)
        return;
    values[code] = newValue;
    status.erase(code);
    errors.erase(code);
    note.clear();
    if (onEdited) onEdited();
}

void FirmwareSettingsModel::setBoolValue(int code, bool checked)
{
    setValueText(code, checked ? "1" : "0");
}

void FirmwareSettingsModel::setGroup(const String& id)
{
    if (group == id) return;
    group = id;
    if (onEdited) onEdited();
}

void FirmwareSettingsModel::discard()
{
    values = eeprom;
    status.clear();
    errors.clear();
    confirming = false;
    note = "Changes discarded.";
    if (onEdited) onEdited();
}

void FirmwareSettingsModel::revert(int code)
{
    setValueText(code, valueOr(eeprom, code, String()));
}

void FirmwareSettingsModel::flipMaskBit(int code, int bitIndex)
{
    const int current = qstr(valueOr(values, code, "0")).trimmed().toInt();
    setValueText(code, text(QString::number(current ^ (1 << bitIndex))));
}

void FirmwareSettingsModel::setQuery(const String& v)
{
    if (query == v) return;
    query = v;
    if (onEdited) onEdited();
}

void FirmwareSettingsModel::setOnlyModified(bool v)
{
    if (onlyModified == v) return;
    onlyModified = v;
    if (onEdited) onEdited();
}

void FirmwareSettingsModel::rebuild()
{
    locked = writing || reading;
    readDisabled = locked || !canWriteLive;

    const std::vector<int> modified = modifiedCodes();
    const bool invalid = hasInvalid();

    chips.clear();
    {
        FirmwareChip all;
        all.id = "all";
        all.label = "All";
        all.selected = group == all.id;
        chips.push_back(all);
        for (GrblSettingGroup g : grblSettingGroups()) {
            FirmwareChip chip;
            chip.id = text(grblSettingGroupId(g));
            chip.label = text(grblSettingGroupName(g));
            chip.selected = group == chip.id;
            chips.push_back(chip);
        }
    }

    const QString q = qstr(query).trimmed().toLower();
    rows.clear();

    for (GrblSettingGroup g : grblSettingGroups()) {
        const String groupId = text(grblSettingGroupId(g));
        if (group != "all" && group != groupId)
            continue;

        Rml::Vector<FirmwareRow> groupRows;
        for (const GrblSettingDef& def : grblSettingsCatalog()) {
            if (def.group != g)
                continue;

            const String v = valueOr(values, def.code, text(def.defaultValue));
            const String baseline = valueOr(eeprom, def.code, text(def.defaultValue));
            const bool mod = v != baseline;
            const auto statusIt = status.find(def.code);
            const FirmwareWriteState st = statusIt != status.end() ? statusIt->second : FirmwareWriteState::None;

            if (onlyModified && !mod && st == FirmwareWriteState::None)
                continue;
            if (!q.isEmpty()) {
                const QString haystack =
                    (QStringLiteral("$%1 ").arg(def.code) + def.name + QLatin1Char(' ') + def.description)
                        .toLower();
                if (!haystack.contains(q))
                    continue;
            }

            FirmwareRow row;
            row.settingCode = def.code;
            row.code = text(QStringLiteral("$%1").arg(def.code));
            row.name = text(def.name);
            row.desc = text(def.description);
            row.unit = text(def.unit);
            row.value = v;
            row.isNum = def.type == GrblSettingType::Int || def.type == GrblSettingType::Float;
            row.isText = def.type == GrblSettingType::String;
            row.isBool = def.type == GrblSettingType::Bool;
            row.isMask = def.type == GrblSettingType::Mask;

            const int n = qstr(v).trimmed().toInt();
            row.on = v == String("1");
            row.boolText = row.on ? "On" : "Off";
            row.bitX = (n & 1) != 0;
            row.bitY = (n & 2) != 0;
            row.bitZ = (n & 4) != 0;

            const bool bad = !validValue(def.type, v);
            row.invalid = bad;
            const rmlui::Theme& theme = rmlui::theme();
            if (st == FirmwareWriteState::Err)
                row.bg = rmlui::hex(theme.errRowBg).toStdString();
            else if (mod || st == FirmwareWriteState::Ok)
                row.bg = rmlui::hex(theme.accentTintRow).toStdString();
            else
                row.bg = "transparent";
            row.codeColor = rmlui::hex(mod ? theme.info : theme.textDim).toStdString();
            row.canRevert = mod && !locked;

            if (st == FirmwareWriteState::Pending) {
                row.badge = "Writing\xE2\x80\xA6";
                row.badgeCls = "hz-badge info";
            } else if (st == FirmwareWriteState::Ok) {
                row.badge = "Written";
                row.badgeCls = "hz-badge ok";
            } else if (st == FirmwareWriteState::Err) {
                row.badge = "Failed";
                row.badgeCls = "hz-badge err";
            } else if (bad) {
                row.badge = "Invalid";
                row.badgeCls = "hz-badge err";
            } else if (mod) {
                row.badge = "Modified";
                row.badgeCls = "hz-badge info";
            }
            row.hasBadge = !row.badge.empty();

            row.showError = st == FirmwareWriteState::Err || bad;
            if (st == FirmwareWriteState::Err)
                row.error = valueOr(errors, def.code, String());
            else if (bad)
                row.error = invalidMessage(def.type);

            groupRows.push_back(row);
        }
        if (groupRows.empty())
            continue;

        FirmwareRow header;
        header.isHeader = true;
        header.title = text(grblSettingGroupName(g));
        header.count = text(QString::number(int(groupRows.size()))
            + (groupRows.size() == 1 ? QStringLiteral(" setting") : QStringLiteral(" settings")));
        rows.push_back(header);
        for (const FirmwareRow& row : groupRows)
            rows.push_back(row);
    }
    noResults = rows.empty() && !reading;

    const int changed = int(modified.size());
    changeCount = text(QString::number(changed) + (changed == 1 ? QStringLiteral(" change") : QStringLiteral(" changes")));
    {
        QStringList parts;
        for (int code : modified)
            parts << QStringLiteral("$%1=%2").arg(code).arg(qstr(valueOr(values, code, String())));
        confirmList = text(parts.join(QStringLiteral(", ")));
    }

    discardDisabled = modified.empty() || locked;
    writeDisabled = modified.empty() || invalid || locked || confirming || !canWriteLive;
    writeLabel = writing
        ? String("Writing\xE2\x80\xA6")
        : (changed > 0 ? text(QStringLiteral("Write %1 to EEPROM").arg(changed)) : String("Write to EEPROM"));

    if (!note.empty()) {
        footerNote = note;
    } else if (invalid) {
        footerNote = "Fix the invalid values before writing.";
    } else if (changed > 0) {
        footerNote = canWriteLive
            ? (changeCount + " not written yet.")
            : (liveBlockedReason.empty() ? String("Connect to this machine to write to EEPROM.")
                                         : liveBlockedReason);
    } else {
        footerNote = "In sync with the controller.";
    }
}

// ------------------------------------------------------------------- binding

void registerFirmwareSettingsTypes(Rml::DataModelConstructor& constructor)
{
    if (auto handle = constructor.RegisterStruct<FirmwareRow>()) {
        handle.RegisterMember("is_header", &FirmwareRow::isHeader);
        handle.RegisterMember("title", &FirmwareRow::title);
        handle.RegisterMember("count", &FirmwareRow::count);
        handle.RegisterMember("code", &FirmwareRow::code);
        handle.RegisterMember("name", &FirmwareRow::name);
        handle.RegisterMember("desc", &FirmwareRow::desc);
        handle.RegisterMember("unit", &FirmwareRow::unit);
        handle.RegisterMember("value", &FirmwareRow::value);
        handle.RegisterMember("is_num", &FirmwareRow::isNum);
        handle.RegisterMember("is_text", &FirmwareRow::isText);
        handle.RegisterMember("is_bool", &FirmwareRow::isBool);
        handle.RegisterMember("is_mask", &FirmwareRow::isMask);
        handle.RegisterMember("on", &FirmwareRow::on);
        handle.RegisterMember("bool_text", &FirmwareRow::boolText);
        handle.RegisterMember("bit_x", &FirmwareRow::bitX);
        handle.RegisterMember("bit_y", &FirmwareRow::bitY);
        handle.RegisterMember("bit_z", &FirmwareRow::bitZ);
        handle.RegisterMember("invalid", &FirmwareRow::invalid);
        handle.RegisterMember("bg", &FirmwareRow::bg);
        handle.RegisterMember("code_color", &FirmwareRow::codeColor);
        handle.RegisterMember("can_revert", &FirmwareRow::canRevert);
        handle.RegisterMember("has_badge", &FirmwareRow::hasBadge);
        handle.RegisterMember("badge", &FirmwareRow::badge);
        handle.RegisterMember("badge_cls", &FirmwareRow::badgeCls);
        handle.RegisterMember("show_error", &FirmwareRow::showError);
        handle.RegisterMember("error", &FirmwareRow::error);
    }
    constructor.RegisterArray<Rml::Vector<FirmwareRow>>();

    if (auto handle = constructor.RegisterStruct<FirmwareChip>()) {
        handle.RegisterMember("id", &FirmwareChip::id);
        handle.RegisterMember("label", &FirmwareChip::label);
        handle.RegisterMember("selected", &FirmwareChip::selected);
    }
    constructor.RegisterArray<Rml::Vector<FirmwareChip>>();

    if (auto handle = constructor.RegisterStruct<FirmwareSettingsModel>()) {
        handle.RegisterMember("query", &FirmwareSettingsModel::getQuery, &FirmwareSettingsModel::setQuery);
        handle.RegisterMember(
            "only_modified", &FirmwareSettingsModel::getOnlyModified, &FirmwareSettingsModel::setOnlyModified);
        handle.RegisterMember("confirming", &FirmwareSettingsModel::confirming);
        handle.RegisterMember("writing", &FirmwareSettingsModel::writing);
        handle.RegisterMember("reading", &FirmwareSettingsModel::reading);
        handle.RegisterMember("rows", &FirmwareSettingsModel::rows);
        handle.RegisterMember("chips", &FirmwareSettingsModel::chips);
        handle.RegisterMember("no_results", &FirmwareSettingsModel::noResults);
        handle.RegisterMember("locked", &FirmwareSettingsModel::locked);
        handle.RegisterMember("read_disabled", &FirmwareSettingsModel::readDisabled);
        handle.RegisterMember("connect_disabled", &FirmwareSettingsModel::connectDisabled);
        handle.RegisterMember("connect_label", &FirmwareSettingsModel::connectLabel);
        handle.RegisterMember("footer_note", &FirmwareSettingsModel::footerNote);
        handle.RegisterMember("discard_disabled", &FirmwareSettingsModel::discardDisabled);
        handle.RegisterMember("write_disabled", &FirmwareSettingsModel::writeDisabled);
        handle.RegisterMember("write_label", &FirmwareSettingsModel::writeLabel);
        handle.RegisterMember("change_count", &FirmwareSettingsModel::changeCount);
        handle.RegisterMember("confirm_list", &FirmwareSettingsModel::confirmList);
    }
}

} // namespace machineui
