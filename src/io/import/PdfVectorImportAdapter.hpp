#pragma once

#include "io/IVectorImportAdapter.hpp"

// PDF, and the Illustrator files that are PDF underneath (.ai saved with
// "Create PDF Compatible File"), read through the prebuilt PDFium resolved at
// runtime by PdfiumLibrary.hpp.
//
// Geometry only, like the DXF adapter: the page's path objects become paths,
// and what a cutter cannot follow -- text, raster images, shadings -- is
// skipped with a diagnostic rather than approximated or rasterized.
class PdfVectorImportAdapter : public IVectorImportAdapter {
public:
    QString adapterName() const override;
    QStringList supportedExtensions() const override;
    bool canImport(const QString& filePath) const override;
    ImportedVectorDocument importFile(const QString& filePath) override;
};
