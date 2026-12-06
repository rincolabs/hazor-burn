#pragma once

#include "core/ShapeTypes.hpp"
#include "io/VectorImportTypes.hpp"

#include <QString>

struct SvgShapeConversionResult {
    bool success = false;
    ShapeData shapeData;
    QString errorMessage;
};

class SvgShapeConverter {
public:
    SvgShapeConversionResult convertFromResource(const QString& resourcePath);

    // Structure-preserving import of an SVG FILE: one entry per drawable
    // element, each carrying its own geometry, style and group trail. The
    // result is the format-neutral IR every vector adapter produces
    // (io/VectorImportTypes.hpp), so the SVG path and the CAD/plotter paths
    // share one importer.
    ImportedVectorDocument convertDocument(const QString& filePath);
};
