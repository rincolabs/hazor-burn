#include "renderer/ScreenStore.hpp"

#include <QPainter>

#include <cmath>

namespace render {

namespace {

constexpr qreal kAffineEpsilon = 1e-6;

// Two affines share a linear part when only their translation differs — that is
// the precondition for reusing pixels by moving them.
bool sameLinearPart(const QTransform& a, const QTransform& b)
{
    return std::abs(a.m11() - b.m11()) < kAffineEpsilon && std::abs(a.m12() - b.m12()) < kAffineEpsilon
           && std::abs(a.m21() - b.m21()) < kAffineEpsilon && std::abs(a.m22() - b.m22()) < kAffineEpsilon
           && std::abs(a.m13() - b.m13()) < kAffineEpsilon && std::abs(a.m23() - b.m23()) < kAffineEpsilon
           && std::abs(a.m33() - b.m33()) < kAffineEpsilon;
}

/*
 * A pan only preserves pixels if it lands on a whole device pixel. Half a pixel
 * of slop would resample the content under a different sub-pixel phase on every
 * frame and the antialiasing would crawl, so a fractional delta is treated as a
 * full repaint instead.
 */
bool integralDelta(qreal dx, qreal dy, QPoint& outDelta)
{
    const qreal rx = std::round(dx);
    const qreal ry = std::round(dy);
    if (std::abs(dx - rx) > 1e-3 || std::abs(dy - ry) > 1e-3)
        return false;
    outDelta = QPoint(int(rx), int(ry));
    return true;
}

}  // namespace

ScreenStore::Update ScreenStore::update(const Fragment& view)
{
    if (!view.isValid()) {
        clear();
        return Update::Recreated;
    }

    if (isValid() && m_fragment.sameView(view))
        return Update::None;

    const bool canShift = isValid() && m_fragment.composeCamStyle == view.composeCamStyle
                          && m_fragment.screenRect.size() == view.screenRect.size()
                          && sameLinearPart(m_fragment.canvasToScreen, view.canvasToScreen);

    QPoint delta;
    if (canShift
        && integralDelta(view.canvasToScreen.dx() - m_fragment.canvasToScreen.dx(),
                         view.canvasToScreen.dy() - m_fragment.canvasToScreen.dy(),
                         delta)) {
        const QRect bounds(QPoint(0, 0), view.screenRect.size());

        // Move the pixels we keep. QImage has no scroll-in-place that is safe
        // for overlapping source and destination, so this trades one allocation
        // per pan for not having to reason about the overlap.
        QImage shifted(m_surface.size(), m_surface.format());
        shifted.setDevicePixelRatio(m_surface.devicePixelRatio());
        shifted.fill(Qt::transparent);
        {
            QPainter p(&shifted);
            p.setCompositionMode(QPainter::CompositionMode_Source);
            p.drawImage(delta, m_surface);
        }
        m_surface = std::move(shifted);

        // What was owed is still owed, just somewhere else; what moved in from
        // off-screen was never drawn.
        m_dirty.translate(delta);
        m_dirty &= bounds;
        m_dirty += QRegion(bounds).subtracted(QRegion(bounds.translated(delta)) & bounds);

        m_fragment = view;
        ++m_contentVersion;
        return Update::Shifted;
    }

    const QSize size = view.screenRect.size();
    if (m_surface.size() != size || m_surface.format() != QImage::Format_ARGB32_Premultiplied) {
        m_surface = QImage(size, QImage::Format_ARGB32_Premultiplied);
    }
    m_surface.fill(Qt::transparent);
    m_fragment = view;
    markDirtyAll();
    ++m_contentVersion;
    return Update::Recreated;
}

void ScreenStore::markDirty(const QRect& screenRect)
{
    if (!isValid() || screenRect.isEmpty())
        return;
    const QRect bounds(QPoint(0, 0), m_fragment.screenRect.size());
    const QRect clipped = screenRect.intersected(bounds);
    if (!clipped.isEmpty())
        m_dirty += clipped;
}

void ScreenStore::markDirtyAll()
{
    if (!m_fragment.isValid())
        return;
    m_dirty = QRegion(QRect(QPoint(0, 0), m_fragment.screenRect.size()));
}

void ScreenStore::markDrawn(const QRect& screenRect)
{
    if (screenRect.isEmpty())
        return;
    m_dirty -= QRegion(screenRect);
    ++m_contentVersion;
}

void ScreenStore::clear()
{
    m_fragment = Fragment{};
    m_surface = QImage();
    m_dirty = QRegion();
    ++m_contentVersion;
}

}  // namespace render
