#include "GridTypes.hpp"

#include <QSettings>
#include <algorithm>

GridSettings GridSettings::load()
{
    GridSettings out;
    QSettings settings;

    settings.beginGroup(QStringLiteral("Grid"));
    out.showGrid = settings.value(QStringLiteral("showGrid"), out.showGrid).toBool();
    out.spacingXMm = clampSpacing(settings.value(QStringLiteral("spacingXMm"), out.spacingXMm).toDouble());
    out.spacingYMm = clampSpacing(settings.value(QStringLiteral("spacingYMm"), out.spacingYMm).toDouble());
    out.subdivisions = std::clamp(settings.value(QStringLiteral("subdivisions"), out.subdivisions).toInt(),
                                  kMinSubdivisions, kMaxSubdivisions);
    out.originXMm = settings.value(QStringLiteral("originXMm"), out.originXMm).toDouble();
    out.originYMm = settings.value(QStringLiteral("originYMm"), out.originYMm).toDouble();
    out.lineColor = settings.value(QStringLiteral("lineColor"), out.lineColor).value<QColor>();
    settings.endGroup();

    return out;
}

void GridSettings::save(const GridSettings& value)
{
    QSettings settings;

    settings.beginGroup(QStringLiteral("Grid"));
    settings.setValue(QStringLiteral("showGrid"), value.showGrid);
    settings.setValue(QStringLiteral("spacingXMm"), clampSpacing(value.spacingXMm));
    settings.setValue(QStringLiteral("spacingYMm"), clampSpacing(value.spacingYMm));
    settings.setValue(QStringLiteral("subdivisions"),
                      std::clamp(value.subdivisions, kMinSubdivisions, kMaxSubdivisions));
    settings.setValue(QStringLiteral("originXMm"), value.originXMm);
    settings.setValue(QStringLiteral("originYMm"), value.originYMm);
    settings.setValue(QStringLiteral("lineColor"), value.lineColor);
    settings.endGroup();
}
