#define BOOST_TEST_MODULE svgimport
#include <boost/test/included/unit_test.hpp>

#include "shape/SvgShapeConverter.hpp"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>

// The SVG importer's STYLE RESOLUTION, end to end: what an element actually
// ends up painted with, given a file that states it through a presentation
// attribute, a <style> stylesheet, an inline style="", or some combination.
//
// test_svgcss.cpp pins which DECLARATIONS reach an element; this pins what the
// importer makes of them. The two halves fail differently -- a matcher bug
// drops a rule, a resolution bug reads the right rule wrongly -- and the
// second kind is the one that used to be invisible: SVG's initial values are
// a solid black fill and no stroke, so a value the importer could not read
// comes out looking like a deliberate authoring choice.

namespace {

// Every case needs a file on disk (convertDocument takes a path), so one
// temporary directory is shared and each case writes its own file into it.
QTemporaryDir& scratch()
{
    static QTemporaryDir dir;
    return dir;
}

ImportedVectorDocument importSvg(const QString& body)
{
    static int counter = 0;
    const QString path = scratch().filePath(QStringLiteral("case%1.svg").arg(++counter));
    QFile file(path);
    BOOST_REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(body.toUtf8());
    file.close();

    SvgShapeConverter converter;
    return converter.convertDocument(path);
}

// A one-path document, with `extra` spliced into the <svg> element's content
// and `attrs` onto the path itself.
QString document(const QString& extra, const QString& pathAttrs)
{
    return QStringLiteral(
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"100mm\" height=\"100mm\" "
        "viewBox=\"0 0 100 100\">%1<path d=\"M 10 10 L 90 10 L 90 90 Z\" %2/></svg>")
        .arg(extra, pathAttrs);
}

// Boost cannot print a QColor, and a failure that only says "false" is not
// worth having -- so colours are compared as #aarrggbb text, which also puts
// the alpha channel in the message.
std::string hex(const QColor& color)
{
    return color.name(QColor::HexArgb).toStdString();
}

const ImportedVectorElement& onlyElement(const ImportedVectorDocument& result)
{
    BOOST_REQUIRE(result.success);
    BOOST_REQUIRE_EQUAL(result.elements.size(), 1u);
    return result.elements.front();
}

} // namespace

// SVG's own initial values, when the file says nothing: black fill, no
// stroke. Everything below is measured against this, so it has to be pinned
// first -- otherwise "the importer returned black" is ambiguous between
// "it read the file" and "it failed to".
BOOST_AUTO_TEST_CASE(initial_values_when_the_file_states_nothing)
{
    const auto result = importSvg(document(QString(), QString()));
    const auto& element = onlyElement(result);

    BOOST_TEST(element.style.fillEnabled);
    BOOST_TEST(hex(element.style.fillColor) == hex(QColor(0, 0, 0)));
    BOOST_TEST(!element.style.strokeEnabled);
    BOOST_TEST(element.visible);
}

BOOST_AUTO_TEST_CASE(presentation_attributes_are_read)
{
    const auto result = importSvg(document(
        QString(), QStringLiteral("fill=\"#ff0000\" stroke=\"lime\" fill-rule=\"evenodd\"")));
    const auto& element = onlyElement(result);

    BOOST_TEST(hex(element.style.fillColor) == hex(QColor(255, 0, 0)));
    BOOST_TEST(element.style.strokeEnabled);
    BOOST_TEST(hex(element.style.strokeColor) == hex(QColor(0, 255, 0)));
    BOOST_TEST((element.path.fillRule == Qt::OddEvenFill));
}

// The case the whole Lexbor integration exists for: a CorelDRAW/Illustrator
// "optimized" export, where the element carries no paint attribute at all and
// every colour lives in a <style> block behind a class. The previous reader
// handled this one shape of file -- it is kept as the baseline.
BOOST_AUTO_TEST_CASE(stylesheet_class_supplies_paint)
{
    const auto result = importSvg(document(
        QStringLiteral("<style>.fil0{fill:#1a1a18}.str0{stroke:#e31e24;stroke-width:0.5}</style>"),
        QStringLiteral("class=\"fil0 str0\"")));
    const auto& element = onlyElement(result);

    BOOST_TEST(hex(element.style.fillColor) == hex(QColor(0x1a, 0x1a, 0x18)));
    BOOST_TEST(element.style.strokeEnabled);
    BOOST_TEST(hex(element.style.strokeColor) == hex(QColor(0xe3, 0x1e, 0x24)));
    BOOST_TEST(element.style.strokeWidth == 0.5);
}

// A type selector styling every path. The previous reader skipped any
// selector not starting with '.', so `path { fill: none }` -- a file that
// states "cut, do not fill", which is what a laser drawing usually says --
// imported as solid black.
BOOST_AUTO_TEST_CASE(type_selector_supplies_paint)
{
    const auto result = importSvg(document(
        QStringLiteral("<style>path{fill:none;stroke:black}</style>"), QString()));
    const auto& element = onlyElement(result);

    BOOST_TEST(!element.style.fillEnabled);
    BOOST_TEST(element.style.strokeEnabled);
}

// The cascade's order: stylesheet beats a presentation attribute, inline
// style beats the stylesheet.
BOOST_AUTO_TEST_CASE(cascade_order_attribute_then_sheet_then_inline)
{
    const auto sheetWins = importSvg(document(
        QStringLiteral("<style>path{fill:#00ff00}</style>"),
        QStringLiteral("fill=\"#ff0000\"")));
    BOOST_TEST(hex(onlyElement(sheetWins).style.fillColor) == hex(QColor(0, 255, 0)));

    const auto inlineWins = importSvg(document(
        QStringLiteral("<style>path{fill:#00ff00}</style>"),
        QStringLiteral("fill=\"#ff0000\" style=\"fill:#0000ff\"")));
    BOOST_TEST(hex(onlyElement(inlineWins).style.fillColor) == hex(QColor(0, 0, 255)));
}

// !important in the stylesheet outranks even the inline style.
BOOST_AUTO_TEST_CASE(important_in_the_sheet_beats_the_inline_style)
{
    const auto result = importSvg(document(
        QStringLiteral("<style>path{fill:#00ff00 !important}</style>"),
        QStringLiteral("style=\"fill:#0000ff\"")));
    BOOST_TEST(hex(onlyElement(result).style.fillColor) == hex(QColor(0, 255, 0)));
}

// Paint inherits down the <g> tree, and a descendant overrides only what it
// states.
BOOST_AUTO_TEST_CASE(paint_inherits_through_groups)
{
    const auto result = importSvg(QStringLiteral(
        "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 100 100\">"
        "<g fill=\"#ff0000\" stroke=\"#00ff00\">"
        "<path d=\"M 0 0 L 10 0 L 10 10 Z\" stroke=\"#0000ff\"/>"
        "</g></svg>"));
    const auto& element = onlyElement(result);

    BOOST_TEST(hex(element.style.fillColor) == hex(QColor(255, 0, 0)));    // inherited
    BOOST_TEST(hex(element.style.strokeColor) == hex(QColor(0, 0, 255)));  // overridden
}

// fill-rule is what decides whether an inner contour reads as a HOLE, and it
// inherits like any other paint property -- including from a stylesheet rule
// on the GROUP, which is how Illustrator writes it.
BOOST_AUTO_TEST_CASE(fill_rule_inherits_from_a_styled_group)
{
    const auto result = importSvg(QStringLiteral(
        "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 100 100\">"
        "<style>g.part{fill-rule:evenodd}</style>"
        "<g class=\"part\"><path d=\"M 0 0 L 10 0 L 10 10 Z\"/></g></svg>"));
    BOOST_TEST((onlyElement(result).path.fillRule == Qt::OddEvenFill));
}

// A stroke width in real units. The previous reader ran toDouble() on the
// whole string, which fails for "0.25mm" and left the width at its inherited
// value -- so a 0.25 mm hairline imported as a 1-user-unit slab. Negative
// control below.
BOOST_AUTO_TEST_CASE(stroke_width_accepts_absolute_units)
{
    const auto result = importSvg(document(
        QString(), QStringLiteral("stroke=\"black\" stroke-width=\"0.25mm\"")));
    // 0.25 mm at the 96 dpi CSS absolute units are defined against.
    const double expected = 0.25 * 96.0 / 25.4;
    BOOST_TEST(onlyElement(result).style.strokeWidth == expected,
               boost::test_tools::tolerance(1e-9));

    // The negative control: the pre-fix reading, a bare toDouble() on the
    // same string, yields nothing at all.
    bool ok = true;
    QStringLiteral("0.25mm").toDouble(&ok);
    BOOST_TEST(!ok);
}

// A RELATIVE length has a reference this importer does not track, so the
// declaration is left alone rather than read as its bare number -- which is
// how `stroke-width: 50%` used to become 50 user units, a 200x error.
BOOST_AUTO_TEST_CASE(relative_stroke_width_is_refused_not_misread)
{
    const auto result = importSvg(document(
        QString(), QStringLiteral("stroke=\"black\" stroke-width=\"50%\"")));
    BOOST_TEST(onlyElement(result).style.strokeWidth == 1.0);
}

// rgb()/rgba() are not understood by QColor, and an unparsed colour falls
// back to SVG's initial black -- "engraved in black" instead of "this is the
// colour the author chose".
BOOST_AUTO_TEST_CASE(functional_rgb_colours_are_parsed)
{
    const auto plain = importSvg(document(
        QString(), QStringLiteral("fill=\"rgb(10, 20, 30)\"")));
    BOOST_TEST(hex(onlyElement(plain).style.fillColor) == hex(QColor(10, 20, 30)));

    const auto percent = importSvg(document(
        QString(), QStringLiteral("fill=\"rgb(100%, 0%, 50%)\"")));
    BOOST_TEST(hex(onlyElement(percent).style.fillColor) == hex(QColor(255, 0, 128)));

    const auto withAlpha = importSvg(document(
        QString(), QStringLiteral("fill=\"rgba(10, 20, 30, 0.5)\"")));
    BOOST_TEST(onlyElement(withAlpha).style.fillColor.alpha() == 128);

    // The negative control: QColor on its own cannot read any of these.
    BOOST_TEST(!QColor(QStringLiteral("rgb(10, 20, 30)")).isValid());
}

// CSS Color 4's 8-digit hex is #RRGGBBAA; Qt reads a 9-character hex string as
// #AARRGGBB. Handing it to QColor unchanged swaps red and alpha, so a
// half-transparent red becomes an opaque dark blue.
BOOST_AUTO_TEST_CASE(eight_digit_hex_is_css_order_not_qt_order)
{
    const auto result = importSvg(document(
        QString(), QStringLiteral("fill=\"#ff000080\"")));
    const auto& element = onlyElement(result);
    BOOST_TEST(element.style.fillColor.red() == 255);
    BOOST_TEST(element.style.fillColor.green() == 0);
    BOOST_TEST(element.style.fillColor.blue() == 0);
    BOOST_TEST(element.style.fillColor.alpha() == 128);

    // The negative control: Qt's own reading of the same string.
    const QColor qtOrder(QStringLiteral("#ff000080"));
    BOOST_TEST(qtOrder.isValid());
    BOOST_TEST(qtOrder.alpha() == 255);
    BOOST_TEST(qtOrder.blue() == 128);
}

// An explicit alpha is the author's, but an inherited fill-opacity still
// multiplies on top of it rather than being discarded.
BOOST_AUTO_TEST_CASE(inherited_fill_opacity_applies_to_a_plain_colour)
{
    const auto result = importSvg(QStringLiteral(
        "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 100 100\">"
        "<g fill-opacity=\"0.5\">"
        "<path d=\"M 0 0 L 10 0 L 10 10 Z\" fill=\"#ff0000\"/>"
        "</g></svg>"));
    // The child states a colour with no alpha, so the group's fill-opacity
    // survives -- SVG 1.1 puts alpha in fill-opacity, and it inherits.
    BOOST_TEST(onlyElement(result).style.fillColor.alpha() == 128);
}

// `fill` and `fill-opacity` are INDEPENDENT properties, so the order they
// happen to be written in must not matter. The previous reader applied each
// declaration as it walked, so `fill` after `fill-opacity` replaced the whole
// colour and discarded the alpha -- the same file, written the other way
// round, imported differently.
BOOST_AUTO_TEST_CASE(fill_opacity_survives_whatever_order_it_is_written_in)
{
    const auto opacityFirst = importSvg(document(
        QString(), QStringLiteral("style=\"fill-opacity:0.5;fill:#ff0000\"")));
    const auto fillFirst = importSvg(document(
        QString(), QStringLiteral("style=\"fill:#ff0000;fill-opacity:0.5\"")));

    BOOST_TEST(onlyElement(opacityFirst).style.fillColor.alpha() == 128);
    BOOST_TEST(onlyElement(fillFirst).style.fillColor.alpha() == 128);
    BOOST_TEST(hex(onlyElement(opacityFirst).style.fillColor)
               == hex(onlyElement(fillFirst).style.fillColor));
}

// `currentColor` resolves against the element's own computed `color`, which
// is itself inherited.
BOOST_AUTO_TEST_CASE(current_color_resolves_against_the_color_property)
{
    const auto result = importSvg(QStringLiteral(
        "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 100 100\">"
        "<g color=\"#123456\">"
        "<path d=\"M 0 0 L 10 0 L 10 10 Z\" fill=\"currentColor\"/>"
        "</g></svg>"));
    BOOST_TEST(hex(onlyElement(result).style.fillColor) == hex(QColor(0x12, 0x34, 0x56)));
}

// visibility:hidden was not handled at all before -- only display:none was,
// so a file that hid a construction line the other way imported it visible
// and burned it.
BOOST_AUTO_TEST_CASE(visibility_hidden_hides_the_element)
{
    const auto hidden = importSvg(document(
        QString(), QStringLiteral("visibility=\"hidden\"")));
    BOOST_TEST(!onlyElement(hidden).visible);

    const auto collapsed = importSvg(document(
        QStringLiteral("<style>path{visibility:collapse}</style>"), QString()));
    BOOST_TEST(!onlyElement(collapsed).visible);

    const auto shown = importSvg(document(
        QString(), QStringLiteral("visibility=\"visible\"")));
    BOOST_TEST(onlyElement(shown).visible);
}

BOOST_AUTO_TEST_CASE(display_none_hides_the_element)
{
    const auto result = importSvg(document(
        QStringLiteral("<style>path{display:none}</style>"), QString()));
    BOOST_TEST(!onlyElement(result).visible);
}

// A <style> whose text contains '>' inside an attribute value, plus a comment
// holding braces. The previous reader found its <style> with
// `<style[^>]*>(.*?)</style>`, so the media attribute truncated the match and
// the whole stylesheet was lost; its comment stripping then fabricated a rule
// out of a comment's innards.
BOOST_AUTO_TEST_CASE(style_element_with_awkward_text_is_still_read)
{
    const auto result = importSvg(document(
        QStringLiteral("<style type=\"text/css\" data-x=\"a&gt;b\">"
                       "/* .ghost { fill: #ff0000 } */"
                       "path{fill:#00ff00}</style>"),
        QStringLiteral("class=\"ghost\"")));
    BOOST_TEST(hex(onlyElement(result).style.fillColor) == hex(QColor(0, 255, 0)));
}

// CDATA is how most tools wrap a stylesheet, and readElementText() has to be
// the thing that unwraps it -- the previous reader removed the markers with a
// string replace, which worked, but only because it never saw an entity.
BOOST_AUTO_TEST_CASE(cdata_wrapped_stylesheet_is_read)
{
    const auto result = importSvg(document(
        QStringLiteral("<style><![CDATA[ .c { fill: #00ff00 } ]]></style>"),
        QStringLiteral("class=\"c\"")));
    BOOST_TEST(hex(onlyElement(result).style.fillColor) == hex(QColor(0, 255, 0)));
}

// A gradient or pattern reference is neither flattened to a guessed colour
// nor a reason to refuse the file: for a cutting app the geometry is the
// point and the paint is cosmetic, so the shape is kept with the colour it
// inherited and the url() is REPORTED instead -- one decorative
// gradient-filled path used to refuse a whole 600-path cut file. It is
// detected on the RESOLVED paint, so one arriving through a stylesheet class
// is caught too.
BOOST_AUTO_TEST_CASE(paint_server_through_a_class_is_reported_not_refused)
{
    const auto result = importSvg(document(
        QStringLiteral("<style>.g{fill:url(#grad)}</style>"),
        QStringLiteral("class=\"g\"")));
    BOOST_REQUIRE(result.success);

    // The shape is in the document, painted with what it inherited -- SVG's
    // initial black, not a gradient stop invented for it.
    const auto& element = onlyElement(result);
    BOOST_TEST(!element.path.commands.empty());
    BOOST_TEST(element.style.fillEnabled);
    BOOST_TEST(hex(element.style.fillColor) == hex(QColor(0, 0, 0)));

    // Counted as styling that could not be honoured and said in words,
    // because a shape whose colour is wrong on purpose is indistinguishable
    // from a deliberately black one otherwise.
    BOOST_TEST(result.diagnostics.stylesSkipped == 1);
    BOOST_TEST(result.diagnostics.elementsSkipped == 0);
    BOOST_REQUIRE_EQUAL(result.diagnostics.warnings.size(), 1);
    BOOST_TEST(result.diagnostics.warnings.front()
                   .contains(QStringLiteral("gradient or pattern")));
}

// ...but a url() that a MORE SPECIFIC rule has replaced with a plain colour
// is not a paint server any more, and must not be reported as one. The
// previous reader scanned the raw attributes and each class's declarations
// independently, so it flagged this file even though the gradient never
// applies -- which is why the assertion here is on the DIAGNOSTIC and not
// just on success: every file above succeeds now.
BOOST_AUTO_TEST_CASE(a_paint_server_overridden_by_a_plain_colour_is_not_reported)
{
    const auto result = importSvg(document(
        QStringLiteral("<style>.g{fill:url(#grad)}#real{fill:#00ff00}</style>"),
        QStringLiteral("class=\"g\" id=\"real\"")));
    BOOST_REQUIRE(result.success);
    BOOST_TEST(hex(onlyElement(result).style.fillColor) == hex(QColor(0, 255, 0)));
    BOOST_TEST(result.diagnostics.stylesSkipped == 0);
    BOOST_TEST(result.diagnostics.warnings.isEmpty());
}

// An inkscape:groupmode="layer" <g> still imports as a Layer container
// (Phase 3's P-13), and the CSS rework must not have disturbed it.
BOOST_AUTO_TEST_CASE(inkscape_layers_survive_the_style_rework)
{
    const auto result = importSvg(QStringLiteral(
        "<svg xmlns=\"http://www.w3.org/2000/svg\" "
        "xmlns:inkscape=\"http://www.inkscape.org/namespaces/inkscape\" "
        "viewBox=\"0 0 100 100\">"
        "<g inkscape:groupmode=\"layer\" inkscape:label=\"Parts\">"
        "<path d=\"M 0 0 L 10 0 L 10 10 Z\"/></g></svg>"));
    const auto& element = onlyElement(result);

    BOOST_REQUIRE_EQUAL(element.groupTrail.size(), 1u);
    BOOST_TEST(element.groupTrail.front().isLayer);
    BOOST_TEST(element.groupTrail.front().label.toStdString() == "Parts");
}

// What the file asked for and did not get, reported rather than swallowed.
// test_svgcss.cpp pins the cascade's own per-counter behaviour; what matters
// here is that those counters REACH the import result -- as stylesSkipped,
// the format-neutral count every adapter reports -- and that the user is told
// in words, because the affected shape arrives painted with SVG's initial
// values and otherwise looks like a deliberate authoring choice.
BOOST_AUTO_TEST_CASE(unhonoured_stylesheet_rules_are_reported)
{
    const auto result = importSvg(document(
        QStringLiteral("<style>@media print{path{fill:#ff0000}}"
                       "path:first-child{stroke:#ff0000}"
                       "path{fill:#00ff00}</style>"),
        QString()));
    BOOST_REQUIRE(result.success);
    BOOST_TEST(result.diagnostics.anythingSkipped());
    // One @media at-rule plus one selector the matcher cannot evaluate.
    BOOST_TEST(result.diagnostics.stylesSkipped == 2);
    // Nothing was dropped or approximated: the shape is there, only its
    // styling was not fully honoured.
    BOOST_TEST(result.diagnostics.elementsSkipped == 0);
    BOOST_TEST(result.diagnostics.geometryApproximated == 0);
    BOOST_REQUIRE_EQUAL(result.diagnostics.warnings.size(), 1);
    BOOST_TEST(result.diagnostics.warnings.front()
                   .contains(QStringLiteral("CSS rules")));
    // The rule it COULD honour still applied.
    BOOST_TEST(hex(onlyElement(result).style.fillColor) == hex(QColor(0, 255, 0)));
}

// A file with no stylesheet at all takes the fast path (no element
// descriptors are built) and must behave identically -- and say nothing,
// since a warning on a file that asked for nothing unusual is noise.
BOOST_AUTO_TEST_CASE(no_stylesheet_reports_no_diagnostics)
{
    const auto result = importSvg(document(
        QString(), QStringLiteral("fill=\"#ff0000\"")));
    BOOST_TEST(!result.diagnostics.anythingSkipped());
    BOOST_TEST(result.diagnostics.stylesSkipped == 0);
    BOOST_TEST(result.diagnostics.warnings.isEmpty());
    BOOST_TEST(hex(onlyElement(result).style.fillColor) == hex(QColor(255, 0, 0)));
}
