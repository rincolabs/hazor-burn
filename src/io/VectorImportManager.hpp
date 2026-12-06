#pragma once

#include "io/IVectorImportAdapter.hpp"

#include <QString>
#include <QStringList>

#include <memory>
#include <vector>

// Routes a file to the right format adapter, and is the single answer to
// "which files open as geometry" — the File filter, the drag-and-drop test and
// the importer all ask it, so registering an adapter is all a format costs.
class VectorImportManager {
public:
    void registerAdapter(std::unique_ptr<IVectorImportAdapter> adapter);

    // The first adapter that claims the file, or nullptr.
    IVectorImportAdapter* adapterForFile(const QString& filePath) const;

    // Union of supported extensions across all adapters (lower-case, no dot).
    QStringList supportedExtensions() const;
    // QFileDialog filters: "all supported", one entry per adapter, "All files".
    QString openFileFilter() const;

    ImportedVectorDocument importFile(const QString& filePath);

private:
    std::vector<std::unique_ptr<IVectorImportAdapter>> m_adapters;
};

// Installs every adapter whose dependencies are available. One that cannot
// find its runtime library does not register, so the format disappears from
// the filter instead of failing at import time.
void registerDefaultVectorImportAdapters(VectorImportManager& manager);
VectorImportManager& vectorImportManager();
