#pragma once

#include "core/ShapeTypes.hpp"

#include <QRectF>
#include <QSizeF>
#include <QString>
#include <QStringList>

#include <vector>

// One group on the way down to a drawable element. Carries the group's own
// state so a hidden group reimports hidden instead of showing its contents.
struct ImportedVectorGroupRef {
    // Identifies the group ELEMENT, not its name: keying on the label would
    // collapse every anonymous group in a file into one.
    int serial = 0;
    QString label;
    bool visible = true;
    // Organizational container rather than a unit (an Inkscape layer, a DXF
    // layer, an HPGL pen) -> LayerTreeNode::GroupRole::Layer.
    bool isLayer = false;
};

// One drawable element, with the group trail it was found under. The trail is
// what lets the importer rebuild nesting instead of flattening the file.
struct ImportedVectorElement {
    VectorPath path;        // source user units, Y-down, transforms applied
    ShapeStyle style;
    std::vector<ImportedVectorGroupRef> groupTrail;  // outermost first
    QString name;           // id/label/handle when the file carries one
    bool visible = true;
};

// What the file asked for and did not get. Generic on purpose: every format
// has its own list, and a skipped feature has no other way to reach the user.
struct ImportedVectorDiagnostics {
    QStringList warnings;
    // Geometry no substitute was invented for (DXF TEXT, a PDF glyph with no
    // outline). Not in the document at all.
    int elementsSkipped = 0;
    // Styling the adapter could not resolve; the element is there, painted
    // with the format's initial values.
    int stylesSkipped = 0;
    // Geometry that arrived subdivided or sampled rather than exact.
    int geometryApproximated = 0;

    bool anythingSkipped() const {
        return elementsSkipped > 0 || stylesSkipped > 0
            || geometryApproximated > 0 || !warnings.isEmpty();
    }
};

struct ImportedVectorDocument {
    bool success = false;
    QString errorMessage;
    std::vector<ImportedVectorElement> elements;
    ImportedVectorDiagnostics diagnostics;
    // The file's coordinate system, in its own user units.
    QRectF viewBox;
    bool hasViewBox = false;
    // Physical size of `viewBox` when the file states real units. Zero when it
    // states none: inventing a scale is how a part comes out the wrong size.
    QSizeF physicalSizeMm;
    bool hasPhysicalSize = false;
};
