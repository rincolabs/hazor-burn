#pragma once

#include "Path.hpp"
#include "core/ShapeTypes.hpp"
#include <QTransform>
#include <QSize>

// One-way adapter from the editor's shape geometry (ShapeTypes::VectorPath)
// to CAM work-space micron (CAM-ARCHITECTURE.md §G.2) — ShapeTypes.hpp is
// UNCHANGED by this; PathConvert is purely a reader at the geom_lib
// boundary. The only reason geom_lib (otherwise Qt6::Core-only, §C.1)
// touches core/ShapeTypes.hpp and Qt6::Gui at all is this single, narrow,
// one-way include.
namespace geometry {

// `localToNdc` is the FULL local-shape-space -> canvas-NDC transform for
// this shape instance: the owning node's accumulatedTransform() composed
// with ShapeData::transform.localToCanvas, in that order
// (`shapeData.transform.localToCanvas * node->accumulatedTransform()` in
// Qt's left-applied-first convention) — a shape nested in a group needs
// the group's transform too, which is why this is accumulatedTransform()
// and not just the node's own `transform` field. The caller builds this:
// geom_lib must not include core/LayerTreeNode.hpp.
//
// `documentSizePx` + `resolutionDpi` carry the NDC -> document px -> work
// space µm steps (§A.3.2/§C.4): canvas NDC spans the full document rect, so
// px = (ndc.x+1)/2 * width, (1-ndc.y)/2 * height (Y flips: NDC is
// conventionally Y-up here, document px is Y-down), then units::pxToUm.
Path convertVectorPath(const VectorPath& path, const QTransform& localToNdc,
                       QSize documentSizePx, double resolutionDpi);

// The same canvas-NDC -> work-space µm step convertVectorPath uses
// internally, exported for callers that map a single point rather than a
// whole VectorPath (e.g. a raster layer's own four corners, which have no
// VectorPath at all -- CAM-ARCHITECTURE.md §F phase 2 raster support).
PointUm ndcToWork(QPointF ndc, QSize documentSizePx, double resolutionDpi);

} // namespace geometry
