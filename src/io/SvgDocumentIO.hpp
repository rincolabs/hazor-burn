#pragma once

#include <QString>

class Document;

// SVG as a DOCUMENT format, not as the icon-library path converter that
// SvgShapeConverter::convertFromResource() provides.
//
// Both directions work in document MILLIMETRES, which is the only choice that
// survives a round trip on a machine that cuts material: the file states
// `width="300mm" height="200mm" viewBox="0 0 300 200"`, so one SVG user unit
// is one millimetre and a 50 mm hole reimports as a 50 mm hole regardless of
// what DPI either end assumed. Exporting in pixels would make the result
// depend on Document::resolutionDpi, and an importer that guessed 96 dpi
// where the author meant 72 would quietly cut the part 33% too large.
namespace svgio {

// Serializes the document's vector geometry: nested <g> for Group nodes
// (structure and presentation only — each <path> already carries its full
// accumulated placement baked into `d`, so emitting the group transform too
// would apply it twice on reimport), carrying inkscape:groupmode="layer" for a
// Layer container so the organization round-trips; <path> for shape layers,
// with fill, stroke, stroke-width and fill-rule. Raster layers are skipped — this is a
// vector interchange format, and silently rasterizing into it would lose the
// one property that makes the file useful.
//
// Returns false and fills `errorMessage` on an I/O failure or when the
// document holds no vector geometry at all.
bool exportDocument(const Document& doc, const QString& filePath,
                    QString* errorMessage = nullptr);

// The SVG text itself, for callers that want to inspect or test it without
// touching the filesystem.
QString buildSvg(const Document& doc);

} // namespace svgio
