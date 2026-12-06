#include "SvgShapeConverter.hpp"

#include <QFile>
#include <QHash>
#include <QIODevice>
#include <QMutex>
#include <QMutexLocker>
#include <QPainterPath>
#include <QRegularExpression>
#include <QSet>
#include <QVector>
#include <QObject>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
#include "shape/PathOps.hpp"
#include "shape/SvgCssStyleSheet.hpp"
#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

namespace {

constexpr double kCircleKappa = 0.5522847498307936;

QMutex& conversionCacheMutex()
{
    static QMutex mutex;
    return mutex;
}

QHash<QString, SvgShapeConversionResult>& conversionCache()
{
    static QHash<QString, SvgShapeConversionResult> cache;
    return cache;
}

PathCommand makeMoveTo(const QPointF& p)
{
    PathCommand c;
    c.type = PathCommandType::MoveTo;
    c.p1 = p;
    return c;
}

PathCommand makeLineTo(const QPointF& p)
{
    PathCommand c;
    c.type = PathCommandType::LineTo;
    c.p1 = p;
    return c;
}

PathCommand makeQuadTo(const QPointF& c1, const QPointF& end)
{
    PathCommand c;
    c.type = PathCommandType::QuadTo;
    c.p1 = c1;
    c.p2 = end;
    return c;
}

PathCommand makeCubicTo(const QPointF& c1, const QPointF& c2, const QPointF& end)
{
    PathCommand c;
    c.type = PathCommandType::CubicTo;
    c.p1 = c1;
    c.p2 = c2;
    c.p3 = end;
    return c;
}

PathCommand makeClosePath()
{
    PathCommand c;
    c.type = PathCommandType::ClosePath;
    return c;
}

QPainterPath painterPathFor(const VectorPath& vectorPath)
{
    QPainterPath path;
    path.setFillRule(vectorPath.fillRule);
    for (const auto& command : vectorPath.commands) {
        switch (command.type) {
        case PathCommandType::MoveTo:
            path.moveTo(command.p1);
            break;
        case PathCommandType::LineTo:
            path.lineTo(command.p1);
            break;
        case PathCommandType::QuadTo:
            path.quadTo(command.p1, command.p2);
            break;
        case PathCommandType::CubicTo:
            path.cubicTo(command.p1, command.p2, command.p3);
            break;
        case PathCommandType::ClosePath:
            path.closeSubpath();
            break;
        }
    }
    return path;
}

QPointF flipPointY(const QPointF& point, const QRectF& bounds)
{
    return QPointF(point.x(), bounds.top() + bounds.bottom() - point.y());
}

VectorPath flipPathY(VectorPath path, const QRectF& bounds)
{
    for (auto& command : path.commands) {
        switch (command.type) {
        case PathCommandType::MoveTo:
        case PathCommandType::LineTo:
            command.p1 = flipPointY(command.p1, bounds);
            break;
        case PathCommandType::QuadTo:
            command.p1 = flipPointY(command.p1, bounds);
            command.p2 = flipPointY(command.p2, bounds);
            break;
        case PathCommandType::CubicTo:
            command.p1 = flipPointY(command.p1, bounds);
            command.p2 = flipPointY(command.p2, bounds);
            command.p3 = flipPointY(command.p3, bounds);
            break;
        case PathCommandType::ClosePath:
            break;
        }
    }
    path.localBounds = bounds;
    return path;
}

double attrDouble(const QXmlStreamAttributes& attrs,
                  const QString& name,
                  double fallback = 0.0)
{
    const QString value = attrs.value(name).toString().trimmed();
    if (value.isEmpty())
        return fallback;
    const auto match = QRegularExpression(QStringLiteral("^([+-]?(?:\\d+\\.?\\d*|\\.\\d+))"))
        .match(value);
    return match.hasMatch() ? match.captured(1).toDouble() : fallback;
}

QString attrString(const QXmlStreamAttributes& attrs, const QString& name)
{
    return attrs.value(name).toString().trimmed();
}

struct SvgStyle {
    Qt::FillRule fillRule = Qt::WindingFill;
    // Paint is inherited down the <g> tree the way SVG specifies. Only needed
    // by the document importer — convertFromResource() recolours the icon from
    // the theme and ignores all of this.
    bool fillEnabled = true;
    QColor fillColor{0, 0, 0, 255};        // SVG's initial fill is black
    bool strokeEnabled = false;            // ...and its initial stroke is none
    QColor strokeColor{0, 0, 0, 255};
    double strokeWidth = 1.0;              // user units
    // The `color` property. Carried only so `fill: currentColor` can be
    // resolved: currentColor is the one paint value whose meaning depends on
    // another inherited property, and dropping it would paint the element
    // black (SVG's initial fill) rather than the colour the file set.
    QColor currentColor{0, 0, 0, 255};
    // Read per element rather than inherited: resolveStyle() RESETS this to
    // true before applying the element's own declarations, so unlike the
    // paint fields it never carries the parent's answer. A hidden container
    // is reproduced by hiding the Group node, so each node keeps the state
    // the file gave IT -- unhiding the container then restores exactly what
    // the children said about themselves. `visibility` is folded in here
    // with `display` because Hazor has one visible flag per node, and both
    // properties answer the same question for an importer: is this drawn.
    // The difference the fold loses (display:none suppresses the subtree,
    // visibility:hidden can be overridden by a descendant's
    // visibility:visible) survives anyway, precisely BECAUSE this is read per
    // element: a child that says visible keeps its own flag.
    bool displayed = true;
};

struct SvgParseContext {
    VectorPath path;
    QRectF viewBox;
    bool hasViewBox = false;
    bool hasClosedPath = false;
    bool hasOpenPath = false;
    QString error;
    // Every <style> element of the file, resolved as a real CSS cascade
    // (shape/SvgCssStyleSheet.hpp). Illustrator/CorelDRAW/Inkscape's
    // "optimized" SVGs put every colour in one stylesheet and reference it
    // from class=, so a reader that only looks at presentation and inline
    // style attributes sees "no fill or stroke stated" — i.e. the SVG spec's
    // own initial values (solid black fill, no stroke), not what the file
    // asks for. And `fill-rule` arrives the same way, which is what decides
    // whether a contour reads as a HOLE.
    SvgCssStyleSheet styleSheet;
    // The open-element path, outermost first, as the CSS matcher needs it.
    // Maintained by parseElement() for EVERY element, not just containers:
    // `path { … }` and `g.frame path { … }` both address elements that are
    // not groups.
    std::vector<SvgCssStyleSheet::Element> cssTrail;

    // ── Document import (structure-preserving) ──
    // Off for convertFromResource(), which wants one flattened path. When on,
    // each drawable element's newly appended commands are sliced out of
    // `path` into its own entry, so the single accumulation above stays the
    // one place path data is built — no second parser, no second copy of the
    // path-data grammar.
    bool collectStructure = false;
    std::vector<ImportedVectorElement> elements;
    std::vector<ImportedVectorGroupRef> groupTrail;
    int groupSerial = 0;
    QSizeF physicalSizeMm;
    bool hasPhysicalSize = false;
    // Elements document import (collectStructure) could not convert at all
    // (text/image content, malformed path data). Each one is contained to
    // itself -- see parseElementCollecting() -- so a single bad shape in a
    // thousand-path file does not refuse the other 999.
    int elementsSkipped = 0;
    // Shapes that DID import but whose fill or stroke named a gradient/
    // pattern (a url() paint server) this importer cannot resolve. The
    // geometry is kept; only the colour fell back to inherited -- see
    // paintIsUnsupportedServer()'s call site in parseElementInner().
    int paintServersSkipped = 0;

    // Every element with an id="", as an independently-parseable fragment --
    // see buildIdIndex(). <use href="#x">, <use xlink:href="#x"> and a
    // drawable's clip-path="url(#x)" all need to re-enter this parser at an
    // arbitrary point of the document, which a forward-only
    // QXmlStreamReader cannot do on its own.
    QHash<QString, QByteArray> idIndex;
    // ids currently being resolved, across the WHOLE call chain (a <use>
    // inside a <use>, a clip-path whose content itself uses one) -- a
    // reference that names one of these is a cycle, refused rather than
    // recursed into forever.
    QSet<QString> resolvingIds;
};

// Every <style> element's text, collected into one cascade before the
// structural walk begins.
//
// Done as a SEPARATE pass, and done with the XML reader rather than a regex
// over the raw bytes:
//
//   * separate, because CSS does not care whether <style> appears before or
//     after the elements that use it, while the one-pass recursive-descent
//     walk below does -- the sheet has to be complete before the first
//     element resolves, not discovered mid-walk;
//   * with the XML reader, because `<style[^>]*>(.*?)</style>` is wrong on
//     any file where an attribute value contains '>' (a style element with
//     media="(min-width: 1px)" is enough), and because readElementText()
//     handles CDATA and entities itself. The previous reader also stripped
//     comments with a regex, which a comment containing braces defeated;
//     Lexbor's tokenizer does that correctly as part of parsing.
//
// Source order across several <style> elements is preserved, because it is
// half of the cascade's tie-break.
SvgCssStyleSheet collectStyleSheets(const QByteArray& raw)
{
    SvgCssStyleSheet sheet;
    QXmlStreamReader xml(raw);
    while (!xml.atEnd()) {
        if (xml.readNext() != QXmlStreamReader::StartElement)
            continue;
        if (xml.name() != QLatin1String("style"))
            continue;
        // An SVG <style> with a type= says what language it is in. Anything
        // other than CSS is not ours to interpret; an absent type means CSS.
        const QString type =
            xml.attributes().value(QStringLiteral("type")).toString().trimmed();
        if (!type.isEmpty() && type.compare(QLatin1String("text/css"),
                                            Qt::CaseInsensitive) != 0) {
            xml.skipCurrentElement();
            continue;
        }
        sheet.addRules(xml.readElementText(QXmlStreamReader::IncludeChildElements));
    }
    return sheet;
}

// Every element with an id="", captured as an independently-parseable
// fragment (see SvgParseContext::idIndex). One pass, separate from the
// structural walk, for the same reason collectStyleSheets() above is: by
// the time a <use> or a clip-path is reached, the element it names could be
// anywhere in the document, already visited or not yet reached, and a
// QXmlStreamReader only ever moves forward through the bytes once.
//
// Namespace processing is off for this pass (and for every fragment it
// produces, once reparsed): a fragment taken from deep in the tree does not
// carry whatever xmlns: declarations its real ancestors stated, so a
// prefixed attribute it relies on -- `xlink:href` on a nested <use>, most
// commonly -- would otherwise make a namespace-aware reader refuse the
// fragment outright for an "undeclared prefix" it has no way to see. This
// importer already matches every tag and attribute by plain qualified
// name (never a resolved namespace URI), so turning namespace processing
// off changes nothing else it reads.
QHash<QString, QByteArray> buildIdIndex(const QByteArray& raw)
{
    struct CaptureFrame {
        QString id;
        QByteArray buffer;
        QXmlStreamWriter writer{&buffer};
    };

    QHash<QString, QByteArray> index;
    QXmlStreamReader xml(raw);
    xml.setNamespaceProcessing(false);
    // Every ancestor (of the token currently being read) that has an id,
    // innermost last -- a token belongs in ALL of their fragments at once,
    // not just the nearest one, so a <g id="outer"><path id="inner"/></g>
    // indexes both "outer" and "inner" from this one pass.
    std::vector<std::unique_ptr<CaptureFrame>> openCaptures;

    while (!xml.atEnd()) {
        const auto token = xml.readNext();
        if (token == QXmlStreamReader::Invalid)
            break;

        for (auto& frame : openCaptures) {
            if (frame)
                frame->writer.writeCurrentToken(xml);
        }

        if (token == QXmlStreamReader::StartElement) {
            const QString id = xml.attributes().value(QStringLiteral("id")).toString();
            if (!id.isEmpty() && !index.contains(id)) {
                auto frame = std::make_unique<CaptureFrame>();
                frame->id = id;
                frame->writer.writeCurrentToken(xml);
                openCaptures.push_back(std::move(frame));
            } else {
                openCaptures.push_back(nullptr);
            }
        } else if (token == QXmlStreamReader::EndElement) {
            if (!openCaptures.empty()) {
                auto frame = std::move(openCaptures.back());
                openCaptures.pop_back();
                if (frame)
                    index.insert(frame->id, frame->buffer);
            }
        }
    }
    return index;
}

// SVG length with an optional unit, in millimetres. Returns false for a bare
// number or a px/%/em value: those assert no physical size, and guessing one
// would silently rescale a part that has to be cut to dimension.
bool lengthToMm(const QString& raw, double& outMm)
{
    const QString text = raw.trimmed().toLower();
    if (text.isEmpty()) return false;
    static const struct { const char* suffix; double perUnitMm; } kUnits[] = {
        {"mm", 1.0},
        {"cm", 10.0},
        {"in", 25.4},
        {"pt", 25.4 / 72.0},
        {"pc", 25.4 / 6.0},
    };
    for (const auto& unit : kUnits) {
        const QString suffix = QString::fromLatin1(unit.suffix);
        if (!text.endsWith(suffix)) continue;
        bool ok = false;
        const double value = text.left(text.size() - suffix.size()).trimmed().toDouble(&ok);
        if (!ok || !(value > 0.0)) return false;
        outMm = value * unit.perUnitMm;
        return true;
    }
    return false;
}

class NumberScanner {
public:
    explicit NumberScanner(QString text)
        : m_text(std::move(text))
    {
    }

    bool hasMore()
    {
        skipSpace();
        return m_pos < m_text.size();
    }

    bool nextIsCommand()
    {
        skipSpace();
        if (m_pos >= m_text.size())
            return false;
        const QChar ch = m_text[m_pos];
        return ch.isLetter();
    }

    QChar readCommand()
    {
        skipSpace();
        return m_pos < m_text.size() ? m_text[m_pos++] : QChar();
    }

    bool hasNumber()
    {
        skipSpace();
        if (m_pos >= m_text.size())
            return false;
        const QChar ch = m_text[m_pos];
        return ch.isDigit() || ch == QLatin1Char('+') || ch == QLatin1Char('-') || ch == QLatin1Char('.');
    }

    bool readNumber(double& out)
    {
        skipSpace();
        const int start = m_pos;
        if (m_pos < m_text.size()
            && (m_text[m_pos] == QLatin1Char('+') || m_text[m_pos] == QLatin1Char('-'))) {
            ++m_pos;
        }

        bool sawDigit = false;
        while (m_pos < m_text.size() && m_text[m_pos].isDigit()) {
            sawDigit = true;
            ++m_pos;
        }

        if (m_pos < m_text.size() && m_text[m_pos] == QLatin1Char('.')) {
            ++m_pos;
            while (m_pos < m_text.size() && m_text[m_pos].isDigit()) {
                sawDigit = true;
                ++m_pos;
            }
        }

        if (!sawDigit) {
            m_pos = start;
            return false;
        }

        if (m_pos < m_text.size()
            && (m_text[m_pos] == QLatin1Char('e') || m_text[m_pos] == QLatin1Char('E'))) {
            const int expStart = m_pos++;
            if (m_pos < m_text.size()
                && (m_text[m_pos] == QLatin1Char('+') || m_text[m_pos] == QLatin1Char('-'))) {
                ++m_pos;
            }
            bool expDigit = false;
            while (m_pos < m_text.size() && m_text[m_pos].isDigit()) {
                expDigit = true;
                ++m_pos;
            }
            if (!expDigit)
                m_pos = expStart;
        }

        bool ok = false;
        out = m_text.mid(start, m_pos - start).toDouble(&ok);
        if (!ok) {
            m_pos = start;
            return false;
        }
        skipComma();
        return true;
    }

    bool readPoint(QPointF& out)
    {
        double x = 0.0;
        double y = 0.0;
        if (!readNumber(x) || !readNumber(y))
            return false;
        out = QPointF(x, y);
        return true;
    }

    // The arc command's large-arc-flag/sweep-flag: always exactly one digit,
    // read as such rather than through readNumber(). SVG allows them to run
    // into the next number with no separator ("a1 1 0 0113 7" has flags 0,1
    // then x=13) -- readNumber() would swallow "01" as one value and misread
    // every argument after it.
    bool readFlag(bool& out)
    {
        skipSpace();
        if (m_pos >= m_text.size())
            return false;
        const QChar ch = m_text[m_pos];
        if (ch != QLatin1Char('0') && ch != QLatin1Char('1'))
            return false;
        out = (ch == QLatin1Char('1'));
        ++m_pos;
        skipComma();
        return true;
    }

private:
    void skipSpace()
    {
        while (m_pos < m_text.size()) {
            const QChar ch = m_text[m_pos];
            if (!ch.isSpace() && ch != QLatin1Char(','))
                break;
            ++m_pos;
        }
    }

    void skipComma()
    {
        while (m_pos < m_text.size()) {
            const QChar ch = m_text[m_pos];
            if (ch.isSpace() || ch == QLatin1Char(','))
                ++m_pos;
            else
                break;
        }
    }

    QString m_text;
    int m_pos = 0;
};

void appendMove(VectorPath& path, const QTransform& xf, const QPointF& p)
{
    path.commands.push_back(makeMoveTo(xf.map(p)));
}

void appendLine(VectorPath& path, const QTransform& xf, const QPointF& p)
{
    path.commands.push_back(makeLineTo(xf.map(p)));
}

void appendQuad(VectorPath& path, const QTransform& xf, const QPointF& c, const QPointF& end)
{
    path.commands.push_back(makeQuadTo(xf.map(c), xf.map(end)));
}

void appendCubic(VectorPath& path,
                 const QTransform& xf,
                 const QPointF& c1,
                 const QPointF& c2,
                 const QPointF& end)
{
    path.commands.push_back(makeCubicTo(xf.map(c1), xf.map(c2), xf.map(end)));
}

void appendClose(SvgParseContext& ctx)
{
    ctx.path.commands.push_back(makeClosePath());
    ctx.hasClosedPath = true;
}

// Every subpath of `path` given the ClosePath it does not have.
//
// SVG 1.1 §11.4: a fill paints "as though each subpath were closed", so a
// FILLED subpath written without `Z` does bound an area the file draws, and
// importing it open loses that. Not cosmetic -- Offset passes a non-closed
// range through unoffset so kerf does nothing (geometry/Offset.cpp), FillGen
// skips it because an open subpath bounds no area (cam/vector/FillGen.cpp),
// and it can never be read as a hole (geometry/Contour.cpp). PDF states the
// same rule for `f` and the PDF adapter applies it the same way
// (io/import/PdfVectorImportAdapter.cpp); the two must not disagree about a
// drawing exported to both.
//
// Only ever called for a filled element: a stroke does NOT close, so a
// contour an unfilled element draws open is open on purpose.
void closeOpenSubpaths(VectorPath& path)
{
    std::vector<PathCommand> out;
    out.reserve(path.commands.size() + 4);
    for (const PathCommand& cmd : path.commands) {
        // A lone MoveTo is a degenerate subpath of one point, not an open
        // contour; closing it would invent a zero-area loop.
        const bool endsSubpath = !out.empty()
            && out.back().type != PathCommandType::ClosePath
            && out.back().type != PathCommandType::MoveTo;
        if (cmd.type == PathCommandType::MoveTo && endsSubpath)
            out.push_back(makeClosePath());
        out.push_back(cmd);
    }
    if (!out.empty() && out.back().type != PathCommandType::ClosePath
        && out.back().type != PathCommandType::MoveTo) {
        out.push_back(makeClosePath());
    }
    path.commands = std::move(out);
}

// SVG elliptical arc -> cubic Beziers, per the conversion in SVG 1.1 Appendix
// F.6. PathCommand has no arc primitive (nothing downstream -- kerf offset,
// fill hatch, flatten -- needs one), so this is the one place arc parameters
// turn into the same cubics every other curve command produces.
//
// Each output segment spans at most 90 degrees, approximated the same way
// kCircleKappa approximates a quarter circle: alpha = 4/3*tan(step/4) reduces
// to kCircleKappa exactly when step is a right angle, so a circle built from
// `A` commands and one built from appendEllipse() come out identical.
void appendArc(VectorPath& path,
               const QTransform& xf,
               const QPointF& from,
               double rx,
               double ry,
               double xAxisRotationDeg,
               bool largeArc,
               bool sweep,
               const QPointF& to)
{
    // "equivalent to omitting the elliptical arc segment entirely" (F.6.2).
    if (from == to)
        return;
    // A zero radius collapses the ellipse to a line (F.6.6, point 1).
    if (rx == 0.0 || ry == 0.0) {
        path.commands.push_back(makeLineTo(xf.map(to)));
        return;
    }
    rx = std::abs(rx);
    ry = std::abs(ry);

    const double phi = xAxisRotationDeg * M_PI / 180.0;
    const double cosPhi = std::cos(phi);
    const double sinPhi = std::sin(phi);

    // F.6.5.1: the endpoints in the ellipse's own (unrotated, centred) frame.
    const double dx2 = (from.x() - to.x()) / 2.0;
    const double dy2 = (from.y() - to.y()) / 2.0;
    const double x1p = cosPhi * dx2 + sinPhi * dy2;
    const double y1p = -sinPhi * dx2 + cosPhi * dy2;

    double rxSq = rx * rx;
    double rySq = ry * ry;
    const double x1pSq = x1p * x1p;
    const double y1pSq = y1p * y1p;

    // F.6.6, point 4: grow both radii equally if they are too small to reach
    // between the two endpoints at all.
    const double lambda = x1pSq / rxSq + y1pSq / rySq;
    if (lambda > 1.0) {
        const double scale = std::sqrt(lambda);
        rx *= scale;
        ry *= scale;
        rxSq = rx * rx;
        rySq = ry * ry;
    }

    // F.6.5.2: the ellipse centre, in the same frame.
    const double sign = (largeArc != sweep) ? 1.0 : -1.0;
    const double num = std::max(0.0, rxSq * rySq - rxSq * y1pSq - rySq * x1pSq);
    const double denom = rxSq * y1pSq + rySq * x1pSq;
    const double coef = denom > 0.0 ? sign * std::sqrt(num / denom) : 0.0;
    const double cxp = coef * rx * y1p / ry;
    const double cyp = coef * -ry * x1p / rx;

    // F.6.5.3: the centre, back in the caller's frame.
    const double cx = cosPhi * cxp - sinPhi * cyp + (from.x() + to.x()) / 2.0;
    const double cy = sinPhi * cxp + cosPhi * cyp + (from.y() + to.y()) / 2.0;

    const auto signedAngle = [](double ux, double uy, double vx, double vy) {
        const double dot = ux * vx + uy * vy;
        const double len = std::sqrt((ux * ux + uy * uy) * (vx * vx + vy * vy));
        double a = len > 0.0 ? std::acos(std::clamp(dot / len, -1.0, 1.0)) : 0.0;
        if (ux * vy - uy * vx < 0.0)
            a = -a;
        return a;
    };

    // F.6.5.5 / F.6.5.6: start angle and angular span on the unit circle.
    const double ux = (x1p - cxp) / rx;
    const double uy = (y1p - cyp) / ry;
    const double vx = (-x1p - cxp) / rx;
    const double vy = (-y1p - cyp) / ry;
    const double theta1 = signedAngle(1.0, 0.0, ux, uy);
    double deltaTheta = signedAngle(ux, uy, vx, vy);
    if (!sweep && deltaTheta > 0.0)
        deltaTheta -= 2.0 * M_PI;
    else if (sweep && deltaTheta < 0.0)
        deltaTheta += 2.0 * M_PI;

    const auto pointAt = [&](double theta) {
        const double ex = rx * std::cos(theta);
        const double ey = ry * std::sin(theta);
        return QPointF(cosPhi * ex - sinPhi * ey + cx, sinPhi * ex + cosPhi * ey + cy);
    };
    const auto tangentAt = [&](double theta) {
        const double ex = -rx * std::sin(theta);
        const double ey = ry * std::cos(theta);
        return QPointF(cosPhi * ex - sinPhi * ey, sinPhi * ex + cosPhi * ey);
    };

    const int segments = std::max(1, static_cast<int>(std::ceil(std::abs(deltaTheta) / (M_PI / 2.0))));
    const double step = deltaTheta / segments;
    const double alpha = 4.0 / 3.0 * std::tan(step / 4.0);
    double theta = theta1;
    for (int i = 0; i < segments; ++i) {
        const double nextTheta = theta + step;
        const QPointF p1 = pointAt(theta);
        const QPointF p2 = pointAt(nextTheta);
        const QPointF c1 = p1 + alpha * tangentAt(theta);
        const QPointF c2 = p2 - alpha * tangentAt(nextTheta);
        path.commands.push_back(makeCubicTo(xf.map(c1), xf.map(c2), xf.map(p2)));
        theta = nextTheta;
    }
}

bool parsePathData(const QString& data,
                   const QTransform& xf,
                   SvgParseContext& ctx)
{
    NumberScanner scanner(data);
    QChar command;
    QPointF current;
    QPointF subPathStart;
    QPointF lastCubicControl;
    QPointF lastQuadControl;
    bool hasLastCubic = false;
    bool hasLastQuad = false;

    auto makeAbsolute = [&](const QPointF& p, bool relative) {
        return relative ? current + p : p;
    };
    auto hasInvalidTrailingData = [&]() {
        if (scanner.hasMore() && !scanner.nextIsCommand()) {
            ctx.error = QStringLiteral("This SVG does not contain a valid vector path.");
            return true;
        }
        return false;
    };

    while (scanner.hasMore()) {
        if (scanner.nextIsCommand())
            command = scanner.readCommand();
        if (command.isNull()) {
            ctx.error = QStringLiteral("This SVG does not contain a valid vector path.");
            return false;
        }

        const bool relative = command.isLower();
        const QChar op = command.toUpper();

        if (op == QLatin1Char('A')) {
            double rx = 0.0;
            double ry = 0.0;
            double xRotation = 0.0;
            bool largeArc = false;
            bool sweep = false;
            QPointF end;
            while (scanner.hasNumber()) {
                if (!scanner.readNumber(rx) || !scanner.readNumber(ry)
                    || !scanner.readNumber(xRotation) || !scanner.readFlag(largeArc)
                    || !scanner.readFlag(sweep) || !scanner.readPoint(end)) {
                    ctx.error = QStringLiteral("This SVG does not contain a valid vector path.");
                    return false;
                }
                end = makeAbsolute(end, relative);
                appendArc(ctx.path, xf, current, rx, ry, xRotation, largeArc, sweep, end);
                current = end;
            }
            if (hasInvalidTrailingData())
                return false;
            hasLastCubic = false;
            hasLastQuad = false;
            continue;
        }

        if (op == QLatin1Char('M')) {
            QPointF p;
            if (!scanner.readPoint(p)) {
                ctx.error = QStringLiteral("This SVG does not contain a valid vector path.");
                return false;
            }
            current = makeAbsolute(p, relative);
            subPathStart = current;
            appendMove(ctx.path, xf, current);
            hasLastCubic = false;
            hasLastQuad = false;

            while (scanner.hasNumber()) {
                if (!scanner.readPoint(p)) {
                    ctx.error = QStringLiteral("This SVG does not contain a valid vector path.");
                    return false;
                }
                current = makeAbsolute(p, relative);
                appendLine(ctx.path, xf, current);
            }
            if (hasInvalidTrailingData())
                return false;
            command = relative ? QLatin1Char('l') : QLatin1Char('L');
            continue;
        }

        if (op == QLatin1Char('Z')) {
            appendClose(ctx);
            current = subPathStart;
            hasLastCubic = false;
            hasLastQuad = false;
            command = QChar();
            continue;
        }

        if (op == QLatin1Char('L')) {
            QPointF p;
            while (scanner.hasNumber()) {
                if (!scanner.readPoint(p)) {
                    ctx.error = QStringLiteral("This SVG does not contain a valid vector path.");
                    return false;
                }
                current = makeAbsolute(p, relative);
                appendLine(ctx.path, xf, current);
            }
            if (hasInvalidTrailingData())
                return false;
            hasLastCubic = false;
            hasLastQuad = false;
            continue;
        }

        if (op == QLatin1Char('H')) {
            double x = 0.0;
            while (scanner.hasNumber()) {
                if (!scanner.readNumber(x)) {
                    ctx.error = QStringLiteral("This SVG does not contain a valid vector path.");
                    return false;
                }
                current.setX(relative ? current.x() + x : x);
                appendLine(ctx.path, xf, current);
            }
            if (hasInvalidTrailingData())
                return false;
            hasLastCubic = false;
            hasLastQuad = false;
            continue;
        }

        if (op == QLatin1Char('V')) {
            double y = 0.0;
            while (scanner.hasNumber()) {
                if (!scanner.readNumber(y)) {
                    ctx.error = QStringLiteral("This SVG does not contain a valid vector path.");
                    return false;
                }
                current.setY(relative ? current.y() + y : y);
                appendLine(ctx.path, xf, current);
            }
            if (hasInvalidTrailingData())
                return false;
            hasLastCubic = false;
            hasLastQuad = false;
            continue;
        }

        if (op == QLatin1Char('C')) {
            QPointF c1;
            QPointF c2;
            QPointF end;
            while (scanner.hasNumber()) {
                if (!scanner.readPoint(c1) || !scanner.readPoint(c2) || !scanner.readPoint(end)) {
                    ctx.error = QStringLiteral("This SVG does not contain a valid vector path.");
                    return false;
                }
                c1 = makeAbsolute(c1, relative);
                c2 = makeAbsolute(c2, relative);
                end = makeAbsolute(end, relative);
                appendCubic(ctx.path, xf, c1, c2, end);
                current = end;
                lastCubicControl = c2;
                hasLastCubic = true;
                hasLastQuad = false;
            }
            if (hasInvalidTrailingData())
                return false;
            continue;
        }

        if (op == QLatin1Char('S')) {
            QPointF c2;
            QPointF end;
            while (scanner.hasNumber()) {
                if (!scanner.readPoint(c2) || !scanner.readPoint(end)) {
                    ctx.error = QStringLiteral("This SVG does not contain a valid vector path.");
                    return false;
                }
                const QPointF c1 = hasLastCubic ? current + (current - lastCubicControl) : current;
                c2 = makeAbsolute(c2, relative);
                end = makeAbsolute(end, relative);
                appendCubic(ctx.path, xf, c1, c2, end);
                current = end;
                lastCubicControl = c2;
                hasLastCubic = true;
                hasLastQuad = false;
            }
            if (hasInvalidTrailingData())
                return false;
            continue;
        }

        if (op == QLatin1Char('Q')) {
            QPointF c;
            QPointF end;
            while (scanner.hasNumber()) {
                if (!scanner.readPoint(c) || !scanner.readPoint(end)) {
                    ctx.error = QStringLiteral("This SVG does not contain a valid vector path.");
                    return false;
                }
                c = makeAbsolute(c, relative);
                end = makeAbsolute(end, relative);
                appendQuad(ctx.path, xf, c, end);
                current = end;
                lastQuadControl = c;
                hasLastQuad = true;
                hasLastCubic = false;
            }
            if (hasInvalidTrailingData())
                return false;
            continue;
        }

        if (op == QLatin1Char('T')) {
            QPointF end;
            while (scanner.hasNumber()) {
                if (!scanner.readPoint(end)) {
                    ctx.error = QStringLiteral("This SVG does not contain a valid vector path.");
                    return false;
                }
                const QPointF c = hasLastQuad ? current + (current - lastQuadControl) : current;
                end = makeAbsolute(end, relative);
                appendQuad(ctx.path, xf, c, end);
                current = end;
                lastQuadControl = c;
                hasLastQuad = true;
                hasLastCubic = false;
            }
            if (hasInvalidTrailingData())
                return false;
            continue;
        }

        ctx.error = QStringLiteral("This SVG contains unsupported features.");
        return false;
    }

    return true;
}

QVector<QPointF> parsePoints(const QString& points)
{
    QVector<QPointF> out;
    NumberScanner scanner(points);
    while (scanner.hasMore()) {
        QPointF p;
        if (!scanner.readPoint(p))
            return {};
        out.push_back(p);
    }
    return out;
}

QRectF parseViewBox(const QString& value)
{
    NumberScanner scanner(value);
    double x = 0.0;
    double y = 0.0;
    double w = 0.0;
    double h = 0.0;
    if (!scanner.readNumber(x) || !scanner.readNumber(y)
        || !scanner.readNumber(w) || !scanner.readNumber(h)) {
        return {};
    }
    return QRectF(x, y, w, h);
}

QTransform parseTransform(const QString& value)
{
    QTransform result;
    int pos = 0;
    const QRegularExpression itemRe(QStringLiteral("([A-Za-z]+)\\s*\\(([^)]*)\\)"));
    auto match = itemRe.match(value, pos);
    while (match.hasMatch()) {
        const QString name = match.captured(1).toLower();
        // The bare `transform=""` attribute only ever carries unitless
        // numbers, but this function now also resolves CSS `transform:`
        // (isPresentationProperty() added it to the cascade so a style= or
        // stylesheet value wins like any other property), and CSS Transforms
        // requires a unit on a length -- "translate(5px, 5px)" -- so
        // NumberScanner, which only reads bare numbers, would read "5" and
        // then choke on "px", silently dropping every argument after it
        // (one `translate()` axis moving and the other staying put, with no
        // error at all). 1 CSS px is 1 SVG user unit by definition and SVG's
        // own unitless rotate()/skewX()/skewY() angle is already degrees, so
        // dropping either suffix is exact, not an approximation -- rad/grad/
        // turn (legal on a CSS angle, rare in practice) are not handled: that
        // would need an actual conversion, not just removing text.
        QString argsText = match.captured(2);
        argsText.remove(QRegularExpression(QStringLiteral("px|deg"),
                                           QRegularExpression::CaseInsensitiveOption));
        NumberScanner scanner(argsText);
        QVector<double> args;
        while (scanner.hasMore()) {
            double n = 0.0;
            if (!scanner.readNumber(n))
                break;
            args.push_back(n);
        }

        QTransform op;
        if (name == QLatin1String("matrix") && args.size() >= 6) {
            op.setMatrix(args[0], args[1], 0.0,
                         args[2], args[3], 0.0,
                         args[4], args[5], 1.0);
        } else if (name == QLatin1String("translate") && !args.isEmpty()) {
            op.translate(args[0], args.size() >= 2 ? args[1] : 0.0);
        } else if (name == QLatin1String("scale") && !args.isEmpty()) {
            op.scale(args[0], args.size() >= 2 ? args[1] : args[0]);
        } else if (name == QLatin1String("rotate") && !args.isEmpty()) {
            if (args.size() >= 3) {
                op.translate(args[1], args[2]);
                op.rotate(args[0]);
                op.translate(-args[1], -args[2]);
            } else {
                op.rotate(args[0]);
            }
        } else if (name == QLatin1String("skewx") && !args.isEmpty()) {
            // SVG: skewX(a) == matrix(1,0,tan(a),1,0,0) -- same (a,b,c,d,e,f)
            // -> setMatrix(a,b,0,c,d,0,e,f,1) mapping the "matrix" branch
            // above uses, just with the function's own coefficients.
            op.setMatrix(1.0, 0.0, 0.0,
                         std::tan(args[0] * M_PI / 180.0), 1.0, 0.0,
                         0.0, 0.0, 1.0);
        } else if (name == QLatin1String("skewy") && !args.isEmpty()) {
            // skewY(a) == matrix(1,tan(a),0,1,0,0).
            op.setMatrix(1.0, std::tan(args[0] * M_PI / 180.0), 0.0,
                         0.0, 1.0, 0.0,
                         0.0, 0.0, 1.0);
        }

        result = result * op;
        pos = match.capturedEnd();
        match = itemRe.match(value, pos);
    }
    return result;
}

// ── The SVG style cascade ───────────────────────────────────────────────────
// Three sources feed every property, and SVG 1.1 §6.4 fixes their order:
// a presentation attribute acts as an author rule of specificity zero at the
// START of the author stylesheet, so the stylesheet beats it, and an inline
// style="" beats the stylesheet. !important re-sorts the last two above
// everything that is not important.
//
// The declarations are collected into a MAP first and only then interpreted,
// which is the part the previous reader got wrong: it applied each
// declaration to the style as it went, so `fill-opacity: .5` followed by
// `fill: red` wiped the alpha the first one had just set. `fill` and
// `fill-opacity` are independent properties in CSS; resolving the map first
// is what makes their written order stop mattering.

// A CSS property name is ASCII-case-insensitive; a VALUE is not, except for
// the keywords. Values are kept verbatim here (a url(#id) is case-sensitive)
// and lower-cased at the one place that compares against a keyword.
using DeclarationMap = QHash<QString, QString>;

// The SVG presentation attributes this importer can act on. A presentation
// attribute only counts when it is one of these NAMES -- `d` and `id` are
// plain attributes, never stylable, and feeding them into the cascade would
// make `[d]` a style source.
//
// `transform` and `clip-path` DO belong here even though SVG 1.1 treated
// `transform` as attribute-only: CSS Transforms (which SVG2 adopted) makes
// both genuinely stylable, and real files from web-based tools set either
// through `style=""` or a stylesheet class rather than the bare attribute.
// Nothing downstream INTERPRETS them through resolveStyle() the way fill or
// stroke is interpreted -- they ride in `resolved` for parseElementInner()/
// parseElementCollecting() to read directly -- so adding them here only
// decides which of the three sources (attribute, sheet, inline) wins; it
// changes nothing about what the values mean.
bool isPresentationProperty(const QString& name)
{
    static const QSet<QString> kNames = {
        QStringLiteral("fill"),          QStringLiteral("fill-rule"),
        QStringLiteral("fill-opacity"),  QStringLiteral("stroke"),
        QStringLiteral("stroke-width"),  QStringLiteral("stroke-opacity"),
        QStringLiteral("opacity"),       QStringLiteral("display"),
        QStringLiteral("visibility"),    QStringLiteral("color"),
        QStringLiteral("transform"),     QStringLiteral("clip-path"),
    };
    return kNames.contains(name);
}

// `a: b; c: d` -> the map. Splitting on ';' is safe for the properties above
// (none of their values may contain one) and is what an inline style
// attribute is; the STYLESHEET never comes through here -- Lexbor's tokenizer
// splits that one, which is why a url() holding a brace or a semicolon no
// longer breaks a rule.
void addInlineDeclarations(const QString& style, bool important, DeclarationMap& out)
{
    for (const QString& declaration : style.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        const int colon = declaration.indexOf(QLatin1Char(':'));
        if (colon <= 0) continue;
        QString value = declaration.mid(colon + 1).trimmed();
        const bool isImportant = value.endsWith(QLatin1String("!important"), Qt::CaseInsensitive);
        if (isImportant)
            value = value.left(value.size() - 10).trimmed();
        if (isImportant != important || value.isEmpty()) continue;
        out.insert(declaration.left(colon).trimmed().toLower(), value);
    }
}

// Absolute CSS lengths in SVG USER UNITS, at the 96 dpi the CSS absolute
// units are defined against -- the conversion every SVG renderer applies.
// Returns false for a relative unit (%, em, ex, rem, ch, vw, …), whose
// reference this importer does not track: the declaration is then left alone
// rather than silently read as its bare number, which is how
// `stroke-width: 50%` used to become 50 user units.
//
// This is why the previous reader lost `stroke-width: 0.25mm` entirely: a
// plain toDouble() on "0.25mm" fails, so the width stayed at the inherited
// value and a hairline imported as a slab.
bool lengthToUserUnits(const QString& raw, double& out)
{
    const QString text = raw.trimmed().toLower();
    if (text.isEmpty()) return false;

    static const struct { const char* suffix; double perUnit; } kUnits[] = {
        {"px", 1.0},
        {"in", 96.0},
        {"cm", 96.0 / 2.54},
        {"mm", 96.0 / 25.4},
        {"q",  96.0 / 101.6},
        {"pt", 96.0 / 72.0},
        {"pc", 96.0 / 6.0},
    };
    for (const auto& unit : kUnits) {
        const QString suffix = QString::fromLatin1(unit.suffix);
        if (!text.endsWith(suffix)) continue;
        bool ok = false;
        const double value = text.left(text.size() - suffix.size()).trimmed().toDouble(&ok);
        if (!ok) return false;
        out = value * unit.perUnit;
        return true;
    }

    bool ok = false;
    const double value = text.toDouble(&ok);
    if (!ok) return false;    // a relative unit, or not a length at all
    out = value;              // bare number: already user units
    return true;
}

// An SVG paint colour. QColor::fromString covers the SVG colour keywords and
// the #rgb/#rrggbb forms but NOT the functional ones, so rgb()/rgba() are
// parsed here -- CorelDRAW and several web toolchains emit them, and an
// unparsed colour falls back to SVG's initial black, which on a cut file is
// the difference between "this contour is engraved" and "this contour is not
// drawn at all".
//
// `statedAlpha` reports whether the VALUE carried its own alpha. It decides
// whether the caller may keep the inherited alpha: in SVG 1.1 a paint value
// has no alpha at all (`fill-opacity` owns it, and it INHERITS), so
// `<g fill-opacity=".5"><path fill="red">` has to come out half transparent
// -- while an explicit rgba()/#rrggbbaa is the author stating the alpha here
// and now, which fill-opacity then multiplies rather than replaces.
bool parseSvgColor(const QString& raw, QColor& out, bool* statedAlpha = nullptr)
{
    const QString text = raw.trimmed();
    if (statedAlpha) *statedAlpha = false;
    if (text.isEmpty()) return false;

    // CSS Color 4's 8-digit hex is #RRGGBBAA. Qt reads a 9-character hex
    // string as #AARRGGBB -- the opposite order -- so handing this one to
    // QColor would swap the red and alpha channels and paint a half-
    // transparent red as an opaque dark blue.
    if (text.size() == 9 && text.startsWith(QLatin1Char('#'))) {
        bool ok = false;
        const uint packed = text.mid(1).toUInt(&ok, 16);
        if (ok) {
            out = QColor(static_cast<int>((packed >> 24) & 0xff),
                         static_cast<int>((packed >> 16) & 0xff),
                         static_cast<int>((packed >> 8) & 0xff),
                         static_cast<int>(packed & 0xff));
            if (statedAlpha) *statedAlpha = true;
            return true;
        }
        return false;
    }

    if (text.startsWith(QLatin1String("rgb("), Qt::CaseInsensitive)
        || text.startsWith(QLatin1String("rgba("), Qt::CaseInsensitive)) {
        const int open = text.indexOf(QLatin1Char('('));
        const int close = text.lastIndexOf(QLatin1Char(')'));
        if (open < 0 || close <= open) return false;
        static const QRegularExpression separators(QStringLiteral("[,/\\s]+"));
        const QStringList parts = text.mid(open + 1, close - open - 1)
                                      .split(separators, Qt::SkipEmptyParts);
        if (parts.size() < 3) return false;

        int channels[3] = {0, 0, 0};
        for (int i = 0; i < 3; ++i) {
            QString part = parts[i].trimmed();
            const bool percent = part.endsWith(QLatin1Char('%'));
            if (percent) part.chop(1);
            bool ok = false;
            const double value = part.toDouble(&ok);
            if (!ok) return false;
            // value / 100 * 255 rather than value * 2.55: 50 * 2.55 is
            // 127.49999999999999 in binary floating point, so the rounded
            // result would be 127 where CSS says 128.
            channels[i] = std::clamp(
                static_cast<int>((percent ? value / 100.0 * 255.0 : value) + 0.5), 0, 255);
        }
        int alpha = 255;
        if (parts.size() >= 4) {
            QString part = parts[3].trimmed();
            const bool percent = part.endsWith(QLatin1Char('%'));
            if (percent) part.chop(1);
            bool ok = false;
            const double value = part.toDouble(&ok);
            if (ok) {
                alpha = std::clamp(
                    static_cast<int>((percent ? value / 100.0 : value) * 255.0 + 0.5), 0, 255);
                if (statedAlpha) *statedAlpha = true;
            }
        }
        out = QColor(channels[0], channels[1], channels[2], alpha);
        return true;
    }

    const QColor color(text);
    if (!color.isValid()) return false;
    out = color;
    return true;
}

// `inherit` / `initial` / `unset` / `revert`. All four mean "do not take this
// declaration's word for it", and for every property here the right answer is
// the inherited value the resolve already started from -- `fill`, `stroke`,
// `fill-rule`, `stroke-width` and `color` are all inherited properties, so
// inherit and unset coincide, and `initial`/`revert` on a freshly-inherited
// style differ only in a case this model has no field for.
bool isCssWideKeyword(const QString& lowered)
{
    return lowered == QLatin1String("inherit") || lowered == QLatin1String("initial")
        || lowered == QLatin1String("unset") || lowered == QLatin1String("revert");
}

// Does the resolved paint point at a paint SERVER (a gradient or pattern)?
// Those are references into <defs>, which this importer does not resolve.
// For a cutting app the geometry is what matters, not the cosmetic colour, so
// this is a STYLE diagnostic, never a reason to drop the shape: the caller
// counts it and lets resolveStyle()'s own fallback stand (a url() value fails
// parseSvgColor() same as any other unreadable colour, so the paint already
// comes out as whatever was inherited -- see resolvePaint() above). Checked
// on the RESOLVED value rather than on the raw attributes, so a gradient that
// arrives through a stylesheet class is caught too -- the previous reader
// scanned the attribute text and the class's declarations separately, and
// missed the case where a more specific rule had REPLACED the url() with a
// plain colour (flagging a shape that was actually fine).
bool paintIsUnsupportedServer(const DeclarationMap& declarations)
{
    for (const QString& property : {QStringLiteral("fill"), QStringLiteral("stroke")}) {
        const QString value = declarations.value(property);
        if (value.contains(QLatin1String("url("), Qt::CaseInsensitive))
            return true;
    }
    return false;
}

// Collects every declaration that applies to the element, in cascade order,
// into one map. Later insertions overwrite earlier ones, so the map holds the
// WINNER per property once this returns.
DeclarationMap collectDeclarations(const QXmlStreamAttributes& attrs,
                                   const SvgCssStyleSheet& styleSheet,
                                   const std::vector<SvgCssStyleSheet::Element>& trail)
{
    DeclarationMap declarations;
    const QString inlineStyle = attrs.value(QStringLiteral("style")).toString();
    const auto sheetDeclarations =
        styleSheet.isEmpty() ? std::vector<SvgCssStyleSheet::Declaration>()
                             : styleSheet.declarationsFor(trail);

    // 1. presentation attributes — specificity zero, before the stylesheet
    for (const auto& attr : attrs) {
        const QString name = attr.name().toString().toLower();
        if (isPresentationProperty(name))
            declarations.insert(name, attr.value().toString().trimmed());
    }
    // 2. the author stylesheet, already sorted weakest-first
    for (const auto& declaration : sheetDeclarations) {
        if (!declaration.important)
            declarations.insert(declaration.property, declaration.value);
    }
    // 3. the inline style attribute
    addInlineDeclarations(inlineStyle, /*important=*/false, declarations);
    // 4. !important in the stylesheet
    for (const auto& declaration : sheetDeclarations) {
        if (declaration.important)
            declarations.insert(declaration.property, declaration.value);
    }
    // 5. !important inline — the top of the cascade
    addInlineDeclarations(inlineStyle, /*important=*/true, declarations);

    return declarations;
}

// The resolved style, from the inherited `parent` plus whatever the element's
// own cascade says. `trail` must already have this element at its back.
SvgStyle resolveStyle(const QXmlStreamAttributes& attrs, SvgStyle parent,
                      const SvgCssStyleSheet& styleSheet,
                      const std::vector<SvgCssStyleSheet::Element>& trail,
                      DeclarationMap* resolvedOut = nullptr)
{
    const DeclarationMap declarations = collectDeclarations(attrs, styleSheet, trail);
    if (resolvedOut) *resolvedOut = declarations;

    // `color` first: `fill: currentColor` reads it, and CSS says currentColor
    // resolves against the element's OWN computed color, not its parent's.
    const auto stated = [&declarations](const QString& property, QString& value) {
        const auto it = declarations.constFind(property);
        if (it == declarations.constEnd()) return false;
        value = it.value().trimmed();
        if (value.isEmpty() || isCssWideKeyword(value.toLower())) return false;
        return true;
    };

    QString value;
    if (stated(QStringLiteral("color"), value)) {
        QColor color;
        if (parseSvgColor(value, color))
            parent.currentColor = color;
    }

    // Paint. `none` disables it; `currentColor` takes the computed color;
    // anything else is a colour. An UNPARSEABLE value leaves the inherited
    // paint alone rather than forcing black, because "I could not read this"
    // and "the author asked for black" are different answers.
    const auto resolvePaint = [&](const QString& property, bool& enabled, QColor& color) {
        QString raw;
        if (!stated(property, raw)) return;
        const QString lowered = raw.toLower();
        if (lowered == QLatin1String("none")) {
            enabled = false;
            return;
        }
        if (lowered == QLatin1String("currentcolor")) {
            enabled = true;
            color = parent.currentColor;
            return;
        }
        QColor parsed;
        bool statedAlpha = false;
        if (parseSvgColor(raw, parsed, &statedAlpha)) {
            enabled = true;
            // An SVG 1.1 paint value carries no alpha -- fill-opacity does,
            // and it inherits -- so a colour that states none keeps the
            // inherited alpha rather than resetting to opaque. A value that
            // DOES state one (rgba(), #rrggbbaa) is the author overriding it.
            if (!statedAlpha)
                parsed.setAlpha(color.alpha());
            color = parsed;
        }
    };
    resolvePaint(QStringLiteral("fill"), parent.fillEnabled, parent.fillColor);
    resolvePaint(QStringLiteral("stroke"), parent.strokeEnabled, parent.strokeColor);

    if (stated(QStringLiteral("fill-rule"), value)) {
        parent.fillRule = value.compare(QLatin1String("evenodd"), Qt::CaseInsensitive) == 0
            ? Qt::OddEvenFill
            : Qt::WindingFill;
    }

    if (stated(QStringLiteral("stroke-width"), value)) {
        double width = 0.0;
        if (lengthToUserUnits(value, width) && width >= 0.0)
            parent.strokeWidth = width;
    }

    // `opacity` is the ELEMENT's opacity, not a paint opacity, and Hazor has
    // no per-object opacity on a shape layer's style -- so it is folded into
    // both paints, which is exact for a single-paint element and an
    // approximation for one that is both filled and stroked (the two should
    // composite together and then fade as a group). fill-opacity and
    // stroke-opacity are the real per-paint ones and multiply on top.
    const auto alphaOf = [&](const QString& property, double& factor) {
        QString raw;
        if (!stated(property, raw)) return;
        const bool percent = raw.endsWith(QLatin1Char('%'));
        if (percent) raw.chop(1);
        bool ok = false;
        const double parsed = raw.toDouble(&ok);
        if (ok)
            factor *= std::clamp(percent ? parsed / 100.0 : parsed, 0.0, 1.0);
    };
    double fillFactor = 1.0;
    double strokeFactor = 1.0;
    alphaOf(QStringLiteral("opacity"), fillFactor);
    strokeFactor = fillFactor;
    alphaOf(QStringLiteral("fill-opacity"), fillFactor);
    alphaOf(QStringLiteral("stroke-opacity"), strokeFactor);
    if (fillFactor < 1.0)
        parent.fillColor.setAlpha(std::clamp(
            static_cast<int>(parent.fillColor.alpha() * fillFactor + 0.5), 0, 255));
    if (strokeFactor < 1.0)
        parent.strokeColor.setAlpha(std::clamp(
            static_cast<int>(parent.strokeColor.alpha() * strokeFactor + 0.5), 0, 255));

    // display:none removes the element; visibility:hidden/collapse keeps its
    // box but paints nothing. For an importer both mean "not drawn", and the
    // node carries one visible flag -- see SvgStyle::displayed.
    parent.displayed = true;
    if (stated(QStringLiteral("display"), value)
        && value.compare(QLatin1String("none"), Qt::CaseInsensitive) == 0)
        parent.displayed = false;
    if (stated(QStringLiteral("visibility"), value)
        && (value.compare(QLatin1String("hidden"), Qt::CaseInsensitive) == 0
            || value.compare(QLatin1String("collapse"), Qt::CaseInsensitive) == 0))
        parent.displayed = false;

    return parent;
}

// The element as the CSS matcher has to see it. SVG is XML, so names stay
// case-sensitive; a namespace prefix is dropped because QXmlStreamReader
// already reports the local name and a selector addressing `svg|path` is
// matched on `path`.
SvgCssStyleSheet::Element cssElementFor(const QString& name,
                                        const QXmlStreamAttributes& attrs)
{
    SvgCssStyleSheet::Element element;
    element.tag = name;
    element.id = attrs.value(QStringLiteral("id")).toString();
    static const QRegularExpression whitespace(QStringLiteral("\\s+"));
    element.classes = attrs.value(QStringLiteral("class")).toString()
                          .split(whitespace, Qt::SkipEmptyParts);
    element.attributes.reserve(static_cast<std::size_t>(attrs.size()));
    for (const auto& attr : attrs) {
        element.attributes.emplace_back(attr.name().toString(),
                                        attr.value().toString());
    }
    return element;
}

void appendRect(SvgParseContext& ctx, const QTransform& xf, QRectF r, double rx, double ry)
{
    if (r.width() <= 0.0 || r.height() <= 0.0)
        return;
    rx = std::clamp(rx, 0.0, r.width() * 0.5);
    ry = std::clamp(ry, 0.0, r.height() * 0.5);
    if (rx <= 0.0 || ry <= 0.0) {
        appendMove(ctx.path, xf, r.topLeft());
        appendLine(ctx.path, xf, r.topRight());
        appendLine(ctx.path, xf, r.bottomRight());
        appendLine(ctx.path, xf, r.bottomLeft());
        appendClose(ctx);
        return;
    }

    const double ox = rx * kCircleKappa;
    const double oy = ry * kCircleKappa;
    appendMove(ctx.path, xf, QPointF(r.left() + rx, r.top()));
    appendLine(ctx.path, xf, QPointF(r.right() - rx, r.top()));
    appendCubic(ctx.path, xf,
                QPointF(r.right() - rx + ox, r.top()),
                QPointF(r.right(), r.top() + ry - oy),
                QPointF(r.right(), r.top() + ry));
    appendLine(ctx.path, xf, QPointF(r.right(), r.bottom() - ry));
    appendCubic(ctx.path, xf,
                QPointF(r.right(), r.bottom() - ry + oy),
                QPointF(r.right() - rx + ox, r.bottom()),
                QPointF(r.right() - rx, r.bottom()));
    appendLine(ctx.path, xf, QPointF(r.left() + rx, r.bottom()));
    appendCubic(ctx.path, xf,
                QPointF(r.left() + rx - ox, r.bottom()),
                QPointF(r.left(), r.bottom() - ry + oy),
                QPointF(r.left(), r.bottom() - ry));
    appendLine(ctx.path, xf, QPointF(r.left(), r.top() + ry));
    appendCubic(ctx.path, xf,
                QPointF(r.left(), r.top() + ry - oy),
                QPointF(r.left() + rx - ox, r.top()),
                QPointF(r.left() + rx, r.top()));
    appendClose(ctx);
}

void appendEllipse(SvgParseContext& ctx,
                   const QTransform& xf,
                   const QPointF& center,
                   double rx,
                   double ry)
{
    if (rx <= 0.0 || ry <= 0.0)
        return;
    const double ox = rx * kCircleKappa;
    const double oy = ry * kCircleKappa;
    appendMove(ctx.path, xf, QPointF(center.x(), center.y() - ry));
    appendCubic(ctx.path, xf,
                QPointF(center.x() + ox, center.y() - ry),
                QPointF(center.x() + rx, center.y() - oy),
                QPointF(center.x() + rx, center.y()));
    appendCubic(ctx.path, xf,
                QPointF(center.x() + rx, center.y() + oy),
                QPointF(center.x() + ox, center.y() + ry),
                QPointF(center.x(), center.y() + ry));
    appendCubic(ctx.path, xf,
                QPointF(center.x() - ox, center.y() + ry),
                QPointF(center.x() - rx, center.y() + oy),
                QPointF(center.x() - rx, center.y()));
    appendCubic(ctx.path, xf,
                QPointF(center.x() - rx, center.y() - oy),
                QPointF(center.x() - ox, center.y() - ry),
                QPointF(center.x(), center.y() - ry));
    appendClose(ctx);
}

// Forward declaration: the recursive descent below calls the wrapper, which
// is what performs the per-element slicing for document import.
void parseElement(QXmlStreamReader& xml, SvgParseContext& ctx,
                  const QTransform& parentTransform, const SvgStyle& parentStyle);

// `style` and `resolved` are this element's OWN resolved style and winning
// declarations, computed once by parseElement(). They are passed in rather
// than recomputed here because the resolve is not idempotent: `opacity` and
// `fill-opacity` MULTIPLY into the paint alpha, so resolving the same element
// twice halved it twice -- a 50% fill imported at 25%.
void parseElementInner(QXmlStreamReader& xml,
                       SvgParseContext& ctx,
                       const QTransform& parentTransform,
                       const SvgStyle& style,
                       const DeclarationMap& resolved)
{
    if (!ctx.error.isEmpty())
        return;

    const QString name = xml.name().toString();
    const QXmlStreamAttributes attrs = xml.attributes();
    // `resolved` already carries the attribute's own value at cascade
    // priority zero (isPresentationProperty() lists "transform"), so this
    // reads whichever of the attribute, the stylesheet or an inline style=
    // actually won -- not just the bare XML attribute.
    QTransform transform = parentTransform * parseTransform(resolved.value(QStringLiteral("transform")));

    if (name == QLatin1String("svg")) {
        double widthMm = 0.0;
        double heightMm = 0.0;
        if (lengthToMm(attrString(attrs, QStringLiteral("width")), widthMm)
            && lengthToMm(attrString(attrs, QStringLiteral("height")), heightMm)) {
            ctx.physicalSizeMm = QSizeF(widthMm, heightMm);
            ctx.hasPhysicalSize = true;
        }
        const QRectF viewBox = parseViewBox(attrString(attrs, QStringLiteral("viewBox")));
        if (viewBox.isValid() && viewBox.width() > 0.0 && viewBox.height() > 0.0) {
            ctx.viewBox = viewBox;
            ctx.hasViewBox = true;
        } else {
            const double w = attrDouble(attrs, QStringLiteral("width"));
            const double h = attrDouble(attrs, QStringLiteral("height"));
            if (w > 0.0 && h > 0.0) {
                ctx.viewBox = QRectF(0.0, 0.0, w, h);
                ctx.hasViewBox = true;
            }
        }

        while (xml.readNextStartElement())
            parseElement(xml, ctx, transform, style);
        return;
    }

    // `<a>` is a hyperlink wrapper with no rendering effect of its own --
    // SVG 1.1 says it is transparent to geometry, the same way `<g>` is.
    if (name == QLatin1String("g") || name == QLatin1String("a")) {
        while (xml.readNextStartElement())
            parseElement(xml, ctx, transform, style);
        return;
    }

    if (name == QLatin1String("switch")) {
        // `<switch>` draws exactly ONE child -- the first whose
        // requiredFeatures/requiredExtensions/systemLanguage test this
        // importer can evaluate, which is none of them, so a conforming
        // file's universal fallback (the child that states none of the
        // three) is what actually gets picked. Capturing every child up
        // front (rather than committing to the first one seen) is what
        // makes that possible without a second parse of the file: a
        // forward-only reader cannot un-skip an earlier child once a later
        // one turns out to be the one wanted.
        //
        // Falling back to the first child when NO fallback is stated is
        // deliberate too: the alternative, drawing nothing, discards real
        // geometry on a guess the file never resolved either way, and
        // drawing every child would double geometry the file authored as
        // mutually exclusive alternatives -- a worse failure on a cut file
        // than picking the "wrong" one.
        QByteArray fallbackChild;
        QByteArray firstChild;
        while (xml.readNextStartElement()) {
            const bool hasTest = xml.attributes().hasAttribute(QStringLiteral("requiredFeatures"))
                || xml.attributes().hasAttribute(QStringLiteral("requiredExtensions"))
                || xml.attributes().hasAttribute(QStringLiteral("systemLanguage"));
            QByteArray captured;
            {
                QXmlStreamWriter writer(&captured);
                int depth = 0;
                for (;;) {
                    writer.writeCurrentToken(xml);
                    if (xml.tokenType() == QXmlStreamReader::StartElement)
                        ++depth;
                    else if (xml.tokenType() == QXmlStreamReader::EndElement && --depth == 0)
                        break;
                    if (xml.atEnd() || xml.hasError())
                        break;
                    xml.readNext();
                }
            }
            if (firstChild.isEmpty())
                firstChild = captured;
            if (fallbackChild.isEmpty() && !hasTest)
                fallbackChild = captured;
        }
        const QByteArray& chosen = !fallbackChild.isEmpty() ? fallbackChild : firstChild;
        if (!chosen.isEmpty()) {
            QXmlStreamReader picked(chosen);
            picked.setNamespaceProcessing(false);
            if (picked.readNextStartElement())
                parseElement(picked, ctx, transform, style);
        }
        return;
    }

    if (name == QLatin1String("use")) {
        QString href = attrString(attrs, QStringLiteral("href"));
        if (href.isEmpty())
            href = attrString(attrs, QStringLiteral("xlink:href"));
        if (!href.startsWith(QLatin1Char('#'))) {
            // No local target: either the attribute is absent (an empty
            // <use> is valid SVG) or it points at ANOTHER file
            // ("other.svg#id"), which this importer does not fetch. Neither
            // is an error on this document.
            xml.skipCurrentElement();
            return;
        }
        const QString targetId = href.mid(1);
        const auto fragmentIt = ctx.idIndex.constFind(targetId);
        if (fragmentIt == ctx.idIndex.constEnd() || ctx.resolvingIds.contains(targetId)) {
            // Unknown id, or a cycle (<use> A referencing B referencing A) --
            // either way there is no geometry to stand in for this element.
            ctx.error = QStringLiteral("This SVG contains unsupported features.");
            xml.skipCurrentElement();
            return;
        }

        // SVG 1.1 §5.6: the instance is as if the referenced element were
        // cloned into a <g> at the use site, with x/y acting as that g's
        // translate -- composed with `transform`, which already carries
        // this <use> element's OWN transform (see the top of this
        // function), exactly the way parentTransform composes for every
        // other element.
        const QTransform useTransform = transform
            * QTransform().translate(attrDouble(attrs, QStringLiteral("x")),
                                     attrDouble(attrs, QStringLiteral("y")));

        QXmlStreamReader fragment(fragmentIt.value());
        fragment.setNamespaceProcessing(false);
        if (!fragment.readNextStartElement()) {
            xml.skipCurrentElement();
            return;
        }

        ctx.resolvingIds.insert(targetId);
        if (fragment.name() == QLatin1String("symbol") || fragment.name() == QLatin1String("svg")) {
            // Never drawn on its own (SVG 1.1 §5.5) -- only its CHILDREN
            // are, positioned by whatever referenced it. A <symbol>'s own
            // viewBox, used to additionally scale its content to the
            // <use>'s width/height, is not applied: this importer does not
            // track that mapping for a plain nested <svg> either, and a
            // symbol instanced at a mismatched size is the one residual
            // gap of this feature, called out rather than guessed at.
            const bool needsTrail = !ctx.styleSheet.isEmpty();
            if (needsTrail)
                ctx.cssTrail.push_back(cssElementFor(fragment.name().toString(), fragment.attributes()));
            DeclarationMap containerResolved;
            const SvgStyle containerStyle = resolveStyle(fragment.attributes(), style,
                                                         ctx.styleSheet, ctx.cssTrail, &containerResolved);
            while (fragment.readNextStartElement())
                parseElement(fragment, ctx, useTransform, containerStyle);
            if (needsTrail)
                ctx.cssTrail.pop_back();
        } else {
            parseElement(fragment, ctx, useTransform, style);
        }
        ctx.resolvingIds.remove(targetId);

        xml.skipCurrentElement();
        return;
    }

    // Checked only below this point: a container's own fill is never drawn,
    // only inherited, and a drawable descendant is free to override it with
    // a plain colour. Noted, not refused: the shape still has geometry to
    // cut even though its decorative paint could not be resolved, and
    // resolveStyle() already fell back to the inherited colour for it.
    if (paintIsUnsupportedServer(resolved))
        ++ctx.paintServersSkipped;

    ctx.path.fillRule = style.fillRule;

    if (name == QLatin1String("path")) {
        const QString d = attrString(attrs, QStringLiteral("d"));
        if (d.isEmpty()) {
            ctx.error = QStringLiteral("This SVG does not contain a valid vector path.");
        } else {
            parsePathData(d, transform, ctx);
        }
        xml.skipCurrentElement();
        return;
    }

    if (name == QLatin1String("rect")) {
        const double x = attrDouble(attrs, QStringLiteral("x"));
        const double y = attrDouble(attrs, QStringLiteral("y"));
        const double w = attrDouble(attrs, QStringLiteral("width"));
        const double h = attrDouble(attrs, QStringLiteral("height"));
        double rx = attrDouble(attrs, QStringLiteral("rx"));
        double ry = attrDouble(attrs, QStringLiteral("ry"));
        if (rx <= 0.0) rx = ry;
        if (ry <= 0.0) ry = rx;
        appendRect(ctx, transform, QRectF(x, y, w, h), rx, ry);
        xml.skipCurrentElement();
        return;
    }

    if (name == QLatin1String("circle")) {
        const double r = attrDouble(attrs, QStringLiteral("r"));
        appendEllipse(ctx, transform,
                      QPointF(attrDouble(attrs, QStringLiteral("cx")),
                              attrDouble(attrs, QStringLiteral("cy"))),
                      r,
                      r);
        xml.skipCurrentElement();
        return;
    }

    if (name == QLatin1String("ellipse")) {
        appendEllipse(ctx, transform,
                      QPointF(attrDouble(attrs, QStringLiteral("cx")),
                              attrDouble(attrs, QStringLiteral("cy"))),
                      attrDouble(attrs, QStringLiteral("rx")),
                      attrDouble(attrs, QStringLiteral("ry")));
        xml.skipCurrentElement();
        return;
    }

    if (name == QLatin1String("line")) {
        appendMove(ctx.path, transform,
                   QPointF(attrDouble(attrs, QStringLiteral("x1")),
                           attrDouble(attrs, QStringLiteral("y1"))));
        appendLine(ctx.path, transform,
                   QPointF(attrDouble(attrs, QStringLiteral("x2")),
                           attrDouble(attrs, QStringLiteral("y2"))));
        ctx.hasOpenPath = true;
        xml.skipCurrentElement();
        return;
    }

    if (name == QLatin1String("polyline") || name == QLatin1String("polygon")) {
        const QVector<QPointF> points = parsePoints(attrString(attrs, QStringLiteral("points")));
        if (!points.isEmpty()) {
            appendMove(ctx.path, transform, points.first());
            for (int i = 1; i < points.size(); ++i)
                appendLine(ctx.path, transform, points[i]);
            if (name == QLatin1String("polygon"))
                appendClose(ctx);
            else
                ctx.hasOpenPath = true;
        }
        xml.skipCurrentElement();
        return;
    }

    // Definitions that never draw anything themselves, wherever they sit --
    // the common case is inside <defs>, but the spec does not require that,
    // and a <linearGradient> sitting loose at the top level is exactly as
    // inert as one that is. Skipped quietly: this importer never resolves a
    // url() paint, so these elements produce no geometry and no diagnostic
    // either way, and flagging their mere PRESENCE (rather than a drawable
    // element that actually references one, which paintIsUnsupportedServer
    // already catches) used to fail files that use any of them at all.
    if (name == QLatin1String("defs")
        || name == QLatin1String("title")
        || name == QLatin1String("desc")
        || name == QLatin1String("metadata")
        || name == QLatin1String("mask")
        || name == QLatin1String("clipPath")
        || name == QLatin1String("filter")
        || name == QLatin1String("pattern")
        || name == QLatin1String("symbol")
        || name == QLatin1String("linearGradient")
        || name == QLatin1String("radialGradient")) {
        xml.skipCurrentElement();
        return;
    }

    // Content this importer cannot turn into cut geometry. Recorded as a
    // per-element failure -- parseElementCollecting() (document import)
    // drops just this one element and keeps going; convertFromResource()
    // (one custom-shape icon) has nothing to fall back to and fails outright.
    if (name == QLatin1String("text") || name == QLatin1String("image")) {
        ctx.error = QStringLiteral("This SVG contains unsupported features.");
    }

    xml.skipCurrentElement();
}

// Whether THIS element declares display:none — its OWN state, never its
// ancestors'. SVG suppresses a hidden container's whole subtree, and the
// import reproduces that by hiding the Group node, so each node has to keep
// the flag the file gave it: unhiding the container then restores exactly
// what the children said about themselves, which is what spec §6 requires of
// container state.
// Structure-preserving wrapper.
//
// convertFromResource() wants ONE flattened path and gets the worker's
// behaviour untouched. Document import needs an entry per drawable element
// with its own style and group trail, and gets it by slicing out whatever
// commands the worker just appended — so the path-data grammar, the transform
// composition and the primitive conversions all stay in exactly one place
// instead of being reimplemented for the second caller.
void parseElementCollecting(QXmlStreamReader& xml,
                            SvgParseContext& ctx,
                            const QTransform& parentTransform,
                            const SvgStyle& style,
                            const DeclarationMap& resolved);

// The one place an element's style is resolved, and the one place the CSS
// trail is maintained.
//
// Both, around BOTH modes, for the same reason: the trail is the matcher's
// whole view of the document, and the resolve is not idempotent. An earlier
// arrangement resolved in the collecting wrapper AND again in the worker --
// "deterministic, so the two cannot disagree", which held only while every
// property was assigned absolutely. The moment `opacity` became a MULTIPLIER
// (which is what makes `opacity` and `fill-opacity` compose correctly) the
// second resolve halved an already-halved alpha.
void parseElement(QXmlStreamReader& xml,
                  SvgParseContext& ctx,
                  const QTransform& parentTransform,
                  const SvgStyle& parentStyle)
{
    if (!ctx.error.isEmpty())
        return;
    // The trail is skipped entirely when the file has no stylesheet: with
    // nothing to match, building a descriptor per element would be pure cost,
    // and the overwhelming majority of SVGs style through attributes alone.
    const bool needsTrail = !ctx.styleSheet.isEmpty();
    if (needsTrail)
        ctx.cssTrail.push_back(cssElementFor(xml.name().toString(), xml.attributes()));

    DeclarationMap resolved;
    const SvgStyle style = resolveStyle(xml.attributes(), parentStyle,
                                        ctx.styleSheet, ctx.cssTrail, &resolved);

    if (ctx.collectStructure)
        parseElementCollecting(xml, ctx, parentTransform, style, resolved);
    else
        parseElementInner(xml, ctx, parentTransform, style, resolved);

    if (needsTrail)
        ctx.cssTrail.pop_back();
}

// A clipped region's result is inherently a polygon -- QPainterPath's own
// boolean ops flatten curves internally to compute it (same trade-off
// shape/PathOps.hpp's own boolean tools document), so there is no curve to
// recover afterwards. Commands are emitted as plain LineTo runs rather than
// routed through pathops::fromPainterPath(), which rebuilds curves under a
// document-millimetre tolerance that has no meaning yet at SVG-import time
// (the mm scale is only decided later, in ImageController_Vector.cpp).
VectorPath flattenedPathFromPolygons(const QPainterPath& shape)
{
    VectorPath out;
    for (const QPolygonF& polygon : shape.toSubpathPolygons()) {
        if (polygon.size() < 2)
            continue;
        const bool closed = polygon.size() > 2 && polygon.first() == polygon.last();
        const int count = closed ? polygon.size() - 1 : polygon.size();
        out.commands.push_back(makeMoveTo(polygon.at(0)));
        for (int i = 1; i < count; ++i)
            out.commands.push_back(makeLineTo(polygon.at(i)));
        if (closed)
            out.commands.push_back(makeClosePath());
    }
    return out;
}

// Clips every ImportedVectorElement document import added to ctx.elements
// since `elementsBefore`, in place; one that ends up with no geometry left
// is dropped rather than kept as an empty shape.
//
// Applied to the whole ELEMENTS LIST rather than as one combined command
// range (the simpler thing a lone drawable leaf's clip-path could use,
// since nothing has been copied out of ctx.path yet when its own
// parseElementInner() call returns) because a <g> or a <use> can expand
// into several ALREADY-COMMITTED elements -- each sliced out of ctx.path
// into its own ImportedVectorElement by this same function, for each
// descendant, before the container's own clip-path is even known -- and
// ctx.elements is the one place left that still reflects every one of them
// once that has happened.
void clipElementsSince(SvgParseContext& ctx, std::size_t elementsBefore,
                       const QPainterPath& clipShape)
{
    std::size_t write = elementsBefore;
    for (std::size_t read = elementsBefore; read < ctx.elements.size(); ++read) {
        QPainterPath shape = painterPathFor(ctx.elements[read].path);
        shape.setFillRule(ctx.elements[read].path.fillRule);
        const QPainterPath clipped = shape.intersected(clipShape);
        VectorPath clippedPath = flattenedPathFromPolygons(clipped);
        if (clippedPath.commands.empty())
            continue;
        clippedPath.fillRule = ctx.elements[read].path.fillRule;
        clippedPath.closed = true;
        clippedPath.localBounds = clipped.boundingRect();
        clippedPath.nodeTypes.assign(clippedPath.commands.size(), PathNodeType::Corner);
        ctx.elements[read].path = std::move(clippedPath);
        if (write != read)
            ctx.elements[write] = std::move(ctx.elements[read]);
        ++write;
    }
    ctx.elements.resize(write);
}

// Resolves clip-path="url(#id)" into flattened clip geometry, in
// `elementTransform` -- the FULL transform the clipped element's own
// geometry is already expressed in, parent chain and the element's own
// transform="" both included. That is what `clipPathUnits="userSpaceOnUse"`
// (SVG's default, and the only mode this function resolves) means by "the
// current user coordinate system in place when the clipPath is
// referenced": the <clipPath>'s OWN position in the document does not
// enter into it at all, only the referencing element's.
//
// `clipPathUnits="objectBoundingBox"` is refused (returns false): it scales
// the clip to the clipped element's own bounding box, which does not exist
// yet in this single forward pass over the element's geometry.
bool resolveClipPath(SvgParseContext& ctx, const QString& value,
                     const QTransform& elementTransform, QPainterPath& outClip)
{
    static const QRegularExpression urlRe(
        QStringLiteral("^url\\(\\s*['\"]?#([^'\"\\)\\s]+)['\"]?\\s*\\)$"));
    const auto match = urlRe.match(value);
    if (!match.hasMatch())
        return false;
    const QString id = match.captured(1);
    const auto it = ctx.idIndex.constFind(id);
    if (it == ctx.idIndex.constEnd() || ctx.resolvingIds.contains(id))
        return false;

    QXmlStreamReader fragment(it.value());
    fragment.setNamespaceProcessing(false);
    if (!fragment.readNextStartElement() || fragment.name() != QLatin1String("clipPath"))
        return false;
    if (attrString(fragment.attributes(), QStringLiteral("clipPathUnits"))
            .compare(QLatin1String("objectBoundingBox"), Qt::CaseInsensitive) == 0)
        return false;

    const QTransform clipTransform = elementTransform
        * parseTransform(attrString(fragment.attributes(), QStringLiteral("transform")));

    SvgParseContext clipCtx;
    // clipCtx.styleSheet is deliberately left default/empty: SvgCssStyleSheet
    // is move-only (it owns a Lexbor handle), so sharing the document's own
    // sheet here would mean either cloning it per clip-path resolution or
    // restructuring SvgParseContext to hold it by reference. The only thing
    // a clip-path's content contributes is geometry -- resolveClipPath()
    // never looks at clipCtx.elements' paint -- so the one thing this gives
    // up is a clip CHILD styled through a stylesheet class/selector rather
    // than a plain presentation attribute; its geometry still imports.
    clipCtx.idIndex = ctx.idIndex;
    clipCtx.resolvingIds = ctx.resolvingIds;
    clipCtx.resolvingIds.insert(id);
    while (fragment.readNextStartElement())
        parseElement(fragment, clipCtx, clipTransform, SvgStyle());

    if (!clipCtx.error.isEmpty() || clipCtx.path.commands.empty())
        return false;

    outClip = painterPathFor(clipCtx.path);
    outClip.setFillRule(clipCtx.path.fillRule);
    return true;
}

void parseElementCollecting(QXmlStreamReader& xml,
                            SvgParseContext& ctx,
                            const QTransform& parentTransform,
                            const SvgStyle& style,
                            const DeclarationMap& resolved)
{
    const QString name = xml.name().toString();
    const QXmlStreamAttributes attrs = xml.attributes();
    // Every tag whose parseElementInner() branch works by RECURSING --
    // calling parseElement() again for children or referenced content --
    // rather than appending its own primitive commands directly. Each of
    // those already lands in ctx.elements as its own separate entry by the
    // time this element's own parseElementInner() call returns, so this
    // element must not ALSO turn the same leftover ctx.path range into a
    // second, duplicate entry for itself.
    const bool isContainer = (name == QLatin1String("g")
                              || name == QLatin1String("svg")
                              || name == QLatin1String("a")
                              || name == QLatin1String("switch")
                              || name == QLatin1String("use"));

    QString label = attrString(attrs, QStringLiteral("inkscape:label"));
    if (label.isEmpty())
        label = attrString(attrs, QStringLiteral("id"));

    const bool pushesGroup = (name == QLatin1String("g"));
    if (pushesGroup) {
        ImportedVectorGroupRef group;
        group.serial = ++ctx.groupSerial;
        group.isLayer = attrString(attrs, QStringLiteral("inkscape:groupmode"))
                        == QLatin1String("layer");
        group.label = label.isEmpty()
            ? (group.isLayer ? QStringLiteral("Layer") : QStringLiteral("Group"))
            : label;
        group.visible = style.displayed;
        ctx.groupTrail.push_back(group);
    }

    const std::size_t before = ctx.path.commands.size();
    const std::size_t elementsBefore = ctx.elements.size();
    parseElementInner(xml, ctx, parentTransform, style, resolved);
    const std::size_t after = ctx.path.commands.size();

    if (pushesGroup)
        ctx.groupTrail.pop_back();

    // Document import isolates a failure to the element that caused it:
    // parseElementInner() already consumed this element's own XML content
    // (every branch that sets ctx.error still calls skipCurrentElement()),
    // so the reader is in sync and the walk can simply carry on to the next
    // sibling. Whatever commands this element appended before failing are
    // not a shape anyone asked for -- drop them rather than leave a stray
    // partial path in the shared accumulator. convertFromResource() (the
    // other caller of this parser, collectStructure == false) never reaches
    // this function, so one bad element still fails that single-shape import
    // outright, which is what it wants.
    if (!ctx.error.isEmpty()) {
        ctx.path.commands.resize(before);
        ++ctx.elementsSkipped;
        ctx.error.clear();
        return;
    }

    if (!isContainer && after > before) {
        ImportedVectorElement element;
        element.path.commands.assign(ctx.path.commands.begin() + static_cast<long>(before),
                                     ctx.path.commands.begin() + static_cast<long>(after));
        // Before nodeTypes, which is sized from the command count.
        if (style.fillEnabled)
            closeOpenSubpaths(element.path);
        element.path.nodeTypes.assign(element.path.commands.size(), PathNodeType::Corner);
        element.path.fillRule = style.fillRule;
        element.path.closed = pathops::hasClosedSubpath(element.path);
        element.path.localBounds = painterPathFor(element.path).boundingRect();
        element.style.fillEnabled = style.fillEnabled;
        element.style.fillColor = style.fillColor;
        element.style.strokeEnabled = style.strokeEnabled;
        element.style.strokeColor = style.strokeColor;
        element.style.strokeWidth = style.strokeWidth;
        element.groupTrail = ctx.groupTrail;
        element.name = label;
        element.visible = style.displayed;
        ctx.elements.push_back(std::move(element));
    }

    // clip-path: applied once everything this element expanded into --
    // its own single entry just above, or, for a container/<use>, every
    // descendant entry its children/referenced content already added to
    // ctx.elements inside parseElementInner() -- has landed there. A clip
    // this importer cannot honour (objectBoundingBox units, a missing or
    // cyclic reference) drops the geometry it would have bounded rather
    // than keep it unclipped -- importing whatever the file meant to hide
    // is the wrong failure mode on a cut file.
    const QString clipValue = resolved.value(QStringLiteral("clip-path")).trimmed();
    if (!clipValue.isEmpty() && !isCssWideKeyword(clipValue.toLower())
        && clipValue.compare(QLatin1String("none"), Qt::CaseInsensitive) != 0) {
        const QTransform elementTransform = parentTransform
            * parseTransform(resolved.value(QStringLiteral("transform")));
        QPainterPath clipShape;
        if (resolveClipPath(ctx, clipValue, elementTransform, clipShape)) {
            clipElementsSince(ctx, elementsBefore, clipShape);
        } else {
            ctx.elements.resize(elementsBefore);
            ++ctx.elementsSkipped;
        }
    }
}

QString rectToString(const QRectF& rect)
{
    return QStringLiteral("%1 %2 %3 %4")
        .arg(rect.x())
        .arg(rect.y())
        .arg(rect.width())
        .arg(rect.height());
}

} // namespace

SvgShapeConversionResult SvgShapeConverter::convertFromResource(const QString& resourcePath)
{
    {
        QMutexLocker locker(&conversionCacheMutex());
        const auto it = conversionCache().constFind(resourcePath);
        if (it != conversionCache().constEnd())
            return it.value();
    }

    const auto finish = [&resourcePath](const SvgShapeConversionResult& result) {
        QMutexLocker locker(&conversionCacheMutex());
        conversionCache().insert(resourcePath, result);
        return result;
    };

    SvgShapeConversionResult result;

    QFile file(resourcePath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        result.errorMessage = QStringLiteral("Could not load this custom shape.");
        return finish(result);
    }
    const QByteArray raw = file.readAll();

    SvgParseContext ctx;
    ctx.styleSheet = collectStyleSheets(raw);
    ctx.idIndex = buildIdIndex(raw);

    QXmlStreamReader xml(raw);
    while (xml.readNextStartElement()) {
        if (xml.name() != QLatin1String("svg")) {
            result.errorMessage = QStringLiteral("Could not load this custom shape.");
            return finish(result);
        }
        parseElement(xml, ctx, QTransform(), SvgStyle());
    }

    if (!ctx.error.isEmpty()) {
        result.errorMessage = ctx.error;
        return finish(result);
    }
    if (xml.hasError()) {
        result.errorMessage = QStringLiteral("Could not load this custom shape.");
        return finish(result);
    }
    if (ctx.path.commands.empty()) {
        result.errorMessage = QStringLiteral("This SVG does not contain a valid vector path.");
        return finish(result);
    }

    const QRectF geometryBounds = painterPathFor(ctx.path).boundingRect();
    if (geometryBounds.isEmpty()) {
        result.errorMessage = QStringLiteral("This SVG does not contain a valid vector path.");
        return finish(result);
    }

    ctx.path.localBounds = ctx.hasViewBox ? ctx.viewBox : geometryBounds;
    ctx.path.closed = ctx.hasClosedPath && !ctx.hasOpenPath;

    ShapeData shape;
    shape.path = flipPathY(ctx.path, ctx.path.localBounds);
    shape.metadata.presetId = QStringLiteral("custom-svg-icon");
    shape.metadata.parameters.insert(QStringLiteral("sourceResourcePath"), resourcePath);
    shape.metadata.parameters.insert(QStringLiteral("sourceViewBox"), rectToString(ctx.path.localBounds));
    shape.metadata.parametricEditable = false;

    result.shapeData = shape;
    result.success = true;
    return finish(result);
}

ImportedVectorDocument SvgShapeConverter::convertDocument(const QString& filePath)
{
    ImportedVectorDocument result;

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        result.errorMessage = QObject::tr("Could not open \"%1\".").arg(filePath);
        return result;
    }
    const QByteArray raw = file.readAll();

    SvgParseContext ctx;
    ctx.collectStructure = true;
    ctx.styleSheet = collectStyleSheets(raw);
    ctx.idIndex = buildIdIndex(raw);

    QXmlStreamReader xml(raw);
    while (xml.readNextStartElement()) {
        if (xml.name() != QLatin1String("svg")) {
            result.errorMessage = QObject::tr("This file is not an SVG document.");
            return result;
        }
        parseElement(xml, ctx, QTransform(), SvgStyle());
    }

    if (!ctx.error.isEmpty()) {
        result.errorMessage = ctx.error;
        return result;
    }
    if (xml.hasError()) {
        result.errorMessage = QObject::tr("This SVG could not be parsed: %1")
                                  .arg(xml.errorString());
        return result;
    }
    if (ctx.elements.empty()) {
        result.errorMessage = QObject::tr("This SVG contains no vector geometry.");
        return result;
    }

    result.elements = std::move(ctx.elements);
    result.viewBox = ctx.viewBox;
    result.hasViewBox = ctx.hasViewBox;
    result.physicalSizeMm = ctx.physicalSizeMm;
    result.hasPhysicalSize = ctx.hasPhysicalSize;
    result.diagnostics.elementsSkipped = ctx.elementsSkipped;
    if (ctx.elementsSkipped > 0) {
        result.diagnostics.warnings
            << QObject::tr("%1 shape(s) used features this importer cannot convert "
                           "(text, embedded images, or malformed path data) and "
                           "were left out.")
                   .arg(ctx.elementsSkipped);
    }
    // The cascade's own counters, folded into the format-neutral shape the
    // importer reports. A rule it could not evaluate is a rule whose geometry
    // arrives painted with SVG's initial values (solid black fill, no stroke),
    // so it has to survive as something the user can read.
    const SvgCssStyleSheet::Diagnostics css = ctx.styleSheet.diagnostics();
    result.diagnostics.stylesSkipped = css.selectorsUnsupported
        + css.atRulesSkipped + css.nestedRulesSkipped + ctx.paintServersSkipped;
    if (ctx.paintServersSkipped > 0) {
        result.diagnostics.warnings
            << QObject::tr("%1 shape(s) named a gradient or pattern fill/stroke this "
                           "importer cannot render; the shape was kept with its "
                           "inherited colour instead.")
                   .arg(ctx.paintServersSkipped);
    }
    if (css.anythingSkipped()) {
        result.diagnostics.warnings
            << QObject::tr("Of %1 CSS rules, %2 selectors could not be evaluated, "
                           "%3 at-rules and %4 nested rules were skipped; the "
                           "affected shapes use SVG's default fill and stroke.")
                   .arg(css.rulesTotal)
                   .arg(css.selectorsUnsupported)
                   .arg(css.atRulesSkipped)
                   .arg(css.nestedRulesSkipped);
    }
    result.success = true;
    return result;
}
