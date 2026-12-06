#pragma once

#include "operations/OperationParams.hpp"

#include <QString>
#include <QVariantMap>
#include <vector>

// How an IMAGE OBJECT's pixels become burn intensities, stored on
// LayerTreeNode::rasterProcess (feat-image-raster-flow.md D1). It belongs to
// the object, not to the operation: swapping the operation must not redefine
// the preparation of the image, and the same image in two operations keeps one
// configuration. The operation keeps only what EXECUTION needs (speed, power,
// passes, DPI, scan method, overscan).
enum class RasterMode { Threshold, Grayscale, Ordered, ErrorDiffusion, Halftone };

struct RasterProcessData {
    RasterMode mode = RasterMode::ErrorDiffusion;
    // Ordered (Bayer/BayerBlue) and ErrorDiffusion (the 8 kernels) only.
    DitherMethod algorithm = DitherMethod::FloydSteinberg;
    int thresholdLevel = 128;      // Threshold: luminance at or below this burns
    double gamma = 1.0;            // Grayscale/Halftone tonal response
    // No power floor here: the low end of the power range is
    // OperationParams::minPower01, applied by the backend at compile time
    // next to power01. This struct says which pixels burn and how dark they
    // are; what "dark" costs in watts is the operation's half of the job.
    int halftoneCellPx = 8;
    double halftoneAngleDeg = 45.0;
    int halftoneShape = 0;         // 0 circle, 1 diamond, 2 line
    bool invert = false;
    // Neighbourhood pre-filters, 0..100 (D4 — they read neighbours, so they
    // cannot be per-pixel adjustment layers). 0 disables.
    int preSharpen = 0;
    int preDenoise = 0;

    bool usesAlgorithm() const
    {
        return mode == RasterMode::Ordered || mode == RasterMode::ErrorDiffusion;
    }

    // Bridges to/from the generic scalar QVariantMap the project-file
    // serializer round-trips, same contract as CurvesData::toParams().
    QVariantMap toParams() const;
    static RasterProcessData fromParams(const QVariantMap& params);

    // D5: an image object in a pre-feature .hburn has no rasterProcess, and the
    // dither it burned with lived on the operation. Reproduces it exactly.
    static RasterProcessData fromOperationParams(const OperationParams& params);
};

namespace rasterprocess {

struct ModeInfo { RasterMode mode; QString id; QString displayName; };
const std::vector<ModeInfo>& modes();
QString modeId(RasterMode mode);
RasterMode modeFromId(const QString& id, RasterMode fallback = RasterMode::ErrorDiffusion);

// The dither kernels, split by which mode offers them. One table for the
// persisted id, the menu label and the mode gate, so the dialog's combo and
// the .hburn writer cannot disagree about a kernel's name.
struct AlgorithmInfo { DitherMethod method; QString id; QString displayName; bool ordered; };
const std::vector<AlgorithmInfo>& algorithms();
QString algorithmId(DitherMethod method);
DitherMethod algorithmFromId(const QString& id,
                             DitherMethod fallback = DitherMethod::FloydSteinberg);

struct ShapeInfo { int shape; QString displayName; };
const std::vector<ShapeInfo>& halftoneShapes();

} // namespace rasterprocess
