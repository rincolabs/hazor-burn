#pragma once

#include "io/VectorImportTypes.hpp"

#include <QString>
#include <QStringList>

// One interface per vector interchange format. An adapter only produces the
// neutral IR; ImageController::importVectorDocument owns the Document, the
// layer tree and undo, which is what makes a new format cost one adapter.
// Must be safe on malformed input: fail with an errorMessage, never crash.
class IVectorImportAdapter {
public:
    virtual ~IVectorImportAdapter() = default;

    virtual QString adapterName() const = 0;
    // Lower-case, no dot.
    virtual QStringList supportedExtensions() const = 0;

    // Cheap content sniff: extension match plus a light magic-byte check.
    virtual bool canImport(const QString& filePath) const = 0;

    virtual ImportedVectorDocument importFile(const QString& filePath) = 0;
};
