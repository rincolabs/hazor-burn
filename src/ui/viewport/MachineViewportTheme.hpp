#pragma once

#include <QColor>
#include <QString>
#include <QVector>

// THE WORK AREA'S OWN THEME, deliberately independent of the application's.
//
// What the viewport draws is not UI chrome: it is a picture of a machine with
// a material on its bed, and the material is the subject. A wood board must
// look like wood whichever theme the rest of the window is wearing, and a
// scorch mark must be the brown-to-black a laser leaves -- neither follows an
// accent colour. So this palette is self-contained and the user picks it in
// the viewport itself.
namespace viewporttheme {

enum class Id {
    Light,
    Wood,
};

struct Palette {
    Id id = Id::Light;
    QString name;

    QColor backdrop;       // around the bed, outside the machine
    QColor bed;            // the work area; ignored where `texture` covers it
    QColor bedBorder;
    QColor material;       // the stock, when the job declares one
    QColor materialBorder;
    QColor axes;           // the machine origin marker
    QColor travel;         // a rapid, beam off
    QColor planned;        // where the job will cut, before it has
    QColor text;

    // What the beam leaves, from the faintest mark it can make to full power.
    // Two colours rather than one because a burn is not a tint of a single
    // ink: it goes from a light scorch to charred, and only a ramp shows that.
    QColor burnFaint;
    QColor burnFull;
    // How the depicted material darkens with the energy put into it. A real
    // burn saturates -- the first tenth of the power does far more than the
    // last -- so below 1.0 is a curve and 1.0 is a linear instrument reading
    // of the commanded power, which is what the Light theme wants.
    double burnResponseGamma = 1.0;

    QColor head;
    // A bed photographed rather than filled -- empty for a flat palette.
    QString texture;
    // How much darker the bed is than the material cut from it, so a board
    // laid on the machine reads as a separate thing out of the same grain.
    int bedShade = 0;
};

const QVector<Palette>& all();
const Palette& byId(Id id);

// The last palette the user chose, shared by every viewport through QSettings.
Id stored();
void store(Id id);

} // namespace viewporttheme
