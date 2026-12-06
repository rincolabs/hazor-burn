#define BOOST_TEST_MODULE svgcss
#include <boost/test/included/unit_test.hpp>

#include "shape/SvgCssStyleSheet.hpp"

#include <QString>

// The CSS cascade for SVG import (shape/SvgCssStyleSheet.hpp), Lexbor-backed.
//
// What is pinned here is the half of the importer that decides WHICH
// declarations reach an element. It is tested on its own because the failure
// mode is silent and expensive: a stylesheet rule that is skipped, or applied
// in the wrong order, leaves the element with the SVG spec's initial values
// (black fill, no stroke) or with the wrong `fill-rule` -- and fill-rule is
// what says which contour of a part is a hole. Nothing warns; the part is
// simply cut wrong.
//
// Several cases carry a NEGATIVE CONTROL in their comment naming the file
// shape the previous regex-based reader got wrong, following
// test_vector_structure.cpp's convention.

namespace {

using Element = SvgCssStyleSheet::Element;

Element element(const QString& tag, const QString& id = QString(),
                const QStringList& classes = {})
{
    Element e;
    e.tag = tag;
    e.id = id;
    e.classes = classes;
    return e;
}

// The winning value of `property` after the whole returned list is applied in
// order -- i.e. what the importer's own resolver will end up with.
QString winner(const SvgCssStyleSheet& sheet, const std::vector<Element>& trail,
               const QString& property)
{
    QString value;
    for (const auto& declaration : sheet.declarationsFor(trail)) {
        if (declaration.property == property)
            value = declaration.value;
    }
    return value;
}

int countOf(const SvgCssStyleSheet& sheet, const std::vector<Element>& trail,
            const QString& property)
{
    int n = 0;
    for (const auto& declaration : sheet.declarationsFor(trail)) {
        if (declaration.property == property) ++n;
    }
    return n;
}

} // namespace

// The baseline the previous reader already handled: a single class selector.
// Everything below is what it did not.
BOOST_AUTO_TEST_CASE(class_selector_applies)
{
    SvgCssStyleSheet sheet;
    sheet.addRules(QStringLiteral(".cls-1 { fill: none; stroke: #ff0000 }"));
    const std::vector trail = {element(QStringLiteral("path"), {}, {QStringLiteral("cls-1")})};

    BOOST_TEST(winner(sheet, trail, QStringLiteral("fill")).toStdString() == "none");
    BOOST_TEST(winner(sheet, trail, QStringLiteral("stroke")).toStdString() == "#ff0000");
}

// A class name is CASE-SENSITIVE in SVG, because SVG is XML. Matching it the
// HTML way would paint `class="cls1"` with `.CLS1`'s colour.
BOOST_AUTO_TEST_CASE(class_and_type_selectors_are_case_sensitive)
{
    SvgCssStyleSheet sheet;
    sheet.addRules(QStringLiteral(".CLS1 { fill: red } PATH { stroke: blue }"));
    const std::vector trail = {element(QStringLiteral("path"), {}, {QStringLiteral("cls1")})};

    BOOST_TEST(winner(sheet, trail, QStringLiteral("fill")).isEmpty());
    BOOST_TEST(winner(sheet, trail, QStringLiteral("stroke")).isEmpty());
}

// Type, id, universal and attribute selectors. The regex reader skipped every
// one of these -- it only ever looked at a leading '.', so a file styled as
// `path { fill: none }` imported as solid black.
BOOST_AUTO_TEST_CASE(type_id_universal_and_attribute_selectors_apply)
{
    SvgCssStyleSheet sheet;
    SvgCssStyleSheet::Element path = element(QStringLiteral("path"), QStringLiteral("outer"));
    path.attributes = {{QStringLiteral("data-role"), QStringLiteral("hole")}};

    sheet.addRules(QStringLiteral(
        "* { stroke-width: 1 }"
        "path { fill: aqua }"
        "#outer { stroke: lime }"
        "[data-role=\"hole\"] { fill-rule: evenodd }"));

    const std::vector trail = {path};
    BOOST_TEST(winner(sheet, trail, QStringLiteral("stroke-width")).toStdString() == "1");
    BOOST_TEST(winner(sheet, trail, QStringLiteral("fill")).toStdString() == "aqua");
    BOOST_TEST(winner(sheet, trail, QStringLiteral("stroke")).toStdString() == "lime");
    BOOST_TEST(winner(sheet, trail, QStringLiteral("fill-rule")).toStdString() == "evenodd");
}

// Specificity decides, not source order: the id rule is written FIRST and
// still wins. The regex reader had no notion of specificity at all -- it
// concatenated a class's declarations and applied them in the order the
// element's class="" listed them, so which rule won depended on the order the
// author happened to write the attribute in.
BOOST_AUTO_TEST_CASE(specificity_beats_source_order)
{
    SvgCssStyleSheet sheet;
    sheet.addRules(QStringLiteral(
        "#part { fill: correct }"
        ".cls { fill: wrong }"
        "path { fill: alsowrong }"));

    const std::vector trail = {
        element(QStringLiteral("path"), QStringLiteral("part"), {QStringLiteral("cls")})};
    BOOST_TEST(winner(sheet, trail, QStringLiteral("fill")).toStdString() == "correct");
}

// Equal specificity: the LATER rule wins. This is the case that made the
// regex reader's output depend on the class="" attribute's word order.
BOOST_AUTO_TEST_CASE(equal_specificity_breaks_on_source_order)
{
    SvgCssStyleSheet sheet;
    sheet.addRules(QStringLiteral(".a { fill: first } .b { fill: second }"));

    const std::vector trail = {
        element(QStringLiteral("path"), {},
                {QStringLiteral("b"), QStringLiteral("a")})};
    BOOST_TEST(winner(sheet, trail, QStringLiteral("fill")).toStdString() == "second");
}

// Source order spans <style> elements too, in the order they were added.
BOOST_AUTO_TEST_CASE(source_order_spans_style_elements)
{
    SvgCssStyleSheet sheet;
    sheet.addRules(QStringLiteral(".a { fill: first }"));
    sheet.addRules(QStringLiteral(".a { fill: second }"));

    const std::vector trail = {element(QStringLiteral("path"), {}, {QStringLiteral("a")})};
    BOOST_TEST(winner(sheet, trail, QStringLiteral("fill")).toStdString() == "second");
}

// !important outranks specificity, so it has to sort AFTER a more specific
// plain declaration rather than with it.
BOOST_AUTO_TEST_CASE(important_outranks_higher_specificity)
{
    SvgCssStyleSheet sheet;
    sheet.addRules(QStringLiteral(
        "#part { fill: specific }"
        ".cls { fill: important !important }"));

    const std::vector trail = {
        element(QStringLiteral("path"), QStringLiteral("part"), {QStringLiteral("cls")})};
    BOOST_TEST(winner(sheet, trail, QStringLiteral("fill")).toStdString() == "important");
}

// Declaration order inside one block must survive the cascade sort, or the
// last writer in a block stops being the winner.
BOOST_AUTO_TEST_CASE(declaration_order_within_a_block_survives)
{
    SvgCssStyleSheet sheet;
    sheet.addRules(QStringLiteral(".a { fill: first; stroke: x; fill: last }"));

    const std::vector trail = {element(QStringLiteral("path"), {}, {QStringLiteral("a")})};
    BOOST_TEST(winner(sheet, trail, QStringLiteral("fill")).toStdString() == "last");
    BOOST_TEST(countOf(sheet, trail, QStringLiteral("fill")) == 2);
}

// Descendant and child combinators, against the open-element trail.
BOOST_AUTO_TEST_CASE(descendant_and_child_combinators)
{
    SvgCssStyleSheet sheet;
    sheet.addRules(QStringLiteral(
        "g.frame path { fill: descendant }"
        "svg > g.frame { stroke: child }"));

    const std::vector trail = {
        element(QStringLiteral("svg")),
        element(QStringLiteral("g"), {}, {QStringLiteral("frame")}),
        element(QStringLiteral("path")),
    };
    BOOST_TEST(winner(sheet, trail, QStringLiteral("fill")).toStdString() == "descendant");

    const std::vector frameTrail = {trail[0], trail[1]};
    BOOST_TEST(winner(sheet, frameTrail, QStringLiteral("stroke")).toStdString() == "child");
}

// A child combinator must NOT match across a skipped generation.
BOOST_AUTO_TEST_CASE(child_combinator_does_not_match_a_grandchild)
{
    SvgCssStyleSheet sheet;
    sheet.addRules(QStringLiteral("svg > path { fill: wrong }"));

    const std::vector trail = {
        element(QStringLiteral("svg")),
        element(QStringLiteral("g")),
        element(QStringLiteral("path")),
    };
    BOOST_TEST(winner(sheet, trail, QStringLiteral("fill")).isEmpty());
}

// Descendant matching has to BACKTRACK: `.a .b .c` against a trail whose
// first candidate for `.b` is the wrong one still matches via the second. A
// greedy right-to-left walk without backtracking reports no match here.
BOOST_AUTO_TEST_CASE(descendant_matching_backtracks)
{
    SvgCssStyleSheet sheet;
    sheet.addRules(QStringLiteral(".a .b .c { fill: matched }"));

    const std::vector trail = {
        element(QStringLiteral("g"), {}, {QStringLiteral("a")}),
        element(QStringLiteral("g"), {}, {QStringLiteral("b")}),
        element(QStringLiteral("g"), {}, {QStringLiteral("b")}),
        element(QStringLiteral("path"), {}, {QStringLiteral("c")}),
    };
    BOOST_TEST(winner(sheet, trail, QStringLiteral("fill")).toStdString() == "matched");
}

// A compound selector is one element's worth of conditions, so `.a.b` must
// not match an element carrying only one of them.
BOOST_AUTO_TEST_CASE(compound_selector_requires_every_condition)
{
    SvgCssStyleSheet sheet;
    sheet.addRules(QStringLiteral("path.a.b { fill: both }"));

    const std::vector both = {
        element(QStringLiteral("path"), {},
                {QStringLiteral("a"), QStringLiteral("b")})};
    BOOST_TEST(winner(sheet, both, QStringLiteral("fill")).toStdString() == "both");

    const std::vector one = {element(QStringLiteral("path"), {}, {QStringLiteral("a")})};
    BOOST_TEST(winner(sheet, one, QStringLiteral("fill")).isEmpty());
}

// [attr] is a PRESENCE test and must not be confused with [attr=""], which
// Lexbor reports with the same match operator and the same empty value.
BOOST_AUTO_TEST_CASE(attribute_presence_differs_from_empty_value)
{
    SvgCssStyleSheet sheet;
    sheet.addRules(QStringLiteral(
        "[data-k] { fill: present }"
        "[data-k=\"\"] { stroke: empty }"));

    SvgCssStyleSheet::Element withValue = element(QStringLiteral("path"));
    withValue.attributes = {{QStringLiteral("data-k"), QStringLiteral("v")}};
    const std::vector valueTrail = {withValue};
    BOOST_TEST(winner(sheet, valueTrail, QStringLiteral("fill")).toStdString() == "present");
    BOOST_TEST(winner(sheet, valueTrail, QStringLiteral("stroke")).isEmpty());

    SvgCssStyleSheet::Element withEmpty = element(QStringLiteral("path"));
    withEmpty.attributes = {{QStringLiteral("data-k"), QString()}};
    const std::vector emptyTrail = {withEmpty};
    BOOST_TEST(winner(sheet, emptyTrail, QStringLiteral("fill")).toStdString() == "present");
    BOOST_TEST(winner(sheet, emptyTrail, QStringLiteral("stroke")).toStdString() == "empty");
}

// The attribute operators, including the `i` modifier.
BOOST_AUTO_TEST_CASE(attribute_operators)
{
    SvgCssStyleSheet sheet;
    sheet.addRules(QStringLiteral(
        "[k~=\"mid\"] { fill: include }"
        "[k^=\"one\"] { stroke: prefix }"
        "[k$=\"end\"] { display: suffix }"
        "[k*=\"e mi\"] { visibility: substring }"
        "[k=\"ONE MID END\" i] { fill-rule: insensitive }"));

    SvgCssStyleSheet::Element e = element(QStringLiteral("path"));
    e.attributes = {{QStringLiteral("k"), QStringLiteral("one mid end")}};
    const std::vector trail = {e};

    BOOST_TEST(winner(sheet, trail, QStringLiteral("fill")).toStdString() == "include");
    BOOST_TEST(winner(sheet, trail, QStringLiteral("stroke")).toStdString() == "prefix");
    BOOST_TEST(winner(sheet, trail, QStringLiteral("display")).toStdString() == "suffix");
    BOOST_TEST(winner(sheet, trail, QStringLiteral("visibility")).toStdString() == "substring");
    BOOST_TEST(winner(sheet, trail, QStringLiteral("fill-rule")).toStdString() == "insensitive");
}

// A selector list shares one declaration block, and either selector may be
// the one that matches.
BOOST_AUTO_TEST_CASE(selector_list_shares_its_block)
{
    SvgCssStyleSheet sheet;
    sheet.addRules(QStringLiteral(".a, #b, rect { fill: shared }"));

    const std::vector byClass = {element(QStringLiteral("path"), {}, {QStringLiteral("a")})};
    const std::vector byId = {element(QStringLiteral("path"), QStringLiteral("b"))};
    const std::vector byType = {element(QStringLiteral("rect"))};
    BOOST_TEST(winner(sheet, byClass, QStringLiteral("fill")).toStdString() == "shared");
    BOOST_TEST(winner(sheet, byId, QStringLiteral("fill")).toStdString() == "shared");
    BOOST_TEST(winner(sheet, byType, QStringLiteral("fill")).toStdString() == "shared");
}

// Lexbor's tokenizer is the reason this file does not use a regex: a comment
// holding braces, and a url() holding a brace, both broke the old
// `([^{}]+)\{([^{}]*)\}` rule splitter -- it would emit a rule out of the
// comment's innards.
BOOST_AUTO_TEST_CASE(comments_and_braces_in_values_do_not_fabricate_rules)
{
    SvgCssStyleSheet sheet;
    sheet.addRules(QStringLiteral(
        "/* .ghost { fill: fabricated } */"
        ".real { fill: url(\"#g{1}\"); stroke: black }"));

    const std::vector ghost = {element(QStringLiteral("path"), {}, {QStringLiteral("ghost")})};
    BOOST_TEST(winner(sheet, ghost, QStringLiteral("fill")).isEmpty());

    const std::vector real = {element(QStringLiteral("path"), {}, {QStringLiteral("real")})};
    BOOST_TEST(winner(sheet, real, QStringLiteral("stroke")).toStdString() == "black");
    BOOST_TEST(winner(sheet, real, QStringLiteral("fill")).contains(QLatin1String("url(")));
}

// An @media block must not be applied unconditionally, and must be counted so
// the importer can say the file's styles were only partly honoured.
BOOST_AUTO_TEST_CASE(at_rules_are_skipped_and_counted)
{
    SvgCssStyleSheet sheet;
    sheet.addRules(QStringLiteral("@media print { .a { fill: printonly } }"));

    const std::vector trail = {element(QStringLiteral("path"), {}, {QStringLiteral("a")})};
    BOOST_TEST(winner(sheet, trail, QStringLiteral("fill")).isEmpty());
    BOOST_TEST(sheet.diagnostics().atRulesSkipped == 1);
    BOOST_TEST(sheet.diagnostics().anythingSkipped());
}

// A selector this matcher cannot evaluate takes its whole rule out rather
// than being partly honoured, and is reported.
BOOST_AUTO_TEST_CASE(unsupported_selectors_drop_their_rule_and_are_counted)
{
    SvgCssStyleSheet sheet;
    sheet.addRules(QStringLiteral(
        "path:first-child { fill: pseudo }"
        "rect + path { stroke: sibling }"
        ".ok { fill: kept }"));

    const std::vector trail = {
        element(QStringLiteral("path"), {}, {QStringLiteral("ok")})};
    BOOST_TEST(winner(sheet, trail, QStringLiteral("fill")).toStdString() == "kept");
    BOOST_TEST(winner(sheet, trail, QStringLiteral("stroke")).isEmpty());
    BOOST_TEST(sheet.diagnostics().selectorsUnsupported == 2);
}

// A rule whose every selector was refused must not leave its declarations
// behind in the pool, where a later rule's index range would pick them up.
BOOST_AUTO_TEST_CASE(a_fully_refused_rule_leaves_no_orphan_declarations)
{
    SvgCssStyleSheet sheet;
    sheet.addRules(QStringLiteral(
        "path:hover { fill: dropped }"
        ".a { stroke: kept }"));

    const std::vector trail = {element(QStringLiteral("path"), {}, {QStringLiteral("a")})};
    const auto declarations = sheet.declarationsFor(trail);
    BOOST_TEST(declarations.size() == 1u);
    if (declarations.size() == 1u) {
        BOOST_TEST(declarations.front().property.toStdString() == "stroke");
        BOOST_TEST(declarations.front().value.toStdString() == "kept");
    }
}

BOOST_AUTO_TEST_CASE(empty_and_malformed_input_is_harmless)
{
    SvgCssStyleSheet sheet;
    sheet.addRules(QString());
    sheet.addRules(QStringLiteral("   \n\t "));
    BOOST_TEST(sheet.isEmpty());

    sheet.addRules(QStringLiteral("} { fill: ; .broken"));
    const std::vector trail = {element(QStringLiteral("path"), {}, {QStringLiteral("broken")})};
    BOOST_TEST(winner(sheet, trail, QStringLiteral("fill")).isEmpty());
}

// Property names are ASCII-case-insensitive in CSS and are normalised here,
// so the importer can compare them without lower-casing at every call site.
BOOST_AUTO_TEST_CASE(property_names_are_lowercased)
{
    SvgCssStyleSheet sheet;
    sheet.addRules(QStringLiteral(".a { FILL-RULE: evenodd }"));

    const std::vector trail = {element(QStringLiteral("path"), {}, {QStringLiteral("a")})};
    BOOST_TEST(winner(sheet, trail, QStringLiteral("fill-rule")).toStdString() == "evenodd");
}
