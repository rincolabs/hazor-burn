#pragma once

#include <QString>

// Reads an .rml document and expands Hazor's one extension to the format:
//
//     <include src="panel-laser.rml"/>
//
// resolved relative to the file it appears in, recursively.
//
// RmlUi's own template mechanism cannot express this -- a document may carry
// exactly one <body template="...">, and that wraps the document rather than
// pulling fragments into it -- while the design system's screens are assembled
// from panels that the Wizard and the Edit dialog both include. Expanding
// before the parse (the result goes to Rml::Context::LoadDocumentFromMemory)
// keeps it honest: what RmlUi sees is one ordinary document, so data bindings
// written inside a partial are instanced by the normal XML path and behave
// exactly as if they had been typed inline.
namespace rmlui {

// Returns the expanded markup, or an empty string on failure (missing file,
// include cycle), with the reason in `error` when one is given.
QString loadDocumentMarkup(const QString& path, QString* error = nullptr);

} // namespace rmlui
