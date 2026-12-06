#include "AdjustmentParamSpec.hpp"

#include <QCoreApplication>

namespace adjustspec {

namespace {

QString tr(const char* text)
{
    return QCoreApplication::translate("adjustspec", text);
}

const std::vector<ParamSpec>& exposureParams()
{
    static const std::vector<ParamSpec> kSpecs = {
        { QStringLiteral("exposureEv"), tr("Exposure"), -5.0, 5.0, 0.0, 2,
          tr("Exposure compensation in stops; each stop doubles or halves the tone.") },
    };
    return kSpecs;
}

const std::vector<ParamSpec>& brightnessParams()
{
    static const std::vector<ParamSpec> kSpecs = {
        { QStringLiteral("brightness"), tr("Brightness"), -100.0, 100.0, 0.0, 0,
          tr("Shifts every tone by the same amount.") },
    };
    return kSpecs;
}

const std::vector<ParamSpec>& contrastParams()
{
    static const std::vector<ParamSpec> kSpecs = {
        { QStringLiteral("contrast"), tr("Contrast"), -100.0, 100.0, 0.0, 0,
          tr("Steepens or flattens the tone response around mid grey.") },
    };
    return kSpecs;
}

const std::vector<ParamSpec>& levelsParams()
{
    static const std::vector<ParamSpec> kSpecs = {
        { QStringLiteral("inBlack"), tr("Input black"), 0.0, 255.0, 0.0, 0,
          tr("Tones at or below this become the output black.") },
        { QStringLiteral("inWhite"), tr("Input white"), 0.0, 255.0, 255.0, 0,
          tr("Tones at or above this become the output white.") },
        { QStringLiteral("gamma"), tr("Gamma"), 0.1, 10.0, 1.0, 2,
          tr("Midtone response between the two input points.") },
        { QStringLiteral("outBlack"), tr("Output black"), 0.0, 255.0, 0.0, 0,
          tr("Darkest tone the result reaches.") },
        { QStringLiteral("outWhite"), tr("Output white"), 0.0, 255.0, 255.0, 0,
          tr("Brightest tone the result reaches.") },
    };
    return kSpecs;
}

} // namespace

const std::vector<ParamSpec>& params(const QString& adjustmentType)
{
    static const std::vector<ParamSpec> kNone;
    if (adjustmentType == QLatin1String("exposure")) return exposureParams();
    if (adjustmentType == QLatin1String("brightness")) return brightnessParams();
    if (adjustmentType == QLatin1String("contrast")) return contrastParams();
    if (adjustmentType == QLatin1String("levels")) return levelsParams();
    return kNone;
}

QVariantMap defaultParams(const QString& adjustmentType)
{
    QVariantMap out;
    for (const ParamSpec& spec : params(adjustmentType))
        out[spec.key] = spec.defaultValue;
    return out;
}

} // namespace adjustspec
