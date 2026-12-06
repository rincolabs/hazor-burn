#pragma once

#include <QString>
#include <QVariantMap>
#include <vector>

// The scalar parameters of an adjustment, as the UI needs to show them: key,
// label, range, default and precision.
//
// One table, two readers -- the Prepare Image dialog's node stack and
// ToneAdjustmentWidget in the properties panel -- so a range here cannot
// disagree with a range there. The clamps in adjustments::buildToneLuts() are
// the authority these mirror.
//
// Empty for an adjustment whose model is not a flat scalar list (Curves has a
// point list, Color Balance and Hue/Saturation encoded strings, Solid Color a
// colour); those get their own editors.
namespace adjustspec {

struct ParamSpec {
    QString key;
    QString label;
    double min = 0.0;
    double max = 1.0;
    double defaultValue = 0.0;
    int decimals = 0;
    QString toolTip;
};

const std::vector<ParamSpec>& params(const QString& adjustmentType);

// Every spec'd parameter at its default, which is what a freshly added
// adjustment of this type carries.
QVariantMap defaultParams(const QString& adjustmentType);

} // namespace adjustspec
