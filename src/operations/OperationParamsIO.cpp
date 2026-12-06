#include "OperationParamsIO.hpp"

#include "core/RasterProcessData.hpp"

#include <QJsonValue>
#include <QMetaType>
#include <QVariant>
#include <algorithm>

namespace operations::io {

namespace {

QString powerModeToString(PowerMode mode)
{
    switch (mode) {
        case PowerMode::Default:  return QStringLiteral("default");
        case PowerMode::Constant: return QStringLiteral("constant");
        case PowerMode::Dynamic:  return QStringLiteral("dynamic");
    }
    return QStringLiteral("default");
}

PowerMode powerModeFromString(const QString& s)
{
    if (s == QLatin1String("constant")) return PowerMode::Constant;
    if (s == QLatin1String("dynamic"))  return PowerMode::Dynamic;
    return PowerMode::Default;
}

// The kernel names live in rasterprocess::algorithmId(), because the Raster
// Processing node persists the same vocabulary -- two tables would let a
// dither name mean one thing on the node and another on the operation.
QString ditherMethodToString(DitherMethod m) { return rasterprocess::algorithmId(m); }
DitherMethod ditherMethodFromString(const QString& s) { return rasterprocess::algorithmFromId(s); }

QString scanMethodToString(ScanMethod m)
{
    switch (m) {
        case ScanMethod::HorizontalBidirectional:  return QStringLiteral("horizontal_bidi");
        case ScanMethod::HorizontalUnidirectional: return QStringLiteral("horizontal_uni");
        case ScanMethod::VerticalBidirectional:    return QStringLiteral("vertical_bidi");
        case ScanMethod::VerticalUnidirectional:   return QStringLiteral("vertical_uni");
        case ScanMethod::Crosshatch:                return QStringLiteral("crosshatch");
        case ScanMethod::Diagonal:                  return QStringLiteral("diagonal");
        case ScanMethod::Spiral:                    return QStringLiteral("spiral");
    }
    return QStringLiteral("horizontal_bidi");
}

ScanMethod scanMethodFromString(const QString& s)
{
    if (s == QLatin1String("horizontal_uni")) return ScanMethod::HorizontalUnidirectional;
    if (s == QLatin1String("vertical_bidi"))  return ScanMethod::VerticalBidirectional;
    if (s == QLatin1String("vertical_uni"))   return ScanMethod::VerticalUnidirectional;
    if (s == QLatin1String("crosshatch"))     return ScanMethod::Crosshatch;
    if (s == QLatin1String("diagonal"))       return ScanMethod::Diagonal;
    if (s == QLatin1String("spiral"))         return ScanMethod::Spiral;
    return ScanMethod::HorizontalBidirectional;
}

QJsonValue variantToJson(const QVariant& value)
{
    if (value.canConvert<QColor>()) {
        const QColor color = value.value<QColor>();
        if (color.isValid()) return color.name(QColor::HexArgb);
    }
    switch (value.metaType().id()) {
    case QMetaType::Bool: return value.toBool();
    case QMetaType::Int: return value.toInt();
    case QMetaType::Double:
    case QMetaType::Float: return value.toDouble();
    case QMetaType::QString: return value.toString();
    default: return value.toString();
    }
}

QVariant jsonToVariant(const QJsonValue& value)
{
    if (value.isBool()) return value.toBool();
    if (value.isDouble()) return value.toDouble();
    if (value.isString()) {
        const QString s = value.toString();
        const QColor color(s);
        if (color.isValid() && (s.startsWith(QLatin1Char('#')) || s.startsWith(QLatin1String("rgba"))))
            return color;
        return s;
    }
    return QVariant();
}

QJsonObject variantMapToJson(const QVariantMap& map)
{
    QJsonObject o;
    for (auto it = map.begin(); it != map.end(); ++it)
        o[it.key()] = variantToJson(it.value());
    return o;
}

QVariantMap variantMapFromJson(const QJsonObject& o)
{
    QVariantMap map;
    for (auto it = o.begin(); it != o.end(); ++it)
        map[it.key()] = jsonToVariant(it.value());
    return map;
}

} // namespace

QString kerfDirectionToString(KerfDirection d)
{
    switch (d) {
        case KerfDirection::Auto:    return QStringLiteral("auto");
        case KerfDirection::Outward: return QStringLiteral("outward");
        case KerfDirection::Inward:  return QStringLiteral("inward");
    }
    return QStringLiteral("auto");
}

KerfDirection kerfDirectionFromString(const QString& s)
{
    if (s == QLatin1String("outward")) return KerfDirection::Outward;
    if (s == QLatin1String("inward"))  return KerfDirection::Inward;
    return KerfDirection::Auto;
}

QString cutDirectionToString(CutDirection d)
{
    switch (d) {
        case CutDirection::Auto:             return QStringLiteral("auto");
        case CutDirection::Clockwise:        return QStringLiteral("cw");
        case CutDirection::CounterClockwise: return QStringLiteral("ccw");
    }
    return QStringLiteral("auto");
}

CutDirection cutDirectionFromString(const QString& s)
{
    if (s == QLatin1String("cw"))  return CutDirection::Clockwise;
    if (s == QLatin1String("ccw")) return CutDirection::CounterClockwise;
    return CutDirection::Auto;
}

QString operationProcessToString(OperationProcess process)
{
    switch (process) {
        case OperationProcess::Cut:     return QStringLiteral("cut");
        case OperationProcess::Score:   return QStringLiteral("score");
        case OperationProcess::Engrave: return QStringLiteral("engrave");
    }
    return QStringLiteral("cut");
}

OperationProcess operationProcessFromString(const QString& s)
{
    if (s == QLatin1String("score"))   return OperationProcess::Score;
    if (s == QLatin1String("engrave")) return OperationProcess::Engrave;
    return OperationProcess::Cut;
}

QString operationModeToString(OperationMode mode)
{
    switch (mode) {
        case OperationMode::Line:        return QStringLiteral("line");
        case OperationMode::Fill:        return QStringLiteral("fill");
        case OperationMode::FillOffset:  return QStringLiteral("fill_offset");
        case OperationMode::ImageRaster: return QStringLiteral("image_raster");
        case OperationMode::Dots:        return QStringLiteral("dots");
    }
    return QStringLiteral("line");
}

OperationMode operationModeFromString(const QString& s)
{
    if (s == QLatin1String("fill"))         return OperationMode::Fill;
    if (s == QLatin1String("fill_offset"))  return OperationMode::FillOffset;
    if (s == QLatin1String("image_raster")) return OperationMode::ImageRaster;
    if (s == QLatin1String("dots"))         return OperationMode::Dots;
    return OperationMode::Line;
}

OperationIdentity operationIdentityFromLegacyType(const QString& s)
{
    // "engrave" was the flat enum's one entry with no generator of its own:
    // it fell through to the contour branch, which is exactly what
    // Engrave/Line now is by design. The legacy Engrave presets the
    // LaserGRBL catalog is full of therefore keep burning identically.
    if (s == QLatin1String("score"))   return {OperationProcess::Score,   OperationMode::Line};
    if (s == QLatin1String("engrave")) return {OperationProcess::Engrave, OperationMode::Line};
    if (s == QLatin1String("fill"))    return {OperationProcess::Engrave, OperationMode::Fill};
    if (s == QLatin1String("offset_fill"))
        return {OperationProcess::Engrave, OperationMode::FillOffset};
    // "raster" was renamed to "image" long before this split; both read back
    // as the one raster mode.
    if (s == QLatin1String("raster") || s == QLatin1String("image"))
        return {OperationProcess::Engrave, OperationMode::ImageRaster};
    if (s == QLatin1String("dots"))    return {OperationProcess::Engrave, OperationMode::Dots};
    return {OperationProcess::Cut, OperationMode::Line};
}

QString legacyOperationTypeString(OperationProcess process, OperationMode mode)
{
    switch (process) {
        case OperationProcess::Cut:   return QStringLiteral("cut");
        case OperationProcess::Score: return QStringLiteral("score");
        case OperationProcess::Engrave:
            switch (mode) {
                case OperationMode::Line:        return QStringLiteral("engrave");
                case OperationMode::Fill:        return QStringLiteral("fill");
                case OperationMode::FillOffset:  return QStringLiteral("offset_fill");
                case OperationMode::ImageRaster: return QStringLiteral("image");
                case OperationMode::Dots:        return QStringLiteral("dots");
            }
            return QStringLiteral("engrave");
    }
    return QStringLiteral("cut");
}

OperationIdentity operationIdentityFromJson(const QJsonObject& o)
{
    OperationIdentity identity =
        operationIdentityFromLegacyType(o.value("type").toString());
    if (o.contains("process"))
        identity.process = operationProcessFromString(o.value("process").toString());
    if (o.contains("mode"))
        identity.mode = operationModeFromString(o.value("mode").toString());
    if (!isOperationIdentityValid(identity.process, identity.mode))
        identity.mode = defaultOperationMode(identity.process);
    return identity;
}

void writeOperationIdentity(QJsonObject& o, OperationProcess process, OperationMode mode)
{
    o["process"] = operationProcessToString(process);
    o["mode"] = operationModeToString(mode);
    o["type"] = legacyOperationTypeString(process, mode);
}

QJsonObject operationParamsToJson(const OperationParams& p)
{
    QJsonObject o;
    o["speedMmPerSec"] = p.speedMmPerSec;
    o["power01"] = p.power01;
    o["minPower01"] = p.minPower01;
    o["passes"] = p.passes;
    o["powerMode"] = powerModeToString(p.powerMode);
    o["airAssist"] = p.airAssist;
    o["kerfMm"] = p.kerfMm;
    o["kerfDirection"] = kerfDirectionToString(p.kerfDirection);
    o["cutDirection"] = cutDirectionToString(p.cutDirection);
    o["perforationEnabled"] = p.perforationEnabled;
    o["perforationCutMm"] = p.perforationCutMm;
    o["perforationSkipMm"] = p.perforationSkipMm;
    o["overcutMm"] = p.overcutMm;
    o["startPauseMs"] = p.startPauseMs;
    o["endPauseMs"] = p.endPauseMs;
    o["dpi"] = p.dpi;
    o["dither"] = ditherMethodToString(p.dither);
    o["scan"] = scanMethodToString(p.scan);
    o["overscanMm"] = p.overscanMm;
    o["scanAngleDeg"] = p.scanAngleDeg;
    o["crossHatch"] = p.crossHatch;
    if (!p.extended.isEmpty())
        o["extended"] = variantMapToJson(p.extended);
    return o;
}

OperationParams operationParamsFromJson(const QJsonObject& o)
{
    OperationParams p;
    p.speedMmPerSec = o.value("speedMmPerSec").toDouble(0.0);
    p.power01 = o.value("power01").toDouble(0.0);
    p.minPower01 = std::clamp(o.value("minPower01").toDouble(0.0), 0.0, 1.0);
    // Clamped on the way in, not trusted: a hand-edited (or older, or
    // third-party) file does not go through the panel that caps this, and
    // the Toolpath IR narrows it to uint16 -- 65536 wrapped to 0 drops the
    // operation's geometry out of the job entirely.
    p.passes = std::clamp(o.value("passes").toInt(1), 1, kMaxPasses);
    p.powerMode = powerModeFromString(o.value("powerMode").toString());
    p.airAssist = o.value("airAssist").toBool(false);
    p.kerfMm = o.value("kerfMm").toDouble(0.0);
    p.kerfDirection = kerfDirectionFromString(o.value("kerfDirection").toString());
    p.cutDirection = cutDirectionFromString(o.value("cutDirection").toString());
    p.perforationEnabled = o.value("perforationEnabled").toBool(false);
    p.perforationCutMm = std::max(0.0, o.value("perforationCutMm").toDouble(0.0));
    p.perforationSkipMm = std::max(0.0, o.value("perforationSkipMm").toDouble(0.0));
    p.overcutMm = std::max(0.0, o.value("overcutMm").toDouble(0.0));
    p.startPauseMs = std::max(0.0, o.value("startPauseMs").toDouble(0.0));
    p.endPauseMs = std::max(0.0, o.value("endPauseMs").toDouble(0.0));
    p.dpi = o.value("dpi").toDouble(254.0);
    p.dither = ditherMethodFromString(o.value("dither").toString());
    p.scan = scanMethodFromString(o.value("scan").toString());
    p.overscanMm = o.value("overscanMm").toDouble(0.0);
    // A Fill written before the hatch had an angle of its own stated its
    // axis through `scan`, the field it used to share with the raster
    // traversal. Reading that one case keeps such a file hatching the way
    // it did instead of silently turning 90 degrees; everything this build
    // writes carries the key, so the fallback fires once at most.
    p.scanAngleDeg = o.contains("scanAngleDeg")
        ? o.value("scanAngleDeg").toDouble(0.0)
        : (p.scan == ScanMethod::VerticalBidirectional
           || p.scan == ScanMethod::VerticalUnidirectional ? 90.0 : 0.0);
    p.crossHatch = o.value("crossHatch").toBool(false);
    if (o.value("extended").isObject())
        p.extended = variantMapFromJson(o.value("extended").toObject());
    // Both were written into the untyped bag by the card and the preset
    // editor while nothing read them back (no generator, no compiler). They
    // are typed fields now, so the stale keys are dropped rather than
    // round-tripped forever as a second, dead copy of a live value.
    p.extended.remove(QStringLiteral("minPower01"));
    p.extended.remove(QStringLiteral("airAssist"));
    return p;
}

} // namespace operations::io
