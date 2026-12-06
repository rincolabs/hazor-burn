#include "HandleGlyphs.hpp"

#include <QTransform>

#include <cmath>

namespace handleglyphs {
namespace {

// Samples per quadrant of the rotate glyph's arc. The arc spans one quadrant
// and is never drawn larger than ~24 px, so 16 segments put the facets well
// under half a pixel.
constexpr int kArcSegments = 16;

void addTriangle(std::vector<QPointF>& fill,
                 const QPointF& a, const QPointF& b, const QPointF& c)
{
    fill.push_back(a);
    fill.push_back(b);
    fill.push_back(c);
}

void addQuad(std::vector<QPointF>& fill,
             const QPointF& a, const QPointF& b, const QPointF& c, const QPointF& d)
{
    addTriangle(fill, a, b, c);
    addTriangle(fill, a, c, d);
}

// Inkscape's draw_carrow: a quarter-ring with an arrowhead on each end, the
// concave side facing the glyph's own bottom-left corner.
Glyph buildRotate(double size)
{
    const double delta = (size - 3.0) / 4.0;
    const double tipX  = 1.5;
    const double tipY  = delta + 1.5;
    const double outX  = tipX + delta;
    const double outY  = tipY - delta;
    const double inY   = outY + delta / 2.0;

    const QPointF arcCentre(outX, size - outX);
    const double radiusOuter = (size - inY) - outX;
    const double radiusInner = (size - tipY - delta / 2.0) - outX;

    // Head A closes the arc's 270° end, head B its 0° end. Both are isosceles:
    // every boundary point between tip and base lies on the base line, so the
    // fill is one triangle each.
    const QPointF headATip(tipX, tipY);
    const QPointF headABase0(outX, outY);
    const QPointF headABase1(outX, tipY + delta);

    const QPointF headBTip(size - tipY, size - tipX);
    const QPointF headBBase0(size - outY, size - outX);
    const QPointF headBBase1(size - tipY - delta, size - outX);

    std::vector<QPointF> outer;
    std::vector<QPointF> inner;
    outer.reserve(kArcSegments + 1);
    inner.reserve(kArcSegments + 1);
    for (int i = 0; i <= kArcSegments; ++i) {
        // 3π/2 → 2π, i.e. from straight up to straight right (y-down screen).
        const double a = 1.5 * M_PI + (0.5 * M_PI * i) / kArcSegments;
        const QPointF unit(std::cos(a), std::sin(a));
        outer.push_back(arcCentre + unit * radiusOuter);
        inner.push_back(arcCentre + unit * radiusInner);
    }

    Glyph glyph;
    for (int i = 0; i < kArcSegments; ++i)
        addQuad(glyph.fill, inner[i], outer[i], outer[i + 1], inner[i + 1]);
    addTriangle(glyph.fill, headATip, headABase0, headABase1);
    addTriangle(glyph.fill, headBTip, headBBase0, headBBase1);

    glyph.outline << headATip << headABase0;
    for (const QPointF& p : outer)
        glyph.outline << p;
    glyph.outline << headBBase0 << headBTip << headBBase1;
    for (int i = kArcSegments; i >= 0; --i)
        glyph.outline << inner[i];
    glyph.outline << headABase1;

    return glyph;
}

// Inkscape's draw_darrow: a double-headed straight arrow along +X.
Glyph buildShear(double size)
{
    const double tipX = 0.5;
    const double tipY = size / 2.0;
    const double delta = (size - 1.0) / 4.0;
    const double outX = tipX + delta;
    const double outY = tipY - delta;
    const double inY  = outY + delta / 2.0;

    Glyph glyph;
    addQuad(glyph.fill,
            QPointF(outX, inY), QPointF(size - outX, inY),
            QPointF(size - outX, size - inY), QPointF(outX, size - inY));
    addTriangle(glyph.fill, QPointF(tipX, tipY),
                QPointF(outX, outY), QPointF(outX, size - outY));
    addTriangle(glyph.fill, QPointF(size - tipX, tipY),
                QPointF(size - outX, outY), QPointF(size - outX, size - outY));

    glyph.outline << QPointF(tipX, tipY)
                  << QPointF(outX, outY)
                  << QPointF(outX, inY)
                  << QPointF(size - outX, inY)
                  << QPointF(size - outX, outY)
                  << QPointF(size - tipX, tipY)
                  << QPointF(size - outX, size - outY)
                  << QPointF(size - outX, size - inY)
                  << QPointF(outX, size - inY)
                  << QPointF(outX, size - outY);

    return glyph;
}

} // namespace

Glyph build(Kind kind, double size, double angleRad)
{
    Glyph glyph = (kind == Kind::Rotate) ? buildRotate(size) : buildShear(size);

    QTransform place;
    place.rotateRadians(angleRad);
    place.translate(-size / 2.0, -size / 2.0);

    for (QPointF& p : glyph.fill)
        p = place.map(p);
    for (QPointF& p : glyph.outline)
        p = place.map(p);
    return glyph;
}

double rotateAngleFor(const QPointF& toCentre)
{
    if (std::abs(toCentre.x()) < 1e-9 && std::abs(toCentre.y()) < 1e-9)
        return 0.0;
    // buildRotate's concave side faces (-1, +1) — 135° in screen-y-down terms.
    return std::atan2(toCentre.y(), toCentre.x()) - 0.75 * M_PI;
}

double shearAngleFor(const QPointF& edgeDirection)
{
    if (std::abs(edgeDirection.x()) < 1e-9 && std::abs(edgeDirection.y()) < 1e-9)
        return 0.0;
    return std::atan2(edgeDirection.y(), edgeDirection.x());
}

} // namespace handleglyphs
