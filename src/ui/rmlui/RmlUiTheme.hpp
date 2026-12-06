#pragma once

#include <QByteArray>
#include <QColor>
#include <QString>

namespace rmlui {

// Complete colour palette for the RmlUi design system.
//
// Panel/form backgrounds, neutral borders, separators and scrollbar thumbs are
// derived from `baseColor` via uniform RGB channel offsets -- the same model
// ClassicTheme uses on the Qt side. Text, button, accent and semantic status
// colours are fixed tokens (not shifted when `baseColor` moves), kept here so
// every RCSS rule, RML template and C++ screen reads from one theme file.
struct Theme {
    QColor baseColor;

    // ── Derived from baseColor: panels & chrome ──
    QColor bgPanel;             // dialog / body / active tab / active step (base)
    QColor bgHeader;            // header / footer / sidebar / tabs / popup menus / scrollbar track
    QColor bgCard;              // form groups / selectable cards / filter & footer bars
    QColor bgCardHover;         // hovered selectable card
    QColor bgItemHover;         // hovered tab / wizard step / dropdown option
    QColor bgWell;              // recessed preview wells (workspace origin, position bed)
    QColor bgElevated;          // neutral notice and badge surfaces

    // ── Derived from baseColor: form controls ──
    QColor bgField;             // text input / select / combo / checkbox / toggle / radio / progress track
    QColor bgFieldFocus;        // focused text input
    QColor bgFieldDisabled;     // disabled form controls / read-only readout

    // ── Derived from baseColor: neutral borders, dividers & scrollbars ──
    QColor borderDark;          // structural chrome dividers (header/footer/sidebar/columns)
    QColor borderSubtle;        // subtle inner dividers / disabled field borders / well borders
    QColor border;              // card & group borders / .hz-sep / active step border
    QColor borderStrong;        // form control borders / popup borders / notice & empty borders
    QColor borderHover;         // hovered form control & card borders / radio & checkbox outlines
    QColor borderBright;        // hovered origin handle outline
    QColor scrollbarThumb;      // vertical scrollbar handle
    QColor scrollbarThumbHover; // hovered vertical scrollbar handle

    // ── Fixed tokens: text ──
    QColor text;
    QColor textDim;
    QColor textBadge;
    QColor textMuted;
    QColor textDisabled;
    QColor textOnDisabledAccent;
    QColor textOnDone;
    QColor white;

    // ── Fixed tokens: buttons ──
    QColor btnBg;
    QColor btnBgHover;
    QColor btnBgActive;
    QColor btnBgDisabled;
    QColor btnBorder;
    QColor btnBorderHover;
    QColor btnBorderDisabled;
    QColor btnDangerBg;
    QColor btnDangerBgHover;
    QColor btnDangerBorder;

    // ── Fixed tokens: accent ──
    QColor accent;
    QColor accentHover;
    QColor accentHoverBorder;
    QColor accentPress;
    QColor accentHi;
    QColor accentFocus;
    QColor accentTint;
    QColor accentTintRow;
    QColor accentDisabledBg;
    QColor accentDisabledBorder;

    // ── Fixed tokens: semantic status ──
    QColor ok;
    QColor okBg;
    QColor warn;
    QColor warnBg;
    QColor warnBorder;
    QColor warnBannerBg;
    QColor warnBannerBorder;
    QColor err;
    QColor errBg;
    QColor errRowBg;
    QColor errBorder;
    QColor info;
    QColor infoBg;
    QColor infoBorder;

    static Theme fromBase(const QColor& base);
};

// Default RmlUi theme, anchored on Qt ClassicTheme's base color (#43474b).
const Theme& theme();

// Convenience helper for C++ screens feeding RmlUi data-style-* bindings.
inline QString hex(const QColor& color) { return color.name(QColor::HexRgb); }

// Expands `${token}` placeholders in RCSS or RML text into plain `#rrggbb` hex
// strings from the active RmlUi theme. RmlUi's RCSS does not support CSS
// variables (`var()`), so HazorRmlFileInterface (for .rcss) and
// loadDocumentMarkup (for inline styles in .rml) expand these tokens in memory
// before handing pure RCSS/RML to RmlUi.
QString applyThemeTokens(const QString& text, const Theme& t = theme());
QByteArray applyThemeTokens(const QByteArray& utf8, const Theme& t = theme());

} // namespace rmlui
