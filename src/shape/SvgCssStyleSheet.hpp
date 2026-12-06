#pragma once

#include <QString>
#include <QStringList>

#include <memory>
#include <utility>
#include <vector>

// The CSS cascade for SVG import, backed by Lexbor (Apache-2.0, vendored at
// 3rdparty-src/lexbor/ -- see its own PROVENANCE.md and
// licenses/Lexbor-Apache-2.0.txt).
//
// ── Why this exists ─────────────────────────────────────────────────────────
// Every drawing tool that exports SVG writes paint a different way.
// Presentation attributes (fill="red"), an inline style="fill:red", and a
// <style> stylesheet referenced by class= are all in common use, and
// Illustrator/CorelDRAW "optimized" output uses the third exclusively. A
// reader that misses one does not fail loudly: it falls back to the SVG
// spec's own initial values -- solid black fill, no stroke -- and the file
// imports looking like something the author never drew. Worse for this
// application, `fill-rule` arrives the same way, and fill-rule is what says
// which contour of a part is a HOLE.
//
// So the stylesheet has to be resolved properly, which means specificity,
// cascade order and !important -- not a class-name lookup table.
//
// ── What Lexbor does here, and what it does not ─────────────────────────────
// Lexbor parses: the CSS tokenizer (comments, strings, url(), escapes,
// nested parens), the declaration grammar, the selector grammar, and the
// specificity calculation. Those are the parts that are hard to get right and
// easy to get subtly wrong, and they are exactly what a regex over the
// stylesheet text cannot do.
//
// Lexbor does NOT match the selectors. Its lexbor/selectors module matches
// against a Lexbor DOM, i.e. it needs the document parsed by Lexbor's HTML
// parser -- a second parse of every file, to be correlated with the
// QXmlStreamReader walk that actually builds the geometry
// (SvgShapeConverter.cpp). HTML5 foreign content is not XML, and wherever the
// two walks disagreed the correlation would attach a style to the wrong path
// without saying so, in a file that is about to be cut. So each parsed
// selector chain is compiled once into a small C++ form and matched against
// the open-element trail the XML walk already maintains. One parse, no
// correlation.
//
// Lexbor also does not MODEL svg paint properties -- it knows 107 CSS
// properties and `fill`/`stroke`/`fill-rule`/`stroke-width` are not among
// them. Nothing is lost: every declaration carries byte offsets back into the
// source text, so the name and value come out verbatim whether Lexbor
// understood the property or not. Interpreting an SVG paint value stays
// SvgShapeConverter's job, which is where it belongs -- this class is about
// WHICH declarations apply, never what they mean.
class SvgCssStyleSheet
{
public:
    // One element of the open-element path, as selector matching needs to see
    // it. SVG is XML, so `tag`, `id` and class names are CASE-SENSITIVE --
    // unlike HTML, where a type selector is matched case-insensitively.
    struct Element {
        QString tag;        // local name, namespace prefix stripped
        QString id;         // the id="" attribute
        QStringList classes;
        // Only what [attr] / [attr=value] selectors need. Kept as a flat list
        // rather than a hash: an SVG element carries a handful of attributes
        // and attribute selectors are rare, so a linear scan of a vector is
        // both faster and smaller than hashing every attribute of every
        // element in the file on the chance that one rule asks.
        std::vector<std::pair<QString, QString>> attributes;

        const QString* attribute(const QString& name) const;
    };

    // One declaration that applies to an element, with the flag the cascade
    // needs. `property` is lower-cased (CSS property names are
    // ASCII-case-insensitive); `value` is verbatim, because what a value means
    // is the caller's business.
    struct Declaration {
        QString property;
        QString value;
        bool important = false;
    };

    // What was parsed but cannot be honoured. Reported rather than swallowed:
    // "this file's styles were partly ignored" is something the user can act
    // on (flatten the stylesheet in the authoring tool), and silence here
    // means a part cut with the wrong fill-rule and no hint why.
    struct Diagnostics {
        int rulesTotal = 0;
        // Selectors using a combinator or pseudo this matcher cannot evaluate
        // against a streaming walk (+ ~ || and every :pseudo / ::pseudo). The
        // RULE is skipped, not guessed at.
        int selectorsUnsupported = 0;
        // @media / @supports / @font-face and friends. Applying a conditional
        // rule unconditionally would be worse than ignoring it.
        int atRulesSkipped = 0;
        // CSS nesting: a style rule with child rules inside it.
        int nestedRulesSkipped = 0;

        bool anythingSkipped() const {
            return selectorsUnsupported > 0 || atRulesSkipped > 0
                || nestedRulesSkipped > 0;
        }
    };

    SvgCssStyleSheet();
    ~SvgCssStyleSheet();
    SvgCssStyleSheet(SvgCssStyleSheet&&) noexcept;
    SvgCssStyleSheet& operator=(SvgCssStyleSheet&&) noexcept;
    SvgCssStyleSheet(const SvgCssStyleSheet&) = delete;
    SvgCssStyleSheet& operator=(const SvgCssStyleSheet&) = delete;

    // Appends the rules of one <style> element's text. Call once per <style>
    // in document order: source order is half of the cascade's tie-break, so
    // the order these arrive in is the order they win in.
    void addRules(const QString& css);

    bool isEmpty() const;
    const Diagnostics& diagnostics() const;

    // The author-stylesheet declarations that apply to `trail.back()`, sorted
    // into CASCADE ORDER: weakest first, so applying them in sequence and
    // letting the last writer win is correct. Ties break on source order, so
    // a later rule of equal specificity wins -- as CSS says.
    //
    // `trail` is the open-element path, OUTERMOST first, including the element
    // being resolved. Returns both important and non-important declarations
    // (important ones last); the caller interleaves them with presentation
    // attributes and the inline style="" to form the full SVG cascade, since
    // only the caller has those. SvgShapeConverter::resolveStyle does that in
    // one place.
    std::vector<Declaration> declarationsFor(const std::vector<Element>& trail) const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
