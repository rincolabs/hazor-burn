#include "SvgCssStyleSheet.hpp"

#include <lexbor/css/css.h>

#include <QByteArray>
#include <QRegularExpression>

#include <algorithm>
#include <tuple>

namespace {

// How a compound selector relates to the one on its LEFT. Lexbor's CLOSE
// combinator ("two compound selectors [key=val].foo", i.e. the same element)
// never reaches this enum: compilation folds a CLOSE-joined selector into the
// compound it belongs to, which is what makes matching a plain walk over
// elements instead of a walk over selectors.
enum class Combinator { Descendant, Child };

// One simple selector. `AttrPresent` ([attr]) and `AttrValue` ([attr=v]) are
// separate kinds because Lexbor reports both with match == EQUAL and an empty
// value, distinguishable only by whether `value.data` is null -- so the
// distinction is made once, here, rather than re-derived at every match.
struct Simple {
    enum class Kind { Any, Type, Id, Class, AttrPresent, AttrValue };
    Kind kind = Kind::Any;
    QString name;
    QString value;
    lxb_css_selector_match_t match = LXB_CSS_SELECTOR_MATCH_EQUAL;
    bool insensitive = false;
};

struct Compound {
    std::vector<Simple> simples;
    Combinator toPrevious = Combinator::Descendant;  // unused for the first
};

// One COMPLEX selector (`#a > .b .c`) plus the declaration block it selects.
// A rule written with a selector list (`.a, #b { … }`) compiles to one of
// these per selector, all pointing at the same declarations: CSS applies the
// block with the specificity of whichever selector matched, and when two of
// them match, emitting the block twice at two specificities lands the same
// value either way.
struct CompiledRule {
    std::vector<Compound> compounds;   // left to right
    quint32 specificity = 0;           // (a << 18) | (b << 9) | c
    int order = 0;                     // source order, the cascade's tie-break
    int firstDeclaration = 0;
    int declarationCount = 0;
};

QString strOf(const lexbor_str_t& s)
{
    if (!s.data) return QString();
    return QString::fromUtf8(reinterpret_cast<const char*>(s.data),
                             static_cast<int>(s.length));
}

bool compileSimple(const lxb_css_selector_t* sel, Simple& out)
{
    switch (sel->type) {
    case LXB_CSS_SELECTOR_TYPE_ANY:
        out.kind = Simple::Kind::Any;
        return true;
    case LXB_CSS_SELECTOR_TYPE_ELEMENT:
        out.kind = Simple::Kind::Type;
        out.name = strOf(sel->name);
        return !out.name.isEmpty();
    case LXB_CSS_SELECTOR_TYPE_ID:
        out.kind = Simple::Kind::Id;
        out.name = strOf(sel->name);
        return !out.name.isEmpty();
    case LXB_CSS_SELECTOR_TYPE_CLASS:
        out.kind = Simple::Kind::Class;
        out.name = strOf(sel->name);
        return !out.name.isEmpty();
    case LXB_CSS_SELECTOR_TYPE_ATTRIBUTE:
        out.name = strOf(sel->name);
        if (out.name.isEmpty()) return false;
        out.kind = sel->u.attribute.value.data ? Simple::Kind::AttrValue
                                               : Simple::Kind::AttrPresent;
        out.value = strOf(sel->u.attribute.value);
        out.match = sel->u.attribute.match;
        out.insensitive = sel->u.attribute.modifier == LXB_CSS_SELECTOR_MODIFIER_I;
        return true;
    default:
        // Every pseudo-class and pseudo-element. :first-child and :nth-child
        // ARE answerable from a streaming walk in principle, but only by
        // tracking each open element's position among its siblings, and
        // nothing that authoring tools emit for SVG needs it -- so the whole
        // family is refused rather than half-supported, and counted.
        return false;
    }
}

// Lexbor's selector chain -> `compounds`. Returns false when the chain uses
// something this matcher cannot evaluate, in which case the caller skips the
// rule entirely: a partially-applied selector is a wrong selector.
bool compileChain(const lxb_css_selector_list_t* list, std::vector<Compound>& out)
{
    for (const lxb_css_selector_t* sel = list->first; sel; sel = sel->next) {
        Simple simple;
        if (!compileSimple(sel, simple))
            return false;

        if (sel == list->first) {
            out.push_back(Compound{});
        } else {
            switch (sel->combinator) {
            case LXB_CSS_SELECTOR_COMBINATOR_CLOSE:
                break;  // same element -- stays in the current compound
            case LXB_CSS_SELECTOR_COMBINATOR_DESCENDANT:
                out.push_back(Compound{{}, Combinator::Descendant});
                break;
            case LXB_CSS_SELECTOR_COMBINATOR_CHILD:
                out.push_back(Compound{{}, Combinator::Child});
                break;
            default:
                // '+', '~' and '||' need the subject's PRECEDING SIBLINGS,
                // which the one-pass walk does not keep: an element is
                // resolved while its parent is still open, so its siblings
                // either have not been seen yet or have already been
                // discarded. Keeping them would cost memory proportional to
                // the widest element list in the file for a selector form
                // that no SVG exporter emits.
                return false;
            }
        }
        out.back().simples.push_back(std::move(simple));
    }
    return !out.empty();
}

bool attributeMatches(const QString& actual, const Simple& simple)
{
    const Qt::CaseSensitivity cs =
        simple.insensitive ? Qt::CaseInsensitive : Qt::CaseSensitive;
    const QString& want = simple.value;

    switch (simple.match) {
    case LXB_CSS_SELECTOR_MATCH_EQUAL:
        return actual.compare(want, cs) == 0;
    case LXB_CSS_SELECTOR_MATCH_INCLUDE:
        if (want.isEmpty()) return false;
        {
            static const QRegularExpression whitespace(QStringLiteral("\\s+"));
            for (const QString& item : actual.split(whitespace, Qt::SkipEmptyParts)) {
                if (item.compare(want, cs) == 0) return true;
            }
        }
        return false;
    case LXB_CSS_SELECTOR_MATCH_DASH:
        return actual.compare(want, cs) == 0
            || actual.startsWith(want + QLatin1Char('-'), cs);
    case LXB_CSS_SELECTOR_MATCH_PREFIX:
        return !want.isEmpty() && actual.startsWith(want, cs);
    case LXB_CSS_SELECTOR_MATCH_SUFFIX:
        return !want.isEmpty() && actual.endsWith(want, cs);
    case LXB_CSS_SELECTOR_MATCH_SUBSTRING:
        return !want.isEmpty() && actual.contains(want, cs);
    default:
        return false;
    }
}

// SVG is XML, so a type selector, an id and a class name are all
// CASE-SENSITIVE here -- unlike HTML, where `PATH` matches <path>. Getting
// this backwards would make `.Cls1` match class="cls1".
bool matchSimple(const Simple& simple, const SvgCssStyleSheet::Element& element)
{
    switch (simple.kind) {
    case Simple::Kind::Any:
        return true;
    case Simple::Kind::Type:
        return element.tag == simple.name;
    case Simple::Kind::Id:
        return !element.id.isEmpty() && element.id == simple.name;
    case Simple::Kind::Class:
        return element.classes.contains(simple.name);
    case Simple::Kind::AttrPresent:
        return element.attribute(simple.name) != nullptr;
    case Simple::Kind::AttrValue: {
        const QString* actual = element.attribute(simple.name);
        return actual && attributeMatches(*actual, simple);
    }
    }
    return false;
}

bool matchCompound(const Compound& compound, const SvgCssStyleSheet::Element& element)
{
    for (const Simple& simple : compound.simples) {
        if (!matchSimple(simple, element)) return false;
    }
    return true;
}

// Right-to-left matching with backtracking on Descendant -- the standard
// order, and the reason it is standard: the rightmost compound selects the
// subject, so a rule that cannot possibly apply is rejected on its first
// comparison instead of after walking the whole ancestor chain.
//
// `compoundIndex` and `trailIndex` both count down. Child steps exactly one
// ancestor; Descendant tries every ancestor and must backtrack, because
// `.a .b .c` against <a><b><b><c>> only matches if the FIRST .b tried is
// allowed to be given up on.
bool matchFrom(const std::vector<Compound>& compounds, int compoundIndex,
               const std::vector<SvgCssStyleSheet::Element>& trail, int trailIndex)
{
    if (compoundIndex < 0) return true;
    if (trailIndex < 0) return false;

    const Compound& compound = compounds[static_cast<std::size_t>(compoundIndex)];
    if (!matchCompound(compound, trail[static_cast<std::size_t>(trailIndex)]))
        return false;
    if (compoundIndex == 0) return true;

    if (compound.toPrevious == Combinator::Child)
        return matchFrom(compounds, compoundIndex - 1, trail, trailIndex - 1);

    for (int ancestor = trailIndex - 1; ancestor >= 0; --ancestor) {
        if (matchFrom(compounds, compoundIndex - 1, trail, ancestor))
            return true;
    }
    return false;
}

} // namespace

const QString* SvgCssStyleSheet::Element::attribute(const QString& name) const
{
    for (const auto& entry : attributes) {
        if (entry.first == name) return &entry.second;
    }
    return nullptr;
}

struct SvgCssStyleSheet::Impl {
    std::vector<CompiledRule> rules;
    // One flat pool the rules index into, rather than a vector per rule: a
    // selector list shares one declaration block, and this is what lets two
    // compiled rules point at the same declarations without copying them.
    std::vector<Declaration> declarations;
    Diagnostics diagnostics;
    int nextOrder = 0;
};

SvgCssStyleSheet::SvgCssStyleSheet() : m_impl(std::make_unique<Impl>()) {}
SvgCssStyleSheet::~SvgCssStyleSheet() = default;
SvgCssStyleSheet::SvgCssStyleSheet(SvgCssStyleSheet&&) noexcept = default;
SvgCssStyleSheet& SvgCssStyleSheet::operator=(SvgCssStyleSheet&&) noexcept = default;

bool SvgCssStyleSheet::isEmpty() const { return m_impl->rules.empty(); }

const SvgCssStyleSheet::Diagnostics& SvgCssStyleSheet::diagnostics() const
{
    return m_impl->diagnostics;
}

void SvgCssStyleSheet::addRules(const QString& css)
{
    if (css.trimmed().isEmpty()) return;

    // Lexbor reports every declaration as a pair of byte OFFSETS into the
    // data it was handed (it does not model SVG paint properties, so the
    // name and value come back as source slices rather than parsed values).
    // The bytes therefore have to outlive the parse, and only the parse --
    // everything kept below is a QString copy.
    const QByteArray utf8 = css.toUtf8();

    lxb_css_parser_t* parser = lxb_css_parser_create();
    if (!parser) return;
    if (lxb_css_parser_init(parser, nullptr) != LXB_STATUS_OK
        || lxb_css_parser_selectors_init(parser) != LXB_STATUS_OK) {
        lxb_css_parser_destroy(parser, true);
        return;
    }

    lxb_css_stylesheet_t* sheet = lxb_css_stylesheet_create(nullptr);
    if (!sheet) {
        lxb_css_parser_destroy(parser, true);
        return;
    }

    const lxb_status_t status = lxb_css_stylesheet_parse(
        sheet, parser, reinterpret_cast<const lxb_char_t*>(utf8.constData()),
        static_cast<size_t>(utf8.size()));
    if (status != LXB_STATUS_OK) {
        // Lexbor's own contract: broken CSS is not an error, so a failure
        // here is an allocation failure. Nothing partial is kept.
        lxb_css_stylesheet_destroy(sheet, true);
        lxb_css_parser_destroy(parser, true);
        return;
    }

    const lxb_css_rule_list_t* root = lxb_css_rule_list(sheet->root);
    for (const lxb_css_rule_t* rule = root ? root->first : nullptr;
         rule; rule = rule->next) {
        if (rule->type == LXB_CSS_RULE_AT_RULE) {
            // @media / @supports / @font-face. A conditional block applied
            // unconditionally is worse than one ignored -- @media print
            // would repaint the whole drawing.
            ++m_impl->diagnostics.atRulesSkipped;
            continue;
        }
        if (rule->type == LXB_CSS_RULE_BAD_STYLE) {
            // A prelude Lexbor could not parse as a selector list at all --
            // a pseudo-element among them is the common cause.
            ++m_impl->diagnostics.rulesTotal;
            ++m_impl->diagnostics.selectorsUnsupported;
            continue;
        }
        if (rule->type != LXB_CSS_RULE_STYLE)
            continue;

        const lxb_css_rule_style_t* style = lxb_css_rule_style(rule);
        if (!style || !style->selector || !style->declarations)
            continue;
        ++m_impl->diagnostics.rulesTotal;
        if (style->child && style->child->first)
            ++m_impl->diagnostics.nestedRulesSkipped;

        // The block is appended once; every selector of the list that
        // compiles points at this same range.
        const int firstDeclaration = static_cast<int>(m_impl->declarations.size());
        for (const lxb_css_rule_t* node = style->declarations->first;
             node; node = node->next) {
            if (node->type != LXB_CSS_RULE_DECLARATION) continue;
            const lxb_css_rule_declaration_t* declaration = lxb_css_rule_declaration(node);
            if (!declaration) continue;
            const auto& offset = declaration->offset;
            if (offset.name_end <= offset.name_begin
                || offset.value_end < offset.value_begin
                || offset.value_end > static_cast<size_t>(utf8.size()))
                continue;

            Declaration out;
            out.property = QString::fromUtf8(
                utf8.constData() + offset.name_begin,
                static_cast<int>(offset.name_end - offset.name_begin)).trimmed().toLower();
            out.value = QString::fromUtf8(
                utf8.constData() + offset.value_begin,
                static_cast<int>(offset.value_end - offset.value_begin)).trimmed();
            out.important = declaration->important;
            if (!out.property.isEmpty())
                m_impl->declarations.push_back(std::move(out));
        }
        const int declarationCount =
            static_cast<int>(m_impl->declarations.size()) - firstDeclaration;
        if (declarationCount == 0)
            continue;

        bool anyCompiled = false;
        for (const lxb_css_selector_list_t* list = style->selector; list;
             list = list->next) {
            CompiledRule compiled;
            if (!compileChain(list, compiled.compounds)) {
                ++m_impl->diagnostics.selectorsUnsupported;
                continue;
            }
            compiled.specificity =
                (static_cast<quint32>(lxb_css_selector_sp_a(list->specificity)) << 18)
                | (static_cast<quint32>(lxb_css_selector_sp_b(list->specificity)) << 9)
                | static_cast<quint32>(lxb_css_selector_sp_c(list->specificity));
            compiled.order = m_impl->nextOrder++;
            compiled.firstDeclaration = firstDeclaration;
            compiled.declarationCount = declarationCount;
            m_impl->rules.push_back(std::move(compiled));
            anyCompiled = true;
        }
        if (!anyCompiled)
            m_impl->declarations.resize(static_cast<std::size_t>(firstDeclaration));
    }

    lxb_css_stylesheet_destroy(sheet, true);
    lxb_css_parser_destroy(parser, true);
}

std::vector<SvgCssStyleSheet::Declaration>
SvgCssStyleSheet::declarationsFor(const std::vector<Element>& trail) const
{
    std::vector<Declaration> out;
    if (trail.empty() || m_impl->rules.empty()) return out;

    // (!important, specificity, source order) is the CSS cascade's own key,
    // and the sort is STABLE so the order of declarations inside one block
    // survives -- `fill: g; fill: h` has to stay g-then-h, or the last
    // writer is no longer the winner.
    struct Keyed {
        quint32 specificity;
        int order;
        bool important;
        const Declaration* declaration;
    };
    std::vector<Keyed> keyed;
    for (const CompiledRule& rule : m_impl->rules) {
        if (!matchFrom(rule.compounds,
                       static_cast<int>(rule.compounds.size()) - 1,
                       trail, static_cast<int>(trail.size()) - 1))
            continue;
        for (int i = 0; i < rule.declarationCount; ++i) {
            const Declaration& declaration =
                m_impl->declarations[static_cast<std::size_t>(rule.firstDeclaration + i)];
            keyed.push_back({rule.specificity, rule.order, declaration.important,
                             &declaration});
        }
    }

    std::stable_sort(keyed.begin(), keyed.end(), [](const Keyed& a, const Keyed& b) {
        return std::tie(a.important, a.specificity, a.order)
             < std::tie(b.important, b.specificity, b.order);
    });

    out.reserve(keyed.size());
    for (const Keyed& entry : keyed)
        out.push_back(*entry.declaration);
    return out;
}
