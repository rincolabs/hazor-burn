#include "RasterProcessData.hpp"

#include <algorithm>

namespace rasterprocess {

const std::vector<ModeInfo>& modes()
{
    static const std::vector<ModeInfo> kModes = {
        { RasterMode::Threshold,      QStringLiteral("threshold"),      QStringLiteral("Threshold") },
        { RasterMode::Grayscale,      QStringLiteral("grayscale"),      QStringLiteral("Grayscale") },
        { RasterMode::Ordered,        QStringLiteral("ordered"),        QStringLiteral("Ordered") },
        { RasterMode::ErrorDiffusion, QStringLiteral("error_diffusion"), QStringLiteral("Error Diffusion") },
        { RasterMode::Halftone,       QStringLiteral("halftone"),       QStringLiteral("Newsprint") },
    };
    return kModes;
}

QString modeId(RasterMode mode)
{
    for (const ModeInfo& info : modes()) {
        if (info.mode == mode) return info.id;
    }
    return QStringLiteral("error_diffusion");
}

RasterMode modeFromId(const QString& id, RasterMode fallback)
{
    for (const ModeInfo& info : modes()) {
        if (info.id == id) return info.mode;
    }
    return fallback;
}

const std::vector<AlgorithmInfo>& algorithms()
{
    // The id strings are the ones ProjectFileService has always written for
    // OperationParams::dither — a .hburn's dither name must not change meaning.
    static const std::vector<AlgorithmInfo> kAlgorithms = {
        { DitherMethod::FloydSteinberg,    QStringLiteral("floyd_steinberg"),      QStringLiteral("Floyd-Steinberg"), false },
        { DitherMethod::Atkinson,          QStringLiteral("atkinson"),             QStringLiteral("Atkinson"), false },
        { DitherMethod::JarvisJudiceNinke, QStringLiteral("jarvis_judice_ninke"),  QStringLiteral("Jarvis-Judice-Ninke"), false },
        { DitherMethod::Stucki,            QStringLiteral("stucki"),               QStringLiteral("Stucki"), false },
        { DitherMethod::Burkes,            QStringLiteral("burkes"),               QStringLiteral("Burkes"), false },
        { DitherMethod::Sierra3,           QStringLiteral("sierra3"),              QStringLiteral("Sierra 3"), false },
        { DitherMethod::Sierra2,           QStringLiteral("sierra2"),              QStringLiteral("Sierra 2"), false },
        { DitherMethod::Sierra2_4a,        QStringLiteral("sierra2_4a"),           QStringLiteral("Sierra 2-4A"), false },
        { DitherMethod::Bayer,             QStringLiteral("bayer"),                QStringLiteral("Bayer 8×8"), true },
        { DitherMethod::BayerBlue,         QStringLiteral("bayer_blue"),           QStringLiteral("Bayer Blue Noise"), true },
    };
    return kAlgorithms;
}

QString algorithmId(DitherMethod method)
{
    for (const AlgorithmInfo& info : algorithms()) {
        if (info.method == method) return info.id;
    }
    return QStringLiteral("floyd_steinberg");
}

DitherMethod algorithmFromId(const QString& id, DitherMethod fallback)
{
    for (const AlgorithmInfo& info : algorithms()) {
        if (info.id == id) return info.method;
    }
    return fallback;
}

const std::vector<ShapeInfo>& halftoneShapes()
{
    static const std::vector<ShapeInfo> kShapes = {
        { 0, QStringLiteral("Round") },
        { 1, QStringLiteral("Diamond") },
        { 2, QStringLiteral("Line") },
    };
    return kShapes;
}

} // namespace rasterprocess

QVariantMap RasterProcessData::toParams() const
{
    QVariantMap params;
    params[QStringLiteral("mode")] = rasterprocess::modeId(mode);
    params[QStringLiteral("algorithm")] = rasterprocess::algorithmId(algorithm);
    params[QStringLiteral("thresholdLevel")] = thresholdLevel;
    params[QStringLiteral("gamma")] = gamma;
    params[QStringLiteral("halftoneCellPx")] = halftoneCellPx;
    params[QStringLiteral("halftoneAngleDeg")] = halftoneAngleDeg;
    params[QStringLiteral("halftoneShape")] = halftoneShape;
    params[QStringLiteral("invert")] = invert;
    params[QStringLiteral("preSharpen")] = preSharpen;
    params[QStringLiteral("preDenoise")] = preDenoise;
    return params;
}

RasterProcessData RasterProcessData::fromParams(const QVariantMap& params)
{
    RasterProcessData data;
    data.mode = rasterprocess::modeFromId(params.value(QStringLiteral("mode")).toString(),
                                          data.mode);
    data.algorithm = rasterprocess::algorithmFromId(
        params.value(QStringLiteral("algorithm")).toString(), data.algorithm);
    data.thresholdLevel = std::clamp(
        params.value(QStringLiteral("thresholdLevel"), data.thresholdLevel).toInt(), 0, 255);
    // The clamps are the DIALOG's own slider ranges, deliberately: a file
    // carrying a value outside one would be shown clamped by the slider and
    // still burned with the stored number, which is the one thing the shared
    // conversion (D2) exists to make impossible.
    data.gamma = std::clamp(
        params.value(QStringLiteral("gamma"), data.gamma).toDouble(), 0.1, 4.0);
    data.halftoneCellPx = std::clamp(
        params.value(QStringLiteral("halftoneCellPx"), data.halftoneCellPx).toInt(), 2, 32);
    data.halftoneAngleDeg = std::clamp(
        params.value(QStringLiteral("halftoneAngleDeg"), data.halftoneAngleDeg).toDouble(),
        0.0, 90.0);
    data.halftoneShape = std::clamp(
        params.value(QStringLiteral("halftoneShape"), data.halftoneShape).toInt(), 0, 2);
    data.invert = params.value(QStringLiteral("invert"), data.invert).toBool();
    data.preSharpen = std::clamp(
        params.value(QStringLiteral("preSharpen"), data.preSharpen).toInt(), 0, 100);
    data.preDenoise = std::clamp(
        params.value(QStringLiteral("preDenoise"), data.preDenoise).toInt(), 0, 100);
    return data;
}

RasterProcessData RasterProcessData::fromOperationParams(const OperationParams& params)
{
    RasterProcessData data;
    // Bayer/BayerBlue are the ordered pair; everything else diffuses error.
    const DitherMethod method = params.dither;
    data.algorithm = method;
    data.mode = (method == DitherMethod::Bayer || method == DitherMethod::BayerBlue)
        ? RasterMode::Ordered : RasterMode::ErrorDiffusion;
    return data;
}
