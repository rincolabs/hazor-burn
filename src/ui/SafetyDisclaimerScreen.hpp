#pragma once

#include "ui/rmlui/RmlUiScreen.hpp"

#include <RmlUi/Core/DataModelHandle.h>

namespace Rml {
class Event;
}

// One-time startup Safety Notice & Open-Source Disclaimer (also reviewable at
// any time via Help -> Safety Notice). Backed by
// src/resources/rmlui/safety-disclaimer.rml.
//
// Acceptance is stored as an integer version in QSettings so future material
// revisions to the safety notice can re-prompt once without losing track of
// prior acknowledgements.
class SafetyDisclaimerScreen final : public RmlUiScreen {
    Q_OBJECT

public:
    static constexpr int kCurrentVersion = 1;

    static bool isAccepted();
    static void markAccepted();

    // `reviewOnly = false` (default): first-run mode with mandatory checkbox
    // gating "I Understand, Continue" and a "Quit" option.
    // `reviewOnly = true`: read-only review mode opened from Help menu.
    explicit SafetyDisclaimerScreen(bool reviewOnly = false, QObject* parent = nullptr);

    bool wasAccepted() const { return m_accepted; }
    bool requestedQuit() const { return m_requestedQuit; }
    bool requestedCalibration() const { return m_requestedCalibration; }

    QString documentPath() const override;
    QString modelName() const override;
    QString windowTitle() const override;
    QSize preferredSize() const override;
    void bindModel(Rml::DataModelConstructor& constructor) override;
    void documentLoaded(Rml::ElementDocument* document) override;

private:
    void rebuild();
    void refresh();

    bool getAcknowledged() const { return m_acknowledged; }
    void setAcknowledged(bool value);

    void evAcceptContinue(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evQuitApp(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evOpenCalibration(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evCloseDialog(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);

    bool m_reviewOnly = false;
    bool m_acknowledged = false;
    bool m_accepted = false;
    bool m_requestedQuit = false;
    bool m_requestedCalibration = false;

    // --- bound model
    bool m_requireConfirm = true;
    bool m_continueDisabled = true;
    Rml::String m_badgeText;
    Rml::String m_badgeCls;
    Rml::String m_footerNote;
};
