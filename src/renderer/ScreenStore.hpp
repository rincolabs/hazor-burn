#pragma once

#include <QImage>
#include <QRect>
#include <QRegion>
#include <QTransform>
#include <QtGlobal>

namespace render {

/*
 * ScreenStore — the canvas' vector pixels, in screen space.
 *
 * This is Inkscape's Stores/Fragment pair, trimmed to what this canvas needs.
 * The point of the type is the invariant it carries: the pixels in `surface`
 * are only meaningful together with the affine they were drawn under, so the
 * two travel as ONE value (`Fragment`) and are replaced together. Keeping the
 * transform next to the buffer is what makes "the view moved" answerable
 * without re-deriving it from the camera, and it is what lets a pan reuse the
 * pixels it already has.
 *
 * Coordinates: `screenRect` is in device pixels with the origin at the widget's
 * top-left, the same space the overlays already draw in. `canvasToScreen` maps
 * canvas/document pixels into it.
 */
struct Fragment
{
    QRect screenRect;           // device px, origin = widget top-left
    QTransform canvasToScreen;  // canvas (document px) -> screen px

    /*
     * The CAM re-style flag rides on the fragment, not on the Document.
     *
     * It means "the thing being drawn is the canvas, which is in CAM mode" —
     * which is exactly what a fragment is. Every other consumer of the vector
     * rasterizer (thumbnail, .hburn render, CAM preparation) builds its own
     * fragment with the flag off and therefore cannot accidentally bake
     * contour lines and stipple dots into a file.
     */
    bool composeCamStyle = false;

    bool isValid() const { return !screenRect.isEmpty(); }

    // Same pixels mean the same thing only if both halves agree.
    bool sameView(const Fragment& other) const
    {
        return screenRect == other.screenRect && canvasToScreen == other.canvasToScreen
               && composeCamStyle == other.composeCamStyle;
    }
};

class ScreenStore
{
public:
    /*
     * What `update()` did with the pixels it was holding.
     *
     * Recreated — the affine changed in a way pixels cannot survive (zoom,
     *             rotate, resize): the surface is new and entirely dirty.
     * Shifted   — the affine changed by a whole number of screen pixels (a
     *             pan): the old pixels were moved and only the newly exposed
     *             margin is dirty.
     * None      — the view did not move; the dirty region is whatever edits
     *             have marked since the last frame.
     */
    enum class Update
    {
        None,
        Shifted,
        Recreated
    };

    // Reconcile the store with the view the canvas is about to draw.
    Update update(const Fragment& view);

    bool isValid() const { return !m_surface.isNull() && m_fragment.isValid(); }
    const Fragment& fragment() const { return m_fragment; }
    bool composeCamStyle() const { return m_fragment.composeCamStyle; }

    QImage& surface() { return m_surface; }
    const QImage& surface() const { return m_surface; }

    const QRegion& dirty() const { return m_dirty; }
    bool hasDirty() const { return !m_dirty.isEmpty(); }

    // Screen-space invalidation. `markDirty` takes widget-origin device px.
    void markDirty(const QRect& screenRect);
    void markDirtyAll();

    // The painter covered `screenRect`; it is no longer owed.
    void markDrawn(const QRect& screenRect);

    void clear();

    /*
     * Bumped every time the surface' pixels change, so the owner of the GL
     * texture can upload on change instead of on every frame. This is the
     * store's whole contract with the GPU: it never touches GL itself.
     */
    quint64 contentVersion() const { return m_contentVersion; }

private:
    Fragment m_fragment;
    QImage m_surface;
    QRegion m_dirty;
    quint64 m_contentVersion = 0;
};

}  // namespace render
