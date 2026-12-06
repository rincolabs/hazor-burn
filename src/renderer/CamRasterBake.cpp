#include "renderer/CamRasterBake.hpp"

#include "cam/JobSnapshot.hpp"
#include "cam/raster/RasterConvert.hpp"
#include "core/CanvasDisplayMode.hpp"
#include "core/Document.hpp"
#include "core/LayerTreeNode.hpp"
#include "core/RasterProcessData.hpp"
#include "geometry/Units.hpp"
#include "operations/Operation.hpp"
#include "operations/OperationParams.hpp"

#include <QImage>

#include <cmath>

namespace camraster {
namespace {

// A FIDELITY cap, not a correctness one, and the one place this bake is
// allowed to disagree with the job: a 600 dpi grid over a bed-sized image is
// hundreds of megapixels, and the screen has nowhere to put them. Past the
// cap the bake is computed at the DPI that fits and the dither pattern is
// correspondingly coarser than the burn's -- the burn itself reads the
// operation's real DPI and is untouched. Eight megapixels is more than a 4K
// viewport can show of one object, so the cap is invisible in practice.
constexpr double kMaxBakePixels = 8.0e6;

// The raster DPI this object will be burned at: the first ENABLED Image
// Raster operation covering it (its own or an ancestor's, resolved through
// the one shared lookup so the bake cannot disagree with the chips or the
// re-style), or OperationParams' default when nothing does yet -- the same
// fallback the Prepare Image dialog previews an unassigned image on.
double rasterDpiFor(const Document& doc, const objops::Index& index,
                    const LayerTreeNode& node)
{
    for (int opIndex : index.operationsFor(node)) {
        if (opIndex < 0 || opIndex >= static_cast<int>(doc.operations.size()))
            continue;
        const Operation& op = doc.operations[opIndex];
        if (!op.enabled || op.mode != OperationMode::ImageRaster)
            continue;
        if (op.params.dpi > 0.0)
            return op.params.dpi;
    }
    return OperationParams{}.dpi;
}

// `dpi` lowered until the grid fits kMaxBakePixels. The physical size comes
// from the same placement the job uses, so the estimate is the grid the job
// would really build rather than a guess from the source file's pixels.
double cappedDpi(const Document& doc, const LayerTreeNode& node, double dpi)
{
    const geometry::RectUm bounds =
        cam::rasterObjectWorkBounds(node, doc.size, doc.resolutionDpi);
    const double widthIn = units::umToMm(bounds.right - bounds.left) / units::kMmPerInch;
    const double heightIn = units::umToMm(bounds.bottom - bounds.top) / units::kMmPerInch;
    const double pixels = widthIn * dpi * heightIn * dpi;
    if (!(pixels > kMaxBakePixels))
        return dpi;
    return dpi * std::sqrt(kMaxBakePixels / pixels);
}

// Everything the bake depends on besides the node's own pixels, which carry
// their own flag (LayerTreeNode::CamRasterBake::dirty). Never 0: that value
// means "nothing baked".
quint64 bakeKey(const RasterProcessData& cfg, double dpi)
{
    quint64 key = 1469598103934665603ull;
    const auto mix = [&key](quint64 value) {
        key = (key ^ value) * 1099511628211ull;
    };
    mix(static_cast<quint64>(cfg.mode));
    mix(static_cast<quint64>(cfg.algorithm));
    mix(static_cast<quint64>(cfg.thresholdLevel));
    mix(static_cast<quint64>(std::llround(cfg.gamma * 1000.0)));
    mix(static_cast<quint64>(cfg.halftoneCellPx));
    mix(static_cast<quint64>(std::llround(cfg.halftoneAngleDeg * 1000.0)));
    mix(static_cast<quint64>(cfg.halftoneShape));
    mix(cfg.invert ? 1ull : 0ull);
    mix(static_cast<quint64>(cfg.preSharpen));
    mix(static_cast<quint64>(cfg.preDenoise));
    mix(static_cast<quint64>(std::llround(dpi * 1000.0)));
    return key ? key : 1ull;
}

// Burn intensities as INK: black at the intensity's own alpha, so a pixel
// that does not burn is transparent and the canvas shows through it. The
// Prepare Image dialog inks the same buffer onto opaque white because it is
// previewing the material; the canvas is not the material, and painting one
// over the document would hide every object the image sits on.
//
// Straight alpha and Format_RGBA8888: the same contract as every other layer
// source, so neither the GPU upload nor the CPU resampler needs a special
// case (black is its own premultiplication anyway).
QImage inkImage(const cam::DitheredRaster& raster)
{
    if (raster.width <= 0 || raster.height <= 0)
        return {};
    QImage out(raster.width, raster.height, QImage::Format_RGBA8888);
    for (int y = 0; y < raster.height; ++y) {
        uchar* row = out.scanLine(y);
        for (int x = 0; x < raster.width; ++x) {
            uchar* px = row + static_cast<std::ptrdiff_t>(x) * 4;
            px[0] = 0;
            px[1] = 0;
            px[2] = 0;
            px[3] = raster.at(x, y);
        }
    }
    return out;
}

} // namespace

bool isImageObject(const LayerTreeNode& node)
{
    return node.type == LayerTreeNode::Type::Layer
        && node.layer
        && !node.layer->isTextLayer()
        && !node.layer->isShapeLayer()
        && !node.baseRenderImageSize().isEmpty();
}

void Baker::refresh(Document& doc)
{
    // Original mode reads no bake, so there is nothing to keep current. The
    // cached ones are deliberately NOT dropped: toggling the mode is the
    // interaction this exists for, and a dither of a prepared photo is not
    // something to recompute twice for one round trip.
    if (doc.displayMode != CanvasDisplayMode::Cam)
        return;

    if (m_doc != &doc) {
        m_doc = &doc;
        m_index = objops::Index{};
    }
    m_index.sync(doc.operations, doc.camGeneration);

    for (LayerTreeNode* node : doc.flatten()) {
        if (!node || !isImageObject(*node))
            continue;
        // Nothing draws a hidden object, so nothing has to be converted for
        // one. The `dirty` flag is left standing rather than consumed, so
        // showing it again bakes it on that frame.
        if (!node->isEffectivelyVisible())
            continue;

        // An object that was never prepared bakes with the defaults, exactly
        // as cam::JobSnapshot burns it -- what the canvas shows is still what
        // the machine would do with it today.
        const RasterProcessData cfg =
            node->rasterProcess ? *node->rasterProcess : RasterProcessData{};
        const double dpi = rasterDpiFor(doc, m_index, *node);
        const quint64 key = bakeKey(cfg, dpi);

        LayerTreeNode::CamRasterBake& bake = node->camRasterBake;
        if (!bake.dirty && bake.key == key && !bake.image.isNull())
            continue;

        // Cleared before the attempt, not after: a node whose pixels resolve
        // to nothing must not re-enter the conversion on every single frame.
        bake.dirty = false;

        // The SAME pair the toolpath is generated from and the Prepare Image
        // dialog previews through (feat-image-raster-flow.md D2). A second
        // conversion here is exactly what would let the canvas lie.
        const cam::JobObjectRaster payload = cam::resolveRasterObject(
            *node, doc.size, doc.resolutionDpi, cappedDpi(doc, *node, dpi),
            cam::RasterPlacement::StretchedToBounds);
        if (payload.width <= 0 || payload.height <= 0) {
            bake.image = QImage();
            bake.key = 0;
            continue;
        }
        const cam::GraySource src{payload.gray.data(), payload.width,
                                  payload.width, payload.height};

        bake.image = inkImage(cam::convertRaster(src, cfg));
        // Where resolveRasterObject placed those pixels, in the node's own
        // base-pixel space: it resolves the EFFECTED image, so its rect is
        // the one the padding (if any) belongs to. Placing a padded bake by
        // the unpadded frame would draw the engraving offset and over-sized.
        //
        // This rect is also why the resolve above asks for StretchedToBounds:
        // the compositors draw the bake into it and then apply the node's
        // accumulated transform, so a rotation or a shear reaches the screen
        // from there. A job has nowhere to put one and bakes it into the
        // pixels instead; letting that happen here would skew the engraving
        // twice.
        const QRectF effected = node->effectedImageBounds();
        bake.bounds = effected.isEmpty() ? node->baseRenderImageBounds() : effected;
        bake.key = bake.image.isNull() ? 0 : key;
        bake.textureOutdated = true;
    }
}

} // namespace camraster
