#include "GrblSettingsCatalog.hpp"

#include <QHash>

namespace {

GrblSettingDef def(int code, GrblSettingGroup group, const char* name, GrblSettingType type, const char* unit,
                   const char* defaultValue, const char* description)
{
    GrblSettingDef d;
    d.code = code;
    d.group = group;
    d.name = QString::fromUtf8(name);
    d.type = type;
    d.unit = QString::fromUtf8(unit);
    d.defaultValue = QString::fromUtf8(defaultValue);
    d.description = QString::fromUtf8(description);
    return d;
}

// Ported verbatim from the design canvas' GrblSettings.dc.html catalog() --
// same codes, groups, defaults and descriptions, so the screen the user
// reviewed is the screen that shipped.
QVector<GrblSettingDef> buildCatalog()
{
    using G = GrblSettingGroup;
    using T = GrblSettingType;
    return {
        def(30, G::Laser, "Max spindle / laser power", T::Int, "S", "1000", "S value that means 100% power."),
        def(31, G::Laser, "Min spindle / laser power", T::Int, "S", "0", "S value used as 0% power."),
        def(32, G::Laser, "Laser mode", T::Bool, "", "0",
            "Keeps moving while power changes. Required for engraving."),
        def(100, G::Motion, "X steps per mm", T::Float, "st/mm", "80.000", "Motor steps for 1 mm on X."),
        def(101, G::Motion, "Y steps per mm", T::Float, "st/mm", "80.000", "Motor steps for 1 mm on Y."),
        def(102, G::Motion, "Z steps per mm", T::Float, "st/mm", "80.000", "Motor steps for 1 mm on Z."),
        def(110, G::Motion, "X max rate", T::Float, "mm/min", "6000.000", "Fastest X speed."),
        def(111, G::Motion, "Y max rate", T::Float, "mm/min", "6000.000", "Fastest Y speed."),
        def(112, G::Motion, "Z max rate", T::Float, "mm/min", "500.000", "Fastest Z speed."),
        def(120, G::Motion, "X acceleration", T::Float, "mm/s\xC2\xB2", "500.000", "How fast X reaches speed."),
        def(121, G::Motion, "Y acceleration", T::Float, "mm/s\xC2\xB2", "500.000", "How fast Y reaches speed."),
        def(122, G::Motion, "Z acceleration", T::Float, "mm/s\xC2\xB2", "10.000", "How fast Z reaches speed."),
        def(130, G::Travel, "X max travel", T::Float, "mm", "400.000",
            "Usable length of X. Used by soft limits."),
        def(131, G::Travel, "Y max travel", T::Float, "mm", "400.000",
            "Usable length of Y. Used by soft limits."),
        def(132, G::Travel, "Z max travel", T::Float, "mm", "200.000",
            "Usable length of Z. Used by soft limits."),
        def(20, G::Travel, "Soft limits", T::Bool, "", "0", "Rejects moves outside max travel. Needs homing."),
        def(21, G::Travel, "Hard limits", T::Bool, "", "0", "Stops on a limit switch trigger."),
        def(5, G::Travel, "Invert limit pins", T::Bool, "", "0", "For normally-closed limit switches."),
        def(22, G::Homing, "Homing cycle", T::Bool, "", "0", "Enables $H. Needs limit switches."),
        def(23, G::Homing, "Homing direction invert", T::Mask, "", "0",
            "Axes that home toward the negative side."),
        def(24, G::Homing, "Homing feed", T::Float, "mm/min", "25.000", "Slow speed to locate the switch."),
        def(25, G::Homing, "Homing seek", T::Float, "mm/min", "500.000", "Fast speed to find the switch."),
        def(26, G::Homing, "Homing debounce", T::Int, "ms", "250", "Wait before reading the switch again."),
        def(27, G::Homing, "Homing pull-off", T::Float, "mm", "1.000", "Backs off the switch after homing."),
        def(0, G::Stepper, "Step pulse time", T::Int, "\xC2\xB5s", "10", "Length of each step pulse."),
        def(1, G::Stepper, "Step idle delay", T::Int, "ms", "25",
            "Hold time before motors are released. 255 keeps them on."),
        def(2, G::Stepper, "Step pulse invert", T::Mask, "", "0", "Inverts the step signal per axis."),
        def(3, G::Stepper, "Direction invert", T::Mask, "", "0", "Reverses motor direction per axis."),
        def(4, G::Stepper, "Invert step enable", T::Bool, "", "0", "For drivers with active-high enable."),
        def(6, G::Stepper, "Invert probe pin", T::Bool, "", "0", "For normally-closed probes."),
        def(10, G::Report, "Status report options", T::Int, "mask", "1", "Fields sent in status reports."),
        def(11, G::Report, "Junction deviation", T::Float, "mm", "0.010", "Cornering speed. Lower is smoother."),
        def(12, G::Report, "Arc tolerance", T::Float, "mm", "0.002", "Precision of G2/G3 arcs."),
        def(13, G::Report, "Report in inches", T::Bool, "", "0", "Reports positions in inches."),
        // grblHAL extends classic Grbl 1.1's 34 entries with per-axis slots
        // for a 4th-6th axis (A/B/C), extra homing passes, parking and
        // networking -- the rest of what a real controller's $$ dump (and
        // its own web/LCD settings screen) shows beyond the base table above.
        def(103, G::Motion, "A steps per mm", T::Float, "st/mm", "80.000", "Motor steps for 1 mm on A."),
        def(104, G::Motion, "B steps per mm", T::Float, "st/mm", "80.000", "Motor steps for 1 mm on B."),
        def(105, G::Motion, "C steps per mm", T::Float, "st/mm", "80.000", "Motor steps for 1 mm on C."),
        def(113, G::Motion, "A max rate", T::Float, "mm/min", "500.000", "Fastest A speed."),
        def(114, G::Motion, "B max rate", T::Float, "mm/min", "500.000", "Fastest B speed."),
        def(115, G::Motion, "C max rate", T::Float, "mm/min", "500.000", "Fastest C speed."),
        def(123, G::Motion, "A acceleration", T::Float, "mm/s\xC2\xB2", "10.000", "How fast A reaches speed."),
        def(124, G::Motion, "B acceleration", T::Float, "mm/s\xC2\xB2", "10.000", "How fast B reaches speed."),
        def(125, G::Motion, "C acceleration", T::Float, "mm/s\xC2\xB2", "10.000", "How fast C reaches speed."),
        def(133, G::Travel, "A max travel", T::Float, "mm", "200.000", "Usable length of A. Used by soft limits."),
        def(134, G::Travel, "B max travel", T::Float, "mm", "200.000", "Usable length of B. Used by soft limits."),
        def(135, G::Travel, "C max travel", T::Float, "mm", "200.000", "Usable length of C. Used by soft limits."),
        def(40, G::Travel, "Limit jog commands", T::Bool, "", "0", "Clamps jog moves to max travel on homed axes."),
        def(28, G::Homing, "G73 retract", T::Float, "mm", "0.100", "Pull-off distance for G73 chip-breaking drills."),
        def(41, G::Homing, "Parking enable", T::Bool, "", "0",
            "Retracts along the parking axis on a feed hold or door open."),
        def(42, G::Homing, "Parking axis", T::Int, "", "2", "Axis parking motion uses. 0=X, 1=Y, 2=Z."),
        def(43, G::Homing, "Homing passes", T::Int, "", "1", "How many homing passes run in sequence."),
        def(44, G::Homing, "Homing pass 1 axes", T::Mask, "", "4", "Axes homed in the first pass."),
        def(45, G::Homing, "Homing pass 2 axes", T::Mask, "", "3", "Axes homed in the second pass."),
        def(46, G::Homing, "Homing pass 3 axes", T::Mask, "", "0", "Axes homed in the third pass."),
        def(47, G::Homing, "Homing pass 4 axes", T::Mask, "", "0", "Axes homed in the fourth pass."),
        def(50, G::Network, "WiFi mode", T::Int, "", "1", "0 disables WiFi, 1 is access point, 2 joins a network."),
        def(51, G::Network, "WiFi AP SSID", T::String, "", "", "Name of this machine's own WiFi hotspot."),
        def(52, G::Network, "WiFi AP password", T::String, "", "", "Password for this machine's own WiFi hotspot."),
        def(53, G::Network, "WiFi station SSID", T::String, "", "", "Network this machine joins in station mode."),
        def(54, G::Network, "WiFi station password", T::String, "", "",
            "Password for the network this machine joins."),
    };
}

} // namespace

const QVector<GrblSettingGroup>& grblSettingGroups()
{
    static const QVector<GrblSettingGroup> groups = {
        GrblSettingGroup::Laser, GrblSettingGroup::Motion, GrblSettingGroup::Travel,
        GrblSettingGroup::Homing, GrblSettingGroup::Stepper, GrblSettingGroup::Report,
        GrblSettingGroup::Network,
    };
    return groups;
}

QString grblSettingGroupId(GrblSettingGroup group)
{
    switch (group) {
        case GrblSettingGroup::Laser: return QStringLiteral("laser");
        case GrblSettingGroup::Motion: return QStringLiteral("motion");
        case GrblSettingGroup::Travel: return QStringLiteral("travel");
        case GrblSettingGroup::Homing: return QStringLiteral("homing");
        case GrblSettingGroup::Stepper: return QStringLiteral("stepper");
        case GrblSettingGroup::Report: return QStringLiteral("report");
        case GrblSettingGroup::Network: return QStringLiteral("network");
    }
    return QString();
}

QString grblSettingGroupName(GrblSettingGroup group)
{
    switch (group) {
        case GrblSettingGroup::Laser: return QStringLiteral("Laser");
        case GrblSettingGroup::Motion: return QStringLiteral("Motion");
        case GrblSettingGroup::Travel: return QStringLiteral("Travel & Limits");
        case GrblSettingGroup::Homing: return QStringLiteral("Homing");
        case GrblSettingGroup::Stepper: return QStringLiteral("Stepper & Signals");
        case GrblSettingGroup::Report: return QStringLiteral("Reporting & Planner");
        case GrblSettingGroup::Network: return QStringLiteral("Network");
    }
    return QString();
}

const QVector<GrblSettingDef>& grblSettingsCatalog()
{
    static const QVector<GrblSettingDef> catalog = buildCatalog();
    return catalog;
}

const GrblSettingDef* grblSettingByCode(int code)
{
    static const QHash<int, int> indexByCode = [] {
        QHash<int, int> map;
        const QVector<GrblSettingDef>& catalog = grblSettingsCatalog();
        for (int i = 0; i < catalog.size(); ++i)
            map.insert(catalog[i].code, i);
        return map;
    }();
    const auto it = indexByCode.constFind(code);
    return it == indexByCode.constEnd() ? nullptr : &grblSettingsCatalog()[it.value()];
}
