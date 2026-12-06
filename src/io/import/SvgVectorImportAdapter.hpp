#pragma once

#include "io/IVectorImportAdapter.hpp"

// Thin wrapper over SvgShapeConverter, which already produces the neutral IR.
class SvgVectorImportAdapter : public IVectorImportAdapter {
public:
    QString adapterName() const override;
    QStringList supportedExtensions() const override;
    bool canImport(const QString& filePath) const override;
    ImportedVectorDocument importFile(const QString& filePath) override;
};
