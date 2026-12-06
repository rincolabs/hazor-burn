#pragma once

#include "io/IVectorImportAdapter.hpp"

// DXF (AutoCAD Drawing Interchange Format), read through the vendored
// libdxfrw (3rdparty-src/libdxfrw/). Geometry only: the entities a cutter can
// follow become paths, and the ones it cannot (text, dimensions, hatches) are
// skipped with a diagnostic rather than approximated.
class DxfVectorImportAdapter : public IVectorImportAdapter {
public:
    QString adapterName() const override;
    QStringList supportedExtensions() const override;
    bool canImport(const QString& filePath) const override;
    ImportedVectorDocument importFile(const QString& filePath) override;
};
