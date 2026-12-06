#pragma once

#include <QString>
#include <QVector>

// The GRBL `$n` settings table the Edit Machine dialog's Firmware tab lets a
// user browse and change (ported from the design canvas' GrblSettings.dc.html
// catalog()). GrblSettings.hpp stays the small, curated set phase 1's own
// code actually reasons about ($30/$31/$32, $130/$131, ...); this is the
// bigger, display-and-edit-only table a human reads off the controller's own
// documentation, so the two are deliberately separate and neither is derived
// from the other.
enum class GrblSettingType { Int, Float, Bool, Mask, String };

// Display/filter grouping only -- matches the Firmware tab's filter chips,
// in the order they are shown.
enum class GrblSettingGroup { Laser, Motion, Travel, Homing, Stepper, Report, Network };

struct GrblSettingDef {
    int code = 0; // the `n` in `$n` -- NOT an array index, never assume contiguous
    GrblSettingGroup group = GrblSettingGroup::Motion;
    QString name;
    GrblSettingType type = GrblSettingType::Float;
    QString unit; // empty for a bare count/flag
    // The controller's own factory value, as text -- shown before anything
    // has ever been read from a real machine (feat-discovery-machine.md's
    // "offline copy" for this tab: there is always something to show).
    QString defaultValue;
    QString description;
};

// Every group, in filter-chip order.
const QVector<GrblSettingGroup>& grblSettingGroups();
QString grblSettingGroupId(GrblSettingGroup group);   // "laser", "motion", ...
QString grblSettingGroupName(GrblSettingGroup group); // "Laser", "Motion", ...

// Every `$n` the Firmware tab knows about, in catalog (display) order.
const QVector<GrblSettingDef>& grblSettingsCatalog();
// nullptr if `code` is not in the catalog.
const GrblSettingDef* grblSettingByCode(int code);
