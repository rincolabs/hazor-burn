#include "ui/SafetyDisclaimerScreen.hpp"

#include <RmlUi/Core/DataModelHandle.h>
#include <RmlUi/Core/Variant.h>

#include <QSettings>

namespace {

constexpr char kDisclaimerVersionKey[] = "safety/disclaimerAcceptedVersion";

Rml::String text(const QString& value)
{
    return value.toUtf8().constData();
}

} // namespace

bool SafetyDisclaimerScreen::isAccepted()
{
    QSettings settings;
    return settings.value(QLatin1String(kDisclaimerVersionKey), 0).toInt() >= kCurrentVersion;
}

void SafetyDisclaimerScreen::markAccepted()
{
    QSettings settings;
    settings.setValue(QLatin1String(kDisclaimerVersionKey), kCurrentVersion);
}

SafetyDisclaimerScreen::SafetyDisclaimerScreen(bool reviewOnly, QObject* parent)
    : RmlUiScreen(parent)
    , m_reviewOnly(reviewOnly)
    , m_acknowledged(reviewOnly)
{
    rebuild();
}

QString SafetyDisclaimerScreen::documentPath() const
{
    return QStringLiteral(":/rmlui/safety-disclaimer.rml");
}

QString SafetyDisclaimerScreen::modelName() const
{
    return QStringLiteral("safety_disclaimer");
}

QString SafetyDisclaimerScreen::windowTitle() const
{
    return tr("Important Safety Notice");
}

QSize SafetyDisclaimerScreen::preferredSize() const
{
    return QSize(740, m_reviewOnly ? 560 : 640);
}

void SafetyDisclaimerScreen::bindModel(Rml::DataModelConstructor& constructor)
{
    constructor.Bind("require_confirm", &m_requireConfirm);
    constructor.Bind("continue_disabled", &m_continueDisabled);
    constructor.Bind("badge_text", &m_badgeText);
    constructor.Bind("badge_cls", &m_badgeCls);
    constructor.Bind("footer_note", &m_footerNote);

    constructor.BindFunc("acknowledged",
        [this](Rml::Variant& v) { v = getAcknowledged(); },
        [this](const Rml::Variant& v) { setAcknowledged(v.Get<bool>(false)); });

    constructor.BindEventCallback("accept_continue", &SafetyDisclaimerScreen::evAcceptContinue, this);
    constructor.BindEventCallback("quit_app", &SafetyDisclaimerScreen::evQuitApp, this);
    constructor.BindEventCallback("open_calibration", &SafetyDisclaimerScreen::evOpenCalibration, this);
    constructor.BindEventCallback("close_dialog", &SafetyDisclaimerScreen::evCloseDialog, this);
}

void SafetyDisclaimerScreen::documentLoaded(Rml::ElementDocument*)
{
    refresh();
}

void SafetyDisclaimerScreen::setAcknowledged(bool value)
{
    if (m_acknowledged == value) return;
    m_acknowledged = value;
    refresh();
}

void SafetyDisclaimerScreen::rebuild()
{
    m_requireConfirm = !m_reviewOnly;
    m_continueDisabled = !m_acknowledged;
    if (m_reviewOnly) {
        m_badgeText = text(tr("Acknowledged"));
        m_badgeCls = "hz-badge ok";
        m_footerNote = "";
    } else {
        m_badgeText = text(tr("Open Source \xC2\xB7 GPL-3.0"));
        m_badgeCls = "hz-badge warn";
        m_footerNote = m_acknowledged
            ? ""
            : text(tr("Confirm the checkbox above to continue."));
    }
}

void SafetyDisclaimerScreen::refresh()
{
    rebuild();
    refreshModel();
}

void SafetyDisclaimerScreen::evAcceptContinue(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (!m_acknowledged) return;
    markAccepted();
    m_accepted = true;
    emit closeRequested();
}

void SafetyDisclaimerScreen::evQuitApp(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_requestedQuit = true;
    emit closeRequested();
}

void SafetyDisclaimerScreen::evOpenCalibration(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_requestedCalibration = true;
    emit closeRequested();
}

void SafetyDisclaimerScreen::evCloseDialog(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    emit closeRequested();
}
