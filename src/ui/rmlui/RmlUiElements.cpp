#include "ui/rmlui/RmlUiElements.hpp"

#include <RmlUi/Core/ElementInstancer.h>
#include <RmlUi/Core/Elements/ElementFormControl.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/EventListener.h>
#include <RmlUi/Core/Factory.h>
#include <RmlUi/Core/ID.h>

namespace {

// <button>, as the design system's markup expects it: ElementFormControl is
// what turns the `disabled` attribute into the :disabled pseudo class, and the
// click listener below is what keeps a disabled button from acting.
//
// The listener is added in the constructor, before any data-event-click
// controller can attach its own -- RmlUi dispatches a phase's listeners in
// registration order, so stopping propagation here is enough to keep the
// binding from running. Every screen still re-checks its own preconditions in
// the callback: a swallowed click is a UI nicety, never the only guard.
class ButtonElement final : public Rml::ElementFormControl, public Rml::EventListener {
public:
    explicit ButtonElement(const Rml::String& tag) : Rml::ElementFormControl(tag)
    {
        AddEventListener(Rml::EventId::Click, this);
    }

    Rml::String GetValue() const override { return GetAttribute<Rml::String>("value", ""); }
    void SetValue(const Rml::String& value) override { SetAttribute("value", value); }

    void ProcessEvent(Rml::Event& event) override
    {
        if (IsDisabled())
            event.StopImmediatePropagation();
    }
};

} // namespace

void registerRmlUiElements()
{
    // Static: Rml::Factory keeps the pointer, and instancers must outlive every
    // element they made (RmlUi calls ReleaseElement on them during Shutdown).
    static Rml::ElementInstancerGeneric<ButtonElement> buttonInstancer;
    Rml::Factory::RegisterElementInstancer("button", &buttonInstancer);
}
