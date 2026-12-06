#pragma once

// Hazor's custom RmlUi element instancers, registered once by RmlUiRuntime
// right after Rml::Initialise().
//
// There is exactly one so far: <button>. RmlUi ships no instancer for that tag
// (it is a plain element, like <div>), so `disabled` would be an inert
// attribute -- no :disabled pseudo class for RCSS to style, and the click
// still firing. Hazor's design system styles and gates buttons with
// `disabled`/`data-attrif-disabled` throughout, so the tag is given the same
// form-control behaviour the markup already assumes.
void registerRmlUiElements();
