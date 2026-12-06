#include "ui/rmlui/RmlUiTheme.hpp"

#include <QDebug>

#include <algorithm>
#include <array>
#include <utility>

namespace rmlui {

namespace {

// Same channel-offset derivation as ClassicTheme / DarkerTheme on the Qt side.
QColor tone(const QColor& c, int delta)
{
    return QColor(
        std::clamp(c.red() + delta, 0, 255),
        std::clamp(c.green() + delta, 0, 255),
        std::clamp(c.blue() + delta, 0, 255));
}

} // namespace

Theme Theme::fromBase(const QColor& base)
{
    Theme t;
    t.baseColor = base;

    // Derived from baseColor: panels & chrome
    t.bgPanel         = base;
    t.bgHeader        = tone(base, -13);
    t.bgCard          = tone(base, -7);
    t.bgCardHover     = tone(base, -1);
    t.bgItemHover     = tone(base, -3);
    t.bgWell          = tone(base, -17);
    t.bgElevated      = tone(base, +10);

    // Derived from baseColor: form controls
    t.bgField         = tone(base, -21);
    t.bgFieldFocus    = tone(base, -26);
    t.bgFieldDisabled = tone(base, -12);

    // Derived from baseColor: neutral borders, dividers & scrollbars
    t.borderDark          = tone(base, -28);
    t.borderSubtle        = tone(base, +9);
    t.border              = tone(base, +15);
    t.borderStrong        = tone(base, +27);
    t.borderHover         = tone(base, +49);
    t.borderBright        = tone(base, +85);
    t.scrollbarThumb      = tone(base, +32);
    t.scrollbarThumbHover = tone(base, +64);

    // Fixed tokens: text
    t.text                 = QColor(QStringLiteral("#e8e9eb"));
    t.textDim              = QColor(QStringLiteral("#b4b6bb"));
    t.textBadge            = QColor(QStringLiteral("#d2d4d8"));
    t.textMuted            = QColor(QStringLiteral("#8b8d93"));
    t.textDisabled         = QColor(QStringLiteral("#6b6d73"));
    t.textOnDisabledAccent = QColor(QStringLiteral("#dfe3e8"));
    t.textOnDone           = QColor(QStringLiteral("#14261c"));
    t.white                = QColor(QStringLiteral("#ffffff"));

    // Fixed tokens: buttons
    t.btnBg             = QColor(QStringLiteral("#45474c"));
    t.btnBgHover        = QColor(QStringLiteral("#50525a"));
    t.btnBgActive       = QColor(QStringLiteral("#3b3c40"));
    t.btnBgDisabled     = QColor(QStringLiteral("#3a3b3f"));
    t.btnBorder         = QColor(QStringLiteral("#55575d"));
    t.btnBorderHover    = QColor(QStringLiteral("#6b6d73"));
    t.btnBorderDisabled = QColor(QStringLiteral("#4a4b50"));
    t.btnDangerBg       = QColor(QStringLiteral("#432a2b"));
    t.btnDangerBgHover  = QColor(QStringLiteral("#553335"));
    t.btnDangerBorder   = QColor(QStringLiteral("#6e3b3d"));

    // Fixed tokens: accent
    t.accent               = QColor(QStringLiteral("#2f6fd6"));
    t.accentHover          = QColor(QStringLiteral("#3270da"));
    t.accentHoverBorder    = QColor(QStringLiteral("#8bb4f2"));
    t.accentPress          = QColor(QStringLiteral("#2459b0"));
    t.accentHi             = QColor(QStringLiteral("#7aabf7"));
    t.accentFocus          = QColor(QStringLiteral("#bcd5fa"));
    t.accentTint           = QColor(QStringLiteral("#2b3a54"));
    t.accentTintRow        = QColor(QStringLiteral("#2f3a4d"));
    t.accentDisabledBg     = QColor(QStringLiteral("#2a4d86"));
    t.accentDisabledBorder = QColor(QStringLiteral("#5a7fb8"));

    // Fixed tokens: semantic status
    t.ok               = QColor(QStringLiteral("#7bd6a0"));
    t.okBg             = QColor(QStringLiteral("#27392f"));
    t.warn             = QColor(QStringLiteral("#f2c46d"));
    t.warnBg           = QColor(QStringLiteral("#43391f"));
    t.warnBorder       = QColor(QStringLiteral("#6e5a2a"));
    t.warnBannerBg     = QColor(QStringLiteral("#413527"));
    t.warnBannerBorder = QColor(QStringLiteral("#6e5a3b"));
    t.err              = QColor(QStringLiteral("#ff9a95"));
    t.errBg            = QColor(QStringLiteral("#432a2b"));
    t.errRowBg         = QColor(QStringLiteral("#3a2829"));
    t.errBorder        = QColor(QStringLiteral("#6e3b3d"));
    t.info             = QColor(QStringLiteral("#8fb8f5"));
    t.infoBg           = QColor(QStringLiteral("#2b3a54"));
    t.infoBorder       = QColor(QStringLiteral("#3f5a86"));

    return t;
}

const Theme& theme()
{
    // Base color matches ClassicTheme (src/theme/ClassicTheme.cpp).
    static const Theme instance = Theme::fromBase(QColor(QStringLiteral("#43474b")));
    return instance;
}

QString applyThemeTokens(const QString& text, const Theme& t)
{
    if (!text.contains(QLatin1String("${")))
        return text;

    const std::array<std::pair<QLatin1String, const QColor*>, 60> tokens{{
        // Panels & chrome
        {QLatin1String("${bg-panel}"),                &t.bgPanel},
        {QLatin1String("${bg-header}"),               &t.bgHeader},
        {QLatin1String("${bg-card}"),                 &t.bgCard},
        {QLatin1String("${bg-card-hover}"),           &t.bgCardHover},
        {QLatin1String("${bg-item-hover}"),           &t.bgItemHover},
        {QLatin1String("${bg-well}"),                 &t.bgWell},
        {QLatin1String("${bg-elevated}"),             &t.bgElevated},
        // Form controls
        {QLatin1String("${bg-field}"),                &t.bgField},
        {QLatin1String("${bg-field-focus}"),          &t.bgFieldFocus},
        {QLatin1String("${bg-field-disabled}"),       &t.bgFieldDisabled},
        // Borders, dividers & scrollbars
        {QLatin1String("${border-dark}"),             &t.borderDark},
        {QLatin1String("${border-subtle}"),           &t.borderSubtle},
        {QLatin1String("${border}"),                  &t.border},
        {QLatin1String("${border-strong}"),           &t.borderStrong},
        {QLatin1String("${border-hover}"),            &t.borderHover},
        {QLatin1String("${border-bright}"),           &t.borderBright},
        {QLatin1String("${scrollbar-thumb}"),         &t.scrollbarThumb},
        {QLatin1String("${scrollbar-thumb-hover}"),   &t.scrollbarThumbHover},
        // Text
        {QLatin1String("${text}"),                    &t.text},
        {QLatin1String("${text-dim}"),                &t.textDim},
        {QLatin1String("${text-badge}"),              &t.textBadge},
        {QLatin1String("${text-muted}"),              &t.textMuted},
        {QLatin1String("${text-disabled}"),           &t.textDisabled},
        {QLatin1String("${text-on-disabled-accent}"), &t.textOnDisabledAccent},
        {QLatin1String("${text-on-done}"),            &t.textOnDone},
        {QLatin1String("${white}"),                   &t.white},
        // Buttons
        {QLatin1String("${btn-bg}"),                  &t.btnBg},
        {QLatin1String("${btn-bg-hover}"),            &t.btnBgHover},
        {QLatin1String("${btn-bg-active}"),           &t.btnBgActive},
        {QLatin1String("${btn-bg-disabled}"),         &t.btnBgDisabled},
        {QLatin1String("${btn-border}"),              &t.btnBorder},
        {QLatin1String("${btn-border-hover}"),        &t.btnBorderHover},
        {QLatin1String("${btn-border-disabled}"),     &t.btnBorderDisabled},
        {QLatin1String("${btn-danger-bg}"),           &t.btnDangerBg},
        {QLatin1String("${btn-danger-bg-hover}"),     &t.btnDangerBgHover},
        {QLatin1String("${btn-danger-border}"),       &t.btnDangerBorder},
        // Accent
        {QLatin1String("${accent}"),                  &t.accent},
        {QLatin1String("${accent-hover}"),            &t.accentHover},
        {QLatin1String("${accent-hover-border}"),     &t.accentHoverBorder},
        {QLatin1String("${accent-press}"),            &t.accentPress},
        {QLatin1String("${accent-hi}"),               &t.accentHi},
        {QLatin1String("${accent-focus}"),            &t.accentFocus},
        {QLatin1String("${accent-tint}"),             &t.accentTint},
        {QLatin1String("${accent-tint-row}"),         &t.accentTintRow},
        {QLatin1String("${accent-disabled-bg}"),      &t.accentDisabledBg},
        {QLatin1String("${accent-disabled-border}"),  &t.accentDisabledBorder},
        // Semantic status
        {QLatin1String("${ok}"),                      &t.ok},
        {QLatin1String("${ok-bg}"),                   &t.okBg},
        {QLatin1String("${warn}"),                    &t.warn},
        {QLatin1String("${warn-bg}"),                 &t.warnBg},
        {QLatin1String("${warn-border}"),             &t.warnBorder},
        {QLatin1String("${warn-banner-bg}"),          &t.warnBannerBg},
        {QLatin1String("${warn-banner-border}"),      &t.warnBannerBorder},
        {QLatin1String("${err}"),                     &t.err},
        {QLatin1String("${err-bg}"),                  &t.errBg},
        {QLatin1String("${err-row-bg}"),              &t.errRowBg},
        {QLatin1String("${err-border}"),              &t.errBorder},
        {QLatin1String("${info}"),                    &t.info},
        {QLatin1String("${info-bg}"),                 &t.infoBg},
        {QLatin1String("${info-border}"),             &t.infoBorder},
    }};

    QString out = text;
    for (const auto& [placeholder, color] : tokens)
        out.replace(placeholder, hex(*color));

    if (out.contains(QLatin1String("${")))
        qWarning() << "RmlUiTheme: unresolved theme token left in RCSS/RML";
    return out;
}

QByteArray applyThemeTokens(const QByteArray& utf8, const Theme& t)
{
    if (!utf8.contains("${"))
        return utf8;
    return applyThemeTokens(QString::fromUtf8(utf8), t).toUtf8();
}

} // namespace rmlui
