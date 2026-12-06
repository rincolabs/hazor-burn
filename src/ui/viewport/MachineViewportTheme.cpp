#include "MachineViewportTheme.hpp"

#include <QCoreApplication>
#include <QSettings>

namespace viewporttheme {

namespace {

constexpr auto kSettingsKey = "machineViewport/theme";

Palette makeLight()
{
    Palette palette;
    palette.id = Id::Light;
    palette.name = QCoreApplication::translate("viewporttheme", "Light");
    palette.backdrop = QColor("#E4E4E4");
    palette.bed = QColor("#FFFFFF");
    palette.bedBorder = QColor("#C8C8C8");
    palette.material = QColor("#FAFAFA");
    palette.materialBorder = QColor("#9A9A9A");
    palette.axes = QColor("#6E6E6E");
    palette.travel = QColor("#A8A8A8");
    palette.planned = QColor("#B4B4B4");
    palette.text = QColor("#5A5A5A");
    palette.burnFaint = QColor("#9A9A9A");
    palette.burnFull = QColor("#000000");
    palette.head = QColor("#D4451A");

    return palette;
}

Palette makeWood()
{
    Palette palette;
    palette.id = Id::Wood;
    palette.name = QCoreApplication::translate("viewporttheme", "Wood");
    palette.backdrop = QColor("#201914");
    palette.bed = QColor("#D8C3A0");
    palette.bedBorder = QColor("#4A3420");
    palette.material = QColor("#E8D6B8");
    palette.materialBorder = QColor(74, 52, 32, 170);
    palette.axes = QColor(90, 62, 38, 200);
    palette.travel = QColor(104, 78, 54, 130);
    palette.planned = QColor(70, 46, 26, 120);
    palette.text = QColor("#C3AC90"); // sits on the backdrop, not on the board
    palette.burnFaint = QColor("#9A6327");
    palette.burnFull = QColor("#180C04");
    palette.burnResponseGamma = 0.7;
    palette.head = QColor("#D4451A");
    palette.texture = QStringLiteral(":/textures/wood-maple.jpg");
    palette.bedShade = 46;

    return palette;
}

} // namespace

const QVector<Palette>& all()
{
    static const QVector<Palette> palettes = {makeLight(), makeWood()};

    return palettes;
}

const Palette& byId(Id id)
{
    for (const Palette& palette : all()) {
        if (palette.id == id)
            return palette;
    }

    return all().front();
}

Id stored()
{
    QSettings settings;
    const QString name = settings.value(QLatin1String(kSettingsKey)).toString();

    return name == QLatin1String("wood") ? Id::Wood : Id::Light;
}

void store(Id id)
{
    QSettings settings;
    settings.setValue(QLatin1String(kSettingsKey),
                      id == Id::Wood ? QLatin1String("wood") : QLatin1String("light"));
}

} // namespace viewporttheme
