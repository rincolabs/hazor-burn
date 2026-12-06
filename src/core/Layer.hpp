#pragma once

#include <QImage>
#include <QPoint>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QStringList>
#include <QTransform>
#include <QString>
#include <memory>
#include <cstdint>

#include "TileManager.hpp"
#include "DirtyRegion.hpp"
#include "RenderScheduler.hpp"
#include "RasterLayerStorage.hpp"

struct TextLayerData;
struct ShapeData;
struct DistortData;
struct GradientFillData;
struct SmartObjectData;
class LayerTreeNode;

// The enum VALUE is persisted (.hburn `blendMode`, ProjectFileService) and is
// the `mode` argument of the set_layer_blend_mode tool, so modes are appended
// here and never reordered. Picker order is a separate table
// (blend::uiOrder, renderer/BlendRules.hpp).
enum class BlendMode {
    Normal = 0,
    Multiply,
    Screen,
    Overlay,
    Darken,
    Lighten,
    ColorDodge,
    ColorBurn,
    HardLight,
    SoftLight,
    Difference,
    Exclusion,
    Hue,
    Saturation,
    Color,
    Luminosity,
    LinearBurn,
    LinearDodge,
    VividLight,
    LinearLight,
    PinLight,
    HardMix,
    DarkerColor,
    LighterColor,
    Subtract,
    Divide,
    Dissolve
};

enum class LayerType {
    Raster = 0,
    Text,
    Shape,
    Adjustment,
    Group
};

// Per-node editing locks (stored on LayerTreeNode::lockFlags). Each is an
// independent bit so the four lock toggles can coexist. LockAll is a
// distinct *master* bit (not the OR of the others) so "fully locked" can block
// operations the partial locks allow (delete, merge, rasterize, mask editing).
// Always query lock state through the LayerTreeNode::is*Locked()/canEdit*()
// helpers rather than testing bits directly — they fold LockAll in correctly.
enum LockFlag {
    LockNone = 0,
    LockTransparent = 1 << 0,   // protect transparency (alpha-preserve)
    LockImage = 1 << 1,         // protect pixels (no raster/content edits)
    LockPosition = 1 << 2,      // protect position (no move/transform)
    LockAll = 1 << 3            // master lock (everything but selection/visibility)
};

class Layer {
public:
    QString name;
    QImage cpuImage;
    unsigned int textureId = 0;
    unsigned int fbo = 0;

    QImage maskImage;
    QImage maskRawImage;
    // maskOrigin: logical layer-pixel coordinate that mask pixel (0,0) corresponds to.
    // Non-zero when the layer expanded into negative coordinates (e.g. tiles above/left).
    QPoint maskOrigin;
    unsigned int maskTextureId = 0;
    unsigned int maskFbo = 0;
    bool maskVisible = true;
    float maskDensity = 1.0f;
    float maskFeather = 0.0f;
    bool maskTextureOutdated = false;

    LayerTreeNode* owner = nullptr;

    QImage cachedMaskThumb;
    bool maskThumbDirty = true;

    bool isTextLayer() const { return textData != nullptr; }
    bool isShapeLayer() const { return shapeData != nullptr; }
    bool isDistortLayer() const { return distortData != nullptr; }
    bool isGradientFillLayer() const { return gradientFillData != nullptr; }
    bool isSmartObjectLayer() const { return smartObjectData != nullptr; }

    // True for layer types whose cpuImage can be edited directly (brush,
    // eraser, fill, clone, filters, clear). False for the non-destructive
    // content models (text, shape, Smart Object) whose rendered pixels
    // are derived and must go through their own re-edit path or Rasterize
    // instead. For a Smart Object this gate is also what makes sharing one
    // QImage across every instance of a render key safe: nothing writes to it,
    // so nothing detaches the buffer (see SmartObjectData.hpp).
    // Distort layers stay true: a direct edit on one is handled by dropping
    // distortData, not by blocking the edit (see ImageController::
    // checkDestructiveOp). Centralizes what used to be a handful of ad hoc
    // `isTextLayer() || isShapeLayer()` checks scattered across tools, so
    // LayerTreeNode::canEditPixels().
    bool hasDirectlyEditablePixels() const {
        return !isTextLayer() && !isShapeLayer() && !isSmartObjectLayer();
    }

    // Single predicate for "render this layer through its viewport-adaptive
    // sprite cache". A layer mask vetoes the sprite: the mask lives in layer-image
    // space while the sprite covers world-aligned shape bounds, and the GPU mask
    // UV (scale+offset only) cannot map between the two. With a mask present every
    // path (live GPU, CPU projection, merge) draws cpuImage with the node's
    // accumulated transform so the mask geometry is identical everywhere.
    //
    // A TEXT layer qualifies on the same terms, and only ever in CAM display
    // mode: GPUViewport::refreshShapeLayerSprites builds its sprite from the
    // derived glyph geometry when an operation style applies and CLEARS it
    // otherwise, so an empty sprite is what keeps Original mode drawing the
    // text's own pixels. That invariant is the predicate's precondition —
    // a text sprite must never outlive the mode that asked for it.
    // NOTE: since renderer/VectorRasterPass took over the drawing of vector
    // objects, nothing refreshes a sprite and this predicate is false for
    // every node. It and `shapeCache` are deleted as their own change.
    bool shapeSpriteRenderable() const {
        return (isShapeLayer() || isTextLayer())
            && !shapeCache.image.isNull() && maskImage.isNull();
    }

    std::shared_ptr<TextLayerData> textData;
    std::shared_ptr<ShapeData> shapeData;

    // A shape sprite's footprint in DOCUMENT pixels: the rect its NDC quad
    // [-1,1]² maps to, and therefore the one size that PLACES the layer
    // (shapegeom::naturalBase, shape/ShapeNodeGeometry.hpp).
    //
    // It is normally identical to cpuImage.size(), because ShapeRenderer::
    // render rasterizes the padded NDC bounds 1:1 at the document's pixel
    // density. The two diverge only when those bounds exceed the sprite caps:
    // the raster is then rendered SMALLER than its footprint so the object
    // survives as a softer preview, and reading cpuImage.size() there would
    // shrink the quad by the downscale factor — drawing AND cutting the shape
    // at the wrong size. Empty means "ask the raster", which is every layer
    // that never hit a cap.
    QSize shapeSpriteFootprint;

    QSize spriteFootprintPx() const {
        return shapeSpriteFootprint.isEmpty() ? cpuImage.size()
                                              : shapeSpriteFootprint;
    }
    // Non-destructive Distort/Perspective metadata (original pixels + quad).
    // When present, cpuImage holds the rendered warp; the warp stays re-editable.
    std::shared_ptr<DistortData> distortData;
    // Future non-destructive Gradient Fill layer payload. Raster application is
    // implemented today; this keeps the layer model ready for editable fills.
    std::shared_ptr<GradientFillData> gradientFillData;
    // Non-destructive Smart Object metadata (which document this layer
    // displays). When present, cpuImage holds that document's rendered
    // composite — a regenerable CACHE, never the source of truth. Held as
    // shared_ptr<const ...> on purpose; see SmartObjectData.hpp for why the
    // payload carries a docId and never a Document*.
    std::shared_ptr<const SmartObjectData> smartObjectData;

    // Transform snapshot used by "Reset Transform" to restore the layer's
    // initial placement/scale when the layer was created/imported/pasted.
    QTransform resetTransform;
    bool hasResetTransform = false;

    // ── Tile system (Phase 1) ────────────────────────────────
    core::TileManager tileManager;
    core::DirtyRegion dirtyRegion;
    bool tiledSystem = false;
    core::RasterLayerStorage rasterStorage;

    // The cpuImage BUFFER's dimensions — 0 when there is no buffer. These are
    // not the layer's extent: ask rasterBaseSize() for that. The dense
    // TileManager paths are the callers, and they must keep reading the buffer,
    // because a dense tile grid indexes into cpuImage directly (which is also
    // why enableTiling() below cannot run without one).
    int imageWidth()  const { return cpuImage.width(); }
    int imageHeight() const { return cpuImage.height(); }

    bool usesRasterStorage() const { return rasterStorage.isEnabled(); }

    // The layer's logical extent in layer pixels: the rect its NDC quad
    // [-1,1]² maps to, and the frame every coordinate chain measures against
    // (hit test, the Move tool's bounding box, mask alignment, screenToImage,
    // the compositors' img→canvas transform).
    //
    // Resolved from the three places that can know it, most authoritative
    // first:
    //   1. rasterStorage's base size, while sparse storage is on — Image Size
    //      and Canvas Size restate it there, and the tile geometry is indexed
    //      against it;
    //   2. cpuImage, for a flat layer, where the buffer IS the extent;
    //   3. m_logicalSize, for a layer that has neither — a blank sparse layer
    //      owns no cpuImage at all (see ImageController::newLayer), and an
    //      adjustment layer never had pixels to begin with.
    QSize rasterBaseSize() const {
        if (rasterStorage.isEnabled() && rasterStorage.baseSize().isValid()
            && !rasterStorage.baseSize().isEmpty()) {
            return rasterStorage.baseSize();
        }
        if (!cpuImage.isNull())
            return cpuImage.size();
        return m_logicalSize;
    }

    // Declares the extent of a layer that carries no buffer. Writes both the
    // field and the sparse storage's base size when storage is already on, so
    // the two cannot answer rasterBaseSize() differently.
    void setLogicalSize(const QSize& size) {
        if (!size.isValid() || size.isEmpty())
            return;
        m_logicalSize = size;
        if (rasterStorage.isEnabled())
            rasterStorage.setBaseSize(size);
    }

    QRect maskTargetBounds() const {
        QRect bounds(QPoint(0, 0), rasterBaseSize());
        if (rasterStorage.isEnabled()) {
            const QRect content = rasterStorage.contentBounds();
            if (!content.isEmpty())
                bounds = bounds.isEmpty() ? content : bounds.united(content);
        }
        return bounds;
    }

    // rasterBaseSize(), not cpuImage.size(), for the fall-through: a sparse
    // layer with no tiles yet has no bounds to report from the storage and no
    // buffer to measure, and both of these are read as the layer's frame (the
    // CPU compositor's img→canvas transform, the Move tool's outline) — an
    // empty rect there collapses the frame to 0×0 and divides by it.
    QRectF renderImageBounds() const {
        if (rasterStorage.isEnabled()) {
            const QRect bounds = rasterStorage.logicalBounds();
            if (!bounds.isEmpty())
                return QRectF(bounds);
        }
        return QRectF(QPointF(0, 0), rasterBaseSize());
    }

    QRectF contentImageBounds() const {
        if (rasterStorage.isEnabled()) {
            QRect bounds = rasterStorage.contentBounds();
            if (bounds.isEmpty())
                bounds = rasterStorage.logicalBounds();
            if (!bounds.isEmpty())
                return QRectF(bounds);
        }
        return QRectF(QPointF(0, 0), rasterBaseSize());
    }

    // Alpha content bounds of cpuImage (flat raster layers): the tight rect of
    // pixels with alpha > 0, in image coordinates. Cached — the scan is O(W×H) —
    // and revalidated by a (cacheKey, size) match, which covers every mutation
    // that assigns a new QImage. In-place writes (scanLine/bits on a sole-owner
    // buffer keep the cacheKey) must call invalidateContentBounds(); the central
    // hooks are ImageController::markLayerDirty and the GPU→CPU readbacks.
    // Returns the full image rect for formats without alpha (nothing to trim).
    QRect cpuContentBounds() const;
    void invalidateContentBounds() { cpuContentBoundsDirty = true; }

    QImage renderImage() const {
        if (rasterStorage.isEnabled()) {
            QRect bounds;
            QImage image = rasterStorage.toImage(&bounds);
            if (!image.isNull())
                return image;
        }
        return cpuImage;
    }

    // Returns a full base-size image compositing rasterStorage tiles at their correct
    // pixel positions on top of cpuImage. Use this (not renderImage()) whenever a
    // destructive operation needs a position-correct, full-size pixel snapshot.
    QImage compositeImage() const;

    // Like compositeImage(), but the buffer is grown to also include rasterStorage
    // tiles painted OUTSIDE baseSize (out-of-bounds brush dabs that expanded the
    // layer). outBounds reports — in layer-pixel coordinates — the rect the returned
    // image covers; its origin may be negative or extend past baseSize. Use this (not
    // compositeImage()) when an op must preserve out-of-bounds pixels (e.g. Distort).
    QImage compositeImageExpanded(QRect* outBounds = nullptr) const;

    void enableRasterStorage(int tileSize = 256) {
        if (!isTextLayer() && !isShapeLayer()) {
            // A layer with no buffer carries its extent in m_logicalSize. Hand
            // it over first: enableFromImage() on a null image keeps whatever
            // base size the storage already has, and with none it falls back to
            // a single tile — which would silently rescale the layer the first
            // time anything painted on it.
            if (cpuImage.isNull())
                rasterStorage.setBaseSize(m_logicalSize);
            rasterStorage.enableFromImage(cpuImage, tileSize);
            tiledSystem = false;
            tileManager.clear();
            dirtyRegion.clear();
            pendingGpuUpload = true;
            textureOutdated = true;
        }
    }

    void replaceRasterStorageWithImage(const QImage& image,
                                       const QPoint& origin = QPoint(0, 0),
                                       int tileSize = 256) {
        rasterStorage.replaceWithImage(image, origin, tileSize);
        cpuImage = image.convertToFormat(QImage::Format_RGBA8888);
        tiledSystem = false;
        tileManager.clear();
        dirtyRegion.clear();
        pendingGpuUpload = true;
        textureOutdated = true;
    }

    // Ensures the raster storage covers localRect (in image-local pixel coords).
    // If the backing storage expanded, *outAdjust receives the QTransform that the
    // caller must pre-multiply onto the node's transform to preserve visual position.
    // Returns true if expansion occurred (outAdjust is meaningful).
    bool ensureWritableRect(const QRect& localRect, QTransform* outAdjust = nullptr);

    void enableTiling(int tileSize = 256) {
        if (imageWidth() > 0 && imageHeight() > 0) {
            tileManager.init(imageWidth(), imageHeight(), tileSize);
            tiledSystem = true;
        }
    }

    void disableTiling() {
        tileManager.clear();
        dirtyRegion.clear();
        tiledSystem = false;
    }

    bool textureOutdated = true;
    bool pendingGpuUpload = false;

    // cpuContentBounds() cache (see above). Mutable: the scan is a logically
    // const query performed lazily on first use after an edit.
    mutable QRect cpuContentBoundsCache;
    mutable qint64 cpuContentBoundsKey = 0;
    mutable bool cpuContentBoundsDirty = true;

    struct ShapeRenderCache {
        QImage image;
        QTransform spriteTransform;
        bool dirty = true;
        float zoom = -1.0f;
        QSize documentSize;
        std::shared_ptr<ShapeData> shapeSnapshot;
        QTransform transformSnapshot;
        float scaleX = 0.0f;
        float scaleY = 0.0f;
        // Resolved CAM display style baked into `image`; 0 is Original mode.
        quint64 camStyleKey = 0;
        // For a TEXT layer there is no shapeData to snapshot against, so this
        // is the TextVectorCache key the sprite was built from. 0 on a shape
        // layer, which uses shapeSnapshot instead.
        quint64 textGeometryKey = 0;
    };
    ShapeRenderCache shapeCache;

    // Derived glyph geometry of a TEXT layer (text/TextGeometry.hpp). A
    // CACHE, never the source of truth: the TextLayerData is, and the text
    // stays editable with its operations attached — nothing here is persisted
    // and nothing reads it to answer "what is this object".
    //
    // `key` is textvec::geometryKey, a hash of exactly the properties that
    // move a glyph (content, family, size, weight, spacing, alignment,
    // layout). An operation's power, speed or position in the Operation Flow
    // is not in it, so editing one never rebuilds an outline; a content or
    // font edit changes it and always does. `imagePx` is the layer-image grid
    // the geometry was mapped against, so a re-render that resizes the sprite
    // invalidates it too.
    struct TextVectorCache {
        std::shared_ptr<const ShapeData> shape;   // local-quad outlines
        QSize imagePx;
        QStringList substitutedFamilies;
        quint64 key = 0;

        bool fontSubstituted() const { return !substitutedFamilies.isEmpty(); }
    };
    TextVectorCache textVectorCache;

    // ── Mipmap / LOD (Phase 8) ───────────────────────────────
    unsigned int lodTextures[4] = {0, 0, 0, 0};
    QImage lodLevels[4];
    bool lodDirty[4] = {true, true, true, true};

    int lodImageWidth(core::RenderScheduler::LOD lod) const {
        int w = imageWidth();
        int s = static_cast<int>(lod);
        return std::max(1, w >> s);
    }

    int lodImageHeight(core::RenderScheduler::LOD lod) const {
        int h = imageHeight();
        int s = static_cast<int>(lod);
        return std::max(1, h >> s);
    }

private:
    // Last-resort source for rasterBaseSize() — see it and setLogicalSize().
    // Private on purpose: the whole point is that there is one way to state a
    // bufferless layer's extent, so nothing can set this without also keeping
    // the sparse storage in step.
    QSize m_logicalSize;
};
