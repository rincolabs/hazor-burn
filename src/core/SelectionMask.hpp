#pragma once

#include <QImage>
#include <QRectF>
#include <QPointF>
#include <QSize>
#include <cstdlib>
#include <vector>

enum class SelectMode { Replace = 0, Add = 1, Subtract = 2, Intersect = 3 };
enum class SelectType { Rectangular = 0, Elliptical = 1, Lasso = 2, MagicWand = 3, QuickSelect = 4, MagneticLasso = 5, PolygonalLasso = 6 };

// ─────────────────────────────────────────────────────────────────────────
// The document's selection, as an 8-bit coverage mask in DOCUMENT PIXELS
// (255 = fully selected; every intermediate value is real feather /
// anti-alias coverage, which is why no operation here thresholds).
//
// The buffer is allocated LAZILY. `resize()` only records the canvas size —
// it is called for every new document, every load and every geometry change,
// and a document with nothing selected has no use for a full-canvas plane of
// zeros (at 300 DPI a 1000 × 1000 mm work area is 133 MB of them, copied
// again into every undo snapshot). width()/height() therefore report the
// LOGICAL canvas size whether or not a buffer exists.
//
// What makes "no buffer" safe for the ~130 places that read the mask:
//
//  • isEmpty() reports TRUE and bounds() an empty rect when nothing is
//    allocated, and every consumer that goes on to index raw bytes gates on
//    `active() && !isEmpty()`. So an absent buffer reads as "nothing is
//    selected" everywhere, which is exactly what it means.
//  • the non-const bits()/image() ALLOCATE, so a write path cannot reach a
//    null buffer even if it never checked.
//
// A non-const image().isNull() is therefore always false and useless as a
// guard — ask hasBuffer() instead.
//
// `create()` still allocates eagerly on purpose: its callers want a zeroed
// plane to write into directly. Mutators that cannot change an empty
// selection (feather/grow/shrink/border/smooth/translate/applyTransform — all
// no-ops on an all-zero mask) deliberately do NOT allocate; invert() does,
// because inverting nothing selects everything.
// ─────────────────────────────────────────────────────────────────────────
class SelectionMask {
public:
    SelectionMask() = default;

    void create(int w, int h);
    void clear();
    void setRect(const QRectF& rectDoc, SelectMode mode, bool antiAlias = false);
    void setEllipse(const QRectF& rectDoc, SelectMode mode, bool antiAlias = true);
    void setPolygon(const std::vector<QPointF>& points, SelectMode mode, bool antiAlias = true);
    void setMagicWand(int seedX, int seedY, float tolerance, bool contiguous,
                      SelectMode mode, const uchar* srcBits, int srcW, int srcH,
                      const double* invAffine = nullptr);
    // Combines an externally-produced 8-bit grayscale mask (e.g. an AI Object
    // Selection result) into the selection using the shared combine rule, so the
    // result lands in the selection exactly like every other selection tool.
    // The incoming mask is expected at document resolution (255 = selected).
    void combineGrayscaleMask(const QImage& mask8, SelectMode mode);
    void invert();
    void resize(int w, int h);

    void feather(float radius);
    void grow(int pixels);
    void shrink(int pixels);
    void border(int pixels);
    void smooth(float radius);
    void translate(int dx, int dy);
    void applyTransform(float scaleX, float scaleY, float angleDeg,
                        int centerX, int centerY);

    QRectF bounds() const;
    bool isEmpty() const;
    bool isSelected(int x, int y) const;

    // Shared color-match rule for Magic Wand / Quick Select so a given
    // tolerance selects the same pixels in every tool: RGB Manhattan distance
    // within tol·3 AND alpha within tol (a fully transparent pixel never
    // matches an opaque seed even when its RGB is identical).
    static bool colorMatches(const uchar* px, int sR, int sG, int sB, int sA,
                             float tolerance)
    {
        const int tol = static_cast<int>(tolerance);
        const int rgb = std::abs(static_cast<int>(px[0]) - sR)
                      + std::abs(static_cast<int>(px[1]) - sG)
                      + std::abs(static_cast<int>(px[2]) - sB);
        return rgb <= tol * 3 && std::abs(static_cast<int>(px[3]) - sA) <= tol;
    }

    // The LOGICAL canvas size, which is what callers mean by "the selection's
    // dimensions" — reported whether or not a buffer is allocated. The buffer
    // wins when present so a mask assigned through image() at a size that does
    // not match the canvas still describes itself correctly.
    int width() const { return m_mask.isNull() ? m_logicalSize.width() : m_mask.width(); }
    int height() const { return m_mask.isNull() ? m_logicalSize.height() : m_mask.height(); }
    // Whether a buffer is actually allocated. Use this — never
    // `image().isNull()` — to ask "is there a selection buffer at all" from a
    // non-const path: the non-const image() below allocates, so the isNull()
    // test would answer `false` unconditionally and defeat the guard.
    bool hasBuffer() const { return !m_mask.isNull(); }
    bool active() const { return m_active; }
    void setActive(bool a) { m_active = a; }

    // Non-const access may mutate the mask (SelectionCommand undo/redo, quick
    // select dabs, refine previews), so it conservatively drops the cached
    // isEmpty()/bounds() result — and allocates the buffer if it is not there
    // yet, which is what makes every write path safe without each one having
    // to remember. A caller that only wants to READ should either go through a
    // const reference or test hasBuffer() first.
    uchar* bits() { ensureAllocated(); m_cacheValid = false; return m_mask.bits(); }
    const uchar* constBits() const { return m_mask.constBits(); }
    const QImage& image() const { return m_mask; }
    QImage& image() { ensureAllocated(); m_cacheValid = false; return m_mask; }

    // Replaces the buffer outright — undo/redo, a Refine Edge result, a mask
    // loaded from a channel. Prefer this over assigning through image(), which
    // would materialise a full-canvas buffer just to drop it on the next line;
    // a null `mask` is the legitimate "nothing selected" state.
    void setImage(QImage mask)
    {
        m_mask = std::move(mask);
        m_cacheValid = false;
    }

    QImage m_mask;
    bool m_active = false;

private:
    void updateCache() const;
    // Materialises an all-zero buffer at the logical canvas size. No-op when
    // one already exists, and when no logical size has been recorded yet
    // (a default-constructed mask on a document with no geometry) — the
    // mutators keep their own null check for that case.
    void ensureAllocated();

    // The canvas size the mask describes, kept even while no buffer is
    // allocated. Set by create()/resize(); see the class comment.
    QSize m_logicalSize;

    // isEmpty()/bounds() are full-mask scans called several times per frame by
    // the marching-ants pipeline; cache them until the mask mutates.
    mutable bool m_cacheValid = false;
    mutable bool m_cachedEmpty = true;
    mutable QRectF m_cachedBounds;
};
