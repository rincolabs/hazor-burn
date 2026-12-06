#include "CanvasView.hpp"
#include "CanvasInputMapper.hpp"
#include "core/CrashHandler.hpp"
#include "core/Document.hpp"
#include "core/Layer.hpp"
#include "core/LayerTreeNode.hpp"
#include "core/LayerEffect.hpp"
#include "core/BoxSelection.hpp"
#include "transform/ObjectBounds.hpp"
#include "transform/TransformController.hpp"
#include "controller/ImageController.hpp"
#include "controller/Commands.hpp"
#include "engine/ImageEngine.hpp"
#include "engine/ColorSamplerService.hpp"
#include "engine/ShapeRenderer.hpp"
#include "shape/ShapeCommands.hpp"
#include "shape/PathEditor.hpp"
#include "shape/PathOps.hpp"
#include "shape/ShapeNodeGeometry.hpp"
#include "engine/ShapeVectorRenderer.hpp"
#include "shape/ShapeLayerUpdater.hpp"
#include "shape/ShapePresetFactory.hpp"
#include "shape/SvgShapeConverter.hpp"
#include "gradient/GradientRenderer.hpp"
#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include "text/TextRenderer.hpp"
#include "text/TextLayoutEngine.hpp"
#include "TileRenderer.hpp"
#include "core/ViewportCamera.hpp"
#include "GPUViewport.hpp"
#include "DocumentCompositor.hpp"
#include "MeasureOverlay.hpp"
#include "GoToPositionOverlay.hpp"
#include "RulerGuideOverlay.hpp"
#include "transform/SnapEngine.hpp"
#include "ui/ShortcutManager.hpp"
#include "ui/AppMessageDialog.hpp"
#include "ui/CursorUtils.hpp"
#include "io/ImageCodec.hpp"
#include "io/VectorImportManager.hpp"
#include "processing/FilterProcessor.hpp"

#include <QtConcurrent/QtConcurrent>
#include <QMargins>
#include <QMatrix4x4>
#include <QWheelEvent>
#include <QMouseEvent>
#include <QShowEvent>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QFocusEvent>
#include <QMimeData>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDragLeaveEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QUrl>
#include <QByteArray>
#include <QDebug>
#include <QPainter>
#include <QPainterPath>
#include <QBitmap>
#include <QRegion>
#include <QTransform>
#include <QApplication>
#include <QLayout>
#include <QScrollBar>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <functional>
#include <iterator>
#include <limits>

static bool snapDebugEnabled()
{
    static const bool enabled = [] {
        const QByteArray value = qgetenv("IMAGE_EDITOR_SNAP_DEBUG").trimmed().toLower();
        return !value.isEmpty() && value != "0" && value != "false" && value != "off";
    }();
    return enabled;
}

// A QMouseEvent the OS synthesised from a pen reports a Pen/Eraser pointer type
// (a physical mouse reports Generic). We drive non-paint tools from tabletEvent
// directly, so such OS-synthetic mouse twins must be dropped to avoid double input.
static bool isPenSyntheticMouse(const QMouseEvent* e)
{
    const auto t = e->pointerType();
    return t == QPointingDevice::PointerType::Pen
        || t == QPointingDevice::PointerType::Eraser;
}

static QTransform unitRectToCanvasTransform(const QRectF& canvasBounds)
{
    QTransform xf;
    xf.setMatrix(canvasBounds.width(), 0.0, 0.0,
                 0.0, canvasBounds.height(), 0.0,
                 canvasBounds.left(), canvasBounds.top(), 1.0);
    return xf;
}

static QTransform svgBoundsToCanvasTransform(const QRectF& localBounds, const QRectF& canvasBounds)
{
    if (localBounds.width() == 0.0 || localBounds.height() == 0.0)
        return QTransform();

    const double sx = canvasBounds.width() / localBounds.width();
    const double sy = canvasBounds.height() / localBounds.height();
    QTransform xf;
    xf.setMatrix(sx, 0.0, 0.0,
                 0.0, sy, 0.0,
                 canvasBounds.left() - sx * localBounds.left(),
                 canvasBounds.top() - sy * localBounds.top(),
                 1.0);
    return xf;
}

static ShapeData makeShapeDataFromDrag(ShapeToolMode mode,
                                       const QPointF& start,
                                       const QPointF& current,
                                       const QColor& fillColor,
                                       const QColor& strokeColor,
                                       double strokeWidth,
                                       double cornerRadius,
                                       int sides,
                                       bool antiAlias,
                                       const ShapeData* customShapeTemplate,
                                       const QSize& documentSize)
{
    // (docW/2, docH/2): maps canvas [-1,1] space to document pixels so rounded
    // corners can be made circular in pixels, not just in (anisotropic) canvas
    // space. Falls back to square units when the document size is unknown.
    const QPointF canvasToPixelScale(
        std::max(1, documentSize.width()) * 0.5,
        std::max(1, documentSize.height()) * 0.5);

    ShapeData data;
    data.style.fillColor = fillColor;
    data.style.fillEnabled = true;
    data.style.strokeColor = strokeColor;
    data.style.strokeEnabled = true;
    data.style.strokeWidth = std::max(0.0, strokeWidth);
    data.style.antiAlias = antiAlias;

    const QRectF unitBounds(0.0, 0.0, 1.0, 1.0);
    QRectF canvasBounds(start, current);
    canvasBounds = canvasBounds.normalized();

    switch (mode) {
    case ShapeToolMode::Rectangle: {
        // Build the corners directly in canvas space so they are circular for any
        // aspect ratio (cornerRadius is a canvas/NDC radius, not a local one).
        data.transform.localToCanvas = unitRectToCanvasTransform(canvasBounds);
        data.path = cornerRadius > 0.0
            ? ShapePresetFactory::createRoundedRectangleForTransform(
                  unitBounds, cornerRadius, data.transform.localToCanvas,
                  canvasToPixelScale)
            : ShapePresetFactory::createRectangle(unitBounds);
        data.metadata.presetId = QStringLiteral("rectangle");
        data.metadata.parameters.insert(QStringLiteral("cornerRadius"), cornerRadius);
        data.metadata.parametricEditable = true;
        break;
    }
    case ShapeToolMode::Ellipse:
        data.path = ShapePresetFactory::createEllipse(unitBounds);
        data.transform.localToCanvas = unitRectToCanvasTransform(canvasBounds);
        data.metadata.presetId = QStringLiteral("ellipse");
        break;
    case ShapeToolMode::Line: {
        data.path = ShapePresetFactory::createLine(QPointF(0.0, 0.0), QPointF(1.0, 0.0));
        data.style.fillEnabled = false;
        data.style.strokeEnabled = true;
        QTransform xf;
        xf.setMatrix(current.x() - start.x(), current.y() - start.y(), 0.0,
                     0.0, 1.0, 0.0,
                     start.x(), start.y(), 1.0);
        data.transform.localToCanvas = xf;
        data.metadata.presetId = QStringLiteral("line");
        break;
    }
    case ShapeToolMode::Polygon:
        data.path = ShapePresetFactory::createPolygon(unitBounds, sides);
        data.transform.localToCanvas = unitRectToCanvasTransform(canvasBounds);
        data.metadata.presetId = QStringLiteral("polygon");
        data.metadata.parameters.insert(QStringLiteral("sides"), sides);
        data.metadata.parametricEditable = true;
        break;
    case ShapeToolMode::Arrow: {
        ArrowOptions options;
        data.path = ShapePresetFactory::createArrow(unitBounds, options);
        data.transform.localToCanvas = unitRectToCanvasTransform(canvasBounds);
        data.metadata.presetId = QStringLiteral("arrow");
        data.metadata.parameters.insert(QStringLiteral("headLengthRatio"), options.headLengthRatio);
        data.metadata.parameters.insert(QStringLiteral("headWidthRatio"), options.headWidthRatio);
        data.metadata.parameters.insert(QStringLiteral("bodyWidthRatio"), options.bodyWidthRatio);
        data.metadata.parameters.insert(QStringLiteral("doubleHead"), options.doubleHead);
        data.metadata.parametricEditable = true;
        break;
    }
    case ShapeToolMode::Star: {
        StarOptions options;
        data.path = ShapePresetFactory::createStar(unitBounds, options);
        data.transform.localToCanvas = unitRectToCanvasTransform(canvasBounds);
        data.metadata.presetId = QStringLiteral("star");
        data.metadata.parameters.insert(QStringLiteral("points"), options.points);
        data.metadata.parameters.insert(QStringLiteral("innerRadiusRatio"), options.innerRadiusRatio);
        data.metadata.parametricEditable = true;
        break;
    }
    case ShapeToolMode::CustomShape:
        if (customShapeTemplate) {
            data.path = customShapeTemplate->path;
            data.metadata = customShapeTemplate->metadata;
            const QRectF localBounds = data.path.localBounds.isValid()
                ? data.path.localBounds
                : unitBounds;
            data.transform.localToCanvas = svgBoundsToCanvasTransform(localBounds, canvasBounds);
        } else {
            data.path = {};
            data.metadata.presetId = QStringLiteral("custom-svg-icon");
        }
        break;
    }

    return data;
}

// Snap the segment (from -> to) to the nearest multiple of 45 degrees while
// preserving the original length. Used by the polygonal lasso when Shift is held.
static QPointF constrainAngle45(const QPointF& from, const QPointF& to)
{
    QPointF v = to - from;
    double len = std::sqrt(v.x() * v.x() + v.y() * v.y());
    if (len < 1e-6)
        return to;
    constexpr double kPi = 3.14159265358979323846;
    double angle = std::atan2(v.y(), v.x());
    double step = kPi / 4.0;
    double snapped = std::round(angle / step) * step;
    return QPointF(from.x() + std::cos(snapped) * len,
                   from.y() + std::sin(snapped) * len);
}

// Which pixel does a continuous document/layer coordinate fall in? Integers sit
// on pixel EDGES (see screenToDocument), so it is floor(x) — what fillBucket()
// already does. std::round()/std::lround() pick the neighbour as soon as the
// fraction reaches 0.5, which covers three quarters of a pixel's area (only the
// top-left quadrant rounds back to its own pixel): zoomed in, a click in the
// same visible pixel seeded a different one depending on where inside it it
// landed. floor also handles negative coordinates, which is what the lround
// here was reaching for.
static inline int docPixelIndex(double coordinate)
{
    return static_cast<int>(std::floor(coordinate));
}

class SelectionDragOverlay : public QWidget {
public:
    enum class Shape { None, Rect, Ellipse, Lasso, PolyLasso };

    explicit SelectionDragOverlay(QWidget* parent = nullptr)
        : QWidget(parent)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
        setAttribute(Qt::WA_TranslucentBackground);
        m_anim.setInterval(66);
        connect(&m_anim, &QTimer::timeout, this, [this]() { update(); });
        hide();
    }

    void beginRect(const QPointF& start, bool ellipse)
    {
        m_shape = ellipse ? Shape::Ellipse : Shape::Rect;
        m_start = start;
        m_current = start;
        m_points.clear();
        show();
        raise();
        if (!m_time.isValid())
            m_time.start();
        if (!m_anim.isActive())
            m_anim.start();
        update();
    }

    void setScreenRect(const QRectF& rect)
    {
        m_shape = Shape::Rect;
        m_start = rect.topLeft();
        m_current = rect.bottomRight();
        m_points.clear();
        show();
        raise();
        if (!m_time.isValid())
            m_time.start();
        if (!m_anim.isActive())
            m_anim.start();
        update();
    }

    void updateRect(const QPointF& current)
    {
        m_current = current;
        update();
    }

    void beginLasso(const QPointF& start)
    {
        m_shape = Shape::Lasso;
        m_points.clear();
        m_points.push_back(start);
        show();
        raise();
        if (!m_time.isValid())
            m_time.start();
        if (!m_anim.isActive())
            m_anim.start();
        update();
    }

    void addLassoPoint(const QPointF& point)
    {
        m_points.push_back(point);
        update();
    }

    // Replaces the whole freehand path (re-projection after mid-gesture zoom).
    void setLassoPath(const QVector<QPointF>& points)
    {
        m_shape = Shape::Lasso;
        m_points = points;
        update();
    }

    // Polygonal lasso: confirmed vertices plus a temporary line to the cursor.
    // All points are in overlay/screen coordinates.
    void setPolyLasso(const QVector<QPointF>& points, const QPointF& preview,
                      bool canClose)
    {
        m_shape = Shape::PolyLasso;
        m_points = points;
        m_previewPoint = preview;
        m_canClose = canClose;
        show();
        raise();
        if (!m_time.isValid())
            m_time.start();
        if (!m_anim.isActive())
            m_anim.start();
        update();
    }

    void finish()
    {
        m_shape = Shape::None;
        m_points.clear();
        m_anim.stop();
        hide();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        if (m_shape == Shape::None) return;

        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);

        qreal offset = m_time.isValid()
            ? std::fmod(static_cast<qreal>(m_time.elapsed()) / 80.0, 8.0)
            : 0.0;
        QPen dark(QColor(0, 0, 0, 220), 1.0);
        dark.setDashPattern({4.0, 4.0});
        dark.setDashOffset(offset);
        QPen light(QColor(255, 255, 255, 235), 1.0);
        light.setDashPattern({4.0, 4.0});
        light.setDashOffset(offset + 4.0);
        QBrush fill(QColor(80, 145, 255, 32));

        auto drawShape = [&](const QPen& pen) {
            p.setPen(pen);
            p.setBrush(fill);
            if (m_shape == Shape::Rect) {
                p.drawRect(QRectF(m_start, m_current).normalized());
            } else if (m_shape == Shape::Ellipse) {
                p.drawEllipse(QRectF(m_start, m_current).normalized());
            } else if (m_shape == Shape::Lasso && m_points.size() > 1) {
                QPainterPath path(m_points.front());
                for (int i = 1; i < m_points.size(); ++i)
                    path.lineTo(m_points[i]);
                p.setBrush(Qt::NoBrush);
                p.drawPath(path);
            } else if (m_shape == Shape::PolyLasso && !m_points.isEmpty()) {
                QPainterPath path(m_points.front());
                for (int i = 1; i < m_points.size(); ++i)
                    path.lineTo(m_points[i]);
                path.lineTo(m_previewPoint);  // temporary rubber-band line
                p.setBrush(Qt::NoBrush);
                p.drawPath(path);
            }
        };

        drawShape(dark);
        drawShape(light);

        if (m_shape == Shape::PolyLasso && !m_points.isEmpty()) {
            // Vertex handles.
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(255, 255, 255, 235));
            for (const QPointF& pt : m_points)
                p.drawEllipse(pt, 2.5, 2.5);

            // Highlight the first vertex; turns green when a click there would
            // close the polygon.
            const qreal r = m_canClose ? 6.0 : 4.0;
            QPen hp(m_canClose ? QColor(80, 200, 120, 255)
                               : QColor(80, 145, 255, 235),
                    m_canClose ? 2.0 : 1.5);
            p.setPen(hp);
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(m_points.front(), r, r);
        }
    }

private:
    Shape m_shape = Shape::None;
    QPointF m_start;
    QPointF m_current;
    QPointF m_previewPoint;
    bool m_canClose = false;
    QVector<QPointF> m_points;
    QElapsedTimer m_time;
    QTimer m_anim;
};

class ShapePreviewOverlay : public QWidget {
public:
    explicit ShapePreviewOverlay(QWidget* parent = nullptr)
        : QWidget(parent)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
        setAttribute(Qt::WA_TranslucentBackground);
        hide();
    }

    void setPreview(const QPainterPath& screenPath,
                    const QColor& fillColor,
                    const QColor& strokeColor,
                    qreal strokeWidth,
                    bool antiAlias)
    {
        m_path = screenPath;
        m_fillColor = fillColor;
        m_strokeColor = strokeColor;
        m_strokeWidth = std::max<qreal>(1.0, strokeWidth);
        m_antiAlias = antiAlias;
        show();
        raise();
        update();
    }

    void finish()
    {
        m_path = QPainterPath();
        hide();
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        if (m_path.isEmpty()) return;

        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, m_antiAlias);

        if (m_fillColor.alpha() > 0) {
            QColor fill = m_fillColor;
            fill.setAlpha(std::clamp(fill.alpha() / 2, 24, 128));
            p.fillPath(m_path, fill);
        }

        if (m_strokeColor.alpha() > 0) {
            QPen stroke(m_strokeColor);
            stroke.setWidthF(m_strokeWidth);
            stroke.setCosmetic(true);
            p.strokePath(m_path, stroke);
        }

        QPen outline(QColor(51, 153, 255, 230));
        outline.setWidthF(1.5);
        outline.setStyle(Qt::DashLine);
        outline.setCosmetic(true);
        p.strokePath(m_path, outline);
    }

private:
    QPainterPath m_path;
    QColor m_fillColor;
    QColor m_strokeColor;
    qreal m_strokeWidth = 1.0;
    bool m_antiAlias = true;
};

struct PathOverlayNode {
    int commandIndex = -1;
    QPointF anchor;
    QPointF incoming;
    QPointF outgoing;
    bool hasIncoming = false;
    bool hasOutgoing = false;
    PathNodeType type = PathNodeType::Corner;
};

class PathEditOverlay : public QWidget {
public:
    explicit PathEditOverlay(QWidget* parent = nullptr)
        : QWidget(parent)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
        setAttribute(Qt::WA_TranslucentBackground);
        hide();
    }

    void setPath(const QPainterPath& path, const QPainterPath& selectedSegment,
                 const QPainterPath& preview, QVector<PathOverlayNode> nodes,
                 const std::vector<int>& selectedNodes, bool showNodes)
    {
        m_path = path;
        m_selectedSegment = selectedSegment;
        m_preview = preview;
        m_nodes = std::move(nodes);
        m_selectedNodes = selectedNodes;
        m_showNodes = showNodes;
        show();
        raise();
        update();
    }

    void finish()
    {
        m_path = QPainterPath();
        m_selectedSegment = QPainterPath();
        m_preview = QPainterPath();
        m_nodes.clear();
        m_selectedNodes.clear();
        hide();
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        auto* theme = ThemeManager::instance()->current();
        const QColor accent = theme ? theme->colorAccent : QColor(70, 150, 255);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setBrush(Qt::NoBrush);

        QPen pathPen(accent, 1.0);
        pathPen.setCosmetic(true);
        painter.setPen(pathPen);
        painter.drawPath(m_path);

        if (!m_selectedSegment.isEmpty()) {
            QPen selected(QColor(255, 185, 70), 3.0);
            selected.setCosmetic(true);
            painter.setPen(selected);
            painter.drawPath(m_selectedSegment);
        }
        if (!m_preview.isEmpty()) {
            QPen previewPen(accent, 1.3, Qt::DashLine);
            previewPen.setCosmetic(true);
            painter.setPen(previewPen);
            painter.drawPath(m_preview);
        }
        if (!m_showNodes)
            return;

        for (const auto& node : m_nodes) {
            const bool selectedNode = std::find(m_selectedNodes.begin(), m_selectedNodes.end(),
                                                node.commandIndex) != m_selectedNodes.end();
            if (selectedNode) {
                QPen handlePen(QColor(255, 255, 255, 175), 1.0);
                handlePen.setCosmetic(true);
                painter.setPen(handlePen);
                if (node.hasIncoming)
                    painter.drawLine(node.anchor, node.incoming);
                if (node.hasOutgoing)
                    painter.drawLine(node.anchor, node.outgoing);

                painter.setPen(QPen(QColor(0, 0, 0, 210), 1.0));
                painter.setBrush(QColor(245, 245, 245));
                if (node.hasIncoming)
                    painter.drawEllipse(node.incoming, 3.5, 3.5);
                if (node.hasOutgoing)
                    painter.drawEllipse(node.outgoing, 3.5, 3.5);
            }

            const qreal radius = selectedNode ? 5.0 : 4.0;
            painter.setPen(QPen(QColor(0, 0, 0, 220), 1.0));
            painter.setBrush(selectedNode ? QColor(255, 185, 70) : QColor(245, 245, 245));
            if (node.type == PathNodeType::Smooth || node.type == PathNodeType::AutoSmooth)
                painter.drawEllipse(node.anchor, radius, radius);
            else if (node.type == PathNodeType::Symmetric) {
                QPolygonF diamond;
                diamond << node.anchor + QPointF(0, -radius)
                        << node.anchor + QPointF(radius, 0)
                        << node.anchor + QPointF(0, radius)
                        << node.anchor + QPointF(-radius, 0);
                painter.drawPolygon(diamond);
            } else {
                painter.drawRect(QRectF(node.anchor - QPointF(radius, radius),
                                        QSizeF(radius * 2.0, radius * 2.0)));
            }
        }
    }

private:
    QPainterPath m_path;
    QPainterPath m_selectedSegment;
    QPainterPath m_preview;
    QVector<PathOverlayNode> m_nodes;
    std::vector<int> m_selectedNodes;
    bool m_showNodes = false;
};

// Editing overlay for Distort/Perspective. The warped pixels are shown by the
// layer itself (composited normally); this overlay only draws the editable quad
// outline and corner handles on top, in screen-pixel space.
class DistortPreviewOverlay : public QWidget {
public:
    explicit DistortPreviewOverlay(QWidget* parent = nullptr)
        : QWidget(parent)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
        setAttribute(Qt::WA_TranslucentBackground);
        hide();
    }

    // dstQuadScreen: the 4 quad corners in widget px (TL,TR,BR,BL).
    void setQuad(const QPolygonF& dstQuadScreen, int activeCorner)
    {
        m_dstQuad = dstQuadScreen;
        m_activeCorner = activeCorner;
        show();
        raise();
        update();
    }

    void finish()
    {
        m_dstQuad.clear();
        hide();
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        if (m_dstQuad.size() != 4) return;

        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);

        // Quad outline (dashed, like the other selection overlays).
        QPainterPath path(m_dstQuad[0]);
        for (int i = 1; i < 4; ++i)
            path.lineTo(m_dstQuad[i]);
        path.closeSubpath();

        QPen dark(QColor(0, 0, 0, 200), 1.0);
        dark.setStyle(Qt::DashLine);
        dark.setCosmetic(true);
        p.setPen(dark);
        p.setBrush(Qt::NoBrush);
        p.drawPath(path);
        QPen light(QColor(255, 255, 255, 230), 1.0);
        light.setDashPattern({4.0, 4.0});
        light.setDashOffset(4.0);
        light.setCosmetic(true);
        p.setPen(light);
        p.drawPath(path);

        // Corner handles (filled squares); active corner highlighted.
        for (int i = 0; i < 4; ++i) {
            const QPointF& c = m_dstQuad[i];
            const qreal s = (i == m_activeCorner) ? 5.0 : 4.0;
            QRectF h(c.x() - s, c.y() - s, 2 * s, 2 * s);
            p.setPen(QPen(QColor(0, 0, 0, 220), 1.0));
            p.setBrush(i == m_activeCorner ? QColor(80, 200, 120, 255)
                                           : QColor(255, 255, 255, 235));
            p.drawRect(h);
        }
    }

private:
    QPolygonF m_dstQuad;
    int m_activeCorner = -1;
};

// The Quick Selection radius cursor: a plain circle at the pointer, the size of
// the dab that will be laid down. Quick Selection uses Qt::BlankCursor, so this
// IS its cursor.
//
// It is what is left of the brush cursor overlay — the tip silhouette, the
// clone source marker and the size/hardness HUD went with the brush engine —
// kept because a selection brush with no visible footprint is unusable.
class SelectRadiusOverlay : public QWidget {
public:
    explicit SelectRadiusOverlay(QWidget* parent = nullptr)
        : QWidget(parent)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
        setAttribute(Qt::WA_TranslucentBackground);
        hide();
    }

    void setRadius(const QPointF& centerScreen, qreal radius)
    {
        m_center = centerScreen;
        m_radius = std::max<qreal>(3.0, radius);
        m_visible = true;
        show();
        raise();
        update();
    }

    void clear()
    {
        m_visible = false;
        hide();
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        if (!m_visible)
            return;
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);

        const QRectF r(m_center.x() - m_radius, m_center.y() - m_radius,
                       m_radius * 2.0, m_radius * 2.0);
        QPainterPath circle;
        circle.addEllipse(r);
        p.fillPath(circle, QColor(255, 255, 255, 28));

        // Dark halo under the white ring, so the cursor stays legible over both
        // a light and a dark document.
        const auto ring = [&](const QColor& color, qreal width) {
            QPen pen(color, width);
            pen.setCosmetic(true);
            p.setPen(pen);
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(r);
        };
        ring(QColor(0, 0, 0, 185), 3.0);
        ring(QColor(255, 255, 255, 235), 1.4);
    }

private:
    QPointF m_center;
    qreal m_radius = 3.0;
    bool m_visible = false;
};

class GradientDragOverlay : public QWidget {
public:
    explicit GradientDragOverlay(QWidget* parent = nullptr)
        : QWidget(parent)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
        setAttribute(Qt::WA_TranslucentBackground);
        hide();
    }

    void setLine(QPointF start, QPointF end, GradientKind kind)
    {
        m_start = start;
        m_end = end;
        m_kind = kind;
        show();
        raise();
        update();
    }

    void finish()
    {
        hide();
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        if (!isVisible())
            return;

        auto* theme = ThemeManager::instance()->current();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);

        auto drawLine = [&](const QPen& pen) {
            painter.setPen(pen);
            painter.drawLine(m_start, m_end);
        };

        QPen halo(QColor(0, 0, 0, 190), 4.0);
        halo.setCosmetic(true);
        QPen line(theme ? theme->colorAccent : QColor(80, 145, 255), 1.8);
        line.setCosmetic(true);
        drawLine(halo);
        drawLine(line);

        const QColor fill = theme ? theme->colorSurface : QColor(30, 30, 30);
        const QColor accent = theme ? theme->colorAccent : QColor(80, 145, 255);
        painter.setPen(QPen(QColor(0, 0, 0, 210), 2.0));
        painter.setBrush(fill);
        painter.drawEllipse(m_start, 5.5, 5.5);
        painter.drawEllipse(m_end, 5.5, 5.5);
        painter.setPen(QPen(accent, 1.6));
        painter.setBrush(Qt::NoBrush);
        painter.drawEllipse(m_start, 5.5, 5.5);
        painter.drawEllipse(m_end, 5.5, 5.5);

        if (m_kind == GradientKind::Radial || m_kind == GradientKind::Diamond) {
            const qreal r = QLineF(m_start, m_end).length();
            QPen guide(QColor(255, 255, 255, 125), 1.0, Qt::DashLine);
            guide.setCosmetic(true);
            painter.setPen(guide);
            if (m_kind == GradientKind::Radial)
                painter.drawEllipse(m_start, r, r);
            else {
                QPolygonF diamond;
                diamond << QPointF(m_start.x(), m_start.y() - r)
                        << QPointF(m_start.x() + r, m_start.y())
                        << QPointF(m_start.x(), m_start.y() + r)
                        << QPointF(m_start.x() - r, m_start.y());
                painter.drawPolygon(diamond);
            }
        }
    }

private:
    QPointF m_start;
    QPointF m_end;
    GradientKind m_kind = GradientKind::Linear;
};

CanvasView::CanvasView(Document* doc, ImageController* controller, QWidget* parent)
    : QOpenGLWidget(parent)
    , m_doc(doc)
    , m_controller(controller)
{
    setMouseTracking(true);
    // Deliver pen hover (proximity) events even when no button is pressed, so the
    // cursor follows the pen as it floats above the tablet — the same way
    // mouse tracking feeds hover for the mouse.
    setAttribute(Qt::WA_TabletTracking, true);
    // Watch the whole application so the tablet's blank-cursor override (which is
    // application-wide) can be dropped the moment the pen moves off the canvas onto
    // the UI. The canvas's own leaveEvent / tablet proximity-leave are not reliably
    // delivered for pen input, so this is the dependable release trigger.
    if (qApp)
        qApp->installEventFilter(this);
    setFocusPolicy(Qt::StrongFocus);
    setAcceptDrops(true);

    m_inputDebug = qEnvironmentVariableIntValue("HAZOR_INPUT_DEBUG") != 0;

    m_overscrollEnabled = core::ViewportCamera::overscrollEnabled();

    // Overlay scrollbars hugging the right / bottom edges. They share the exact
    // pan limits the Hand tool uses (ViewportCamera::panBounds), so dragging
    // either one keeps the canvas inside the same navigable region — including
    // the extra margin when overscroll is enabled.
    m_hScrollBar = new QScrollBar(Qt::Horizontal, this);
    m_vScrollBar = new QScrollBar(Qt::Vertical, this);
    m_hScrollBar->setCursor(Qt::ArrowCursor);
    m_vScrollBar->setCursor(Qt::ArrowCursor);
    m_hScrollBar->hide();
    m_vScrollBar->hide();
    connect(m_hScrollBar, &QScrollBar::valueChanged, this, [this](int) { onScrollBarMoved(); });
    connect(m_vScrollBar, &QScrollBar::valueChanged, this, [this](int) { onScrollBarMoved(); });

    m_eyedropperOverlay = nullptr;
    m_selectDragOverlay = new SelectionDragOverlay(this);
    m_selectDragOverlay->setGeometry(rect());
    m_shapePreviewOverlay = new ShapePreviewOverlay(this);
    m_shapePreviewOverlay->setGeometry(rect());
    m_distortOverlay = new DistortPreviewOverlay(this);
    m_distortOverlay->setGeometry(rect());
    m_selectRadiusOverlay = new SelectRadiusOverlay(this);
    m_selectRadiusOverlay->setGeometry(rect());
    m_gradientOverlay = new GradientDragOverlay(this);
    m_gradientOverlay->setGeometry(rect());
    m_pathOverlay = new PathEditOverlay(this);
    m_pathOverlay->setGeometry(rect());
    m_measureOverlay = new MeasureOverlay(this);
    m_measureOverlay->setGeometry(rect());
    m_goToOverlay = new GoToPositionOverlay(this);
    m_goToOverlay->setGeometry(rect());
    QWidget* rulerParent = parentWidget() ? parentWidget() : this;
    m_rulerGuideOverlay = new RulerGuideOverlay(rulerParent);
    m_rulerGuideOverlay->setGeometry(rulerParent == this ? rect() : rulerParent->rect());
    m_rulerGuideOverlay->setDocument(m_doc);
    m_rulerGuideOverlay->raise();
    if (rulerParent != this) {
        rulerParent->setMouseTracking(true);
        rulerParent->installEventFilter(this);
    }

    auto* th = ThemeManager::instance()->current();
    QString overlayQss = QStringLiteral(
        "QLabel { background: %1; color: %2; border: 1px solid %3;"
        " padding: %4px %5px; font-size: %6px; font-family: monospace; }"
    )
    .arg(th->colorBackgroundPrimary.name())
    .arg(th->colorTextPrimary.name())
    .arg(th->colorBorder.name())
    .arg(th->spaceXS)
    .arg(th->spaceSM)
    .arg(th->fontSizeXS);

    m_eyedropperOverlay = new QLabel(this);
    m_eyedropperOverlay->setVisible(false);

    // The read-out shows the sampled colour itself, as a square on its right:
    // a hex triplet alone is hard to judge against the pixel under the cursor.
    m_eyedropperSwatch = new QLabel(m_eyedropperOverlay);
    m_eyedropperSwatch->setFixedSize(18, 18);
    // Its own rules, or it would inherit the read-out's background, border and
    // padding from the QLabel selector above; the swatch draws itself (border
    // included) into a pixmap instead.
    m_eyedropperSwatch->setStyleSheet(
        QStringLiteral("QLabel { background: transparent; border: none; padding: 0px; }"));
    m_eyedropperOverlay->setStyleSheet(
        overlayQss + QStringLiteral("QLabel { padding-right: %1px; }")
        .arg(th->spaceSM * 2 + m_eyedropperSwatch->width()));
    m_eyedropperOverlay->adjustSize();

    m_transformOverlay = new QLabel(this);
    m_transformOverlay->setStyleSheet(overlayQss);
    m_transformOverlay->setVisible(false);
    m_transformOverlay->adjustSize();

    constexpr int cursorCount = 15;
    for (int i = 0; i < cursorCount; ++i)
        m_cursors[i] = Qt::ArrowCursor;

    // Indexed by Tool, so this table and the enum change together.
    static const char* cursorPaths[cursorCount] = {
        ":/icons/cursor-move.png",        // Move
        ":/icons/cursor-select.png",      // Select
        ":/icons/cursor-zoom.png",        // Zoom
        ":/icons/cursor-hand.png",        // Hand
        ":/icons/cursor-text.png",        // Text
        ":/icons/cursor-crop.png",        // Crop
        ":/icons/cursor-fill.png",        // FillBucket — uses CrossCursor below
        ":/icons/cursor-eyedropper.png",  // Eyedropper — uses CrossCursor below
        ":/icons/cursor-shape.png",       // Shape — uses CrossCursor below
        ":/icons/cursor-gradient.png",    // Gradient — uses CrossCursor below
        ":/icons/cursor-move.png",        // Skew (distort edit) — overlay sets handle cursors
        ":/icons/cursor-shape.png",       // Pen
        ":/icons/cursor-node.png",        // Node — Skew icon aligned to the top-left hotspot
    };
    m_cursors[static_cast<int>(Tool::FillBucket)]  = Qt::CrossCursor;
    m_cursors[static_cast<int>(Tool::Eyedropper)]  = Qt::CrossCursor;
    m_cursors[static_cast<int>(Tool::Shape)]       = Qt::CrossCursor;
    m_cursors[static_cast<int>(Tool::Gradient)]    = Qt::CrossCursor;
    m_cursors[static_cast<int>(Tool::Pen)]         = Qt::CrossCursor;
    m_cursors[static_cast<int>(Tool::Node)]        = Qt::CrossCursor;
    m_cursors[static_cast<int>(Tool::Measure)]     = Qt::CrossCursor;
    m_cursors[static_cast<int>(Tool::GoToPosition)] = Qt::CrossCursor;
    for (int i = 0; i < cursorCount; ++i) {
        QPixmap pm(cursorPaths[i]);
        if (!pm.isNull())
            m_cursors[i] = QCursor(pm, 0, 0);
    }

    // Per-SelectType cursors (Rectangular=0 … PolygonalLasso=6).
    // QuickSelect uses BlankCursor (the radius circle overlay is its cursor).
    static const char* selectCursorPaths[7] = {
        ":/icons/cursor-select.png",   // Rectangular
        ":/icons/cursor-select-elliptical.png",   // Elliptical
        ":/icons/cursor-select-lasso.png",   // Lasso
        ":/icons/cursor-select-magic-wand.png",   // MagicWand
        "",                            // QuickSelect — BlankCursor
        ":/icons/cursor-select-magnetic-lasso.png",   // MagneticLasso
        ":/icons/cursor-select-poligonal-lasso.png",   // PolygonalLasso
    };
    for (int i = 0; i < 7; ++i) {
        if (i == static_cast<int>(SelectType::QuickSelect)) {
            m_selectCursors[i] = Qt::BlankCursor;
            continue;
        }
        QPixmap pm(selectCursorPaths[i]);
        m_selectCursors[i] = pm.isNull() ? QCursor(Qt::CrossCursor) : QCursor(pm, 0, 0);
    }

    connect(&m_textEditor, &TextEditorController::textChanged, this, [this]() {
        rerenderTextLayer();
    });
    connect(&m_textEditor, &TextEditorController::caretChanged, this, [this]() {
        update();
    });

    if (m_controller) {
        connect(m_controller, &ImageController::activeLayerChanged, this, [this](int flatIndex) {
            if (m_doc && m_doc->selectedFlatIndices.size() <= 1)
                invalidateMultiOutlineCache();
            updateSelectionAnimation();
            if (m_freeTransformActive && flatIndex != m_freeTransformFlatIndex) {
                cancelFreeTransform();
            }
            // Switching to another layer cancels the in-progress distort (no auto-
            // commit) so the previous layer is restored. With the Skew tool active,
            // immediately begin a fresh session on the newly selected layer — the
            // current Distort/Perspective mode persists across the switch.
            if (m_currentTool == Tool::Skew) {
                if (m_distortActive && flatIndex != m_distortFlatIndex)
                    cancelDistort();
                if (!m_distortActive)
                    beginDistort(m_distortMode);
            } else if (m_distortActive && flatIndex != m_distortFlatIndex) {
                cancelDistort();
            }
            if (m_gradientDragging) {
                cancelGradientDrag();
            }
            // A group keeps whatever tool is active — paint/fill/gradient tools
            // safely no-op on a group (their active-layer guards return early),
            // while Move transforms the group as a unit. No auto-switch to Move.
            // Selecting another layer (by row OR pixel thumbnail) always returns
            // the edit target to pixels — the previous layer's mask never stays
            // active. Re-entering mask editing requires an explicit click on the
            // new layer's mask thumbnail, which re-enables it right after this
            // reset runs (selection is emitted synchronously before that).
            if (m_editingMask)
                setEditingMask(false);
            if (m_currentTool == Tool::Node || m_currentTool == Tool::Pen) {
                if (m_penActive && flatIndex != m_pathEditIndex)
                    finishPenPath();
                m_pathSelectedNodes.clear();
                m_pathSelectedSegment = -1;
                updatePathOverlay();
                updatePathContext();
            }
        });
        connect(m_controller, &ImageController::layerChanged, this, [this](int flatIndex) {
            if (m_editingMask && flatIndex == (m_doc ? m_doc->activeFlatIndex : -1)) {
                auto* layer = m_doc ? m_doc->activeLayer() : nullptr;
                if (!layer || layer->maskImage.isNull())
                    setEditingMask(false);
            }
        });
        connect(m_controller, &ImageController::selectionChanged, this, [this]() {
            invalidateMultiOutlineCache();
            // Controller/menu/agent/undo selection edits must re-upload the
            // marching-ants texture and (re)start the animation timer — the
            // canvas gestures are not the only mutation path.
            markSelectMaskDirty();
        });
        // Undo/redo restores node transforms without touching the selection,
        // so the cached multi-selection frame would go stale (handles drawn at
        // the pre-undo position, next gesture starting from a stale pivot).
        // Invalidate and let paintGL recompute it fresh. Guarded against
        // mid-gesture invalidation (gestures keep the cache updated live).
        connect(m_controller, &ImageController::documentChanged, this, [this]() {
            if (!m_moving)
                invalidateMultiOutlineCache();
        });
        // Keep the distort outline in sync when undo/redo (or any external edit)
        // changes the active distort layer's quad while a session is open.
        connect(m_controller, &ImageController::imageChanged, this, [this]() {
            if (!m_distortActive || m_distortDragCorner >= 0) return;
            auto* node = m_doc ? m_doc->nodeAt(m_distortFlatIndex) : nullptr;
            if (node && node->layer && node->layer->distortData) {
                m_distortQuad = node->layer->distortData->quad;
                m_distortLastValidQuad = m_distortQuad;
                updateDistortOverlay();
            }
        });
        connect(m_controller, &ImageController::maskEditingChanged, this, [this](bool editing) {
            setEditingMask(editing);
        });
        connect(m_controller, &ImageController::maskOverlayChanged, this, [this]() {
            update();
        });
        connect(m_controller, &ImageController::canvasDisplayModeChanged, this,
                [this](CanvasDisplayMode) { update(); });
    }

    m_previewRenderer = new processing::PreviewRenderer(this);
    connect(m_previewRenderer, &processing::PreviewRenderer::previewReady,
            this, &CanvasView::onPreviewReady);

    m_selectAnimTimer = new QTimer(this);
    m_selectAnimTimer->setInterval(66); // ~15fps for marching ants
    connect(m_selectAnimTimer, &QTimer::timeout, this, [this]() {
        if (!isVisible()) { m_selectAnimTimer->stop(); return; }
        if (hasAnimatedSelectionOverlay())
            update();
        else
            m_selectAnimTimer->stop();
    });

}

static bool isSupportedDropImagePath(const QString& path)
{
    // .hburn isn't an image codec format — it's the project container, opened
    // via MainWindow::loadProjectAsNewTab() — so it must be special-cased
    // here or a dragged project is silently rejected before the drop fires.
    //
    // The vector formats need the same exemption, and this is the filter that
    // decides whether the drag is accepted AT ALL once a document is open
    // (MainWindow hands the canvas every drag while m_canvas exists). The
    // codec registry has never heard of .dxf, .pdf or .ai, so without asking
    // the import manager the drag is refused before dropEvent can emit
    // externalImagesDropped() — and MainWindow::importDroppedPaths(), which
    // already routes vector and raster apart, never gets to see the file.
    // Only .svg sneaks past the registry, via Qt's bundled SVG image plugin.
    return imageCodecRegistry().findReader(path) != nullptr
        || vectorImportManager().adapterForFile(path) != nullptr
        || path.endsWith(QStringLiteral(".hburn"), Qt::CaseInsensitive);
}

static QStringList extractValidDropImagePaths(const QMimeData* mime)
{
    QStringList out;
    if (!mime || !mime->hasUrls()) return out;
    const auto urls = mime->urls();
    for (const QUrl& u : urls) {
        if (!u.isLocalFile()) continue;
        const QString path = u.toLocalFile();
        if (isSupportedDropImagePath(path))
            out.push_back(path);
    }
    return out;
}

CanvasView::~CanvasView()
{
    CrashHandler::breadcrumb("~CanvasView: enter");
    if (qApp)
        qApp->removeEventFilter(this);
    releaseTabletViewportCursor();
    CrashHandler::breadcrumb("~CanvasView: makeCurrent");
    makeCurrent();
    CrashHandler::breadcrumb("~CanvasView: delete GPUViewport");
    delete m_gpuViewport;
    m_gpuViewport = nullptr;
    if (m_previewTexture) {
        auto* gl = QOpenGLContext::currentContext()
                       ? QOpenGLContext::currentContext()->functions()
                       : nullptr;
        if (gl) gl->glDeleteTextures(1, &m_previewTexture);
    }
    CrashHandler::breadcrumb("~CanvasView: doneCurrent");
    doneCurrent();
    CrashHandler::breadcrumb("~CanvasView: done");
}

void CanvasView::cleanupDocumentLayers()
{
    if (m_gpuViewport) {
        CrashHandler::breadcrumb("cleanupDocumentLayers: enter");
        makeCurrent();
        m_gpuViewport->cleanupDocumentLayers(m_doc);
        doneCurrent();
        CrashHandler::breadcrumb("cleanupDocumentLayers: done");
    }
}

void CanvasView::showPreview(const QString& toolName, const QVariantMap& params)
{
    if (!m_doc) { return; }
    auto* node = m_doc->activeNode();
    if (!node || !node->layer) { return; }

    // Use compositeImage() to get the full base-size image with rasterStorage tiles
    // placed at their correct pixel positions (renderImage() returns only tile extents).
    QImage source = node->layer->compositeImage().convertToFormat(QImage::Format_RGBA8888);
    if (source.isNull()) { return; }

    QVariantMap previewParams = params;
    QRect previewRect;   // layer-pixel quad; stays empty unless `source` is padded

    // ── Room for an effect that reaches past the layer bounds ──
    // Applying the filter grows the layer so zoom/radial/motion blur and the
    // convolution blurs are not cropped by the layer's own bounds
    // (ImageController::growLayerForFilter). Pad the preview source to the same
    // rect — the compositor then draws it on the matching, wider quad — or the
    // preview would keep showing a crop the result does not have. Only where the
    // committed filter would grow too: with a selection active the selection is
    // the clip the user asked for, and a text/shape/RAW/Smart Object layer is
    // refused outright (ImageController::checkDestructiveOp).
    const bool selectionActive = m_doc->selection.active() && !m_doc->selection.isEmpty();
    if (m_controller && !selectionActive
        && node->layer->hasDirectlyEditablePixels()) {
        const QRect base(QPoint(0, 0), source.size());
        // Cheap reject before the content-bounds alpha scan — this runs on every
        // slider tick: the reach measured from the whole image rect is an upper
        // bound for any tighter content, so a null one settles it outright.
        const bool mayReachOutside = !processing::FilterProcessor::outwardReach(
            toolName.toStdString(), params, source.size(), QRect()).isNull();
        // Tile-granular content bounds for a dab layer (its cpuImage is the
        // stale base, so cpuContentBounds() would not describe `source`); the
        // committed path scans the flushed composite and can only ask for less.
        const QRect content = !mayReachOutside ? base
            : node->layer->rasterStorage.isEnabled()
                ? node->layer->contentImageBounds().toAlignedRect()
                : node->layer->cpuContentBounds();
        const QRect target = mayReachOutside
            ? m_controller->filterTargetRect(node->layer.get(), source.size(), content,
                                             toolName.toStdString(), params)
            : base;
        if (target != base && target.contains(base)) {
            QImage padded(target.size(), QImage::Format_RGBA8888);
            padded.fill(Qt::transparent);
            {
                QPainter p(&padded);
                p.drawImage(-target.topLeft(), source);
            }
            previewParams = processing::FilterProcessor::paramsForGrownImage(
                toolName.toStdString(), params, source.size(),
                QMargins(-target.left(), -target.top(),
                         target.left() + target.width() - source.width(),
                         target.top() + target.height() - source.height()));
            source = padded;
            previewRect = target;
        }
    }

    m_previewSourceNode = node;
    m_previewPendingLayerRect = previewRect;
    m_previewRenderer->generatePreview(source, toolName.toStdString(),
                                       previewParams, size());
}

void CanvasView::onPreviewReady(const QImage& previewImage)
{
    if (previewImage.isNull()) { return; }

    QImage result = previewImage;

    // Composite within selection at preview resolution (fast — already downscaled)
    if (m_doc && m_previewSourceNode
        && m_doc->selection.active() && !m_doc->selection.isEmpty()) {
        auto* layer = m_previewSourceNode->layer.get();
        QImage sourceImg = layer->compositeImage().convertToFormat(QImage::Format_RGBA8888);
        int lw = sourceImg.width(), lh = sourceImg.height();
        int pw = previewImage.width(),    ph = previewImage.height();
        if (lw > 0 && lh > 0) {
            cv::Mat maskFull = m_doc->selectionMaskForLayer(
                lw, lh, m_previewSourceNode->accumulatedTransform());
            if (!maskFull.empty()) {
                cv::Mat maskSmall;
                cv::Mat origFull = ImageEngine::toCvMatFast(sourceImg);
                // Layer pixels go through the premultiplied path so the
                // unfiltered surround matches PreviewRenderer's downscale; the
                // mask is single channel and stays a plain resize.
                cv::Mat origSmall = ImageEngine::resizePremultiplied(
                    origFull, cv::Size(pw, ph), cv::INTER_AREA);
                cv::resize(maskFull,  maskSmall, cv::Size(pw, ph), 0, 0, cv::INTER_AREA);
                cv::Mat previewCv = ImageEngine::toCvMatFast(previewImage);
                previewCv.copyTo(origSmall, maskSmall);
                result = ImageEngine::toQImageFast(origSmall);
            }
        }
    }

    m_previewImage = result;
    m_previewLayerRect = m_previewPendingLayerRect;
    makeCurrent();
    if (m_previewTexture == 0)
        glGenTextures(1, &m_previewTexture);
    glBindTexture(GL_TEXTURE_2D, m_previewTexture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8,
                 result.width(), result.height(),
                 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 result.constBits());
    m_hasPreview = true;
    doneCurrent();
    update();
}

void CanvasView::clearPreview()
{
    m_previewRenderer->cancel();
    m_previewSourceNode = nullptr;
    m_previewLayerRect = QRect();
    m_previewPendingLayerRect = QRect();

    if (!m_hasPreview) return;

    makeCurrent();
    if (m_previewTexture) {
        glDeleteTextures(1, &m_previewTexture);
        m_previewTexture = 0;
    }
    m_hasPreview = false;
    m_previewImage = QImage();
    doneCurrent();
    update();
}

void CanvasView::syncLayersToGpu()
{
    if (!m_gpuViewport) return;
    // During an adjustment-layer drag only the adjustment params change — no
    // layer pixels or masks. The full sync below re-uploads every raster tile
    // (markAllGpuDirty), recomputes+re-uploads every effected image and re-uploads
    // every mask, all per frame, which stalls the UI on large docs. Skip it: the
    // render path's own lazy needsLayerSync still uploads any layer that's
    // genuinely missing/outdated (first frame) and rebuilds a Single-Layer-Mode
    // adjustment's dirty effected texture, so the preview stays correct.
    // Path gestures rebuild a shape's cropped raster and its placement together.
    // Let GPUViewport::render() refresh the vector sprite before its lazy sync;
    // an eager sync here would briefly upload the previous sprite with the new
    // bounds/transform, making the canvas appear to shrink for one frame.
    const bool pathLiveEdit = m_pathNodeDragging || m_pathHandleDragging
        || (m_penActive && m_pathPreviewSession);
    if (m_adjustmentLiveEdit || pathLiveEdit) {
        update();
        return;
    }
    makeCurrent();
    m_gpuViewport->syncLayersToGpu(m_doc);
    doneCurrent();
}

// ── Temporary contextual tool override (spring-loaded tools) ─────────────────
//
// Some tools temporarily borrow another tool while a modifier/key is held — the
// canonical example is Alt over a paint tool, which samples a colour like the
// Eyedropper. The rule for every such case lives HERE, in one table, so the
// behaviour is identical across tools and is never duplicated inside individual
// tool code. (Space → Hand is the same pattern, but it is a spring-loaded pan
// implemented via m_spacePanActive and is intentionally left untouched so its
// behaviour stays byte-for-byte identical; this resolver covers the
// modifier-activated overrides.)
std::optional<CanvasView::Tool> CanvasView::resolveTemporaryOverride(
    Qt::KeyboardModifiers mods) const
{
    // A gesture in progress owns the input until it ends — never swap mid-stroke.
    if (m_panning || m_moving || m_distortActive
        || m_shapeDragging || m_gradientDragging || m_cropDragging
        || m_selectDragging || m_lassoDrawing || m_polyLassoDrawing)
        return std::nullopt;

    // No tool arms a modifier override since the paint tools left; the resolver
    // stays because Alt/Ctrl overrides are an input-layer concept, and the next
    // tool that wants one plugs in here.
    (void)mods;
    return std::nullopt;
}

void CanvasView::refreshTemporaryOverride()
{
    refreshTemporaryOverride(QApplication::keyboardModifiers());
}

void CanvasView::refreshTemporaryOverride(Qt::KeyboardModifiers mods)
{
    const std::optional<Tool> next = resolveTemporaryOverride(mods);
    const bool overrideChanged = (next != m_temporaryOverrideTool);

    if (!overrideChanged)
        return;

    m_temporaryOverrideTool = next;
    // The eyedropper hover read-out is owned by the eyedropper hover path; if the
    // effective tool is no longer the eyedropper, drop it so it can't linger after
    // the modifier is released.
    if (effectiveTool() != Tool::Eyedropper) {
        m_eyedropperHovering = false;
        if (m_eyedropperOverlay)
            m_eyedropperOverlay->setVisible(false);
    }
    // Purely an interaction/cursor change: no toolChanged, no toolbar/options/
    // history update, no persistent tool state touched. Pass the settled modifier
    // state so a modifier-sensitive cursor flips on the transition, not on a move.
    updateToolCursor(mods);
    updateSelectRadiusOverlay();
    update();
}

void CanvasView::setTool(Tool t)
{
    // Picking a real tool clears any armed contextual override.
    m_temporaryOverrideTool.reset();

    const Tool prevTool = m_currentTool;

    // A group keeps whatever tool the user picks — paint/fill/gradient tools
    // safely no-op on a group (their active-layer guards return early); Move
    // transforms the group as a unit. No auto-switch to Move.

    // Leaving the Skew tool cancels any in-progress distort session (no auto-
    // commit): the layer is restored to its pre-session state. Commit is explicit
    // (Enter / double-click).
    if (m_distortActive && t != Tool::Skew) {
        cancelDistort();
    }

    if (m_freeTransformActive && t != Tool::Move) {
        commitFreeTransform();
    }

    if (m_textToolState == TextToolState::Editing && t != Tool::Text) {
        commitTextEdit();
    }
    if (t != Tool::Text)
        m_contextualTextEdit = false;

    if (m_penActive && t != Tool::Pen)
        finishPenPath();
    if ((m_pathNodeDragging || m_pathHandleDragging) && t != Tool::Node)
        cancelNodeInteraction();

    if (m_moving) {
        m_transformState.mode = InteractionMode::Idle;
        m_moving = false;
        m_boxSelecting = false;
        m_snapMoveStartDocumentBoundsValid = false;
        m_snapMoveIndices.clear();
        m_snapMoveStartTransforms.clear();
        clearSnapBoundsCache();
        clearSnapFeedback();
    }
    m_boxSelecting = false;
    // Cancel pending crop when switching away — commit only on explicit user action
    if (m_currentTool == Tool::Crop && m_cropActive && t != Tool::Crop) {
        cancelCrop();
    }

    m_eyedropperHovering = false;
    if (m_eyedropperOverlay)
        m_eyedropperOverlay->setVisible(false);

    // Switching the main tool cancels a pending Hue/Saturation eyedropper so the
    // editor can drop its armed state (no new adjustment applied).
    if (m_hueSatPickMode != 0) {
        setHueSatPickMode(0);
        emit hueSatPickCancelled();
    }

    // Same for a colour dialog's eyedropper: picking a tool is the user asking
    // for the canvas back, so the dialog un-presses its button and keeps the
    // colour it has.
    if (m_colorPickArmed) {
        setColorPickArmed(false);
        emit colorPickCancelled();
    }

    m_currentTool = t;
    updateSelectRadiusOverlay();

    // Switching tools must NOT leave mask editing on its own. Only tools that
    // edit layer pixels/geometry are incompatible with the active mask and force
    // the target back to pixels; navigation/selection tools keep the mask.
    // Fill and Gradient are mask-aware (they route to the active mask), so they
    // keep the mask target.
    const bool maskIncompatibleTool =
        t == Tool::Text || t == Tool::Shape || t == Tool::Crop
        || t == Tool::Skew
        || t == Tool::Pen || t == Tool::Node;
    if (m_editingMask && maskIncompatibleTool)
        setEditingMask(false);

    if (m_shapeDragging && t != Tool::Shape) {
        cancelShapeDrag();
    }

    if (m_gradientDragging && t != Tool::Gradient) {
        cancelGradientDrag();
    }

    if (m_polyLassoDrawing) {
        cancelPolyLasso();
    }

    if (t != Tool::Text) {
        m_textToolState = TextToolState::Idle;
    }
    if (t == Tool::Crop) {
        resetCrop();
    }
    updateToolCursor();

    // Skew is "distort edit mode": entering it immediately begins a session on
    // the active layer so the handles appear without an extra canvas click. The
    // mode persists while Skew stays active (across layer switches) but resets to
    // Distort whenever the tool is (re-)entered from another tool.
    if (t == Tool::Skew) {
        if (prevTool != Tool::Skew)
            m_distortMode = TransformMode::Distort;
        beginDistort(m_distortMode);
    }

    // A measurement is a QUESTION about the document, not an object in it
    // (transform/MeasureProbe.hpp), so it does not survive the tool that
    // asked it — leaving Measure drops the probe instead of stranding a line
    // over the canvas that nothing can select or delete.
    if (t != Tool::Measure)
        clearMeasurement();

    // Same rule as the measurement above, and for a sharper reason: the
    // marker says "the head was sent here", which is only worth anything
    // while the tool that sent it is the one reading the canvas.
    if (t != Tool::GoToPosition)
        clearGoToPositionTarget();

    if (t == Tool::Pen || t == Tool::Node)
        updatePathOverlay();
    else if (m_pathOverlay)
        m_pathOverlay->finish();
    updatePathContext();

    updateSelectionAnimation();
    emit toolChanged(static_cast<int>(t));
    update();
}

void CanvasView::setShowToolpaths(bool show)
{
    if (m_showToolpaths == show) return;
    m_showToolpaths = show;
    update();
}

void CanvasView::setWorkArea(const MachineWorkAreaOverlay& workArea)
{
    m_workArea = workArea;
    update();
}

void CanvasView::setEditingMask(bool editing)
{
    if (m_settingEditingMask) return;
    m_settingEditingMask = true;

    m_editingMask = editing;
    if (!editing)
        m_grayscaleMaskView = false;
    if (m_controller)
        m_controller->setEditingMask(editing);

    // When entering mask edit mode, make raster masks cover the current layer
    // pixel bounds. Shape masks are transformed with the vector layer, so entering
    // edit mode must not destructively resample them to the current raster cache.
    if (editing && m_doc && m_gpuViewport && m_controller) {
        auto* node = m_doc->activeNode();
        auto* layer = m_doc->activeLayer();
        if (layer && !layer->maskImage.isNull()) {
            const QSize oldMaskSize = layer->maskImage.size();
            QSize targetSize = oldMaskSize;
            QPoint newOrigin = layer->maskOrigin;
            if (layer->isShapeLayer()) {
                // keep targetSize as oldMaskSize
            } else if (layer->rasterStorage.isEnabled()) {
                const QRect targetBounds = layer->maskTargetBounds();
                targetSize = targetBounds.size();
                newOrigin  = targetBounds.topLeft();
            } else {
                targetSize = layer->cpuImage.size();
                // Flat layers: coordinate system always anchored at (0,0).
                newOrigin = QPoint(0, 0);
            }

            if ((targetSize != oldMaskSize || newOrigin != layer->maskOrigin) && !targetSize.isEmpty()) {
                // Sync GPU→CPU first so any painted-but-not-synced strokes are included.
                makeCurrent();
                if (m_controller)
                    m_controller->syncLayerMaskFromGpu(layer);
                // Offset of old mask content in new mask pixel space.
                const int offX = layer->maskOrigin.x() - newOrigin.x();
                const int offY = layer->maskOrigin.y() - newOrigin.y();
                QImage newMask(targetSize, QImage::Format_Grayscale8);
                newMask.fill(255);
                QPainter mp(&newMask);
                mp.drawImage(offX, offY, layer->maskImage);
                mp.end();
                layer->maskImage = newMask;
                layer->maskOrigin = newOrigin;
                m_controller->syncLayerMaskToGpu(layer);
                m_gpuViewport->setupMaskFBO(layer);
                doneCurrent();
            }
        }
    }

    m_settingEditingMask = false;
    updateToolCursor();
    update();
}

void CanvasView::setGradientDefinition(const GradientDefinition& definition)
{
    m_gradientDefinition = definition;
    m_gradientDefinition.normalize();
    if (m_gradientDragging && m_gradientOverlay)
        m_gradientOverlay->setLine(m_gradientStartScreen, m_gradientCurrentScreen,
                                   m_gradientDefinition.kind);
}

bool CanvasView::canPaintActiveRasterLayer() const
{
    if (!m_doc)
        return false;
    auto* node = m_doc->activeNode();
    auto* layer = m_doc->activeLayer();
    if (!node || !layer || node->type != LayerTreeNode::Type::Layer)
        return false;
    if (!node->visible)
        return false;
    if (!node->canEditPixels())
        return false;
    return true;
}

bool CanvasView::ensurePaintTargetLayer(const QString& undoName)
{
    if (!m_doc || !m_controller)
        return false;
    // No open document / closed canvas: nothing to paint on and nothing to create.
    // An empty size with no layers yet (brand new document) is fine: newLayer()
    // below picks a fallback size and stamps it onto the document.
    if (m_doc->size.isEmpty() && m_doc->flatCount() > 0)
        return false;

    // A mode currently owns the canvas → the action must not run (and we must not
    // silently spawn a layer behind a transform/crop/text-edit/distort session).
    if (m_cropActive)
        return false;
    if (m_textToolState == TextToolState::Editing)
        return false;
    if (m_transformState.mode != InteractionMode::Idle)
        return false;
    if (m_freeTransformActive || m_distortActive)
        return false;

    // A layer (pixel/text/shape) or adjustment is already selected: don't
    // auto-create. The tool's own gate (checkDestructiveOp / lock checks /
    // rasterization rules) decides whether the action proceeds or is blocked —
    // the gesture either way.
    if (m_doc->activeLayer())
        return true;

    // Nothing editable is selected (empty document, deselected, or a group is
    // active): create a fresh transparent, document-sized pixel layer above the
    // active node (or at the top), select it, and fold its creation into the same
    // undo step as the paint action that follows.
    m_controller->history().beginMacro(undoName);
    m_controller->newLayer();   // transparent, doc-sized, selected; pushes AddLayer
    return true;
}

void CanvasView::setQuickSelectSize(float diameterPx)
{
    const float clamped = std::clamp(diameterPx, 1.0f, 1000.0f);
    if (qFuzzyCompare(m_quickSelectSize, clamped))
        return;
    m_quickSelectSize = clamped;
    // The cursor circle is the size of the dab, so it follows immediately
    // instead of waiting for the next pointer move.
    updateSelectRadiusOverlay();
}

void CanvasView::updateSelectRadiusOverlay()
{
    if (!m_selectRadiusOverlay)
        return;
    // The EFFECTIVE tool, so the circle steps aside the moment a contextual
    // override (Alt -> Eyedropper) is armed.
    const bool quickSelect = effectiveTool() == Tool::Select
                          && m_selectType == SelectType::QuickSelect;
    if (!quickSelect || !m_doc) {
        m_selectRadiusOverlay->clear();
        return;
    }
    // underMouse() tracks the OS mouse cursor. A pen hovering above the tablet
    // may not drive that cursor (proximity events carry no synthetic mouse), so
    // the circle also stays alive while the tablet is the active device.
    if (!m_quickSelecting && !underMouse() && !m_inputState.isTabletActive()) {
        m_selectRadiusOverlay->clear();
        return;
    }
    // The dab's radius is size*0.5 in document pixels (size is a DIAMETER; see
    // doQuickSelectDab), so its on-screen radius is size*zoom*0.5 — the cursor
    // is the size of what the dab will touch.
    m_selectRadiusOverlay->setRadius(
        m_lastScreenPos,
        std::max<qreal>(3.0, m_quickSelectSize * m_doc->zoom * 0.5));
}

void CanvasView::markSelectMaskDirty(const QRect& region)
{
    if (m_gpuViewport) m_gpuViewport->markSelectNeedsUpload(region);
    updateSelectionAnimation();
    update();
}

void CanvasView::setGrayscaleMaskView(bool enabled)
{
    m_grayscaleMaskView = enabled;
    update();
}

void CanvasView::resetCrop()
{
    m_cropRect = QRectF(-1.0f, -1.0f, 2.0f, 2.0f);
    m_cropActive = true;
    m_cropDragging = false;
    m_cropRotateAngle = 0.0f;
}

void CanvasView::commitCropAction()
{
    if (!m_cropActive || !m_cropRect.isValid()) return;
    if (!m_controller) return;
    if (m_cropDragging) {
        // Finish any pending drag first
        m_cropDragging = false;
    }

    // Convert NDC crop rect to document-pixel space
    double docW = static_cast<double>(m_doc->size.width());
    double docH = static_cast<double>(m_doc->size.height());

    double ndcLeft = std::min(m_cropRect.left(), m_cropRect.right());
    double ndcRight = std::max(m_cropRect.left(), m_cropRect.right());
    double ndcTop = std::max(m_cropRect.top(), m_cropRect.bottom());
    double ndcBottom = std::min(m_cropRect.top(), m_cropRect.bottom());

    // Canvas NDC: x -1..1 maps left→right, y +1..-1 maps top→bottom.
    int cropX = static_cast<int>(std::round((ndcLeft + 1.0) * 0.5 * docW));
    int cropY = static_cast<int>(std::round((1.0 - ndcTop) * 0.5 * docH));
    int cropW = static_cast<int>(std::round((ndcRight - ndcLeft) * 0.5 * docW));
    int cropH = static_cast<int>(std::round((ndcTop - ndcBottom) * 0.5 * docH));

    // Clamp to valid document bounds
    cropX = std::clamp(cropX, 0, static_cast<int>(docW) - 1);
    cropY = std::clamp(cropY, 0, static_cast<int>(docH) - 1);
    cropW = std::clamp(cropW, 1, static_cast<int>(docW) - cropX);
    cropH = std::clamp(cropH, 1, static_cast<int>(docH) - cropY);

    m_controller->cropDocument(QRect(cropX, cropY, cropW, cropH));

    // Exit crop mode
    m_cropActive = false;
    setTool(Tool::Move);
}

void CanvasView::cancelCrop()
{
    m_cropActive = false;
    m_cropDragging = false;
    m_cropRotating = false;
    update();
}

CanvasView::CropHandleId CanvasView::cropHandleAtScreen(QPointF screenPos) const
{
    if (!m_cropActive) return CropHandleId::None;

    float l = std::min(static_cast<float>(m_cropRect.left()), static_cast<float>(m_cropRect.right()));
    float r = std::max(static_cast<float>(m_cropRect.left()), static_cast<float>(m_cropRect.right()));
    float t = std::max(static_cast<float>(m_cropRect.top()), static_cast<float>(m_cropRect.bottom()));
    float b = std::min(static_cast<float>(m_cropRect.top()), static_cast<float>(m_cropRect.bottom()));

    auto toScreen = [&](float x, float y) {
        float sxNdc = static_cast<float>(m_doc->panOffset.x())
                    + m_doc->zoom * static_cast<float>(m_canvasHalfExtents.x()) * x;
        float syNdc = static_cast<float>(m_doc->panOffset.y())
                    + m_doc->zoom * static_cast<float>(m_canvasHalfExtents.y()) * y;
        return QPointF((sxNdc + 1.0f) * 0.5f * width(),
                       (1.0f - syNdc) * 0.5f * height());
    };

    constexpr float hitHalfPx = 18.0f;
    auto hitBox = [&](float x, float y) {
        QPointF p = toScreen(x, y);
        return std::abs(static_cast<float>(screenPos.x() - p.x())) <= hitHalfPx &&
               std::abs(static_cast<float>(screenPos.y() - p.y())) <= hitHalfPx;
    };

    // Check corner handles first (priority over edges)
    if (hitBox(l, t))
        return CropHandleId::TopLeft;
    if (hitBox(r, t))
        return CropHandleId::TopRight;
    if (hitBox(r, b))
        return CropHandleId::BottomRight;
    if (hitBox(l, b))
        return CropHandleId::BottomLeft;

    // Edge midpoints
    float mx = (l + r) * 0.5f;
    float my = (t + b) * 0.5f;
    if (hitBox(mx, t))
        return CropHandleId::Top;
    if (hitBox(r, my))
        return CropHandleId::Right;
    if (hitBox(mx, b))
        return CropHandleId::Bottom;
    if (hitBox(l, my))
        return CropHandleId::Left;

    // Inside the rect
    QPointF ndc = screenToCanvasNdc(screenPos);
    if (ndc.x() >= l && ndc.x() <= r && ndc.y() <= t && ndc.y() >= b)
        return CropHandleId::Inside;

    return CropHandleId::None;
}

QCursor CanvasView::cropCursorForHandle(CropHandleId handle) const
{
    switch (handle) {
    case CropHandleId::TopLeft:
    case CropHandleId::BottomRight:
        return Qt::SizeFDiagCursor;
    case CropHandleId::TopRight:
    case CropHandleId::BottomLeft:
        return Qt::SizeBDiagCursor;
    case CropHandleId::Top:
    case CropHandleId::Bottom:
        return Qt::SizeVerCursor;
    case CropHandleId::Left:
    case CropHandleId::Right:
        return Qt::SizeHorCursor;
    case CropHandleId::Inside:
        return cursorutils::moveCursor();
    default:
        return Qt::ArrowCursor;
    }
}

void CanvasView::setCropAspectRatio(const QSizeF& ratio)
{
    m_cropLockedRatio = ratio;
    update();
}

void CanvasView::setCropGuideType(int type)
{
    m_cropGuideType = static_cast<CropGuideType>(type);
    update();
}

void CanvasView::setCropOverlayOpacity(float opacity)
{
    m_cropOverlayOpacity = opacity;
    update();
}

void CanvasView::setCropStraightenAngle(float angle)
{
    m_cropRotateAngle = angle;
    update();
}

void CanvasView::setCropCustomSize(int w, int h)
{
    if (!m_doc || m_doc->size.isEmpty()) return;
    m_cropLockedRatio = QSizeF(w, h);
    double docW = static_cast<double>(m_doc->size.width());
    double docH = static_cast<double>(m_doc->size.height());

    // Keep center fixed while updating size
    float cx = static_cast<float>(m_cropRect.center().x());
    float cy = static_cast<float>(m_cropRect.center().y());

    // Convert pixel W,H to canvas NDC width,height
    float ndcW = static_cast<float>(w) / static_cast<float>(docW) * 2.0f;
    float ndcH = static_cast<float>(h) / static_cast<float>(docH) * 2.0f;

    m_cropRect = QRectF(cx - ndcW * 0.5f, cy - ndcH * 0.5f, ndcW, ndcH);
    update();
}

void CanvasView::setViewportCursor(const QCursor& cursor)
{
    setCursor(cursor);
    if (m_tabletViewportCursorOverride)
        syncTabletViewportCursor();
}

void CanvasView::syncTabletViewportCursor()
{
    // The pen pointer does not honour the widget's setCursor() the way the mouse
    // does, so EVERY tool needs the application-wide override to actually display
    // its cursor under the tablet (Quick Selection's BlankCursor included). The override
    // leaking onto the UI off-canvas is not handled here — the qApp event filter
    // releases it the moment the pen leaves this widget (see eventFilter).
    const QCursor cursorForTablet = cursor();
    if (m_tabletViewportCursorOverride) {
        if (QApplication::overrideCursor())
            QApplication::changeOverrideCursor(cursorForTablet);
        else
            QApplication::setOverrideCursor(cursorForTablet);
        return;
    }
    if (QApplication::overrideCursor())
        return;
    QApplication::setOverrideCursor(cursorForTablet);
    m_tabletViewportCursorOverride = true;
}

void CanvasView::releaseTabletViewportCursor()
{
    if (!m_tabletViewportCursorOverride)
        return;
    if (QApplication::overrideCursor())
        QApplication::restoreOverrideCursor();
    m_tabletViewportCursorOverride = false;
}

void CanvasView::updateToolCursor()
{
    updateToolCursor(QApplication::keyboardModifiers());
}

void CanvasView::updateToolCursor(Qt::KeyboardModifiers mods)
{
    if (m_panning) return;
    if (m_transformState.mode != InteractionMode::Idle) return;
    if (m_textToolState == TextToolState::Editing) {
        setViewportCursor(QCursor(Qt::IBeamCursor));
        return;
    }
    // Cursor follows the effective tool so a contextual override (e.g. Alt over a
    // paint tool → Eyedropper) shows the override's cursor immediately.
    const Tool tool = effectiveTool();
    if (tool == Tool::Select) {
        setViewportCursor(m_selectCursors[static_cast<int>(m_selectType)]);
        return;
    }
    if (tool == Tool::Crop) {
        setViewportCursor(m_cursors[static_cast<int>(Tool::Crop)]);
        return;
    }
    if (tool == Tool::Eyedropper) {
        setViewportCursor(m_cursors[static_cast<int>(Tool::Eyedropper)]);
        return;
    }
    setViewportCursor(m_cursors[static_cast<int>(tool)]);
}

bool CanvasView::beginTextLayerEdit(int flatIndex, int charIndex, bool selectWord)
{
    auto* node = m_doc ? m_doc->nodeAt(flatIndex) : nullptr;
    if (!node || !node->layer || !node->layer->textData || !m_controller)
        return false;

    if (!node->canEditContent()) {
        m_controller->setActiveNode(flatIndex);
        emit m_controller->operationBlocked(
            tr("The content of this text layer is locked."));
        update();
        return false;
    }

    if (m_textToolState == TextToolState::Editing && m_textLayerIndex != flatIndex)
        commitTextEdit();
    if (m_currentTool != Tool::Text)
        setTool(Tool::Text);

    m_textLayerIndex = flatIndex;
    m_textBeforeSnapshot = *node->layer->textData;
    m_textBeforeTransform = node->transform;
    m_controller->setActiveNode(flatIndex);
    m_textToolState = TextToolState::Editing;
    m_contextualTextEdit = true;
    m_textEditor.beginEdit(node->layer->textData.get());

    if (charIndex >= 0) {
        m_textEditor.setCursorPos(charIndex);
        if (selectWord) {
            TextLayoutEngine engine;
            engine.setData(node->layer->textData.get());
            const int wordStart = engine.wordStart(charIndex);
            const int wordEnd = engine.wordEnd(charIndex);
            m_textEditor.setSelection(wordStart, wordEnd);
            m_textEditor.setCursorPos(wordEnd);
        }
    }

    rerenderTextLayer();
    updateToolCursor();
    return true;
}

void CanvasView::finishContextualTextEdit()
{
    if (!m_contextualTextEdit)
        return;
    m_contextualTextEdit = false;
    if (m_textToolState == TextToolState::Editing)
        commitTextEdit();
    if (m_currentTool == Tool::Text)
        setTool(Tool::Move);
}

void CanvasView::commitTextEdit()
{
    if (m_textToolState != TextToolState::Editing || !m_textEditor.isEditing()) return;
    m_textEditor.endEdit();
    m_textToolState = TextToolState::Idle;

    if (m_controller && m_textLayerIndex >= 0) {
        TextLayerData before = m_textBeforeSnapshot;
        auto* node = m_doc ? m_doc->nodeAt(m_textLayerIndex) : nullptr;
        if (node && node->layer && node->layer->textData) {
            TextLayerData after = *node->layer->textData;
            auto& td = *node->layer->textData;
            td.dirty = true;

            TextRenderer renderer;
            renderer.render(td, node->layer->cpuImage);
            fitTextLayerTransformToImage(node);

            makeCurrent();
            m_controller->syncLayerToGpu(node->layer.get());
            doneCurrent();

            m_controller->commitTextEdit(m_textLayerIndex, before, m_textBeforeTransform);
        }
    }
    m_textLayerIndex = -1;
    m_textBeforeSnapshot = {};
    m_textBeforeTransform = QTransform();
    updateToolCursor();
    update();
}

TextLayerData* CanvasView::activeTextData()
{
    if (m_textEditor.isEditing() && m_textEditor.data())
        return m_textEditor.data();
    if (!m_doc || m_doc->activeFlatIndex < 0) return nullptr;
    auto* node = m_doc->activeNode();
    if (node && node->layer && node->layer->textData) {
        m_textLayerIndex = m_doc->activeFlatIndex;
        return node->layer->textData.get();
    }
    return nullptr;
}

// Whether the active layer's editable content (text spans/paragraphs, shape
// geometry/paint) may change — false when Lock Image Pixels / Lock All is set.
bool CanvasView::activeContentEditable() const
{
    auto* node = m_doc ? m_doc->activeNode() : nullptr;
    return node && node->canEditContent();
}

bool CanvasView::currentTextContext(TextSpan& outChar, ParagraphStyle& outPara)
{
    TextLayerData* td = activeTextData();
    if (!td) return false;

    if (m_textEditor.isEditing() && m_textEditor.data() == td) {
        outChar = m_textEditor.currentStyle();
        const int pos = m_textEditor.hasSelection()
            ? m_textEditor.selLow() : m_textEditor.cursorPos();
        outPara = paragraphStyleAt(*td, paragraphIndexForChar(td->text, pos));
        return true;
    }

    // Not editing: report the last run / first paragraph as a representative.
    if (!td->spans.empty()) outChar = td->spans.back();
    else { outChar = TextSpan{}; outChar.color = Qt::black; }
    outPara = paragraphStyleAt(*td, 0);
    return true;
}

void CanvasView::applyTextCharStyle(const std::function<void(TextSpan&)>& fn)
{
    TextLayerData* td = activeTextData();
    if (!td) return;
    if (!activeContentEditable()) {
        if (m_controller)
            emit m_controller->operationBlocked(
                tr("The content of this text layer is locked."));
        return;
    }

    // Editing: route through the editor so the change lands on the selection
    // (splitting runs) or — with no selection — the pending insertion style.
    if (m_textEditor.isEditing() && m_textEditor.data() == td) {
        m_textEditor.modifyCharStyle(fn);   // emits textChanged → rerenderTextLayer
        return;
    }

    // Not editing (layer merely selected): apply to the whole layer + undo step.
    int idx = (m_doc && m_doc->activeFlatIndex >= 0) ? m_doc->activeFlatIndex : m_textLayerIndex;
    auto* node = (m_doc && idx >= 0) ? m_doc->nodeAt(idx) : nullptr;
    const bool canCommit = node && node->layer
        && node->layer->textData.get() == td && m_controller;

    TextLayerData before = *td;
    QTransform beforeTransform = node ? node->transform : QTransform();

    if (td->spans.empty())
        td->spans.push_back({0, static_cast<int>(td->text.size())});
    for (auto& span : td->spans)
        fn(span);
    td->dirty = true;
    rerenderTextLayer();

    // A colour dialog's live preview is a single gesture: endTextColorPreview()
    // pushes the one undo step it deserves, so the per-change commit that every
    // other style change makes is suppressed while a preview is running.
    if (canCommit && !m_textColorPreview)
        m_controller->commitTextEdit(idx, before, beforeTransform);
}

void CanvasView::applyTextParagraphStyle(const std::function<void(ParagraphStyle&)>& fn)
{
    TextLayerData* td = activeTextData();
    if (!td) return;
    if (!activeContentEditable()) {
        if (m_controller)
            emit m_controller->operationBlocked(
                tr("The content of this text layer is locked."));
        return;
    }
    normalizeParagraphs(*td);

    if (m_textEditor.isEditing() && m_textEditor.data() == td) {
        m_textEditor.applyToParagraphs(fn);   // emits textChanged → rerenderTextLayer
        return;
    }

    int idx = (m_doc && m_doc->activeFlatIndex >= 0) ? m_doc->activeFlatIndex : m_textLayerIndex;
    auto* node = (m_doc && idx >= 0) ? m_doc->nodeAt(idx) : nullptr;
    const bool canCommit = node && node->layer
        && node->layer->textData.get() == td && m_controller;

    TextLayerData before = *td;
    QTransform beforeTransform = node ? node->transform : QTransform();

    for (auto& ps : td->paragraphs)
        fn(ps);
    td->dirty = true;
    rerenderTextLayer();

    if (canCommit)
        m_controller->commitTextEdit(idx, before, beforeTransform);
}

void CanvasView::setTextFont(const QFont& font)
{
    const QString family = font.family();
    applyTextCharStyle([family](TextSpan& s) { s.fontFamily = family; });
}

void CanvasView::setTextSize(int size)
{
    const float v = static_cast<float>(size);
    applyTextCharStyle([v](TextSpan& s) { s.fontSize = v; });
}

void CanvasView::setTextBold(bool bold)
{
    applyTextCharStyle([bold](TextSpan& s) { s.bold = bold; });
}

void CanvasView::setTextItalic(bool italic)
{
    applyTextCharStyle([italic](TextSpan& s) { s.italic = italic; });
}

void CanvasView::setTextUnderline(bool underline)
{
    applyTextCharStyle([underline](TextSpan& s) { s.underline = underline; });
}

void CanvasView::setTextStrikethrough(bool strikethrough)
{
    applyTextCharStyle([strikethrough](TextSpan& s) { s.strikethrough = strikethrough; });
}

void CanvasView::setTextColor(const QColor& color)
{
    applyTextCharStyle([color](TextSpan& s) { s.color = color; });
}

// ── Live text colour preview ────────────────────────────────────────────────
// A colour dialog produces dozens of intermediate colours but deserves exactly
// one undo step. The session snapshots the text layer on the first preview,
// suppresses the per-change commit in applyTextCharStyle, and on close either
// pushes that single step or puts the snapshot back.

void CanvasView::previewTextColor(const QColor& color)
{
    TextLayerData* td = activeTextData();
    if (!td || !activeContentEditable())
        return;   // nothing (or nothing editable) to preview — stay silent

    if (!m_textColorPreview) {
        TextSpan ch;
        ParagraphStyle para;
        m_textColorPreviewColor = currentTextContext(ch, para)
            ? ch.color : QColor(Qt::black);
        m_textColorPreviewIndex = (m_doc && m_doc->activeFlatIndex >= 0)
            ? m_doc->activeFlatIndex : m_textLayerIndex;
        auto* node = (m_doc && m_textColorPreviewIndex >= 0)
            ? m_doc->nodeAt(m_textColorPreviewIndex) : nullptr;
        m_textColorPreviewTransform = node ? node->transform : QTransform();
        m_textColorPreviewBefore = *td;
        m_textColorPreviewData = td;
        m_textColorPreview = true;
    } else if (m_textColorPreviewData != td) {
        // The user selected a different layer while the dialog was open: stop
        // previewing rather than recolour text the dialog was never opened on.
        return;
    }

    setTextColor(color);
}

void CanvasView::endTextColorPreview(bool keep)
{
    if (!m_textColorPreview)
        return;

    auto* node = (m_doc && m_textColorPreviewIndex >= 0)
        ? m_doc->nodeAt(m_textColorPreviewIndex) : nullptr;
    TextLayerData* td = (node && node->layer) ? node->layer->textData.get() : nullptr;
    const bool sameLayer = (td && td == m_textColorPreviewData);

    if (!keep && sameLayer) {
        // Put the original colour back through the normal channel first: that is
        // the only way to clear it from the editor's pending insertion style,
        // which the snapshot assignment below cannot reach. Then restore the
        // snapshot so the runs are exactly what they were before the dialog.
        setTextColor(m_textColorPreviewColor);
        *td = m_textColorPreviewBefore;
        td->dirty = true;
        rerenderTextLayer();
    }

    const bool editing = m_textEditor.isEditing() && m_textEditor.data() == td;
    m_textColorPreview = false;
    m_textColorPreviewData = nullptr;

    // While the text editor is live its own commit (snapshotted at beginEdit)
    // already carries the colour, exactly as typing-time styling does — pushing
    // a step here would overlap it. Not editing: this is the dialog's one step.
    if (keep && sameLayer && !editing && m_controller)
        m_controller->commitTextEdit(m_textColorPreviewIndex,
                                     m_textColorPreviewBefore,
                                     m_textColorPreviewTransform);
}

void CanvasView::setTextAlign(int align)
{
    const TextAlign a = static_cast<TextAlign>(align);
    if (TextLayerData* td = activeTextData())
        td->align = a;   // seed alignment for newly created paragraphs
    applyTextParagraphStyle([a](ParagraphStyle& ps) { ps.alignment = a; });
}

void CanvasView::setTextTracking(double tracking)
{
    const float v = static_cast<float>(tracking);
    applyTextCharStyle([v](TextSpan& s) { s.letterSpacing = v; });
}

void CanvasView::setTextLeading(double leading)
{
    const float v = static_cast<float>(leading);
    if (TextLayerData* td = activeTextData())
        td->lineSpacing = v;   // seed leading for newly created paragraphs
    applyTextParagraphStyle([v](ParagraphStyle& ps) { ps.lineHeight = v; });
}

static QPointF localNdcToPixel(QPointF ndc, const Layer* layer)
{
    if (!layer || layer->cpuImage.isNull())
        return ndc;
    float px = (static_cast<float>(ndc.x()) + 1.0f) * 0.5f * layer->cpuImage.width();
    float py = (1.0f - static_cast<float>(ndc.y())) * 0.5f * layer->cpuImage.height();
    return {px, py};
}

int CanvasView::textLayerCharAt(LayerTreeNode* node, QPointF screenPos)
{
    if (!node || !node->layer || !node->layer->textData) return 0;
    QPointF canvasPos = screenToCanvasNdc(screenPos);
    QTransform inv = node->accumulatedTransform().inverted();
    QPointF localNdc = inv.map(canvasPos);
    QPointF pixelPos = localNdcToPixel(localNdc, node->layer.get());

    TextLayoutEngine engine;
    engine.setData(node->layer->textData.get());
    return engine.hitTest(pixelPos, true);
}

void CanvasView::rerenderTextLayer()
{
    if (!m_controller) return;
    int idx = m_textLayerIndex;
    if (idx < 0 && m_doc)
        idx = m_doc->activeFlatIndex;
    if (idx < 0) return;
    auto* node = m_doc ? m_doc->nodeAt(idx) : nullptr;
    if (!node || !node->layer || !node->layer->textData) return;

    TextRenderer renderer;
    renderer.setEditing(true);
    renderer.setCursorPos(m_textEditor.cursorPos());
    if (m_textEditor.hasSelection()) {
        renderer.setSelection(m_textEditor.selStart(), m_textEditor.selEnd());
    }
    renderer.setCaretVisible(m_textEditor.caretVisible());
    renderer.render(*node->layer->textData, node->layer->cpuImage);
    fitTextLayerTransformToImage(node);

    node->layer->textureOutdated = true;
    node->invalidateEffects();
    // Bump compositionGeneration so the projection cache rebuilds both during
    // live typing (liveEdit=true uses LayerCompositor) and after commit
    // (liveEdit drops to false and the projection must reflect the new text).
    if (m_doc) ++m_doc->compositionGeneration;
    makeCurrent();
    syncLayersToGpu();
    doneCurrent();

    update();
    // Let the options bar follow the caret/selection style during editing.
    emit textStyleContextChanged();
}

void CanvasView::fitTextLayerTransformToImage(LayerTreeNode* node)
{
    if (!m_doc || !node || !node->layer || node->layer->cpuImage.isNull())
        return;

    // Work in WORLD (accumulated) space so this also works for nested text (inside
    // a group), then strip the parent chain to store the result as the node's LOCAL
    // transform. We rescale only the magnitude of the layer's basis vectors to map
    // the freshly rendered cpuImage 1:1 to document pixels, keeping their direction
    // intact so any ROTATION/SHEAR survives (a text layer must not snap back to
    // axis-aligned when re-rendered after a rotate). The basis lengths are
    // measured in VISUAL (document-pixel) space — NDC lengths are anisotropic
    // for non-square documents, so fitting them stretched rotated text by the
    // aspect ratio. The local top-left corner (layer NDC -1,+1) stays anchored
    // in world space, matching the old behaviour for the non-rotated case.
    const QTransform oldAccum = node->accumulatedTransform();

    // 2x2 linear part: x-basis = (m11,m12), y-basis = (m21,m22); center = (m31,m32).
    const double xbx = oldAccum.m11(), xby = oldAccum.m12();
    const double ybx = oldAccum.m21(), yby = oldAccum.m22();
    const double cx  = oldAccum.m31(), cy  = oldAccum.m32();

    const double docW = static_cast<double>(std::max(1, m_doc->size.width()));
    const double docH = static_cast<double>(std::max(1, m_doc->size.height()));

    // Visual length each basis currently spans (document pixels), and the
    // target = the rendered image's own pixel extent. For an upright layer
    // this reduces exactly to the old NDC math.
    const double oldLenX = std::hypot(xbx * docW, xby * docH);
    const double oldLenY = std::hypot(ybx * docW, yby * docH);
    if (oldLenX < 1e-9 || oldLenY < 1e-9)
        return;

    // Rescale each basis vector so its VISUAL length matches the image,
    // keeping its direction.
    const double sx = static_cast<double>(node->layer->cpuImage.width()) / oldLenX;
    const double sy = static_cast<double>(node->layer->cpuImage.height()) / oldLenY;
    const double nXbx = xbx * sx, nXby = xby * sx;
    const double nYbx = ybx * sy, nYby = yby * sy;

    // World position of the local top-left corner (-1,+1) — keep it fixed, then
    // solve for the new center: center = anchor + xbasis - ybasis.
    const double anchorX = -xbx + ybx + cx;
    const double anchorY = -xby + yby + cy;
    const double nCx = anchorX + nXbx - nYbx;
    const double nCy = anchorY + nXby - nYby;

    QTransform naturalWorld;
    naturalWorld.setMatrix(
        nXbx, nXby, 0.0,
        nYbx, nYby, 0.0,
        nCx,  nCy,  1.0);

    QTransform parentAccum;
    for (auto* p = node->parent; p; p = p->parent)
        parentAccum = parentAccum * p->transform;
    node->transform = naturalWorld * parentAccum.inverted();
}

void CanvasView::resizeParagraphTextBoxToTransform(LayerTreeNode* node, bool editing)
{
    if (!m_doc || !node || !node->layer || !node->layer->textData)
        return;
    auto& td = *node->layer->textData;
    if (td.flowMode != TextFlowMode::Paragraph)
        return;

    // Use the basis-vector lengths (not raw m11/m22) so a rotated/sheared text box
    // keeps the size the user dragged instead of the foreshortened axis projection.
    // Lengths are measured in VISUAL (document-pixel) space — NDC lengths are
    // anisotropic for non-square documents and would resize the box of a
    // rotated paragraph by the aspect ratio.
    const QTransform xf = node->transform;
    const double docW = static_cast<double>(std::max(1, m_doc->size.width()));
    const double docH = static_cast<double>(std::max(1, m_doc->size.height()));
    const float imageW = static_cast<float>(
        std::hypot(xf.m11() * docW, xf.m12() * docH));
    const float imageH = static_cast<float>(
        std::hypot(xf.m21() * docW, xf.m22() * docH));
    td.box.width = std::max(16.0f, imageW - 12.0f);
    td.box.height = std::max(16.0f, imageH - 12.0f);
    td.dirty = true;

    TextRenderer renderer;
    renderer.setEditing(editing);
    if (editing) {
        renderer.setCursorPos(m_textEditor.cursorPos());
        if (m_textEditor.hasSelection())
            renderer.setSelection(m_textEditor.selStart(), m_textEditor.selEnd());
        renderer.setCaretVisible(m_textEditor.caretVisible());
    }
    renderer.render(td, node->layer->cpuImage);
    fitTextLayerTransformToImage(node);

    node->layer->textureOutdated = true;
    node->invalidateEffects();
    // Bump the composition generation so the cached CPU projection rebuilds with
    // the freshly re-rendered raster + fitted transform. Without this, when the
    // resize gesture ends (liveEdit drops to false) ProjectionCache::update sees
    // an unchanged generation, keeps its stale texture, and the rendered text
    // lands at the pre-resize position while the transform outline is already
    // correct — only a later move (which bumps the generation) fixes it. Mirrors
    // rerenderTextLayer() and bakeTextLayerResolution() (the Point-text sibling).
    if (m_doc) ++m_doc->compositionGeneration;
    makeCurrent();
    syncLayersToGpu();
    doneCurrent();
}

void CanvasView::initializeGL()
{
    m_gpuViewport = new GPUViewport();
    m_gpuViewport->initialize();
    // Repaint when an off-thread projection composite finishes (Fase C async):
    // the next paint uploads + displays the freshly-built projection. Queued so
    // it is delivered to the GUI thread even though the signal originates there.
    m_gpuViewport->setProjectionRepaintCallback([this]() {
        QMetaObject::invokeMethod(this, [this]() {
            update();
        }, Qt::QueuedConnection);
    });
    // Repaint when an off-thread layer-style bake finishes (Fase D async):
    // the next paint's needsLayerSync poll uploads the freshly baked effect.
    m_gpuViewport->setStyleBakeRepaintCallback([this]() {
        QMetaObject::invokeMethod(this, [this]() { update(); }, Qt::QueuedConnection);
    });
    // A style bake the user is waiting on (ImageController decides) gets the
    // app's standard
    // delayed loading dialog. Queued like the repaint above: this fires from
    // inside syncLayersToGpu, i.e. from paintGL with the GL context current,
    // and a modal dialog spins a nested event loop.
    m_gpuViewport->setStyleBakeBusyCallback([this](bool busy) {
        QMetaObject::invokeMethod(this, [this, busy]() {
            if (m_controller)
                m_controller->setStyleBakeBusy(busy);
        }, Qt::QueuedConnection);
    });
    updateCanvasRect();
    m_antTimer.start();
}

bool CanvasView::hasAnimatedSelectionOverlay() const
{
    if (!m_doc)
        return false;
    if (m_doc->selection.active() && !m_doc->selection.isEmpty())
        return true;

    const bool transformOverlayVisible =
        (m_currentTool == Tool::Move || m_currentTool == Tool::Skew)
        && !m_distortActive
        && (m_showTransformControls || m_freeTransformActive);
    const auto* active = m_doc->activeNode();
    if (!transformOverlayVisible
        || (active && active->type == LayerTreeNode::Type::Adjustment))
        return false;

    std::function<bool(const LayerTreeNode*)> hasVisibleShape;
    hasVisibleShape = [&](const LayerTreeNode* node) {
        if (!node || !node->visible)
            return false;
        if (node->layer && node->layer->shapeData)
            return true;
        return std::any_of(node->children.begin(), node->children.end(),
                           [&](const auto& child) {
            return hasVisibleShape(child.get());
        });
    };

    return std::any_of(m_doc->selectedFlatIndices.begin(),
                       m_doc->selectedFlatIndices.end(), [&](int index) {
        const auto* node = m_doc->nodeAt(index);
        if (!node)
            return false;
        if (node->type == LayerTreeNode::Type::Group)
            return hasVisibleShape(node);
        return node->layer && node->layer->shapeData;
    });
}

void CanvasView::updateSelectionAnimation()
{
    if (!m_selectAnimTimer || !m_doc) return;

    if (hasAnimatedSelectionOverlay()) {
        if (!m_antTimer.isValid())
            m_antTimer.start();
        if (isVisible() && !m_selectAnimTimer->isActive())
            m_selectAnimTimer->start();
    } else if (m_selectAnimTimer->isActive()) {
        m_selectAnimTimer->stop();
    }
}

void CanvasView::updateCanvasRect()
{
    if (!m_doc || m_doc->size.isNull() || m_doc->size.isEmpty() || width() == 0 || height() == 0) {
        m_canvasHalfExtents = QPointF(1.0f, 1.0f);
        return;
    }

    // 100% zoom must be document pixels at 1:1 logical screen pixels.
    // m_canvasHalfExtents controls the pre-zoom screen footprint, so using
    // docPx / viewportPx maps zoom=1.0 to real document size instead of fit-to-view.
    const float docW = static_cast<float>(std::max(1, m_doc->size.width()));
    const float docH = static_cast<float>(std::max(1, m_doc->size.height()));
    const float vpW = static_cast<float>(std::max(1, width()));
    const float vpH = static_cast<float>(std::max(1, height()));
    m_canvasHalfExtents = QPointF(docW / vpW, docH / vpH);
}

bool CanvasView::viewportCanvasMetrics(double& vw, double& vh,
                                       double& cw, double& ch) const
{
    if (!m_doc || m_doc->size.isEmpty() || width() <= 0 || height() <= 0)
        return false;
    vw = std::max(1, width());
    vh = std::max(1, height());
    cw = static_cast<double>(m_doc->zoom) * std::max(1, m_doc->size.width());
    ch = static_cast<double>(m_doc->zoom) * std::max(1, m_doc->size.height());
    return true;
}

// Every visible object's box in the frame ViewportCamera::deskRect works in:
// screen pixels relative to the canvas top-left, so the page is (0,0,cw,ch).
// This is what lets the reachable desk grow with the drawing instead of being
// fixed to the page — the same role doc->getRoot()->desktopVisualBounds() plays
// in Inkscape's CanvasGrid::updateScrollbars.
QRectF CanvasView::contentScaledRect(double cw, double ch) const
{
    if (!m_doc) return {};

    QRectF ndc;
    for (const auto& root : m_doc->roots) {
        // Visual, not Geometric: this decides how far the view may travel, so
        // it has to cover the ink (strokes included), not the fabrication box.
        const QRectF r = objbounds::ndcBounds(*m_doc, root.get(),
                                              objbounds::BBoxType::Visual);
        if (!r.isEmpty())
            ndc = ndc.isNull() ? r : ndc.united(r);
    }
    if (ndc.isNull()) return {};

    // Canvas NDC (x right, y UP over [-1,1]) → the pan convention (y down).
    return QRectF(QPointF((ndc.left()   + 1.0) * 0.5 * cw,
                          (1.0 - ndc.bottom()) * 0.5 * ch),
                  QPointF((ndc.right()  + 1.0) * 0.5 * cw,
                          (1.0 - ndc.top())    * 0.5 * ch)).normalized();
}

// Exponential ease-out time constant shared by the pan and zoom glides, so a
// scroll and a zoom settle with the same weight. An exponential has no hard
// end, so this is not the duration: it reaches 63% in one constant and the
// half-pixel settle tests below cut it off at roughly three, i.e. ~165ms of
// visible motion — short enough to read as responsive rather than inertial.
static constexpr double kViewEaseTimeConstant = 0.055;

QPointF CanvasView::clampedPanOffset(const QPointF& pan) const
{
    double vw, vh, cw, ch;
    if (!viewportCanvasMetrics(vw, vh, cw, ch))
        return pan;

    // panOffset is stored in viewport NDC: it is the clip-space position of the
    // canvas CENTRE (vertex 0,0 maps to clip = panOffset). Convert it to the
    // clampPan() convention (screen-pixel position of the canvas TOP-LEFT),
    // remembering screen Y grows downward while NDC Y grows upward.
    const double specX = (pan.x() + 1.0) * 0.5 * vw - cw * 0.5;
    const double specY = (1.0 - pan.y()) * 0.5 * vh - ch * 0.5;

    const QPointF clamped = core::ViewportCamera::clampPan(
        QPointF(specX, specY), QSizeF(vw, vh), QSizeF(cw, ch), m_overscrollEnabled,
        contentScaledRect(cw, ch));

    // Pixel-grid alignment — the reason this is the LAST step before storing.
    // The canvas top-left lands at (viewport - canvas)/2 device pixels when
    // centred, i.e. on a HALF pixel whenever that difference is odd. A half-pixel
    // offset makes the viewport sample the projection between two texels, so every
    // pixel on screen becomes a blend of its neighbours and the whole image looks
    // soft — even at 100% zoom, where nothing should be resampled at all. Snapping
    // the top-left to whole device pixels is what GIMP gets for free by keeping its
    // scroll offsets integral (gint offset_x/offset_y, app/display/gimpdisplayshell.h).
    // Snapping here (rather than when building the MVP) keeps overlays, hit-testing
    // and the scroll bars reading the exact same aligned value.
    // Stable under repetition: clampPan() may pull a snapped value back by at most
    // half a pixel, and rounding maps it straight back to the same snapped value.
    const double dpr = std::max(1.0, static_cast<double>(devicePixelRatioF()));
    const double snappedX = std::round(clamped.x() * dpr) / dpr;
    const double snappedY = std::round(clamped.y() * dpr) / dpr;

    // Convert the clamped + snapped top-left back to centre-NDC.
    const double newPanX = (snappedX + cw * 0.5) * 2.0 / vw - 1.0;
    const double newPanY = 1.0 - (snappedY + ch * 0.5) * 2.0 / vh;

    return QPointF(newPanX, newPanY);
}

void CanvasView::clampPanOffset()
{
    if (!m_doc) return;
    m_doc->panOffset = clampedPanOffset(m_doc->panOffset);
}

void CanvasView::updateScrollBars()
{
    if (!m_hScrollBar || !m_vScrollBar)
        return;

    double vw, vh, cw, ch;
    if (!viewportCanvasMetrics(vw, vh, cw, ch)) {
        m_hScrollBar->hide();
        m_vScrollBar->hide();
        return;
    }

    const auto b = core::ViewportCamera::panBounds(
        QSizeF(vw, vh), QSizeF(cw, ch), m_overscrollEnabled,
        contentScaledRect(cw, ch));

    // Current canvas top-left (same convention as the bounds).
    const double specX = (m_doc->panOffset.x() + 1.0) * 0.5 * vw - cw * 0.5;
    const double specY = (1.0 - m_doc->panOffset.y()) * 0.5 * vh - ch * 0.5;

    // Scrollbar value grows as the canvas slides left/up (revealing its right/
    // bottom side): value = max - spec. The navigable span (max - min) is the
    // whole range; pageStep = viewport, so the handle reflects the visible
    // fraction (canvas-only with overscroll off, canvas+margin with it on).
    const int rangeX = std::max(0, static_cast<int>(std::lround(b.maxX - b.minX)));
    const int rangeY = std::max(0, static_cast<int>(std::lround(b.maxY - b.minY)));
    const bool showH = rangeX > 0;
    const bool showV = rangeY > 0;

    m_updatingScrollBars = true;
    m_hScrollBar->setPageStep(std::max(1, static_cast<int>(std::lround(vw))));
    m_hScrollBar->setSingleStep(std::max(1, static_cast<int>(std::lround(vw / 20.0))));
    m_hScrollBar->setRange(0, rangeX);
    m_hScrollBar->setValue(static_cast<int>(std::lround(b.maxX - specX)));
    m_vScrollBar->setPageStep(std::max(1, static_cast<int>(std::lround(vh))));
    m_vScrollBar->setSingleStep(std::max(1, static_cast<int>(std::lround(vh / 20.0))));
    m_vScrollBar->setRange(0, rangeY);
    m_vScrollBar->setValue(static_cast<int>(std::lround(b.maxY - specY)));
    m_updatingScrollBars = false;

    // Overlay layout: bars hug the right/bottom edges; when both show they leave
    // a small corner so they don't overlap.
    const int thickness = 12;
    const int wReserve = showV ? thickness : 0;
    const int hReserve = showH ? thickness : 0;

    m_hScrollBar->setVisible(showH);
    m_vScrollBar->setVisible(showV);
    if (showH) {
        m_hScrollBar->setGeometry(0, height() - thickness,
                                  std::max(1, width() - wReserve), thickness);
        m_hScrollBar->raise();
    }
    if (showV) {
        m_vScrollBar->setGeometry(width() - thickness, 0,
                                  thickness, std::max(1, height() - hReserve));
        m_vScrollBar->raise();
    }
}

void CanvasView::onScrollBarMoved()
{
    if (m_updatingScrollBars)
        return;

    cancelPanAnimation();

    double vw, vh, cw, ch;
    if (!viewportCanvasMetrics(vw, vh, cw, ch))
        return;

    const auto b = core::ViewportCamera::panBounds(
        QSizeF(vw, vh), QSizeF(cw, ch), m_overscrollEnabled,
        contentScaledRect(cw, ch));

    // Inverse of updateScrollBars(): spec = max - value.
    const double specX = b.maxX - m_hScrollBar->value();
    const double specY = b.maxY - m_vScrollBar->value();

    const double newPanX = (specX + cw * 0.5) * 2.0 / vw - 1.0;
    const double newPanY = 1.0 - (specY + ch * 0.5) * 2.0 / vh;
    m_doc->panOffset = QPointF(newPanX, newPanY);
    clampPanOffset();
    update();
}

void CanvasView::setOverscrollEnabled(bool enabled)
{
    if (m_overscrollEnabled == enabled)
        return;
    m_overscrollEnabled = enabled;
    clampPanOffset();
    updateScrollBars();
    update();
}



void CanvasView::paintGL()
{
    updateCanvasRect();
    if (m_currentTool == Tool::Pen || m_currentTool == Tool::Node)
        updatePathOverlay();
    // Ease both glides by one frame's worth before anything reads zoom/pan.
    // Riding paintGL()'s own cadence (rather than a wall-clock timer) means
    // they never ask for frames faster than they can actually be produced.
    // Zoom goes first: its cursor-anchor correction is a pan delta, and the pan
    // ease below should run from the already-corrected value.
    const bool zoomAnimated = advanceZoomAnimation();
    const bool panAnimated = advancePanAnimation();
    // Single enforcement net: keeps panOffset valid no matter which path moved
    // it (interactive pan/zoom, viewport resize, document switch, controller
    // reset_view/zoom, project load) before anything reads it this frame.
    clampPanOffset();
    if (panAnimated || zoomAnimated)
        reprojectSelectionDragOverlay();
    // Unconditional, and free when the view has not moved: the candidate-
    // geometry preview is held in screen space and its owner is a MODELESS
    // dialog, so a pan or a zoom underneath it has to be followed.
    reprojectGeometryPreview();

    if (!m_gpuViewport || !m_doc) return;
    // The same kind of net for zoomTarget: outside a glide, the zoom that
    // content resolution is chosen for is simply the live zoom. Holding that
    // true here is why the zoom combo, the controller's zoom tool and project
    // load need no bookkeeping of their own — this is the only place the
    // document is rendered from, so the invariant cannot be observed stale.
    if (!m_zoomAnimating)
        m_doc->zoomTarget = m_doc->zoom;
    if (snapDebugEnabled()) {
        qInfo().noquote()
            << "[Snap][canvas-paintGL]"
            << "canvasSize" << size()
            << "docSize" << m_doc->size
            << "zoom" << m_doc->zoom
            << "pan" << m_doc->panOffset
            << "halfExtents" << m_canvasHalfExtents
            << "compositionGeneration" << m_doc->compositionGeneration
            << "activeFlatIndex" << m_doc->activeFlatIndex;
    }

    RenderParams p;
    p.doc = m_doc;
    p.canvasHalfExtents = m_canvasHalfExtents;

    p.currentTool            = static_cast<int>(m_currentTool);
    p.editingMask            = m_editingMask;
    p.grayscaleMaskView      = m_grayscaleMaskView;
    p.showToolpaths          = m_showToolpaths;
    p.workArea               = m_workArea;

    // On-demand rubylith overlay (per-document view flag). Only force the
    // per-layer path when there is actually an active-layer mask to overlay.
    {
        auto* overlayLayer = m_doc->activeLayer();
        p.showMaskOverlay = m_doc->maskOverlayVisible
                         && overlayLayer && !overlayLayer->maskImage.isNull();
        p.maskOverlayOpacity = m_doc->maskOverlayOpacity;
    }
    // p.showTransformControls  = m_showTransformControls && m_freeTransformActive;
    // While distorting, the DistortPreviewOverlay draws its own quad + handles,
    // so suppress the GPU affine bounding box (which would sit at the hidden
    // layer's old position).
    // Adjustment layers are non-spatial: no bounding box / transform handles.
    {
        auto* activeForXf = m_doc->activeNode();
        const bool adjustmentActive = activeForXf
            && activeForXf->type == LayerTreeNode::Type::Adjustment;
        p.showTransformControls  = !m_distortActive && !adjustmentActive
                                 && (m_showTransformControls || m_freeTransformActive);
    }

    // A single active group drives the same GPU box+handles via the multi-bbox
    // slots. Its frame is recomputed FRESH every frame from the live group
    // transform + children (no cache), so it rotates/scales during a gesture and
    // follows external moves (e.g. the align tool) without staleness.
    if (activeIsSingleGroup()) {
        bool gok = false;
        const QTransform gf = groupFrameTransform(m_doc->activeNode(), &gok);
        if (gok) {
            float gHw, gHh, gRot, gShear; QPointF gC;
            TransformController::decomposeVisual(gf, m_canvasHalfExtents, size(),
                                                 gHw, gHh, gC, gRot, &gShear);
            const QPointF metric(std::max(1e-6, m_canvasHalfExtents.x() * std::max(1, size().width())),
                                 std::max(1e-6, m_canvasHalfExtents.y() * std::max(1, size().height())));
            m_multiResizeGroupBboxCenter = QPointF(gC.x() / metric.x(), gC.y() / metric.y());
            m_multiResizeGroupBboxHw = gHw / metric.x();
            m_multiResizeGroupBboxHh = gHh / metric.y();
            m_multiResizeGroupBboxRotation = gRot;
            m_multiResizeGroupBboxShear = gShear;
            m_multiResizeGroupBboxValid = true;
        } else {
            m_multiResizeGroupBboxValid = false;  // empty group: no box
        }
    } else if (m_doc->selectedFlatIndices.size() > 1) {
        // Multi-selection: same recompute path mousePress uses, so the drawn
        // box and the grabbed box always agree (groups included). The cache is
        // kept while the selection signature matches — gestures update it live.
        if (!multiOutlineMatchesSelection())
            computeMultiSelectionBbox();
    } else {
        m_multiResizeGroupBboxValid = false;
    }

    p.activeMultiTransform = m_multiResizeGroupBboxValid
        || (m_moving && m_multiResizeIndices.size() > 1
            && (m_transformState.mode == InteractionMode::Resizing
                || m_transformState.mode == InteractionMode::Rotating
                || m_transformState.mode == InteractionMode::Shearing));
    p.handleMode = activeHandleMode();
    p.multiBboxCenterX = static_cast<float>(m_multiResizeGroupBboxCenter.x());
    p.multiBboxCenterY = static_cast<float>(m_multiResizeGroupBboxCenter.y());
    p.multiBboxHw = m_multiResizeGroupBboxHw;
    p.multiBboxHh = m_multiResizeGroupBboxHh;
    p.multiBboxRotation = m_multiResizeGroupBboxRotation;
    p.multiBboxShear = m_multiResizeGroupBboxShear;

    p.hasPreview      = m_hasPreview;
    p.previewTexture  = m_previewTexture;
    p.previewLayerRect = m_previewLayerRect;

    p.selectType          = static_cast<int>(m_selectType);
    p.selectStart         = m_selectStart;
    p.selectCurrent       = m_selectCurrent;
    p.selectDragging      = m_selectDragging;
    p.lassoDrawing        = m_lassoDrawing;
    p.lassoCanClose       = m_lassoCanClose;
    p.lassoPoints         = &m_lassoPoints;
    p.antTimer            = &m_antTimer;

    p.cropRect            = m_cropRect;
    p.cropActive          = m_cropActive;
    p.cropGuideType       = static_cast<int>(m_cropGuideType);
    p.cropOverlayOpacity  = m_cropOverlayOpacity;

    p.transformingSelection = m_transformingSelection;

    p.boxSelecting    = m_boxSelecting;
    p.boxSelectStart  = m_boxSelectStart;
    p.boxSelectCurrent = m_boxSelectCurrent;

    p.textToolState  = static_cast<int>(m_textToolState);
    p.textLayerIndex = m_textLayerIndex;
    p.textEditor     = &m_textEditor;

    // Live composite mutations not yet reflected in compositionGeneration: the
    // GPU keeps its per-layer compositor for these frames. Everything else
    // displays the cached CPU projection (overlays still draw on top).
    p.liveEdit = m_moving
              || m_movingSelection
              || m_freeTransformActive
              || m_shapeDragging
              || m_pathNodeDragging
              || m_pathHandleDragging
              || (m_penActive && m_pathPreviewSession)
              || m_adjustmentLiveEdit // Adjustment slider/curve drag in Properties panel
              || (m_distortActive && m_distortDragCorner >= 0) // distort/perspective corner drag
              || (static_cast<int>(m_textToolState) == 2); // text editing

    p.viewportW = width();
    p.viewportH = height();

    if (m_rulerGuideOverlay)
        p.grid = m_rulerGuideOverlay->gridSettings();

    m_gpuViewport->render(p);

    updateRulerGuideOverlay();
    updateScrollBars();

    // The measure probe is stored in document space, so a zoom or pan (which
    // repaint without firing a mouse event) has to re-project it. Only the
    // projection: the crossings it found are already solved.
    if (m_currentTool == Tool::Measure)
        updateMeasureOverlay();

    // The sent marker is anchored to a spot on the BED, so it has to be
    // re-projected for the same reason.
    if (m_currentTool == Tool::GoToPosition)
        updateGoToPositionOverlay();

    // The distort outline is drawn in screen px; refresh it each frame so it
    // tracks zoom/pan (which repaint the canvas without firing mouse events).
    if (m_distortActive)
        updateDistortOverlay();

    updateSelectRadiusOverlay();

    // Still easing: ask for the next frame now rather than waiting on another
    // external event to trigger it.
    if (m_panAnimating || m_zoomAnimating)
        update();
}

void CanvasView::resizeGL(int w, int h)
{
    glViewport(0, 0, w, h);
    updateCanvasRect();
    if (m_selectDragOverlay)
        m_selectDragOverlay->setGeometry(rect());
    if (m_shapePreviewOverlay)
        m_shapePreviewOverlay->setGeometry(rect());
    if (m_distortOverlay) {
        m_distortOverlay->setGeometry(rect());
        if (m_distortActive)
            updateDistortOverlay();
    }
    if (m_selectRadiusOverlay) {
        m_selectRadiusOverlay->setGeometry(rect());
        updateSelectRadiusOverlay();
    }
    if (m_gradientOverlay)
        m_gradientOverlay->setGeometry(rect());
    if (m_pathOverlay) {
        m_pathOverlay->setGeometry(rect());
        updatePathOverlay();
    }
    if (m_measureOverlay)
        m_measureOverlay->setGeometry(rect());
    if (m_goToOverlay)
        m_goToOverlay->setGeometry(rect());
    updateRulerGuideOverlay();
    clampPanOffset();      // viewport size changed → re-clamp pan…
    updateScrollBars();    // …and re-layout/re-range the bars
    if (m_pendingFit)
        fitToView();
}

void CanvasView::fitToView()
{
    if (!m_doc || m_doc->size.isEmpty())
        return;

    cancelPanAnimation();
    cancelZoomAnimation();

    const int vpW = width();
    const int vpH = height();
    if (vpW <= 0 || vpH <= 0) {
        // Widget not laid out yet — apply once resizeGL gives us a real size.
        m_pendingFit = true;
        return;
    }

    const float docW = static_cast<float>(std::max(1, m_doc->size.width()));
    const float docH = static_cast<float>(std::max(1, m_doc->size.height()));
    const float fit = std::min(static_cast<float>(vpW) / docW,
                               static_cast<float>(vpH) / docH);

    // Fit large documents inside the viewport (with a small margin so the
    // canvas border/shadow stay visible). Never upscale small images past 100%.
    float zoom = std::min(1.0f, fit * 0.95f);
    zoom = std::clamp(zoom, 0.01f, 100.0f);

    m_doc->zoom = zoom;
    m_doc->zoomTarget = zoom;
    m_doc->panOffset = QPointF(0.0f, 0.0f);
    m_pendingFit = false;

    updateCanvasRect();
    clampPanOffset();
    emit zoomChanged(m_doc->zoom);
    update();
}

void CanvasView::zoomToOriginal()
{
    if (!m_doc) return;
    cancelPanAnimation();
    cancelZoomAnimation();
    m_doc->zoom = std::clamp(1.0f, 0.01f, 100.0f);
    m_doc->zoomTarget = m_doc->zoom;
    m_doc->panOffset = QPointF(0.0f, 0.0f);
    updateCanvasRect();
    clampPanOffset();
    emit zoomChanged(m_doc->zoom);
    update();
}

void CanvasView::setZoom(float zoom)
{
    if (!m_doc) return;

    // Absolute setter (zoom combo, controller, project load). It wins over a
    // glide outright rather than becoming its new destination — and it does so
    // before the early-out, so setting the zoom to wherever a glide currently
    // sits still means "stop here". Single enforcement point: this is why
    // view.zoom_in/out from the menu no longer need their own cancel.
    cancelZoomAnimation();

    const float clampedZoom = std::clamp(zoom, 0.01f, 100.0f);
    if (std::abs(m_doc->zoom - clampedZoom) < 0.0001f)
        return;

    m_doc->zoom = clampedZoom;
    m_doc->zoomTarget = clampedZoom;
    updateCanvasRect();
    // Re-clamp against the new on-screen canvas size so the pan stays valid (and
    // re-centres when overscroll-off zoom makes the canvas smaller than the view).
    clampPanOffset();
    emit zoomChanged(m_doc->zoom);
    update();
}

// Zoom ladder — simple fractions and whole multiples, mirroring GIMP's preset
// table (libgimpwidgets/gimpzoommodel.c). Stepping by a bare factor (the old
// zoom * 1.25) never lands on an exact ratio: from 100% it walks 125%, 156.25%,
// 195.3%… so the viewport is always resampling the projection by an arbitrary
// fraction. On a ladder, the zoom levels people actually stop at (1:1, 1:2, 1:4,
// 2:1, 4:1) are exact pixel replications/decimations, which is the single
// cheapest sharpness win available for the display path.
// Trimmed to the zoom range setZoom() clamps to (0.01 .. 100).
static constexpr float kZoomPresets[] = {
    1.0f / 90,  1.0f / 64,  1.0f / 45, 1.0f / 32,
    1.0f / 23,  1.0f / 16,  1.0f / 11, 1.0f / 8,
    2.0f / 11,  1.0f / 4,   1.0f / 3,  1.0f / 2,
    2.0f / 3,
    1.0f,
    3.0f / 2,   2.0f,       3.0f,      4.0f,
    11.0f / 2,  8.0f,       11.0f,     16.0f,
    23.0f,      32.0f,      45.0f,     64.0f,
    90.0f,
};

// Next/previous ladder entry. The relative epsilon keeps a zoom that is already
// sitting on a preset (or a hair off it after a float round-trip) from being
// treated as "between" that preset and the next one, which would make a step
// silently do nothing.
static float steppedZoom(float current, bool zoomIn)
{
    constexpr int   kCount = static_cast<int>(std::size(kZoomPresets));
    constexpr float kEps   = 1e-3f;

    if (zoomIn) {
        for (int i = 0; i < kCount; ++i)
            if (kZoomPresets[i] > current * (1.0f + kEps))
                return kZoomPresets[i];
        return kZoomPresets[kCount - 1];
    }
    for (int i = kCount - 1; i >= 0; --i)
        if (kZoomPresets[i] < current * (1.0f - kEps))
            return kZoomPresets[i];
    return kZoomPresets[0];
}

void CanvasView::stepZoomAnimated(int steps, const std::optional<QPointF>& anchorWidgetPos)
{
    if (!m_doc || steps == 0) return;

    // Step from the glide's DESTINATION, not from the live zoom: mid-glide
    // m_doc->zoom is a partially eased value sitting between two ladder
    // entries, and stepping off that would make a fast wheel spin land short of
    // the n entries actually asked for (and off-ladder, which is the one thing
    // the preset table exists to prevent).
    const float from = m_zoomAnimating ? m_zoomAnimTarget : m_doc->zoom;
    float target = from;
    for (int i = std::abs(steps); i > 0; --i)
        target = steppedZoom(target, steps > 0);
    target = std::clamp(target, 0.01f, 100.0f);
    if (std::abs(target - from) < 0.0001f)
        return;                     // already parked on the end of the ladder

    // Pivot, captured in canvas-normalised (image) coordinates so it stays the
    // same image point for the whole glide while zoom and pan both move under
    // it. The canvas centre is the no-op pivot — the correction in
    // advanceZoomAnimation() is exactly zero there, which is the behaviour the
    // menu and keyboard zoom have always had.
    m_zoomAnchorCanvas = (anchorWidgetPos && width() > 0 && height() > 0)
        ? screenToCanvasNdc(*anchorWidgetPos)
        : QPointF(0.0, 0.0);

    m_zoomAnimTarget = target;
    m_doc->zoomTarget = target;
    if (!m_zoomAnimating) {
        m_zoomAnimClock.start();
        m_zoomAnimating = true;
        update();
    }
    // Report the commanded zoom rather than the eased value: the readout should
    // show where the gesture is going, and this keeps the signal at one emit per
    // step — the same rate the instant zoom had, instead of one per frame.
    emit zoomChanged(target);
}

bool CanvasView::advanceZoomAnimation()
{
    if (!m_zoomAnimating || !m_doc) return false;

    double vw, vh, cw, ch;
    if (!viewportCanvasMetrics(vw, vh, cw, ch)) {
        cancelZoomAnimation();
        return false;
    }

    const double dt = std::clamp(m_zoomAnimClock.restart() / 1000.0, 0.0, 0.05);
    const double alpha = 1.0 - std::exp(-dt / kViewEaseTimeConstant);

    // Ease in LOG space. The ladder is multiplicative (…1/2, 2/3, 1, 3/2, 2…),
    // so interpolating log(zoom) gives every step the same duration and the
    // same apparent speed, where interpolating zoom itself would crawl through
    // the fractions near 1% and lurch between the whole multiples near 100x.
    const double logTarget = std::log(static_cast<double>(m_zoomAnimTarget));
    const double logFrom   = std::log(static_cast<double>(m_doc->zoom));
    double logNext = logFrom + (logTarget - logFrom) * alpha;

    // The on-screen canvas size is zoom * docSize, so its derivative with
    // respect to log(zoom) is that size itself: this is the same "within half a
    // pixel at the canvas edge" settle test the pan glide uses, written in log
    // space, and it stops the ease asymptotically crawling forever.
    const bool settled = std::abs(logTarget - logNext) * std::max(cw, ch) * 0.5 < 0.5;
    const float nextZoom = settled
        ? m_zoomAnimTarget
        : std::clamp(static_cast<float>(std::exp(logNext)), 0.01f, 100.0f);

    // Cursor anchor. With
    //     clip = panOffset + zoom * canvasHalfExtents * canvasPoint
    // holding an image point's clip position fixed across a zoom change is a
    // pure pan delta, independent of where the pan currently is. That is what
    // lets this compose with a pan glide instead of fighting it: the very same
    // delta is handed to that glide's destination below, so the scroll keeps
    // heading where it was aimed while the zoom pivots under it.
    const double dz = static_cast<double>(nextZoom) - static_cast<double>(m_doc->zoom);
    const QPointF panDelta(-dz * m_canvasHalfExtents.x() * m_zoomAnchorCanvas.x(),
                           -dz * m_canvasHalfExtents.y() * m_zoomAnchorCanvas.y());

    m_doc->zoom = nextZoom;
    m_doc->panOffset += panDelta;
    if (m_panAnimating)
        m_panAnimTarget = clampedPanOffset(m_panAnimTarget + panDelta);

    if (settled) {
        m_zoomAnimating = false;
        m_doc->zoomTarget = m_doc->zoom;
    }
    return true;
}

void CanvasView::cancelZoomAnimation()
{
    m_zoomAnimating = false;
    m_wheelZoomAccum = 0.0;
    // Park the content-resolution key on what is actually on screen, so an
    // abandoned destination never leaves shape sprites rasterized for a zoom
    // the view never reached.
    if (m_doc)
        m_doc->zoomTarget = m_doc->zoom;
}

void CanvasView::zoomIn()
{
    stepZoomAnimated(1, std::nullopt);
}

void CanvasView::zoomOut()
{
    stepZoomAnimated(-1, std::nullopt);
}

void CanvasView::resizeEvent(QResizeEvent* e)
{
    QOpenGLWidget::resizeEvent(e);
    if (m_selectDragOverlay)
        m_selectDragOverlay->setGeometry(rect());
    if (m_shapePreviewOverlay)
        m_shapePreviewOverlay->setGeometry(rect());
    if (m_distortOverlay) {
        m_distortOverlay->setGeometry(rect());
        if (m_distortActive)
            updateDistortOverlay();
    }
    if (m_gradientOverlay)
        m_gradientOverlay->setGeometry(rect());
    if (m_pathOverlay) {
        m_pathOverlay->setGeometry(rect());
        updatePathOverlay();
    }
    if (m_measureOverlay)
        m_measureOverlay->setGeometry(rect());
    if (m_goToOverlay)
        m_goToOverlay->setGeometry(rect());
    updateRulerGuideOverlay();
}

void CanvasView::showEvent(QShowEvent* event)
{
    QOpenGLWidget::showEvent(event);
    updateSelectionAnimation();
}

void CanvasView::dragEnterEvent(QDragEnterEvent* e)
{
    const QStringList paths = extractValidDropImagePaths(e->mimeData());
    if (!paths.isEmpty()) {
        m_externalDragActive = true;
        setCursor(Qt::DragCopyCursor);
        update();
        e->acceptProposedAction();
        return;
    }
    e->ignore();
}

void CanvasView::dragMoveEvent(QDragMoveEvent* e)
{
    const QStringList paths = extractValidDropImagePaths(e->mimeData());
    if (!paths.isEmpty()) {
        if (!m_externalDragActive) {
            m_externalDragActive = true;
            setCursor(Qt::DragCopyCursor);
            update();
        }
        e->acceptProposedAction();
        return;
    }
    e->ignore();
}

void CanvasView::dragLeaveEvent(QDragLeaveEvent* e)
{
    Q_UNUSED(e)
    m_externalDragActive = false;
    updateToolCursor();
    update();
}

void CanvasView::dropEvent(QDropEvent* e)
{
    const QStringList paths = extractValidDropImagePaths(e->mimeData());
    m_externalDragActive = false;
    updateToolCursor();
    update();
    if (paths.isEmpty()) {
        e->ignore();
        return;
    }
    emit externalImagesDropped(paths, e->position());
    e->acceptProposedAction();
}

void CanvasView::wheelEvent(QWheelEvent* e)
{
    if (!m_doc) return;

    if (e->modifiers().testFlag(Qt::ControlModifier)) {
        // One ladder step per notch (same as the zoom buttons and GIMP's wheel
        // binding), so wheel zooming also stops on exact ratios instead of drifting
        // onto arbitrary 1.1^n factors that force a resample at every level.
        //
        // Bank the deltas and spend whole notches rather than stepping once per
        // event: angleDelta is in eighths of a degree and only a classic
        // detented wheel sends a full 120 per event, so a high-resolution wheel
        // or a trackpad would otherwise fire a dozen-plus steps per gesture and
        // cross the entire ladder. Banking also absorbs a horizontal-only wheel
        // (y == 0 contributes nothing) instead of reading it as a step.
        const double notchDelta = e->angleDelta().y();
        if (notchDelta != 0.0 && (notchDelta < 0.0) != (m_wheelZoomAccum < 0.0))
            m_wheelZoomAccum = 0.0;   // direction reversed: drop the stale bank
        m_wheelZoomAccum += notchDelta;
        const int notches = static_cast<int>(m_wheelZoomAccum / 120.0);
        m_wheelZoomAccum -= notches * 120.0;
        // The pan glide is deliberately left running: the anchor correction in
        // advanceZoomAnimation() is applied to its destination too, so the two
        // compose and a zoom no longer throws away scroll distance in flight.
        if (notches != 0)
            stepZoomAnimated(notches, e->position());
        return;
    }

    // Plain scroll pans the canvas like any other scrollable view (Ctrl is
    // the zoom modifier instead); Shift redirects a vertical-only wheel to
    // the horizontal axis for mice without a horizontal wheel.
    constexpr qreal kPixelsPerNotch = 40.0;
    const QPoint pixels  = e->pixelDelta();
    const QPoint degrees = e->angleDelta();
    QPointF delta = pixels.isNull()
        ? QPointF(degrees.x() / 120.0 * kPixelsPerNotch, degrees.y() / 120.0 * kPixelsPerNotch)
        : QPointF(pixels);

    if (delta.x() == 0.0 && delta.y() != 0.0 && e->modifiers().testFlag(Qt::ShiftModifier))
        delta = QPointF(delta.y(), 0.0);

    // Screen Y grows downward while panOffset is stored in clip-space NDC
    // (Y up), so the two axes pick up panOffset with opposite sign.
    const QPointF ndcDelta(2.0 * delta.x() / width(), -2.0 * delta.y() / height());

    // Extend the running glide's destination rather than restarting it, so a
    // steady stream of wheel ticks reads as one continuous slide. paintGL()
    // drives the actual easing (see advancePanAnimation()); kick it off here
    // only when nothing is animating yet, instead of forcing a repaint on
    // every single tick.
    if (!m_panAnimating) {
        m_panAnimTarget = m_doc->panOffset;
        m_panAnimClock.start();
        m_panAnimating = true;
        update();
    }
    m_panAnimTarget = clampedPanOffset(m_panAnimTarget + ndcDelta);
}

bool CanvasView::advancePanAnimation()
{
    if (!m_panAnimating || !m_doc) return false;

    double vw, vh, cw, ch;
    if (!viewportCanvasMetrics(vw, vh, cw, ch)) {
        m_panAnimating = false;
        return false;
    }

    // The target was clamped against the geometry at the time it was set;
    // re-clamp against the current one so a zoom/resize mid-glide can never
    // aim it out of range.
    m_panAnimTarget = clampedPanOffset(m_panAnimTarget);

    const double dt = std::clamp(m_panAnimClock.restart() / 1000.0, 0.0, 0.05);
    const double alpha = 1.0 - std::exp(-dt / kViewEaseTimeConstant);

    QPointF pan = m_doc->panOffset + (m_panAnimTarget - m_doc->panOffset) * alpha;

    // Half a device pixel is imperceptible at any window size — settle there
    // instead of asymptotically crawling toward the target forever.
    const bool settled = std::abs(m_panAnimTarget.x() - pan.x()) * vw * 0.5 < 0.5
                       && std::abs(m_panAnimTarget.y() - pan.y()) * vh * 0.5 < 0.5;
    if (settled) {
        pan = m_panAnimTarget;
        m_panAnimating = false;
    }

    m_doc->panOffset = pan;
    return true;
}

void CanvasView::cancelPanAnimation()
{
    m_panAnimating = false;
}

void CanvasView::leaveEvent(QEvent* e)
{
    QOpenGLWidget::leaveEvent(e);
    releaseTabletViewportCursor();
    // Cursor genuinely left the widget: drop tablet-active so the radius cursor
    // gate (which keeps the cursor alive while the pen hovers) stops holding it on.
    m_inputState.noteTabletLeave();
    // Drop any armed contextual override; re-entering with the modifier still held
    // re-arms it via the mouse-move refresh.
    m_temporaryOverrideTool.reset();
    m_eyedropperHovering = false;
    if (m_eyedropperOverlay)
        m_eyedropperOverlay->setVisible(false);
    if (m_transformOverlay)
        m_transformOverlay->setVisible(false);
    if (m_selectRadiusOverlay)
        m_selectRadiusOverlay->clear();
    // The reticle is where the next click would send the head, so it goes out
    // with the cursor. The sent marker stays: it is history, not an aim.
    m_goToAimScreen.reset();
    if (m_currentTool == Tool::GoToPosition)
        updateGoToPositionOverlay();
    if (m_gradientOverlay && !m_gradientDragging)
        m_gradientOverlay->finish();
    if (m_rulerGuideOverlay) {
        m_rulerGuideOverlay->clearMouseDocumentPos();
        m_rulerGuideOverlay->setSelectedGuideIndex(-1);
    }
    clearSnapFeedback();
}

void CanvasView::focusOutEvent(QFocusEvent* e)
{
    QOpenGLWidget::focusOutEvent(e);
    disarmHeldModifierState();
}

// Every spring-loaded / modifier-held interaction (the contextual secondary-tool
// override from resolveTemporaryOverride(), and the Space → Hand pan) stays armed
// only until its key-release arrives. Losing keyboard focus — Alt+Tab to another
// app, a popup stealing focus — eats that release, so the armed state (and its
// cursor) would otherwise linger until the next mouse move re-ran the resolvers.
// This is the single place that force-disarms all of them: it can't consult
// QApplication::keyboardModifiers() (Alt may still read as held at focus-out time),
// so it resets unconditionally and snaps the cursor back to the selected tool.
// Re-entering with a modifier still held re-arms via the key-press / mouse-move
// refresh, so this stays general across tools rather than patching one of them.
void CanvasView::disarmHeldModifierState()
{
    bool changed = false;

    // Contextual override (table-driven: Alt over a paint tool → Eyedropper, etc.).
    if (m_temporaryOverrideTool) {
        m_temporaryOverrideTool.reset();
        m_eyedropperHovering = false;
        if (m_eyedropperOverlay)
            m_eyedropperOverlay->setVisible(false);
        changed = true;
    }

    // Space spring-pan. A live pan drag owns the input until the mouse release
    // finishes it, so only disarm the idle (armed-but-not-dragging) case.
    if (m_spacePanActive && !m_panning) {
        m_spacePanActive = false;
        changed = true;
    }

    if (changed) {
        updateToolCursor(Qt::NoModifier);
        updateSelectRadiusOverlay();
        update();
    }
}

bool CanvasView::eventFilter(QObject* watched, QEvent* event)
{
    // Contextual override (Alt over a paint tool → Eyedropper, …) must follow the
    // modifier in real time — on the key press AND the key release — never waiting
    // for a mouse move. Alt frequently has keyboard focus elsewhere (a panel, or the
    // menu bar grabbing Alt for mnemonics), so the canvas's own key handlers don't
    // fire; this qApp-wide filter sees every key event regardless of focus. The
    // transitioning modifier is reported inconsistently in modifiers() during its own
    // press/release, so we set/clear its bit explicitly to get the settled state.
    if (event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease) {
        auto* ke = static_cast<QKeyEvent*>(event);
        if (!ke->isAutoRepeat()) {
            Qt::KeyboardModifier bit = Qt::NoModifier;
            switch (ke->key()) {
            case Qt::Key_Alt:
            case Qt::Key_AltGr:   bit = Qt::AltModifier;     break;
            case Qt::Key_Shift:   bit = Qt::ShiftModifier;   break;
            case Qt::Key_Control: bit = Qt::ControlModifier; break;
            case Qt::Key_Meta:    bit = Qt::MetaModifier;    break;
            default: break;
            }
            if (bit != Qt::NoModifier) {
                Qt::KeyboardModifiers mods = ke->modifiers();
                if (event->type() == QEvent::KeyPress)
                    mods |= bit;
                else
                    mods &= ~bit;
                refreshTemporaryOverride(mods);
            }
        }
    }

    // Tablet blank-cursor override safety net (see installEventFilter in the ctor).
    // The override is application-wide, so as soon as the pointer reaches any widget
    // that isn't this canvas, restore the real cursor — otherwise the UI shows a
    // hidden cursor off-canvas. Re-entry re-arms it in tabletEvent. We only observe
    // here (never consume), so normal event delivery is untouched.
    if (m_tabletViewportCursorOverride && watched != this) {
        switch (event->type()) {
        case QEvent::Enter:
        case QEvent::HoverEnter:
            // The pointer crossed INTO a different widget — a real boundary cross,
            // never emitted while moving within the canvas — so it is genuinely
            // off-canvas. Release unconditionally (covers scrollbars / panels that
            // overlap the canvas rect too).
            releaseTabletViewportCursor();
            break;
        case QEvent::MouseMove:
        case QEvent::TabletMove:
        case QEvent::HoverMove:
            // Move events also reach ancestor widgets (window / containers) while
            // the pen is still over the canvas. Releasing on those popped the
            // override every frame, flickering the cursor to the last one set.
            // Only release once the pointer is actually outside this widget.
            if (!rect().contains(mapFromGlobal(QCursor::pos())))
                releaseTabletViewportCursor();
            break;
        default:
            break;
        }
    }

    if (m_rulerGuideOverlay && watched == m_rulerGuideOverlay->parentWidget()
        && watched != this) {
        switch (event->type()) {
        case QEvent::MouseButtonPress: {
            auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() == Qt::LeftButton
                && beginGuideInteraction(mouse->position()))
                return true;
            break;
        }
        case QEvent::MouseMove: {
            auto* mouse = static_cast<QMouseEvent*>(event);
            if (m_guideDragging) {
                updateGuideInteraction(mouse->position());
                return true;
            }
            if (m_rulerGuideOverlay->hitHorizontalRuler(mouse->position())) {
                m_rulerGuideOverlay->parentWidget()->setCursor(Qt::SplitVCursor);
                return false;
            }
            if (m_rulerGuideOverlay->hitVerticalRuler(mouse->position())) {
                m_rulerGuideOverlay->parentWidget()->setCursor(Qt::SplitHCursor);
                return false;
            }
            m_rulerGuideOverlay->parentWidget()->unsetCursor();
            break;
        }
        case QEvent::MouseButtonRelease: {
            auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() == Qt::LeftButton && m_guideDragging) {
                finishGuideInteraction(mouse->position());
                return true;
            }
            break;
        }
        case QEvent::Leave:
            if (!m_guideDragging)
                m_rulerGuideOverlay->parentWidget()->unsetCursor();
            break;
        default:
            break;
        }
    }

    return QOpenGLWidget::eventFilter(watched, event);
}

void CanvasView::toggleMaskRubylith()
{
    if (!m_doc || !m_controller)
        return;
    auto* layer = m_doc->activeLayer();
    if (layer && !layer->maskImage.isNull())
        m_controller->toggleMaskOverlay();
}

void CanvasView::keyReleaseEvent(QKeyEvent* e)
{
    // Releasing a modifier disarms its contextual override immediately, snapping
    // the cursor and dispatch back to the selected tool.
    if (e->key() == Qt::Key_Alt || e->key() == Qt::Key_AltGr)
        refreshTemporaryOverride();

    // Release of the spring-loaded Space Hand. Ignore auto-repeat releases (a
    // held key emits release/press pairs). If a pan drag is mid-flight, let the
    // mouse release finish it; otherwise restore the active tool's cursor now.
    if (e->key() == Qt::Key_Space && !e->isAutoRepeat() && m_spacePanActive) {
        m_spacePanActive = false;
        if (!m_panning)
            updateToolCursor();
        e->accept();
        return;
    }
    QOpenGLWidget::keyReleaseEvent(e);
}

void CanvasView::keyPressEvent(QKeyEvent* e)
{
    // A modifier press may arm a contextual override (e.g. Alt over a paint tool
    // → Eyedropper). Refresh, then fall through so normal handling still runs.
    if (e->key() == Qt::Key_Alt || e->key() == Qt::Key_AltGr)
        refreshTemporaryOverride();


    // Esc cancels an armed colour-dialog eyedropper. The dialog stays open with
    // the colour it already had — only the pick is called off.
    if (e->key() == Qt::Key_Escape && m_colorPickArmed) {
        setColorPickArmed(false);
        emit colorPickCancelled();
        e->accept();
        return;
    }

    // Esc cancels an armed Hue/Saturation eyedropper without applying anything.
    if (e->key() == Qt::Key_Escape && m_hueSatPickMode != 0) {
        if (m_hueSatDragging) {
            m_hueSatDragging = false;
            emit hueSatPickDragEnded();
        }
        setHueSatPickMode(0);
        emit hueSatPickCancelled();
        e->accept();
        return;
    }

    if (m_textToolState == TextToolState::Editing && m_textEditor.isEditing()) {
        if (e->key() == Qt::Key_Escape) {
            if (m_contextualTextEdit)
                finishContextualTextEdit();
            else
                commitTextEdit();
            return;
        }
        if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
            if (!(e->modifiers() & Qt::ShiftModifier)) {
                if (m_contextualTextEdit)
                    finishContextualTextEdit();
                else
                    commitTextEdit();
                return;
            }
            m_textEditor.newLine();
            rerenderTextLayer();
            return;
        }
        if (e->key() == Qt::Key_Backspace) {
            m_textEditor.backspace();
            rerenderTextLayer();
            return;
        }
        if (e->key() == Qt::Key_Delete) {
            m_textEditor.deleteChar();
            rerenderTextLayer();
            return;
        }
        if (e->key() == Qt::Key_Left) {
            m_textEditor.moveLeft(e->modifiers() & Qt::ShiftModifier,
                                  e->modifiers() & Qt::ControlModifier);
            rerenderTextLayer();
            return;
        }
        if (e->key() == Qt::Key_Right) {
            m_textEditor.moveRight(e->modifiers() & Qt::ShiftModifier,
                                   e->modifiers() & Qt::ControlModifier);
            rerenderTextLayer();
            return;
        }
        if (e->key() == Qt::Key_Up) {
            m_textEditor.moveUp(e->modifiers() & Qt::ShiftModifier);
            rerenderTextLayer();
            return;
        }
        if (e->key() == Qt::Key_Down) {
            m_textEditor.moveDown(e->modifiers() & Qt::ShiftModifier);
            rerenderTextLayer();
            return;
        }
        if (e->key() == Qt::Key_Home) {
            m_textEditor.moveHome(e->modifiers() & Qt::ShiftModifier);
            rerenderTextLayer();
            return;
        }
        if (e->key() == Qt::Key_End) {
            m_textEditor.moveEnd(e->modifiers() & Qt::ShiftModifier);
            rerenderTextLayer();
            return;
        }
        if ((e->modifiers() & Qt::ControlModifier) && e->key() == Qt::Key_A) {
            m_textEditor.selectAll();
            rerenderTextLayer();
            return;
        }
        if ((e->modifiers() & Qt::ControlModifier) && e->key() == Qt::Key_C) {
            m_textEditor.copy();
            return;
        }
        if ((e->modifiers() & Qt::ControlModifier) && e->key() == Qt::Key_X) {
            m_textEditor.cut();
            rerenderTextLayer();
            return;
        }
        if ((e->modifiers() & Qt::ControlModifier) && e->key() == Qt::Key_V) {
            m_textEditor.paste();
            rerenderTextLayer();
            return;
        }

        if (!e->text().isEmpty() && e->text()[0].isPrint()) {
            m_textEditor.insertText(e->text());
            rerenderTextLayer();
            return;
        }

        QOpenGLWidget::keyPressEvent(e);
        return;
    }

    // Space-bar = spring-loaded temporary Hand. Arm on the first press only
    // (auto-repeat presses are swallowed, not re-armed); the pan starts on mouse
    // drag and is released in keyReleaseEvent. The text-editing block above
    // already consumed a printable Space, so this never steals typing.
    if (e->key() == Qt::Key_Space) {
        if (!e->isAutoRepeat() && !m_spacePanActive) {
            m_spacePanActive = true;
            if (!m_panning)
                setCursor(Qt::OpenHandCursor);
        }
        e->accept();
        return;
    }

    if (m_currentTool == Tool::Gradient && m_gradientDragging) {
        if (e->key() == Qt::Key_Escape) {
            cancelGradientDrag();
            return;
        }
        if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
            endGradientDrag(m_gradientCurrentScreen, e->modifiers());
            return;
        }
    }

    // Polygonal lasso editing keys (only while a polygon is being drawn).
    if (m_currentTool == Tool::Select && m_selectType == SelectType::PolygonalLasso
        && m_polyLassoDrawing) {
        switch (e->key()) {
        case Qt::Key_Escape:
            cancelPolyLasso();
            return;
        case Qt::Key_Return:
        case Qt::Key_Enter:
            if (m_polyLassoPoints.size() >= 3)
                finalizePolyLasso();
            return;
        case Qt::Key_Backspace:
        case Qt::Key_Delete:
            if (!m_polyLassoPoints.empty())
                m_polyLassoPoints.pop_back();
            if (m_polyLassoPoints.empty())
                cancelPolyLasso();
            else
                updatePolyLassoOverlay();
            return;
        default:
            break;
        }
    }

    if (m_currentTool == Tool::Measure && e->key() == Qt::Key_Escape
        && m_measureStartDoc) {
        clearMeasurement();
        return;
    }

    if (m_currentTool == Tool::GoToPosition && e->key() == Qt::Key_Escape
        && m_goToSentWork) {
        clearGoToPositionTarget();
        return;
    }

    if (m_currentTool == Tool::Pen && m_penActive) {
        if (e->key() == Qt::Key_Escape) {
            cancelPenPath();
            return;
        }
        if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
            finishPenPath();
            return;
        }
        if (e->key() == Qt::Key_Backspace || e->key() == Qt::Key_Delete) {
            removeLastPenPoint();
            return;
        }
    }

    if (m_currentTool == Tool::Node) {
        if (e->key() == Qt::Key_Escape) {
            if (m_boxSelecting) {
                m_boxSelecting = false;
                update();
            } else if (m_pathNodeDragging || m_pathHandleDragging)
                cancelNodeInteraction();
            else {
                m_pathSelectedNodes.clear();
                m_pathSelectedSegment = -1;
                updatePathOverlay();
                updatePathContext();
            }
            return;
        }
        if (e->key() == Qt::Key_Delete || e->key() == Qt::Key_Backspace) {
            removeSelectedPathNodes();
            return;
        }
    }

    if (e->modifiers() & Qt::ControlModifier) {
        if (e->key() == Qt::Key_T) {
            if (m_doc && m_doc->activeLayer()) {
                if (m_freeTransformActive)
                    commitFreeTransform();
                else
                    beginFreeTransform();
                return;
            }

            if (m_doc->selection.active() && !m_doc->selection.isEmpty()) {
                if (m_transformingSelection) {
                    // Confirm transform
                    m_transformingSelection = false;
                    m_selectTransformState.mode = InteractionMode::Idle;
                    update();
                } else {
                    // Enter transform selection mode
                    m_transformingSelection = true;
                    m_selectTransformBefore = m_doc->selection.image().copy();
                    m_selectTransformState.mode = InteractionMode::Idle;
                    m_selectTransformState.flatIndex = -1;
                    QRectF selBounds = m_doc->selection.bounds();
                    float dw = static_cast<float>(m_doc->size.width());
                    float dh = static_cast<float>(m_doc->size.height());
                    float cx = (2.0f * selBounds.center().x() / dw) - 1.0f;
                    float cy = 1.0f - (2.0f * selBounds.center().y() / dh);
                    m_selectTransformState.center = QPointF(cx, cy);
                    m_selectTransformState.startHw = selBounds.width() / dw;
                    m_selectTransformState.startHh = selBounds.height() / dh;
                    m_selectTransformState.startTransform = QTransform();
                    update();
                }
                return;
            }
        }
        if (e->key() == Qt::Key_C) {
            if (m_controller) m_controller->copy();
            return;
        }
        if (e->key() == Qt::Key_V) {
            if (m_controller) m_controller->paste();
            return;
        }
        if (e->key() == Qt::Key_Z)
            return;
    }

    // Transform selection keyboard controls
    if (m_transformingSelection && m_doc->selection.active()) {
        if (e->key() == Qt::Key_Escape) {
            m_doc->selection.setImage(m_selectTransformBefore);
            m_doc->selection.setActive(!m_doc->selection.isEmpty());
            m_transformingSelection = false;
            m_selectTransformState.mode = InteractionMode::Idle;
            markSelectMaskDirty();
            update();
            return;
        }
        if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
            if (m_controller) {
                QImage after = m_doc->selection.image().copy();
                bool afterActive = m_doc->selection.active();
                m_controller->history().push(std::make_unique<SelectionCommand>(
                    m_doc, m_selectTransformBefore, after,
                    true, afterActive, "transform_selection"));
            }
            m_transformingSelection = false;
            m_selectTransformState.mode = InteractionMode::Idle;
            markSelectMaskDirty();
            update();
            return;
        }
        // Keyboard nudging / scaling / rotating
        int dx = 0, dy = 0;
        float dScale = 0.0f;
        float dAngle = 0.0f;
        int step = (e->modifiers() & Qt::ShiftModifier) ? 10 : 1;

        if (e->key() == Qt::Key_Left) dx = -step;
        else if (e->key() == Qt::Key_Right) dx = step;
        else if (e->key() == Qt::Key_Up) dy = -step;
        else if (e->key() == Qt::Key_Down) dy = step;
        else if (e->key() == Qt::Key_Plus || e->key() == Qt::Key_Equal) dScale = 0.05f;
        else if (e->key() == Qt::Key_Minus) dScale = -0.05f;
        else if (e->key() == Qt::Key_BracketLeft) dAngle = -1.0f;
        else if (e->key() == Qt::Key_BracketRight) dAngle = 1.0f;

        if (dx != 0 || dy != 0 || dScale != 0.0f || dAngle != 0.0f) {
            m_doc->selection.setImage(m_selectTransformBefore.copy());
            QRectF selBounds = m_doc->selection.bounds();
            float centerX = selBounds.center().x();
            float centerY = selBounds.center().y();
            float scaleX = 1.0f + dScale;
            float scaleY = 1.0f + dScale;
            // Apply translate via mask shift, or re-apply transform
            if (dScale != 0.0f || dAngle != 0.0f)
                m_doc->selection.applyTransform(scaleX, scaleY, dAngle,
                    static_cast<int>(centerX), static_cast<int>(centerY));
            if (dx != 0 || dy != 0)
                m_doc->selection.translate(dx, dy);
            m_doc->selection.setActive(!m_doc->selection.isEmpty());
            markSelectMaskDirty();
            update();
            return;
        }
    }

    // Escape cancels selection, box selection, or crop
    if (e->key() == Qt::Key_Escape) {
        if (m_distortActive) {
            cancelDistort();
            return;
        }
        if (m_freeTransformActive) {
            cancelFreeTransform();
            return;
        }
        if (m_boxSelecting) {
            m_boxSelecting = false;
            update();
            return;
        }
        if (m_currentTool == Tool::Shape && m_shapeDragging) {
            cancelShapeDrag();
            return;
        }
        if (m_currentTool == Tool::Crop && m_cropActive) {
            resetCrop();
            update();
            return;
        }
        if (m_doc->selection.active() && m_currentTool == Tool::Select && !m_transformingSelection) {
            QImage before = m_doc->selection.image().copy();
            m_doc->selection.clear();
            m_doc->selection.setActive(false);
            markSelectMaskDirty();
            if (m_controller) {
                m_controller->history().push(std::make_unique<SelectionCommand>(
                    m_doc, before, m_doc->selection.image().copy(),
                    true, false, "deselect"));
                emit m_controller->selectionChanged();
            }
            update();
            return;
        }
        // Last: step out one hierarchy level, or clear the object selection
        // when already at the document root. ImageController::exitGroup()
        // decides which — it is the same question, answered in one place.
        // Deliberately below every gesture-cancel branch above: Esc must
        // abandon an in-progress drag before it starts navigating.
        if (m_controller
            && (m_doc->editingGroup() || !m_doc->selectedFlatIndices.empty())) {
            m_controller->exitGroup();
            invalidateMultiOutlineCache();
            update();
            return;
        }
    }

    // Enter commits crop
    if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
        if (m_distortActive) {
            commitDistort();
            return;
        }
        if (m_freeTransformActive) {
            commitFreeTransform();
            return;
        }
        if (m_currentTool == Tool::Crop && m_cropActive) {
            commitCropAction();
            return;
        }
    }

    if (e->key() == Qt::Key_Delete || e->key() == Qt::Key_Backspace) {
        if (m_currentTool == Tool::Text) {
            return;
        }
        // With selection: delete pixels; without: delete layer(s)
        if (m_controller && m_doc->selection.active() && !m_doc->selection.isEmpty()) {
            m_controller->executeTool("delete_selected", {});
        } else if (m_controller) {
            m_controller->removeSelectedNodes();
        }
        return;
    }

    // Move Tool: nudge active/selected layer(s) with arrow keys (1px, or Shift=10px)
    if (m_currentTool == Tool::Move && !m_freeTransformActive && m_doc && m_controller) {
        const bool isArrow = e->key() == Qt::Key_Left || e->key() == Qt::Key_Right
                          || e->key() == Qt::Key_Up   || e->key() == Qt::Key_Down;
        if (isArrow) {
            const int step = (e->modifiers() & Qt::ShiftModifier) ? 10 : 1;
            int dx = 0, dy = 0;
            if      (e->key() == Qt::Key_Left)  dx = -step;
            else if (e->key() == Qt::Key_Right) dx =  step;
            else if (e->key() == Qt::Key_Up)    dy = -step;
            else if (e->key() == Qt::Key_Down)  dy =  step;

            const auto nudgeIndices = collectTransformableSelectedIndices(false);
            std::vector<int> validIndices;
            std::vector<QTransform> beforeXfs, afterXfs;
            for (int idx : nudgeIndices) {
                auto* node = m_doc->nodeAt(idx);
                if (!node) continue;
                validIndices.push_back(idx);
                beforeXfs.push_back(node->transform);
                translateNodeByDocumentDelta(node, QPointF(dx, dy));
                // dx/dy are whole pixels, so this only matters for a layer that
                // was already off-grid: the nudge then also realigns it instead
                // of carrying the fractional offset (and its softness) along.
                snapNodeToPixelGrid(node);
                afterXfs.push_back(node->transform);
            }
            if (!validIndices.empty())
                m_controller->setNodeTransforms(validIndices, afterXfs, beforeXfs);
            e->accept();
            return;
        }
    }

    // "\" (rubylith overlay) is owned by the ShortcutManager dispatcher
    // (canvas.edit_mask), which the qApp event filter resolves before this
    // handler runs.
    switch (e->key()) {
    default: {
        // Check ShortcutManager for tool keys
        auto* scMgr = ShortcutManager::instance();
        struct ToolShortcut {
            const char* id;
            Tool tool;
            int selectType = -1;
        };
        static constexpr ToolShortcut toolShortcuts[] = {
            {"tool.move",          Tool::Move},
            {"tool.select",        Tool::Select},
            {"tool.selection.marquee_rect",    Tool::Select, static_cast<int>(SelectType::Rectangular)},
            {"tool.selection.marquee_ellipse", Tool::Select, static_cast<int>(SelectType::Elliptical)},
            {"tool.selection.lasso",           Tool::Select, static_cast<int>(SelectType::Lasso)},
            {"tool.selection.polygonal_lasso", Tool::Select, static_cast<int>(SelectType::PolygonalLasso)},
            {"tool.selection.magnetic_lasso",  Tool::Select, static_cast<int>(SelectType::MagneticLasso)},
            {"tool.selection.quick_selection", Tool::Select, static_cast<int>(SelectType::QuickSelect)},
            {"tool.selection.magic_wand",      Tool::Select, static_cast<int>(SelectType::MagicWand)},
            {"tool.zoom",          Tool::Zoom},
            {"tool.hand",          Tool::Hand},
            {"tool.text",          Tool::Text},
            {"tool.crop",          Tool::Crop},
            {"tool.fill_bucket",   Tool::FillBucket},
            {"tool.eyedropper",    Tool::Eyedropper},
            {"tool.shape",         Tool::Shape},
            {"tool.gradient",      Tool::Gradient},
            {"tool.skew",          Tool::Skew},
            {"tool.pen",           Tool::Pen},
            {"tool.node",          Tool::Node},
            {"tool.measure",       Tool::Measure},
            {"tool.goto_position", Tool::GoToPosition},
        };
        QKeySequence keySeq(e->modifiers() | e->key());
        bool handled = false;
        for (const auto& toolShortcut : toolShortcuts) {
            QKeySequence seq = scMgr->currentShortcut(QString::fromLatin1(toolShortcut.id));
            if (!seq.isEmpty() && seq == keySeq) {
                setTool(toolShortcut.tool);
                if (toolShortcut.selectType >= 0)
                    setSelectType(static_cast<SelectType>(toolShortcut.selectType));
                handled = true;
                break;
            }
        }
        if (!handled)
            QOpenGLWidget::keyPressEvent(e);
        break;
    }
    }
}

void CanvasView::setSelectType(SelectType t)
{
    // Discard any in-progress polygon when switching to another selection type.
    if (m_polyLassoDrawing && t != SelectType::PolygonalLasso)
        cancelPolyLasso();
    const bool changed = m_selectType != t;
    m_selectType = t;
    // Show/hide the radius cursor immediately when entering/leaving Quick
    // Selection (instead of waiting for the next mouse move).
    updateSelectRadiusOverlay();
    updateToolCursor();
    if (changed)
        emit selectTypeChanged(static_cast<int>(m_selectType));
}

void CanvasView::polyLassoMousePress(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton)
        return;

    const QPointF docPos = screenToDocument(e->position());

    if (!m_polyLassoDrawing) {
        // Capture the combine mode once, at the first click; Shift afterwards is
        // reserved for the 45-degree constraint while drawing.
        const Qt::KeyboardModifiers mods = e->modifiers();
        if ((mods & Qt::ShiftModifier) && (mods & Qt::AltModifier))
            m_polyLassoMode = SelectMode::Intersect;
        else if (mods & Qt::ShiftModifier)
            m_polyLassoMode = SelectMode::Add;
        else if (mods & Qt::AltModifier)
            m_polyLassoMode = SelectMode::Subtract;
        else
            m_polyLassoMode = SelectMode::Replace;

        m_polyLassoDrawing = true;
        m_polyLassoCanClose = false;
        m_polyLassoPoints.clear();
        m_polyLassoPoints.push_back(docPos);
        m_polyLassoPreviewDoc = docPos;
        setFocus();
        updatePolyLassoOverlay();
        return;
    }

    // Already drawing: a click near the first vertex (with 3+ points) closes the
    // polygon; otherwise it adds a new vertex.
    if (m_polyLassoPoints.size() >= 3) {
        QPointF firstScreen = documentToScreen(m_polyLassoPoints.front());
        QPointF d = firstScreen - e->position();
        if (std::sqrt(d.x() * d.x() + d.y() * d.y()) <= 8.0) {
            finalizePolyLasso();
            return;
        }
    }

    QPointF pt = docPos;
    if ((e->modifiers() & Qt::ShiftModifier) && !m_polyLassoPoints.empty())
        pt = constrainAngle45(m_polyLassoPoints.back(), pt);

    // Reject duplicate consecutive vertices.
    if (m_polyLassoPoints.empty() || pt != m_polyLassoPoints.back())
        m_polyLassoPoints.push_back(pt);
    m_polyLassoPreviewDoc = pt;
    updatePolyLassoOverlay();
}

void CanvasView::finalizePolyLasso()
{
    m_polyLassoDrawing = false;
    m_polyLassoCanClose = false;
    if (m_polyLassoPoints.size() >= 3) {
        m_doc->selection.setPolygon(m_polyLassoPoints, m_polyLassoMode,
                                    m_selectAntiAlias);
        m_doc->selection.setActive(true);
        markSelectMaskDirty();
        pushSelectionGestureUndo("polygonal_lasso");
    }
    m_polyLassoPoints.clear();
    if (m_selectDragOverlay)
        m_selectDragOverlay->finish();
    update();
}

void CanvasView::cancelPolyLasso()
{
    m_polyLassoDrawing = false;
    m_polyLassoCanClose = false;
    m_polyLassoPoints.clear();
    if (m_selectDragOverlay)
        m_selectDragOverlay->finish();
    update();
}

void CanvasView::updatePolyLassoOverlay()
{
    if (!m_selectDragOverlay) {
        update();
        return;
    }
    QVector<QPointF> screenPts;
    screenPts.reserve(static_cast<int>(m_polyLassoPoints.size()));
    for (const QPointF& pt : m_polyLassoPoints)
        screenPts.push_back(documentToScreen(pt));
    m_selectDragOverlay->setPolyLasso(screenPts,
                                      documentToScreen(m_polyLassoPreviewDoc),
                                      m_polyLassoCanClose);
}

// True if any visible Normal-Mode (stack) adjustment uses a non-Normal blend
// mode. The GPU per-layer preview applies every adjustment *parameter* exactly
// like the CPU apply() (curves/colour-balance/hue-sat LUTs, opacity, mask,
// preserve-luminosity, colorize), but it draws a non-Normal blend on the
// adjustment node itself as Normal (a documented LayerCompositor limit). Only
// stack adjustments hit that path — Single-Layer-Mode (clipped) adjustments are
// baked into the parent's effected texture by the CPU, so the walk descends into
// Groups but never into Layer children, mirroring treeHasStackAdjustment().
static bool hasBlendedStackAdjustment(
    const std::vector<std::unique_ptr<LayerTreeNode>>& nodes)
{
    for (const auto& n : nodes) {
        if (!n->visible) continue;
        if (n->isAdjustmentLayer() && n->blendMode != BlendMode::Normal)
            return true;
        if (n->type == LayerTreeNode::Type::Group
            && hasBlendedStackAdjustment(n->children))
            return true;
    }
    return false;
}

void CanvasView::setAdjustmentLiveEdit(bool on)
{
    // Keep the CPU projection (visual source of truth) for the rare case the GPU
    // preview can't reproduce — a non-Normal blend on a stack adjustment — so the
    // drag preview never diverges from the committed result.
    if (on && m_doc && hasBlendedStackAdjustment(m_doc->roots))
        on = false;
    if (m_adjustmentLiveEdit == on)
        return;
    m_adjustmentLiveEdit = on;
    // Flip the render path for the next frame: while live (true) the GPU
    // per-layer compositor previews the adjustment cheaply; on commit (false)
    // the canvas falls back to the cached CPU projection, which has just
    // recomposited the final-quality result.
    update();
}

void CanvasView::setCurvesPickMode(int mode)
{
    if (m_curvesPickMode == mode)
        return;
    m_curvesPickMode = mode;
    if (mode != 4)
        m_curvesTargetDragging = false;
    if (mode != 0)
        setCursor(Qt::CrossCursor);
    else
        unsetCursor();
}

void CanvasView::setHueSatPickMode(int mode)
{
    if (m_hueSatPickMode == mode)
        return;
    m_hueSatPickMode = mode;
    if (mode == 0)
        m_hueSatDragging = false;
    if (mode != 0)
        setCursor(Qt::CrossCursor);
    else
        unsetCursor();
}

void CanvasView::setColorPickArmed(bool armed)
{
    if (m_colorPickArmed == armed)
        return;
    m_colorPickArmed = armed;
    m_colorPickDragging = false;
    if (armed) {
        // The eyedropper cursor, not Qt::CrossCursor: the pick samples pixels
        // exactly like the Eyedropper tool, so it should look like it too.
        setViewportCursor(m_cursors[static_cast<int>(Tool::Eyedropper)]);
    } else {
        hideEyedropperReadout();
        updateToolCursor();
        update();
    }
}

void CanvasView::mousePressEvent(QMouseEvent* e)
{
    // Drop the OS's synthetic pen-mouse twin: tabletEvent already drove this input.
    if (!m_synthesizingMouseFromTablet && isPenSyntheticMouse(e)) {
        e->accept();
        return;
    }
    if (!m_synthesizingMouseFromTablet) {
        PointerInputEvent me = CanvasInputMapper::fromMouseEvent(e, PointerPhase::Press);
        m_inputState.noteMouseEvent(me);
    }
    // A new interaction takes over from a leftover wheel-pan glide immediately,
    // the same way touching a surface stops inertial scrolling elsewhere.
    cancelPanAnimation();
    // Space-bar temporary Hand: while Space is held, a left-drag pans the view
    // regardless of the active tool — without switching tools, so a crop /
    // transform / text session in progress is preserved. The generic m_panning
    // path (mouseMove / mouseRelease) finishes the gesture.
    if (m_spacePanActive && e->button() == Qt::LeftButton) {
        m_panning = true;
        m_rightButtonDown = false;
        m_lastMousePos = e->position();
        setCursor(Qt::ClosedHandCursor);
        e->accept();
        return;
    }

    // A colour dialog's eyedropper is armed: sample the pixel under the cursor and
    // keep sampling while the button is held, so dragging over the image previews
    // every colour it crosses. The press is consumed — the active tool must not
    // paint, select or move anything while the user is picking a colour.
    if (m_colorPickArmed && e->button() == Qt::LeftButton && m_doc) {
        m_colorPickDragging = true;
        const QColor sampled = eyedropperSampleColor(e->position());
        updateEyedropperReadout(e->position(), sampled);
        if (sampled.isValid())
            emit colorPickSampled(sampled);
        e->accept();
        return;
    }

    // Curves editor eyedropper/target: report the document-space click position.
    // The editor samples its own input composite (with the curves layer bypassed)
    // so picks read the curve's INPUT and never accumulate the curve's own effect.
    // Black/gray/white (1/2/3) are one-shot; target (4) starts a drag session and
    // stays armed. Fires regardless of the active tool.
    if (m_curvesPickMode != 0 && e->button() == Qt::LeftButton && m_doc) {
        const QPointF docPos = screenToDocument(e->position());
        if (m_curvesPickMode == 4) {
            m_curvesTargetDragging = true;
            m_curvesTargetStartY = e->position().y();
            emit curvesTargetBegan(docPos);
        } else {
            const int mode = m_curvesPickMode;
            setCurvesPickMode(0);
            emit curvesPickRequested(docPos, mode);
        }
        e->accept();
        return;
    }

    // Hue/Saturation editor eyedropper: report the document-space click. The
    // editor samples its bypassed INPUT composite there. Main (1) is one-shot
    // and stays armed; add/subtract (2/3) open a press-drag-release gesture so
    // a drag can sample many hues but commits a single undo step.
    if (m_hueSatPickMode != 0 && e->button() == Qt::LeftButton && m_doc) {
        const QPointF docPos = screenToDocument(e->position());
        if (m_hueSatPickMode == 1) {
            emit hueSatPickClicked(docPos, 1);
        } else {
            m_hueSatDragging = true;
            emit hueSatPickDragBegan(docPos, m_hueSatPickMode);
        }
        e->accept();
        return;
    }

    // AI Object Selection: a left press starts a click/box gesture (the heavy SAM
    // inference runs async on release). Right/middle still pan via the block below.
    // Canvas input is dispatched to the EFFECTIVE tool: when a contextual override
    // is armed (e.g. Alt over a paint tool → Eyedropper) the press is processed by
    // the override, while the selected tool and toolbar stay put.
    const Tool tool = effectiveTool();

    if (e->button() == Qt::MiddleButton) {
        m_panning = true;
        m_lastMousePos = e->position();
        setCursor(Qt::ClosedHandCursor);
        return;
    }

    if (e->button() == Qt::RightButton && tool != Tool::Eyedropper) {
        m_rightButtonDown = true;
        m_rightPressPos = e->position();
        return;
    }

    if (e->button() != Qt::LeftButton && e->button() != Qt::RightButton) return;
    if (e->button() != Qt::LeftButton && tool != Tool::Eyedropper) return;

    if (e->button() == Qt::LeftButton
        && beginGuideInteraction(canvasToRulerOverlayPoint(e->position())))
        return;

    if (tool == Tool::Zoom) {
        // Ladder step (Alt = out), matching the wheel and the zoom buttons —
        // anchored on the click, since picking the spot to magnify is the whole
        // point of clicking with this tool.
        stepZoomAnimated((e->modifiers() & Qt::AltModifier) ? -1 : 1, e->position());
        return;
    }

    if (tool == Tool::Hand) {
        m_panning = true;
        m_lastMousePos = e->position();
        setCursor(Qt::ClosedHandCursor);
        return;
    }

    if (tool == Tool::Crop) {
        m_cropDragging = true;
        m_cropHandle = cropHandleAtScreen(e->position());
        if (m_cropHandle == CropHandleId::None)
            setCursor(m_cursors[static_cast<int>(Tool::Crop)]);
        else
            setCursor(cropCursorForHandle(m_cropHandle));
        m_cropDragStart = e->position();
        m_cropDragOrigRect = m_cropRect;
        m_cropRotating = false;

        if (m_cropHandle == CropHandleId::None) {
            // Click outside arms a new crop rect, but does not replace the current
            // rect until the pointer actually moves.
            QPointF ndcStart = screenToCanvasNdc(e->position());
            ndcStart.setX(std::clamp(static_cast<float>(ndcStart.x()), -1.0f, 1.0f));
            ndcStart.setY(std::clamp(static_cast<float>(ndcStart.y()), -1.0f, 1.0f));
        }
        update();
        return;
    }

    if (tool == Tool::Text) {
        if (m_textToolState == TextToolState::Editing) {
            int hitIndex = pickLayerAtScreenPos(e->position());
            auto* node = hitIndex >= 0 ? m_doc->nodeAt(hitIndex) : nullptr;
            if (node && node->layer && node->layer->textData) {
                if (m_contextualTextEdit && hitIndex != m_textLayerIndex) {
                    finishContextualTextEdit();
                    m_controller->setActiveNode(hitIndex);
                    update();
                    return;
                }
                m_textLayerIndex = hitIndex;
                m_controller->setActiveNode(hitIndex);
                int charIndex = textLayerCharAt(node, e->position());
                if (e->modifiers() & Qt::ShiftModifier) {
                    // Shift+Click extends the selection from the existing anchor.
                    int anchor = m_textEditor.hasSelection()
                        ? m_textEditor.selStart() : m_textEditor.cursorPos();
                    m_textDragStart = anchor;
                    m_textEditor.setSelection(anchor, charIndex);
                    m_textEditor.setCursorPos(charIndex);
                } else {
                    m_textDragStart = charIndex;
                    m_textEditor.clearSelection();
                    m_textEditor.setCursorPos(charIndex);
                }
                rerenderTextLayer();
                updateToolCursor();
            } else {
                const bool contextual = m_contextualTextEdit;
                if (contextual)
                    finishContextualTextEdit();
                else
                    commitTextEdit();
                // A click outside contextual text editing becomes an ordinary
                // selection click instead of being discarded while the tool
                // transitions back to Move.
                m_controller->setActiveNode(hitIndex);
                update();
                return;
            }
        } else {
            int hitIndex = pickLayerAtScreenPos(e->position());
            auto* hitNode = hitIndex >= 0 ? m_doc->nodeAt(hitIndex) : nullptr;
            if (hitNode && hitNode->layer && hitNode->layer->textData
                && !hitNode->canEditContent()) {
                // Locked content: allow selecting the layer, but not editing it.
                m_controller->setActiveNode(hitIndex);
                emit m_controller->operationBlocked(
                    tr("The content of this text layer is locked."));
                update();
                return;
            }
            if (hitNode && hitNode->layer && hitNode->layer->textData) {
                m_textLayerIndex = hitIndex;
                m_textBeforeSnapshot = *hitNode->layer->textData;
                m_textBeforeTransform = hitNode->transform;
                m_controller->setActiveNode(hitIndex);
                m_textToolState = TextToolState::Editing;
                m_textEditor.beginEdit(hitNode->layer->textData.get());
                m_textEditor.setCursorPos(textLayerCharAt(hitNode, e->position()));
                rerenderTextLayer();
                updateToolCursor();
            } else {
                m_textToolState = TextToolState::Creating;
                m_textCreateStart = e->position();
                m_textCreatingBox = false;
                if (m_selectDragOverlay)
                    m_selectDragOverlay->beginRect(e->position(), false);
            }
        }
        return;
    }

    if (tool == Tool::Shape) {
        // Alt is already "draw from centre" for this tool, so it is NOT the
        // snap-suspend modifier here — the toggles are the way to turn
        // snapping off while drawing.
        const QPointF ndcStart = snapCanvasNdcPoint(screenToCanvasNdc(e->position()),
                                                    e->modifiers() & ~Qt::AltModifier);
        beginShapeDrag(ndcStart);
        return;
    }

    if (tool == Tool::Pen) {
        beginPenPoint(e->position());
        return;
    }

    if (tool == Tool::Node) {
        beginNodeInteraction(e->position(), e->modifiers());
        return;
    }

    // Above the empty-document bail-out below: measuring the bed, or the
    // margin around where a part will go, is a legitimate thing to do before
    // there is any geometry at all.
    if (tool == Tool::Measure) {
        if (e->button() == Qt::LeftButton)
            beginMeasureProbe(e->position(), e->modifiers());
        return;
    }

    // Above the empty-document bail-out for the same reason: aiming the head
    // at a corner of the bed is a legitimate thing to do before anything is
    // drawn. No snapping either -- the point of this tool is the spot on the
    // MATERIAL the operator is looking at, which the geometry on screen has
    // no authority over.
    if (tool == Tool::GoToPosition) {
        if (e->button() == Qt::LeftButton) {
            m_goToAimScreen = e->position();
            if (const auto target = goToPositionTargetAt(e->position()))
                emit goToPositionRequested(*target);
            updateGoToPositionOverlay();
        }
        return;
    }

    if (m_doc->flatCount() == 0) {
        if (tool == Tool::Move && m_controller) {
            m_controller->setActiveNode(-1);
            update();
        }
        // Fill Bucket and Gradient still auto-create a layer on an empty
        // document (handled further down via ensurePaintTargetLayer) — every
        // other tool requires an existing layer and bails out here.
        if (tool != Tool::FillBucket && tool != Tool::Gradient)
            return;
    }

    // Distort/Perspective (Skew tool) owns all mouse handling while active: a
    // press either grabs a corner handle or is ignored (commit is explicit).
    if (tool == Tool::Skew && m_distortActive) {
        if (e->button() == Qt::LeftButton)
            distortMousePress(e);
        return;
    }

    if (tool == Tool::Move) {
        // Always reset multi-move cache at the beginning of a new move gesture.
        m_multiMoveIndices.clear();
        m_multiMoveStartTransforms.clear();
        clearSnapBoundsCache();

        auto* activeNode = m_doc->activeNode();
        bool activeIsGroup = activeNode
            && activeNode->type == LayerTreeNode::Type::Group;
        bool onHandle = false;
        bool insideBody = false;
        m_handleModeStepPending = false;
        const bool transformControlsVisible = m_showTransformControls || m_freeTransformActive;

        if (transformControlsVisible && activeNode
            && (activeNode->layer || activeIsGroup)) {
            QPolygonF corners;
            if (m_doc->selectedFlatIndices.size() > 1) {
                // Shared multi-selection frame (layers AND groups). When the
                // cached outline doesn't match the selection, recompute it from
                // every transformable participant — same code path paintGL uses,
                // so the drawn box and the grabbed box always agree.
                if (!multiOutlineMatchesSelection())
                    computeMultiSelectionBbox();
                if (m_multiResizeGroupBboxValid) {
                    QPointF metric(std::max(1e-6, m_canvasHalfExtents.x() * std::max(1, size().width())),
                                   std::max(1e-6, m_canvasHalfExtents.y() * std::max(1, size().height())));
                    QTransform groupXf = TransformController::composeVisual(
                        m_multiResizeGroupBboxHw * metric.x(),
                        m_multiResizeGroupBboxHh * metric.y(),
                        QPointF(m_multiResizeGroupBboxCenter.x() * metric.x(),
                                m_multiResizeGroupBboxCenter.y() * metric.y()),
                        m_multiResizeGroupBboxRotation,
                        m_canvasHalfExtents,
                        size(),
                        m_multiResizeGroupBboxShear);
                    corners = TransformController::cornersFromTransform(groupXf);

                    m_multiResizeGroupStartCenterVis = QPointF(
                        m_multiResizeGroupBboxCenter.x() * metric.x(),
                        m_multiResizeGroupBboxCenter.y() * metric.y());
                    m_multiResizeGroupStartHwVis = m_multiResizeGroupBboxHw * metric.x();
                    m_multiResizeGroupStartHhVis = m_multiResizeGroupBboxHh * metric.y();
                }
                // No transformable participant → corners stays empty, so the
                // handle/rotate hit-tests below fail and the press falls
                // through to move/auto-select.
            } else if (activeIsGroup) {
                // Single group: the transform is applied to the group node itself
                // (children follow via accumulatedTransform). The start frame is
                // the group's fresh visual frame (local-AABB × accumulated), which
                // carries the group's current rotation/scale — same model as a
                // single layer's frame, so resize-after-rotate behaves identically.
                m_groupTransformStart = activeNode->transform;
                m_groupParentAccum = QTransform();
                for (auto* p = activeNode->parent; p; p = p->parent)
                    m_groupParentAccum = m_groupParentAccum * p->transform;

                // The group transforms as a single node — the per-leaf multi-resize
                // loops must never fire for it.
                m_multiResizeIndices.clear();
                m_multiResizeStartTransforms.clear();

                bool gok = false;
                const QTransform gf = groupFrameTransform(activeNode, &gok);
                if (gok) {
                    corners = TransformController::cornersFromTransform(gf);
                    float gHw, gHh, gRot, gShear; QPointF gC;
                    TransformController::decomposeVisual(gf, m_canvasHalfExtents,
                                                         size(), gHw, gHh, gC, gRot,
                                                         &gShear);
                    QPointF metric(std::max(1e-6, m_canvasHalfExtents.x() * std::max(1, size().width())),
                                   std::max(1e-6, m_canvasHalfExtents.y() * std::max(1, size().height())));
                    m_multiResizeGroupBboxCenter = QPointF(gC.x() / metric.x(),
                                                           gC.y() / metric.y());
                    m_multiResizeGroupBboxHw = gHw / metric.x();
                    m_multiResizeGroupBboxHh = gHh / metric.y();
                    m_multiResizeGroupBboxRotation = gRot;
                    m_multiResizeGroupBboxShear = gShear;
                    m_multiResizeGroupBboxValid = true;
                    m_multiResizeGroupStartCenterVis = gC;
                    m_multiResizeGroupStartHwVis = gHw;
                    m_multiResizeGroupStartHhVis = gHh;
                } else {
                }
            } else {
                corners = TransformController::cornersFromNode(activeNode, m_doc->size);
            }
            QPointF screenPos = e->position();

            float ndcX = 2.0f * static_cast<float>(screenPos.x()) / width() - 1.0f;
            float ndcY = 1.0f - 2.0f * static_cast<float>(screenPos.y()) / height();

            // Transform corners from canvas-NDC to screen-NDC
            QMatrix4x4 mvp;
            mvp.translate(m_doc->panOffset.x(), m_doc->panOffset.y());
            mvp.scale(m_doc->zoom);
            mvp.scale(m_canvasHalfExtents.x(), m_canvasHalfExtents.y());

            QPolygonF screenCorners;
            for (auto& p : corners) {
                QVector4D v = mvp * QVector4D(static_cast<float>(p.x()),
                                               static_cast<float>(p.y()), 0, 1);
                screenCorners << QPointF(v.x(), v.y());
            }

            HandlePosition handle = TransformController::handleAt(
                screenPos, screenCorners, size());

            const bool canTransformSelection =
                m_doc->selectedFlatIndices.size() > 1
                    ? m_multiResizeGroupBboxValid
                    : activeNode->canTransform();
            if (handle != HandlePosition::None && handle != HandlePosition::Center) {
                onHandle = true;
                if (canTransformSelection) {
                    // The eight points serve both handle sets; the mode decides
                    // what grabbing one means. Corners rotate and sides shear in
                    // Rotate mode, both scale in Scale mode.
                    const HandleMode handleMode = activeHandleMode();
                    m_transformState.mode =
                        handleMode == HandleMode::Rotate
                            ? (TransformController::handleIsCorner(handle)
                                   ? InteractionMode::Rotating
                                   : InteractionMode::Shearing)
                            : InteractionMode::Resizing;
                    m_transformState.activeHandle = handle;
                    m_transformState.flatIndex = m_doc->activeFlatIndex;
                    m_transformState.startMouseScreen = screenPos;
                    m_transformState.startTransform = activeNode->transform;
                    // Per-gesture snapshot — but never overwrite the session
                    // snapshot while a free-transform session is open.
                    if (!m_freeTransformActive
                        && activeNode->layer && activeNode->layer->textData) {
                        m_textLayerIndex = m_doc->activeFlatIndex;
                        m_textBeforeSnapshot = *activeNode->layer->textData;
                        m_textBeforeTransform = activeNode->transform;
                    }

                    // World (accumulated) start frame, narrowed to the rendered
                    // box via visualFrameForNode(). This puts the scale anchor
                    // (and the rotate pivot) on the visible box corner; with the
                    // raw accumulated frame a sparsely-painted layer anchors at
                    // the full-base corner and jumps/shrinks on the first drag.
                    TransformController::decomposeVisual(
                        TransformController::visualFrameForNode(activeNode, m_doc->size),
                        m_canvasHalfExtents, size(),
                        m_transformState.startHw, m_transformState.startHh,
                        m_transformState.center, m_transformState.rotation,
                        &m_transformState.shear);

                    if (m_doc->selectedFlatIndices.size() > 1 || activeIsGroup) {
                        m_transformState.startHw = m_multiResizeGroupStartHwVis;
                        m_transformState.startHh = m_multiResizeGroupStartHhVis;
                        m_transformState.center = m_multiResizeGroupStartCenterVis;
                        m_transformState.rotation = m_multiResizeGroupBboxRotation;
                        m_transformState.shear = m_multiResizeGroupBboxShear;
                    }
                    float hx = 0, hy = 0;
                    switch (handle) {
                    case HandlePosition::TopLeft:      hx = -1; hy = -1; break;
                    case HandlePosition::Top:          hx =  0; hy = -1; break;
                    case HandlePosition::TopRight:     hx =  1; hy = -1; break;
                    case HandlePosition::Right:        hx =  1; hy =  0; break;
                    case HandlePosition::BottomRight:  hx =  1; hy =  1; break;
                    case HandlePosition::Bottom:       hx =  0; hy =  1; break;
                    case HandlePosition::BottomLeft:   hx = -1; hy =  1; break;
                    case HandlePosition::Left:         hx = -1; hy =  0; break;
                    default: break;
                    }

                    float a = m_transformState.rotation;
                    float c = std::cos(a);
                    float s = std::sin(a);
                    const float cornerX = m_transformState.startHw * hx
                        + m_transformState.shear * m_transformState.startHh * hy;
                    const float cornerY = m_transformState.startHh * hy;
                    m_transformState.anchorCanvas = m_transformState.center
                        - QPointF(c * cornerX - s * cornerY,
                                   s * cornerX + c * cornerY);

                    if (m_doc->selectedFlatIndices.size() > 1)
                        captureMultiResizeStartTransforms();

                    // Snapshot the bounds after multi-resize targets are
                    // captured so rotated multi-selection resizes measure the
                    // full selection rather than just activeNode().
                    m_resizeStartDocBounds = currentTransformDocumentBounds();

                    m_moving = true;
                    setCursor(TransformController::cursorForHandle(handle, handleMode));
                    update();
                    return;
                }
            }

            if (!onHandle) {
                insideBody = (handle == HandlePosition::Center);
            }
        }

        // ── Selection ────────────────────────────────────────────────────
        // Handles already returned above, so what is left is a click on
        // content, and the hierarchy decides what it means.
        //
        // The one case that must NOT re-resolve is a click inside the current
        // selection's own box with no modifier: that starts a MOVE of what is
        // already selected (a group as a unit, or a whole multi-selection).
        // Re-resolving there would collapse a multi-selection to one object
        // the moment the user tried to drag it.
        if (!onHandle) {
            const Qt::KeyboardModifiers mods = e->modifiers();
            const bool modified =
                (mods & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier)) != 0;
            const bool canTransformSelection =
                m_doc->selectedFlatIndices.size() > 1
                    ? m_multiResizeGroupBboxValid
                    : (activeNode && activeNode->canTransform());
            const bool draggingExistingSelection =
                insideBody && !modified && canTransformSelection
                && clickHitsSelection(e->position());

            // Pressing on what is already selected is the start of EITHER a
            // move or the click that steps the handle mode; only the release
            // can tell which, so arm it here and let the drag disarm it.
            m_handleModeStepPending = draggingExistingSelection;
            m_handleModeStepPressPos = e->position();

            if (!draggingExistingSelection) {
                setHandleModeForCurrentSelection(HandleMode::Scale);
                if (!m_autoSelect) {
                    // Auto-Select off keeps the Photoshop contract: a click
                    // moves whatever is already selected and never reselects.
                    // Only an unusable selection falls through to a box drag.
                    if (m_doc->selectedFlatIndices.empty()
                        || !m_doc->activeNode()
                        || (!activeIsGroup && !m_doc->activeNode()->layer)
                        || m_doc->activeNode()->isPositionLocked()) {
                        emit selectionInteractionStarted();
                        m_boxSelecting = true;
                        m_boxSelectStart = screenToCanvasNdc(e->position());
                        m_boxSelectCurrent = m_boxSelectStart;
                        update();
                        return;
                    }
                } else if (applyHierarchicalClick(e->position(), mods)) {
                    activeNode = m_doc->activeNode();
                    if (mods & Qt::ShiftModifier) {
                        // A shift-click is a selection edit, not the start of a
                        // drag — committing to a move here would nudge the set
                        // on the way to the next click.
                        invalidateMultiOutlineCache();
                        update();
                        return;
                    }
                } else {
                    // Nothing under the cursor. An unmodified click on empty
                    // canvas also steps back out of the group being edited,
                    // which is how every reference editor leaves isolation.
                    if (!modified && m_doc->editingGroup())
                        m_controller->exitGroup();
                    emit selectionInteractionStarted();
                    m_boxSelecting = true;
                    m_boxSelectStart = screenToCanvasNdc(e->position());
                    m_boxSelectCurrent = m_boxSelectStart;
                    update();
                    return;
                }
            }
        }

        // Auto-select above may have changed the active node — refresh so the
        // move setup below targets the right node (group vs layer).
        activeNode = m_doc->activeNode();
        activeIsGroup = activeNode
            && activeNode->type == LayerTreeNode::Type::Group;
        const bool singleGroupMove = activeIsSingleGroup();

        // Gather every transformable participant in the selection (layers and
        // groups alike). Only a single selected group takes the dedicated
        // single-group path; a multi-selection whose active node happens to be
        // a group (e.g. a CompoundPath) must still collect every member.
        if (m_doc && !singleGroupMove) {
            m_multiMoveIndices.clear();
            m_multiMoveStartTransforms.clear();
            auto moveIndices = collectTransformableSelectedIndices(false);
            for (int idx : moveIndices) {
                auto* node = m_doc->nodeAt(idx);
                if (!node) continue;
                m_multiMoveIndices.push_back(idx);
                m_multiMoveStartTransforms.push_back(node->transform);
            }
        }

        const bool canStartMove = activeNode
            && (singleGroupMove
                ? activeNode->canTransform()
                : (!m_multiMoveIndices.empty()
                   && (m_doc->selectedFlatIndices.size() > 1
                       || activeNode->layer)));
        if (canStartMove) {
            auto* active = m_doc->activeNode();
            m_transformState.mode = InteractionMode::Moving;
            m_transformState.flatIndex = m_doc->activeFlatIndex;
            m_transformState.startMouseScreen = e->position();
            m_transformState.startTransform = active->transform;
            if (m_doc->selectedFlatIndices.size() > 1 && multiOutlineMatchesSelection()) {
                QPointF metric(std::max(1e-6, m_canvasHalfExtents.x() * std::max(1, size().width())),
                               std::max(1e-6, m_canvasHalfExtents.y() * std::max(1, size().height())));
                m_multiResizeGroupStartCenterVis = QPointF(
                    m_multiResizeGroupBboxCenter.x() * metric.x(),
                    m_multiResizeGroupBboxCenter.y() * metric.y());
            }
            if (!m_freeTransformActive
                && active->layer && active->layer->textData) {
                m_textLayerIndex = m_doc->activeFlatIndex;
                m_textBeforeSnapshot = *active->layer->textData;
                m_textBeforeTransform = active->transform;
            }
            TransformController::decomposeVisual(active->transform,
                m_canvasHalfExtents, size(),
                m_transformState.startHw, m_transformState.startHh,
                m_transformState.center, m_transformState.rotation,
                &m_transformState.shear);
            m_moving = true;
            prepareSnapMoveBounds();
            setCursor(cursorutils::moveCursor());
        }
    }
    else if (tool == Tool::Gradient) {
        // Allow the drag to start even with no layer selected; the target pixel
        // layer is auto-created at apply time (endGradientDrag) so a bare click
        // that never drags leaves no empty layer behind.
        if (!m_doc || m_doc->size.isEmpty())
            return;
        beginGradientDrag(e->position());
    }
    else if (tool == Tool::FillBucket) {
        if (!m_doc || m_doc->size.isEmpty()) return;
        // Mask is the edit target: fill the mask (grayscale), not RGB pixels.
        // Requires an existing layer + mask; never auto-creates a pixel layer.
        // Bypasses checkDestructiveOp (a mask edit is not a pixel edit, and a
        // text/shape layer's mask is still fillable).
        {
            auto* node = m_doc->activeNode();
            auto* layer = m_doc->activeLayer();
            if (m_editingMask && node && layer
                && node->type == LayerTreeNode::Type::Layer && node->visible
                && !layer->maskImage.isNull() && m_controller) {
                const QPointF imgPos = screenToImage(e->position(), layer);
                const QPoint layerPos(static_cast<int>(std::floor(imgPos.x())),
                                      static_cast<int>(std::floor(imgPos.y())));
                m_controller->applyFillBucketToMask(layerPos, m_fillBucketColor,
                                                    m_fillBucketTolerance / 255.0f);
                return;
            }
        }
        // No editable pixel layer selected → auto-create one for this click,
        // grouped with the fill as a single "Fill" undo entry.
        if (!ensurePaintTargetLayer(tr("Fill"))) return;
        auto* node = m_doc->activeNode();
        auto* layer = m_doc->activeLayer();
        // Central gate: blocks Text/Shape and pixel-locked (Lock Image / Lock All).
        if (node && layer && node->type == LayerTreeNode::Type::Layer && node->visible
            && m_controller && m_controller->checkDestructiveOp(layer)) {
            fillBucket(e->position());
        }
        if (m_controller)
            m_controller->history().endMacro();   // no-op unless a layer was created
    }
    else if (tool == Tool::Eyedropper) {
        eyedropperSample(e->position(), e->button(), e->modifiers());
    }
    else if (tool == Tool::Select) {
        m_selectStart = screenToDocument(e->position());
        m_selectCurrent = m_selectStart;

        // While actively drawing a polygon, every left click is a vertex/close
        // action — never a rubber-band or move-selection gesture.
        if (m_selectType == SelectType::PolygonalLasso && m_polyLassoDrawing) {
            polyLassoMousePress(e);
            return;
        }

        if ((e->modifiers() & Qt::ShiftModifier) && (e->modifiers() & Qt::AltModifier))
            m_selectMode = SelectMode::Intersect;
        else if (e->modifiers() & Qt::ShiftModifier)
            m_selectMode = SelectMode::Add;
        else if (e->modifiers() & Qt::AltModifier)
            m_selectMode = SelectMode::Subtract;
        else
            m_selectMode = SelectMode::Replace;

        // Snapshot for the SelectionCommand pushed when this gesture commits
        // (move-selection and magic wand push their own commands).
        m_selectGestureBefore = m_doc->selection.image().copy();
        m_selectGestureBeforeActive = m_doc->selection.active();

        // Check if click is inside existing selection (move mode)
        bool insideSelection = false;
        if (m_selectMode == SelectMode::Replace && m_doc->selection.active() && !m_doc->selection.isEmpty()) {
            // Hit-test the pixel the click is in, not its neighbour: with
            // round(), a click in the right/bottom part of an edge pixel tested
            // the pixel outside the selection and started a new one instead of
            // moving it (and the reverse one pixel further out).
            const int sx = docPixelIndex(m_selectStart.x());
            const int sy = docPixelIndex(m_selectStart.y());
            insideSelection = m_doc->selection.isSelected(sx, sy);
        }

        if (insideSelection) {
            m_movingSelection = true;
            m_selectMoveStart = m_selectStart;
            m_selectMoveBefore = m_doc->selection.image().copy();
            m_selectMoveCurrentDelta = QPoint(0, 0);
            m_selectMoveBoundsBefore = m_doc->selection.bounds();
            if (m_selectDragOverlay)
                m_selectDragOverlay->setScreenRect(documentRectToScreen(m_selectMoveBoundsBefore));
        } else if (m_selectType == SelectType::PolygonalLasso) {
            // Not inside an existing selection → begin a new polygon. The lasso
            // is click-driven and manages its own combine mode / overlay.
            polyLassoMousePress(e);
            return;
        } else if (m_selectType == SelectType::Lasso || m_selectType == SelectType::MagneticLasso) {
            m_lassoDrawing = true;
            m_lassoPoints.clear();
            QPointF startPoint = m_selectStart;
            if (m_selectType == SelectType::MagneticLasso) {
                updateMagneticEdgeMap();
                startPoint = snapToEdge(m_selectStart);
            }
            m_lassoPoints.push_back(startPoint);
            if (m_selectDragOverlay)
                m_selectDragOverlay->beginLasso(documentToScreen(startPoint));
        } else if (m_selectType == SelectType::QuickSelect) {
            m_quickSelecting = true;
            m_quickSelectSrcImage = quickToolSourceImage(m_doc->activeLayer());
            if (m_selectMode == SelectMode::Replace) {
                m_doc->selection.clear();
            } else if (m_selectMode == SelectMode::Intersect) {
                // Intersect: dabs reveal the original selection where the
                // color matches instead of adding — start from empty and copy
                // original values back in doQuickSelectDab.
                m_quickSelectOriginal = m_doc->selection.image().copy();
                m_doc->selection.image().fill(0);
            }
            QRect dab = doQuickSelectDab(m_selectStart);
            // Activate immediately so the marching-ants overlay (which is gated
            // on selection.active()) renders the evolving selection during the
            // drag instead of only after mouse release.
            m_doc->selection.setActive(true);
            markSelectMaskDirty(dab);
            update();

        } else if (m_selectType == SelectType::MagicWand) {
            if (m_controller) {
                // Tool params are document coords (same convention as
                // select_rect); the handler maps doc→layer itself for
                // transformed layers. docPixelIndex, so the seed is the pixel
                // under the cursor rather than its right/bottom neighbour.
                QPointF docPos = screenToDocument(e->position());
                m_controller->executeTool("select_magic_wand", {
                    {"x", static_cast<double>(docPixelIndex(docPos.x()))},
                    {"y", static_cast<double>(docPixelIndex(docPos.y()))},
                    {"tolerance", static_cast<double>(m_quickSelectTolerance)},
                    {"contiguous", 1.0},
                    {"mode", static_cast<double>(static_cast<int>(m_selectMode))}
                });
            }
        } else {
            m_selectDragging = true;
            if (m_selectDragOverlay) {
                bool ellipse = m_selectType == SelectType::Elliptical;
                m_selectDragOverlay->beginRect(e->position(), ellipse);
            }
        }

        // Don't clear for type-specific handlers that manage their own clear
        bool selfClearing = (m_selectType == SelectType::MagicWand
                          || m_selectType == SelectType::QuickSelect
                          || m_selectType == SelectType::Lasso
                          || m_selectType == SelectType::MagneticLasso);
        if (!insideSelection && m_selectMode == SelectMode::Replace && !selfClearing)
            m_doc->selection.clear();

        if (!m_selectDragging && !m_lassoDrawing)
            update();
    }
}

void CanvasView::mouseMoveEvent(QMouseEvent* e)
{
    // A colour dialog's eyedropper owns the pointer while it is armed: a held
    // drag keeps sampling, and a plain hover only moves the read-out so the user
    // can see what the next click would pick.
    if (m_colorPickArmed) {
        const QColor sampled = eyedropperSampleColor(e->position());
        updateEyedropperReadout(e->position(), sampled);
        if (m_colorPickDragging && sampled.isValid())
            emit colorPickSampled(sampled);
        update();
        e->accept();
        return;
    }
    if (m_curvesTargetDragging) {
        emit curvesTargetDragged(
            static_cast<int>(m_curvesTargetStartY - e->position().y()));
        e->accept();
        return;
    }
    if (m_hueSatDragging) {
        emit hueSatPickDragMoved(screenToDocument(e->position()));
        e->accept();
        return;
    }
    // Drop the OS's synthetic pen-mouse twin: tabletEvent already drove this input.
    if (!m_synthesizingMouseFromTablet && isPenSyntheticMouse(e)) {
        e->accept();
        return;
    }
    // Safety net for the contextual override: a modifier may have been pressed or
    // released while the canvas lacked key focus, so re-resolve it here. Cheap and
    // a no-op when the override is unchanged.
    refreshTemporaryOverride();
    if (!m_synthesizingMouseFromTablet) {
        // Record real mouse activity. Past the synthetic-mouse window this hands
        // the active device back to the mouse so painting resumes normally after
        // the pen is set down (acceptance criterion 14).
        PointerInputEvent me = CanvasInputMapper::fromMouseEvent(e, PointerPhase::Move);
        m_inputState.noteMouseEvent(me);
    }
    // Don't let a synthetic mouse-move (the OS twin of a pen move) drag the
    // cursor anchor away from where the pen put it.
    if (!m_inputState.shouldIgnoreSyntheticMouse())
        m_lastScreenPos = e->position();
    if (m_rulerGuideOverlay && m_doc) {
        const QPointF overlayPos = canvasToRulerOverlayPoint(e->position());
        const QPointF docPos = m_rulerGuideOverlay->screenToDocument(overlayPos);
        const bool overCanvas = docPos.x() >= 0.0 && docPos.y() >= 0.0
            && docPos.x() <= m_doc->size.width()
            && docPos.y() <= m_doc->size.height();
        m_rulerGuideOverlay->setMouseDocumentPos(docPos, overCanvas);
    }

    if (m_guideDragging) {
        updateGuideInteraction(canvasToRulerOverlayPoint(e->position()));
        return;
    }

    if (m_panning) {
        QPointF delta = e->position() - m_lastMousePos;

        float ndcX = 2.0f * static_cast<float>(delta.x()) / width();
        float ndcY = -2.0f * static_cast<float>(delta.y()) / height();

        m_doc->panOffset.rx() += ndcX;
        m_doc->panOffset.ry() += ndcY;
        clampPanOffset();

        m_lastMousePos = e->position();
        update();
        return;
    }

    if (m_currentTool == Tool::Skew && m_distortActive) {
        distortMouseMove(e);
        return;
    }

    if (m_currentTool == Tool::Shape && m_shapeDragging) {
        const QPointF ndcCurrent = snapCanvasNdcPoint(screenToCanvasNdc(e->position()),
                                                      e->modifiers() & ~Qt::AltModifier);
        updateShapeDrag(ndcCurrent, e->modifiers());
        return;
    }

    if (m_currentTool == Tool::Measure) {
        if (m_measureDragging)
            updateMeasureProbe(e->position(), e->modifiers());
        else
            updateMeasureHover(e->position());
        return;
    }

    if (m_currentTool == Tool::GoToPosition) {
        m_goToAimScreen = e->position();
        updateGoToPositionOverlay();
        return;
    }

    if (m_currentTool == Tool::Pen) {
        if (m_penDraggingPoint) {
            // A handle drag shapes a curve; there is no reference geometry a
            // control point should be pulled onto, so it is left alone.
            updatePenPoint(e->position());
        } else if (m_penActive) {
            const QPointF preview = snapScreenPoint(e->position(), e->modifiers());
            m_penPreviewLocal = screenToActivePathLocal(preview);
            updatePathOverlay(preview);
        }
        return;
    }

    if (m_currentTool == Tool::Node) {
        if (m_pathNodeDragging || m_pathHandleDragging)
            updateNodeInteraction(e->position());
        else if (m_boxSelecting) {
            m_boxSelectCurrent = screenToCanvasNdc(e->position());
            update();
        }
        return;
    }

    if (m_currentTool == Tool::Text && m_textToolState == TextToolState::Creating) {
        m_textCreatingBox = true;
        if (m_selectDragOverlay)
            m_selectDragOverlay->updateRect(e->position());
        update();
        return;
    }

    if (m_currentTool == Tool::Text && m_textToolState == TextToolState::Editing) {
        if (e->buttons() & Qt::LeftButton) {
            auto* node = m_doc ? m_doc->nodeAt(m_textLayerIndex) : nullptr;
            if (node && node->layer && node->layer->textData) {
                int charIndex = textLayerCharAt(node, e->position());
                if (m_textDragStart >= 0)
                    m_textEditor.setSelection(m_textDragStart, charIndex);
                m_textEditor.setCursorPos(charIndex);
                rerenderTextLayer();
            }
        }
        return;
    }

    if (m_boxSelecting) {
        m_boxSelectCurrent = screenToCanvasNdc(e->position());
        update();
        return;
    }

    if (m_moving && m_transformState.mode != InteractionMode::Idle) {
        auto* movingNode = m_doc->activeNode();
        const bool movingGroup = movingNode
            && movingNode->type == LayerTreeNode::Type::Group;
        const bool hasMultiTargets =
            !m_multiMoveIndices.empty() || !m_multiResizeIndices.empty();
        if (!hasMultiTargets && (!movingNode || (!movingNode->layer && !movingGroup))) {
            m_transformState.mode = InteractionMode::Idle;
            m_moving = false;
            return;
        }

        if (m_transformState.mode == InteractionMode::Moving) {
            applySnapMoveFromStart(e->position(), e->modifiers());
            emit activeTransformChanged();
            if (m_transformOverlay)
                m_transformOverlay->setVisible(false);
            update();
            return;
        }

        QTransform newTransform;
        Qt::KeyboardModifiers resizeModifiers = e->modifiers();
        switch (m_transformState.mode) {
        case InteractionMode::Resizing: {
            auto* resizeNode = m_doc ? m_doc->activeNode() : nullptr;
            if (resizeNode && resizeNode->layer && resizeNode->layer->textData
                && resizeNode->layer->textData->flowMode == TextFlowMode::Point)
                resizeModifiers &= ~Qt::ShiftModifier; // Force proportional for Point text
            newTransform = TransformController::updateResize(
                m_transformState, e->position(), m_doc->zoom,
                m_doc->panOffset, m_canvasHalfExtents, size(),
                resizeModifiers);
            break;
        }
        case InteractionMode::Rotating:
            newTransform = TransformController::updateRotate(
                m_transformState, e->position(), m_doc->zoom,
                m_doc->panOffset, m_canvasHalfExtents, size(),
                e->modifiers());
            break;
        case InteractionMode::Shearing:
            newTransform = TransformController::updateShear(
                m_transformState, e->position(), m_doc->zoom,
                m_doc->panOffset, m_canvasHalfExtents, size(),
                e->modifiers());
            break;
        default:
            break;
        }

        // Apply the new frame to the gesture's nodes as a WORLD-SPACE DELTA:
        //   M = startFrame⁻¹ · newFrame    (canvas-NDC map: anchor-fixed scale,
        //                                   or rotation about the frame center)
        //   local' = startLocal · P · M · P⁻¹      (P = parent chain)
        // One model for every case — single layer (root or nested), single
        // group, and multi-selection (layers and groups alike). Applying the
        // delta on top of the gesture-start transform — instead of replacing
        // the node's world matrix with a recomposed frame — preserves shear
        // and flips already present in the transform (e.g. children of
        // rotated, non-uniformly scaled groups), so grabbing a handle never
        // snaps the layer to a reconstructed unsheared frame.
        const QTransform startFrame = TransformController::composeVisual(
            m_transformState.startHw, m_transformState.startHh,
            m_transformState.center, m_transformState.rotation,
            m_canvasHalfExtents, size(), m_transformState.shear);
        bool frameInvertible = false;
        const QTransform startFrameInverse = startFrame.inverted(&frameInvertible);
        if (!frameInvertible) {
            update();
            return;
        }

        auto applyFrame = [&](const QTransform& frame) {
            const QTransform deltaM = startFrameInverse * frame;
            if (!m_multiResizeIndices.empty()) {
                // Multi-selection resize/rotate: every transformable participant
                // (layers and groups) takes the same world delta around the shared
                // frame; children of selected groups follow via accumulation.
                for (size_t i = 0; i < m_multiResizeIndices.size(); ++i) {
                    auto* node = m_doc->nodeAt(m_multiResizeIndices[i]);
                    if (!node || node->isPositionLocked()) continue;
                    const QTransform& parentAccum = m_multiResizeStartParentAccums[i];
                    node->transform = m_multiResizeStartTransforms[i] * parentAccum
                                      * deltaM * parentAccum.inverted();
                }

                // Keep the displayed multi-bbox in sync with the dragged frame.
                float nHw, nHh, nRot, nShear;
                QPointF nC;
                TransformController::decomposeVisual(frame, m_canvasHalfExtents,
                                                     size(), nHw, nHh, nC, nRot,
                                                     &nShear);
                QPointF metric(std::max(1e-6, m_canvasHalfExtents.x() * std::max(1, size().width())),
                               std::max(1e-6, m_canvasHalfExtents.y() * std::max(1, size().height())));
                m_multiResizeGroupBboxCenter = QPointF(nC.x() / metric.x(),
                                                       nC.y() / metric.y());
                m_multiResizeGroupBboxHw = std::abs(nHw) / metric.x();
                m_multiResizeGroupBboxHh = std::abs(nHh) / metric.y();
                m_multiResizeGroupBboxRotation = nRot;
                m_multiResizeGroupBboxShear = nShear;
                m_multiResizeGroupBboxValid = true;
            } else if (movingGroup) {
                // Single group: children follow via accumulatedTransform(); the
                // display bbox is recomputed fresh per frame in paintGL.
                movingNode->transform = m_groupTransformStart * m_groupParentAccum
                                        * deltaM * m_groupParentAccum.inverted();
            } else {
                QTransform parentAccum;
                for (auto* p = movingNode->parent; p; p = p->parent)
                    parentAccum = parentAccum * p->transform;
                movingNode->transform = m_transformState.startTransform * parentAccum
                                        * deltaM * parentAccum.inverted();
            }
        };
        applyFrame(newTransform);

        // A resize snap corrects the FRAME (a scale about the anchor), never the
        // result's position: translating it dragged the anchor edge off the grid.
        if (m_transformState.mode == InteractionMode::Resizing) {
            QTransform snapCorrection;
            if (resizeSnapFrameCorrection(newTransform, resizeModifiers, snapCorrection))
                applyFrame(newTransform * snapCorrection);
        } else {
            clearSnapFeedback();
        }
        if (m_freeTransformActive)
            m_freeTransformDirty = true;
        emit activeTransformChanged();

        if (m_transformState.mode == InteractionMode::Resizing
            && movingNode && movingNode->layer && movingNode->layer->textData
            && movingNode->layer->textData->flowMode == TextFlowMode::Paragraph) {
            resizeParagraphTextBoxToTransform(movingNode, m_textToolState == TextToolState::Editing);
        }

        if (m_freeTransformActive && m_transformState.mode == InteractionMode::Rotating
            && m_transformOverlay && movingNode) {
            float hw = 1.0f, hh = 1.0f, rot = 0.0f;
            QPointF center;
            TransformController::decomposeVisual(movingNode->transform,
                m_canvasHalfExtents, size(), hw, hh, center, rot);
            float deg = static_cast<float>(rot * 180.0 / M_PI);
            while (deg > 180.0f) deg -= 360.0f;
            while (deg < -180.0f) deg += 360.0f;
            m_transformOverlay->setText(QStringLiteral("Angle: %1°").arg(deg, 0, 'f', 1));
            m_transformOverlay->adjustSize();
            QPoint pos = e->position().toPoint() + QPoint(14, 14);
            if (pos.x() + m_transformOverlay->width() > width())
                pos.setX(e->position().toPoint().x() - m_transformOverlay->width() - 12);
            if (pos.y() + m_transformOverlay->height() > height())
                pos.setY(e->position().toPoint().y() - m_transformOverlay->height() - 12);
            m_transformOverlay->move(pos);
            m_transformOverlay->setVisible(true);
        } else if (m_transformOverlay) {
            m_transformOverlay->setVisible(false);
        }
        update();
        return;
    }

    if (m_currentTool == Tool::Gradient && m_gradientDragging) {
        updateGradientDrag(e->position(), e->modifiers());
        return;
    }

    if (m_transformOverlay && m_transformOverlay->isVisible())
        m_transformOverlay->setVisible(false);

    if (updateGuideHover(canvasToRulerOverlayPoint(e->position())))
        return;

    // Hover feedback (cursor + previews) follows the effective tool so an armed
    // contextual override paints the override's cursor/overlay, not the selected
    // tool's.
    const Tool tool = effectiveTool();

    if (tool == Tool::Select && m_selectType == SelectType::QuickSelect) {
        // Hover only moves the cursor circle, which lives in the
        // SelectRadiusOverlay QWidget on top of the GL canvas — the GL frame
        // itself is unchanged, so a full canvas repaint per mouse move here
        // only burned a complete render pass and made the cursor lag.
        updateSelectRadiusOverlay();
    }

    if (tool == Tool::Move && m_showTransformControls && !m_moving) {
        auto* node = freeTransformNode();
        if (!node)
            node = m_doc ? m_doc->activeNode() : nullptr;
        const bool nodeIsGroup = node && node->type == LayerTreeNode::Type::Group;
        QPolygonF corners;
        if (m_doc && m_doc->selectedFlatIndices.size() > 1) {
            if (!multiOutlineMatchesSelection())
                computeMultiSelectionBbox();
            if (m_multiResizeGroupBboxValid) {
                const QPointF metric(
                    std::max(1e-6, m_canvasHalfExtents.x() * std::max(1, size().width())),
                    std::max(1e-6, m_canvasHalfExtents.y() * std::max(1, size().height())));
                const QTransform groupXf = TransformController::composeVisual(
                    m_multiResizeGroupBboxHw * metric.x(),
                    m_multiResizeGroupBboxHh * metric.y(),
                    QPointF(m_multiResizeGroupBboxCenter.x() * metric.x(),
                            m_multiResizeGroupBboxCenter.y() * metric.y()),
                    m_multiResizeGroupBboxRotation,
                    m_canvasHalfExtents,
                    size(),
                    m_multiResizeGroupBboxShear);
                corners = TransformController::cornersFromTransform(groupXf);
            }
        } else if (node && node->layer)
            corners = TransformController::cornersFromNode(node, m_doc->size);
        else if (nodeIsGroup)
            corners = groupUnionCorners(node);
        if (corners.size() == 4) {
            QMatrix4x4 mvp;
            mvp.translate(m_doc->panOffset.x(), m_doc->panOffset.y());
            mvp.scale(m_doc->zoom);
            mvp.scale(m_canvasHalfExtents.x(), m_canvasHalfExtents.y());
            QPolygonF screenCorners;
            for (auto& p : corners) {
                QVector4D v = mvp * QVector4D(static_cast<float>(p.x()),
                                              static_cast<float>(p.y()), 0, 1);
                screenCorners << QPointF(v.x(), v.y());
            }

            HandlePosition handle = TransformController::handleAt(e->position(), screenCorners, size());
            if (handle != HandlePosition::None && handle != HandlePosition::Center) {
                setCursor(TransformController::cursorForHandle(handle, activeHandleMode()));
            } else if (handle == HandlePosition::Center) {
                setCursor(cursorutils::moveCursor());
            } else {
                updateToolCursor();
            }
        }
    }

    if (tool == Tool::Crop && !m_cropDragging) {
        CropHandleId hoverHandle = cropHandleAtScreen(e->position());
        if (hoverHandle == CropHandleId::None)
            setCursor(m_cursors[static_cast<int>(Tool::Crop)]);
        else
            setCursor(cropCursorForHandle(hoverHandle));
    }

    if (tool == Tool::Eyedropper) {
        m_eyedropperHovering = true;
        m_eyedropperScreenPos = e->position();
        m_eyedropperHoverColor = eyedropperSampleColor(e->position());
        setCursor(m_cursors[static_cast<int>(Tool::Eyedropper)]);
        updateEyedropperReadout(e->position(), m_eyedropperHoverColor);
        update();
    }

    if (m_currentTool == Tool::Select && m_selectDragging) {
        m_selectCurrent = screenToDocument(e->position());
        if (m_selectDragOverlay)
            m_selectDragOverlay->updateRect(e->position());
        return;
    }

    if (m_currentTool == Tool::Select && m_lassoDrawing) {
        m_selectCurrent = screenToDocument(e->position());
        QPointF nextPoint = m_selectCurrent;
        if (m_selectType == SelectType::MagneticLasso && m_magneticEdgeReady)
            nextPoint = snapToEdge(m_selectCurrent);

        // Auto-close affordance in screen pixels so it is zoom-independent,
        // matching the polygonal lasso's 8px rule (a doc-px threshold becomes
        // an 80px dead zone at 8× zoom and unreachable at 0.1×).
        m_lassoCanClose = false;
        if (m_lassoPoints.size() >= 3) {
            QPointF d = documentToScreen(m_lassoPoints[0]) - e->position();
            m_lassoCanClose = std::sqrt(d.x() * d.x() + d.y() * d.y()) <= 8.0;
        }

        if (!m_lassoCanClose)
            m_lassoPoints.push_back(nextPoint);
        if (m_selectDragOverlay && !m_lassoCanClose)
            m_selectDragOverlay->addLassoPoint(documentToScreen(nextPoint));
        // If can close, don't add more points (release will close)

        if (!m_selectDragOverlay)
            update();
        return;
    }

    if (m_currentTool == Tool::Select && m_polyLassoDrawing) {
        QPointF docPos = screenToDocument(e->position());
        if ((e->modifiers() & Qt::ShiftModifier) && !m_polyLassoPoints.empty())
            docPos = constrainAngle45(m_polyLassoPoints.back(), docPos);
        m_polyLassoPreviewDoc = docPos;

        // Close-affordance uses screen distance so it is zoom-independent.
        m_polyLassoCanClose = false;
        if (m_polyLassoPoints.size() >= 3) {
            QPointF firstScreen = documentToScreen(m_polyLassoPoints.front());
            QPointF d = firstScreen - e->position();
            m_polyLassoCanClose =
                std::sqrt(d.x() * d.x() + d.y() * d.y()) <= 8.0;
        }

        updatePolyLassoOverlay();
        return;
    }

    if (m_currentTool == Tool::Select && m_quickSelecting) {
        QPointF current = screenToDocument(e->position());
        QRect dab = doQuickSelectDab(current);
        // Keep the selection active throughout the drag so the overlay and
        // marching ants track every dab in real time (Add/Subtract included).
        m_doc->selection.setActive(true);
        markSelectMaskDirty(dab);
        update();
    }

    if (m_currentTool == Tool::Select && m_movingSelection) {
        QPointF current = screenToDocument(e->position());
        int dx = static_cast<int>(std::round(current.x() - m_selectMoveStart.x()));
        int dy = static_cast<int>(std::round(current.y() - m_selectMoveStart.y()));
        m_selectMoveCurrentDelta = QPoint(dx, dy);
        if (m_selectDragOverlay) {
            QRectF movedBounds = m_selectMoveBoundsBefore.translated(dx, dy);
            m_selectDragOverlay->setScreenRect(documentRectToScreen(movedBounds));
        }
        return;
    }

    if (m_currentTool == Tool::Crop && m_cropDragging) {
        QPointF ndcNow = screenToCanvasNdc(e->position());
        ndcNow.setX(std::clamp(static_cast<float>(ndcNow.x()), -1.0f, 1.0f));
        ndcNow.setY(std::clamp(static_cast<float>(ndcNow.y()), -1.0f, 1.0f));

        QPointF ndcStart = screenToCanvasNdc(m_cropDragStart);
        ndcStart.setX(std::clamp(static_cast<float>(ndcStart.x()), -1.0f, 1.0f));
        ndcStart.setY(std::clamp(static_cast<float>(ndcStart.y()), -1.0f, 1.0f));
        QPointF delta = ndcNow - ndcStart;

        auto boundsOf = [](const QRectF& rect, float& l, float& r, float& t, float& b) {
            l = std::min(static_cast<float>(rect.left()), static_cast<float>(rect.right()));
            r = std::max(static_cast<float>(rect.left()), static_cast<float>(rect.right()));
            t = std::max(static_cast<float>(rect.top()), static_cast<float>(rect.bottom()));
            b = std::min(static_cast<float>(rect.top()), static_cast<float>(rect.bottom()));
        };
        auto makeCropRect = [](float l, float r, float t, float b) {
            float left = std::clamp(std::min(l, r), -1.0f, 1.0f);
            float right = std::clamp(std::max(l, r), -1.0f, 1.0f);
            float top = std::clamp(std::max(t, b), -1.0f, 1.0f);
            float bottom = std::clamp(std::min(t, b), -1.0f, 1.0f);
            return QRectF(QPointF(left, bottom), QSizeF(right - left, top - bottom));
        };

        float ol, or_, ot, ob;
        boundsOf(m_cropDragOrigRect, ol, or_, ot, ob);
        float l = ol, r = or_, t = ot, b = ob;

        switch (m_cropHandle) {
        case CropHandleId::None: {
            if ((e->position() - m_cropDragStart).manhattanLength() < 4.0)
                return;
            l = static_cast<float>(ndcStart.x());
            r = static_cast<float>(ndcNow.x());
            t = static_cast<float>(ndcStart.y());
            b = static_cast<float>(ndcNow.y());
            break;
        }
        case CropHandleId::Inside: {
            // Moving keeps the box size locked. Translate by the raw delta, then
            // clamp the *position* (not the size) so the box stays fully inside
            // the canvas: when it reaches a border it stops there at full size
            // instead of shrinking.
            QPointF rawDelta = screenToCanvasNdc(e->position())
                             - screenToCanvasNdc(m_cropDragStart);
            float bl = static_cast<float>(std::min(m_cropDragOrigRect.left(), m_cropDragOrigRect.right()));
            float br = static_cast<float>(std::max(m_cropDragOrigRect.left(), m_cropDragOrigRect.right()));
            float bb = static_cast<float>(std::min(m_cropDragOrigRect.top(), m_cropDragOrigRect.bottom()));
            float bt = static_cast<float>(std::max(m_cropDragOrigRect.top(), m_cropDragOrigRect.bottom()));
            float dx = std::clamp(static_cast<float>(rawDelta.x()), -1.0f - bl, 1.0f - br);
            float dy = std::clamp(static_cast<float>(rawDelta.y()), -1.0f - bb, 1.0f - bt);
            m_cropRect = m_cropDragOrigRect.translated(QPointF(dx, dy));
            update();
            return;
        }
        case CropHandleId::TopLeft:
            l = static_cast<float>(ndcNow.x());
            t = static_cast<float>(ndcNow.y());
            break;
        case CropHandleId::Top:
            t = static_cast<float>(ndcNow.y());
            break;
        case CropHandleId::TopRight:
            r = static_cast<float>(ndcNow.x());
            t = static_cast<float>(ndcNow.y());
            break;
        case CropHandleId::Right:
            r = static_cast<float>(ndcNow.x());
            break;
        case CropHandleId::BottomRight:
            r = static_cast<float>(ndcNow.x());
            b = static_cast<float>(ndcNow.y());
            break;
        case CropHandleId::Bottom:
            b = static_cast<float>(ndcNow.y());
            break;
        case CropHandleId::BottomLeft:
            l = static_cast<float>(ndcNow.x());
            b = static_cast<float>(ndcNow.y());
            break;
        case CropHandleId::Left:
            l = static_cast<float>(ndcNow.x());
            break;
        }

        bool hasRatio = (m_cropLockedRatio.width() > 0 && m_cropLockedRatio.height() > 0)
                        || m_cropLockedRatio.width() == -1;
        if (hasRatio) {
            double docW = m_doc ? m_doc->size.width() : 1.0;
            double docH = m_doc ? m_doc->size.height() : 1.0;
            float ndcTargetRatio;
            if (m_cropLockedRatio.width() == -1) {
                ndcTargetRatio = 1.0f;
            } else {
                float pixelRatio = m_cropLockedRatio.width() / m_cropLockedRatio.height();
                ndcTargetRatio = pixelRatio * static_cast<float>(docH)
                                 / static_cast<float>(docW);
            }

            auto applyCornerRatio = [&](float ax, float ay) {
                float dx = static_cast<float>(ndcNow.x()) - ax;
                float dy = static_cast<float>(ndcNow.y()) - ay;
                float w = std::abs(dx);
                float h = std::abs(dy);
                if (w / std::max(h, 0.001f) > ndcTargetRatio)
                    h = w / ndcTargetRatio;
                else
                    w = h * ndcTargetRatio;
                float mx = ax + (dx < 0.0f ? -w : w);
                float my = ay + (dy < 0.0f ? -h : h);
                l = ax;
                r = mx;
                t = ay;
                b = my;
            };

            switch (m_cropHandle) {
            case CropHandleId::None: {
                float ax = static_cast<float>(ndcStart.x());
                float ay = static_cast<float>(ndcStart.y());
                applyCornerRatio(ax, ay);
                break;
            }
            case CropHandleId::Top: {
                float h = std::abs(static_cast<float>(ndcNow.y()) - ob);
                float w = h * ndcTargetRatio;
                float cx = (ol + or_) * 0.5f;
                l = cx - w * 0.5f;
                r = cx + w * 0.5f;
                t = static_cast<float>(ndcNow.y());
                b = ob;
                break;
            }
            case CropHandleId::Bottom: {
                float h = std::abs(ot - static_cast<float>(ndcNow.y()));
                float w = h * ndcTargetRatio;
                float cx = (ol + or_) * 0.5f;
                l = cx - w * 0.5f;
                r = cx + w * 0.5f;
                t = ot;
                b = static_cast<float>(ndcNow.y());
                break;
            }
            case CropHandleId::Left: {
                float w = std::abs(or_ - static_cast<float>(ndcNow.x()));
                float h = w / ndcTargetRatio;
                float cy = (ot + ob) * 0.5f;
                l = static_cast<float>(ndcNow.x());
                r = or_;
                t = cy + h * 0.5f;
                b = cy - h * 0.5f;
                break;
            }
            case CropHandleId::Right: {
                float w = std::abs(static_cast<float>(ndcNow.x()) - ol);
                float h = w / ndcTargetRatio;
                float cy = (ot + ob) * 0.5f;
                l = ol;
                r = static_cast<float>(ndcNow.x());
                t = cy + h * 0.5f;
                b = cy - h * 0.5f;
                break;
            }
            case CropHandleId::TopLeft:
                applyCornerRatio(or_, ob);
                break;
            case CropHandleId::TopRight:
                applyCornerRatio(ol, ob);
                break;
            case CropHandleId::BottomRight:
                applyCornerRatio(ol, ot);
                break;
            case CropHandleId::BottomLeft:
                applyCornerRatio(or_, ot);
                break;
            default:
                break;
            }
        }

        m_cropRect = makeCropRect(l, r, t, b);
        if (m_cropRect.width() < 0.01f || m_cropRect.height() < 0.01f)
            return;

        update();
    }

    if (m_currentTool == Tool::Move && !m_moving) {
        auto* node = m_doc->activeNode();
        if (node && node->layer) {
            QPolygonF corners = TransformController::cornersFromNode(node, m_doc->size);
            QMatrix4x4 mvp;
            mvp.translate(m_doc->panOffset.x(), m_doc->panOffset.y());
            mvp.scale(m_doc->zoom);
            mvp.scale(m_canvasHalfExtents.x(), m_canvasHalfExtents.y());

            QPolygonF screenCorners;
            for (auto& p : corners) {
                QVector4D v = mvp * QVector4D(static_cast<float>(p.x()),
                                               static_cast<float>(p.y()), 0, 1);
                screenCorners << QPointF(v.x(), v.y());
            }

            HandlePosition handle = TransformController::handleAt(
                e->position(), screenCorners, size());
            setCursor(TransformController::cursorForHandle(handle, activeHandleMode()));
        } else {
            updateToolCursor();
        }
    }

    auto* layer = m_doc->activeLayer();
    if (layer) {
        QPointF imgPos = screenToImage(e->position(), layer);
        emit mouseImageCoordChanged(imgPos);
    }
}

void CanvasView::mouseReleaseEvent(QMouseEvent* e)
{
    // Drop the OS's synthetic pen-mouse twin: tabletEvent already drove this input.
    if (!m_synthesizingMouseFromTablet && isPenSyntheticMouse(e)) {
        e->accept();
        return;
    }
    if (!m_synthesizingMouseFromTablet) {
        PointerInputEvent me = CanvasInputMapper::fromMouseEvent(e, PointerPhase::Release);
        m_inputState.noteMouseEvent(me);
    }
    if (m_colorPickDragging && e->button() == Qt::LeftButton) {
        m_colorPickDragging = false;
        const QColor sampled = eyedropperSampleColor(e->position());
        // Releasing ends the pick: the dialog disarms itself and un-presses its
        // eyedropper button. An invalid sample (released off the image) keeps the
        // colour the drag last reported rather than clearing it.
        emit colorPickFinished(sampled);
        e->accept();
        return;
    }

    if (m_curvesTargetDragging) {
        m_curvesTargetDragging = false;
        emit curvesTargetEnded();
        e->accept();
        return;
    }

    if (m_hueSatDragging) {
        m_hueSatDragging = false;
        emit hueSatPickDragEnded();
        e->accept();
        return;
    }

    if (m_panning) {
        m_panning = false;
        updateToolCursor();
        return;
    }

    if (m_rightButtonDown && e->button() == Qt::RightButton) {
        m_rightButtonDown = false;
        if (!m_freeTransformActive && !m_distortActive
            && !m_shapeDragging && !m_gradientDragging
            && (e->position() - m_rightPressPos).manhattanLength() < 4.0) {
            emit contextMenuRequested(e->globalPosition().toPoint(),
                                      pickLayerAtScreenPos(e->position()));
        }
        return;
    }

    if (e->button() != Qt::LeftButton) return;

    if (m_guideDragging) {
        finishGuideInteraction(canvasToRulerOverlayPoint(e->position()));
        return;
    }

    if (m_currentTool == Tool::Skew && m_distortActive) {
        distortMouseRelease(e);
        return;
    }

    if (m_currentTool == Tool::Shape && m_shapeDragging) {
        endShapeDrag();
        clearSnapFeedback();
        return;
    }

    if (m_currentTool == Tool::Measure && m_measureDragging) {
        endMeasureProbe();
        return;
    }

    if (m_currentTool == Tool::Pen && m_penDraggingPoint) {
        endPenPoint();
        return;
    }

    if (m_currentTool == Tool::Node
        && (m_pathNodeDragging || m_pathHandleDragging)) {
        endNodeInteraction();
        return;
    }

    if (m_currentTool == Tool::Text && m_textToolState == TextToolState::Creating) {
        m_textToolState = TextToolState::Idle;
        QPointF delta = e->position() - m_textCreateStart;
        bool isDrag = delta.manhattanLength() > 8.0f;
        if (m_selectDragOverlay)
            m_selectDragOverlay->finish();

        if (m_controller && m_doc) {
            QPointF canvasPos = screenToCanvasNdc(m_textCreateStart);
            float boxWidth = 0.0f;
            float boxHeight = 0.0f;

            if (isDrag && m_textCreatingBox) {
                QPointF endCanvas = screenToCanvasNdc(e->position());
                float sx = (canvasPos.x() + 1.0f) * 0.5f * m_doc->size.width();
                float sy = (1.0f - canvasPos.y()) * 0.5f * m_doc->size.height();
                float ex = (endCanvas.x() + 1.0f) * 0.5f * m_doc->size.width();
                float ey = (1.0f - endCanvas.y()) * 0.5f * m_doc->size.height();
                boxWidth = std::abs(ex - sx);
                boxHeight = std::abs(ey - sy);
                canvasPos = QPointF(
                    std::min(canvasPos.x(), endCanvas.x()),
                    std::max(canvasPos.y(), endCanvas.y()));
            }

            TextBox textBox;
            textBox.width = boxWidth;
            textBox.height = boxHeight;

            // m_fillBucketColor IS the foreground colour (MainWindow pushes
            // ColorEngine::foregroundColorChanged into it).
            m_controller->createTextLayer(QString(), textBox, canvasPos,
                                          32.0f, m_fillBucketColor);

            int newIdx = m_doc->flatCount() > 0 ? 0 : -1;
            if (newIdx >= 0) {
                auto* newNode = m_doc->nodeAt(newIdx);
                if (newNode && newNode->layer && newNode->layer->textData) {
                    m_textLayerIndex = newIdx;
                    m_textBeforeSnapshot = *newNode->layer->textData;
                    m_textBeforeTransform = newNode->transform;
                    m_textToolState = TextToolState::Editing;
                    m_textEditor.beginEdit(newNode->layer->textData.get());
                    m_textEditor.setCursorPos(0);
                    rerenderTextLayer();
                }
            }
        }
        m_textCreatingBox = false;
        updateToolCursor();
        update();
        return;
    }

    if (m_textToolState == TextToolState::Editing)
        m_textDragStart = -1;

    if (m_currentTool == Tool::Gradient && m_gradientDragging) {
        endGradientDrag(e->position(), e->modifiers());
        return;
    }

    if (m_boxSelecting) {
        float x1 = std::min(m_boxSelectStart.x(), m_boxSelectCurrent.x());
        float x2 = std::max(m_boxSelectStart.x(), m_boxSelectCurrent.x());
        float y1 = std::min(m_boxSelectStart.y(), m_boxSelectCurrent.y());
        float y2 = std::max(m_boxSelectStart.y(), m_boxSelectCurrent.y());
        QRectF selectionRect(x1, y1, x2 - x1, y2 - y1);

        float minDim = 4.0f / std::max(1.0f, static_cast<float>(std::min(width(), height()))) * 2.0f;
        bool isTiny = (selectionRect.width() < minDim && selectionRect.height() < minDim);

        // Shift and Ctrl both extend, matching the click modifiers.
        const bool extend = (e->modifiers()
            & (Qt::ControlModifier | Qt::ShiftModifier)) != 0;
        if (m_currentTool == Tool::Node) {
            const ShapeData* data = activeEditableShape();
            if (isTiny) {
                if (!extend)
                    m_pathSelectedNodes.clear();
            } else if (data) {
                std::vector<int> candidates;
                const QTransform localToCanvas = activePathLocalToCanvas();
                for (const auto& node : pathedit::nodes(data->path)) {
                    if (selectionRect.contains(localToCanvas.map(node.anchor)))
                        candidates.push_back(node.commandIndex);
                }

                if (extend) {
                    for (int candidate : candidates) {
                        const auto selected = std::find(
                            m_pathSelectedNodes.begin(), m_pathSelectedNodes.end(), candidate);
                        if (selected == m_pathSelectedNodes.end())
                            m_pathSelectedNodes.push_back(candidate);
                        else
                            m_pathSelectedNodes.erase(selected);
                    }
                } else {
                    m_pathSelectedNodes = std::move(candidates);
                }
            }

            m_pathSelectedSegment = -1;
            m_boxSelecting = false;
            updatePathOverlay();
            updatePathContext();
            update();
            return;
        }

        if (isTiny) {
            if (!extend)
                m_controller->setSelectedIndices({});
        } else {
            // findLayersInRect reports LEAF layers; a rubber band has to obey
            // the same hierarchy level a click does, or dragging a box over a
            // group at the document root would select its individual children
            // instead of the group.
            //
            // Alt switches the band from enclose to touch, the same way it
            // makes a click pierce into a group: both mean "be greedier than
            // the default". Shift/Ctrl are already spoken for above (extend),
            // so Alt is the only free modifier here.
            const BoxSelection::Mode bandMode =
                (e->modifiers() & Qt::AltModifier) ? BoxSelection::Mode::Touch
                                                   : BoxSelection::Mode::Contain;
            const std::set<int> leaves =
                BoxSelection::findLayersInRect(m_doc, selectionRect, bandMode);
            std::set<int> candidates;
            for (int leafIndex : leaves) {
                auto* target = resolveClickTarget(leafIndex, /*pierce=*/false);
                const int idx = flatIndexOfNode(target);
                if (idx >= 0)
                    candidates.insert(idx);
            }

            if (extend) {
                std::set<int> newSelection = m_doc->selectedFlatIndices;
                for (int idx : candidates) {
                    if (m_doc->isSelected(idx))
                        newSelection.erase(idx);
                    else
                        newSelection.insert(idx);
                }
                m_controller->setSelectedIndices(newSelection);
            } else {
                m_controller->setSelectedIndices(candidates);
            }
        }

        m_boxSelecting = false;
        update();
        return;
    }

    // Inkscape's SelTrans::increaseState: clicking an object that is ALREADY
    // selected steps scale handles -> rotate handles -> back. A press that
    // turned into a drag is a move, not a click, so the pointer has to have
    // stayed put.
    if (m_handleModeStepPending) {
        m_handleModeStepPending = false;
        const QPointF moved = e->position() - m_handleModeStepPressPos;
        if (std::hypot(moved.x(), moved.y()) <= 3.0) {
            setHandleModeForCurrentSelection(
                activeHandleMode() == HandleMode::Scale ? HandleMode::Rotate
                                                        : HandleMode::Scale);
            updateToolCursor();
            update();
        }
    }

    if (m_moving && m_transformState.mode != InteractionMode::Idle) {
        InteractionMode prevMode = m_transformState.mode;
        m_transformState.mode = InteractionMode::Idle;
        m_moving = false;

        if (m_freeTransformActive) {
            // Free-transform session: gestures accumulate without touching the
            // history — commitFreeTransform/cancelFreeTransform consolidate the
            // whole session into one entry (or none). Record each node's
            // FIRST-seen start transform so the session commit/cancel spans it.
            auto record = [this](int idx, const QTransform& before) {
                for (int existing : m_freeTransformSessionIndices)
                    if (existing == idx) return;
                m_freeTransformSessionIndices.push_back(idx);
                m_freeTransformSessionStartTransforms.push_back(before);
            };
            if (prevMode == InteractionMode::Moving
                && !m_multiMoveIndices.empty()) {
                for (size_t i = 0; i < m_multiMoveIndices.size(); ++i)
                    record(m_multiMoveIndices[i], m_multiMoveStartTransforms[i]);
            } else if ((prevMode == InteractionMode::Resizing
                        || prevMode == InteractionMode::Rotating
                        || prevMode == InteractionMode::Shearing)
                       && !m_multiResizeIndices.empty()) {
                for (size_t i = 0; i < m_multiResizeIndices.size(); ++i)
                    record(m_multiResizeIndices[i], m_multiResizeStartTransforms[i]);
            } else if (m_doc->activeFlatIndex >= 0) {
                record(m_doc->activeFlatIndex, m_transformState.startTransform);
            }
            emit activeTransformChanged();
        } else if (prevMode == InteractionMode::Moving
            && (m_multiMoveIndices.size() > 1
                || (!m_multiMoveIndices.empty()
                    && m_multiMoveIndices[0] != m_doc->activeFlatIndex))
            && m_controller) {
            // Multi-move: commit all selected layers via NodeTransformCommand
            std::vector<int> indices;
            std::vector<QTransform> beforeXfs, afterXfs;
            for (size_t i = 0; i < m_multiMoveIndices.size(); ++i) {
                int idx = m_multiMoveIndices[i];
                auto* mn = m_doc->nodeAt(idx);
                if (!mn) continue;
                indices.push_back(idx);
                beforeXfs.push_back(m_multiMoveStartTransforms[i]);
                afterXfs.push_back(mn->transform);
            }
            if (!indices.empty()) {
                m_controller->setNodeTransforms(indices, afterXfs, beforeXfs);
            }
        } else if ((prevMode == InteractionMode::Resizing
                    || prevMode == InteractionMode::Rotating
                    || prevMode == InteractionMode::Shearing)
                   && !m_multiResizeIndices.empty()
                   && m_controller) {
            // Multi-selection resize/rotate. The list may hold a single entry
            // (e.g. the other participants are locked) — it still must commit
            // through here: the gesture transformed the LISTED nodes, not
            // necessarily the active one.
            const bool isResizeOrRotate =
                (prevMode == InteractionMode::Resizing
                 || prevMode == InteractionMode::Rotating
                 || prevMode == InteractionMode::Shearing);
            auto composite = std::make_unique<CompositeCommand>(
                tr("Transform Multi-Selection"));
            bool anyBaked = false;
            // Indices baked through their own command (TextEditCommand /
            // ModifyShapeCommand). They must NOT also go into the shared
            // NodeTransformCommand: the bake already mutated node->transform and
            // its dedicated command restores it, so duplicating it would
            // double-apply on undo/redo.
            std::vector<bool> bakedListed(m_multiResizeIndices.size(), false);
            if (isResizeOrRotate) {
                for (size_t i = 0; i < m_multiResizeIndices.size(); ++i) {
                    int idx = m_multiResizeIndices[i];
                    auto* mn = m_doc->nodeAt(idx);
                    if (!mn) continue;
                    if (mn->type == LayerTreeNode::Type::Group) {
                        // A group: its node transform stays in the shared command
                        // below; only its vector descendants need baking.
                        anyBaked |= bakeGroupVectorChildrenToComposite(
                            mn, tr("Transform Multi-Selection"), *composite);
                    } else if (bakeVectorNodeToComposite(
                                   mn, idx, m_multiResizeStartTransforms[i],
                                   tr("Transform Multi-Selection"), *composite)) {
                        // A directly-selected Point-text / Shape layer: re-baked
                        // (font/geometry recalculated) and committed via its own
                        // command, so exclude it from the shared transform batch.
                        bakedListed[i] = true;
                        anyBaked = true;
                    }
                }
            }
            {
                std::vector<int> ntfIndices;
                std::vector<QTransform> ntfBefore, ntfAfter;
                for (size_t i = 0; i < m_multiResizeIndices.size(); ++i) {
                    if (bakedListed[i]) continue;
                    int idx = m_multiResizeIndices[i];
                    auto* mn = m_doc->nodeAt(idx);
                    if (!mn) continue;
                    ntfIndices.push_back(idx);
                    ntfBefore.push_back(m_multiResizeStartTransforms[i]);
                    ntfAfter.push_back(mn->transform);
                }
                if (!ntfIndices.empty())
                    composite->add(std::make_unique<NodeTransformCommand>(
                        m_doc, ntfIndices, ntfBefore, ntfAfter,
                        tr("Transform Multi-Selection")));
            }
            if (anyBaked) {
                m_controller->pushCommand(std::move(composite));
            } else {
                std::vector<int> indices;
                std::vector<QTransform> beforeXfs, afterXfs;
                for (size_t i = 0; i < m_multiResizeIndices.size(); ++i) {
                    int idx = m_multiResizeIndices[i];
                    auto* mn = m_doc->nodeAt(idx);
                    if (!mn) continue;
                    indices.push_back(idx);
                    beforeXfs.push_back(m_multiResizeStartTransforms[i]);
                    afterXfs.push_back(mn->transform);
                }
                if (!indices.empty()) {
                    m_controller->setNodeTransforms(indices, afterXfs, beforeXfs);
                }
            }
        } else if (m_controller && m_doc->activeFlatIndex >= 0) {
            auto* node = m_doc->activeNode();
            if (node) {
                auto* textData = node->layer ? node->layer->textData.get() : nullptr;
                if (prevMode == InteractionMode::Resizing && textData
                    && textData->flowMode == TextFlowMode::Paragraph) {
                    resizeParagraphTextBoxToTransform(node, false);
                    m_controller->commitTextEdit(m_doc->activeFlatIndex,
                        m_textBeforeSnapshot, m_textBeforeTransform);
                } else if (node->layer && node->layer->shapeData) {
                    // Re-render (bake) the shape at its new world scale/rotation so it
                    // stays crisp — works whether the shape is top-level or a child of
                    // a (possibly rotated/scaled) group, since bakeShapeTransform now
                    // uses the accumulated WORLD transform. Pure moves keep the raster.
                    if (prevMode == InteractionMode::Resizing
                        || prevMode == InteractionMode::Rotating
                        || prevMode == InteractionMode::Shearing) {
                        m_controller->bakeShapeTransform(m_doc->activeFlatIndex,
                            m_transformState.startTransform);
                    } else {
                        m_controller->setLayerTransform(m_doc->activeFlatIndex,
                            node->transform, &m_transformState.startTransform);
                    }
                } else if (node->type == LayerTreeNode::Type::Group) {
                    const QTransform groupBefore = m_transformState.startTransform;
                    const QTransform groupAfter = node->transform;

                    // TODO - review
                    auto composite = std::make_unique<CompositeCommand>(tr("Transform Group"));
                    composite->add(std::make_unique<NodeTransformCommand>(
                        m_doc, std::vector<int>{m_doc->activeFlatIndex},
                        std::vector<QTransform>{groupBefore},
                        std::vector<QTransform>{groupAfter}, tr("Transform Group")));
                    if (prevMode == InteractionMode::Resizing
                        || prevMode == InteractionMode::Rotating
                        || prevMode == InteractionMode::Shearing) {
                        if (bakeGroupVectorChildrenToComposite(
                                node, tr("Transform Group"), *composite)) {
                            m_controller->pushCommand(std::move(composite));
                        } else {
                            std::vector<int> indices{m_doc->activeFlatIndex};
                            std::vector<QTransform> afterXfs{groupAfter};
                            std::vector<QTransform> beforeXfs{groupBefore};
                            m_controller->setNodeTransforms(indices, afterXfs, beforeXfs);
                        }
                    } else {
                        // Pure move — no vector children need baking.
                        std::vector<int> indices{m_doc->activeFlatIndex};
                        std::vector<QTransform> afterXfs{groupAfter};
                        std::vector<QTransform> beforeXfs{groupBefore};
                        m_controller->setNodeTransforms(indices, afterXfs, beforeXfs);
                    }
                } else if (node->layer && node->layer->textData) {
                    // Point text: the bake re-renders at the new world scale,
                    // mutating fontSize + cpuImage + transform together — a
                    // TextEditCommand restores all three consistently. (The old
                    // FilterCommand path captured the post-bake image as its
                    // "before" and never stored textData, so undo left a baked
                    // font under the pre-resize transform.) When the bake is a
                    // no-op (pure move/rotate) commitTextEdit pushes nothing,
                    // so fall back to a transform-only commit.
                    // Not on a shear: bakeTextLayerResolution measures the
                    // basis lengths, and a leaning Y axis is longer — it would
                    // read as a scale and grow the font on every skew.
                    if (prevMode != InteractionMode::Shearing)
                        bakeTextLayerResolution(node);
                    if (!m_controller->commitTextEdit(m_doc->activeFlatIndex,
                            m_textBeforeSnapshot, m_textBeforeTransform)) {
                        m_controller->setLayerTransform(m_doc->activeFlatIndex,
                            node->transform, &m_transformState.startTransform);
                    }
                } else {
                    m_controller->setLayerTransform(m_doc->activeFlatIndex,
                        node->transform, &m_transformState.startTransform);
                }
            }
        }

        if (prevMode == InteractionMode::Shearing)
            invalidateMultiOutlineCache();

        m_multiMoveIndices.clear();
        m_multiMoveStartTransforms.clear();
        m_multiResizeIndices.clear();
        m_multiResizeStartTransforms.clear();
        m_multiResizeStartParentAccums.clear();
        m_snapMoveStartDocumentBoundsValid = false;
        m_snapMoveIndices.clear();
        m_snapMoveStartTransforms.clear();

        if (m_transformOverlay)
            m_transformOverlay->setVisible(false);
        clearSnapFeedback();
        clearSnapBoundsCache();

        updateToolCursor();
        update();
    }

    if (m_currentTool == Tool::Crop && m_cropDragging) {
        m_cropDragging = false;
        m_cropRotating = false;

        // If the rect is too small after drawing new, reset to full canvas
        if (m_cropRect.width() < 0.02f || m_cropRect.height() < 0.02f) {
            resetCrop();
        }
        m_cropActive = true;
        update();
    }

    if (m_currentTool == Tool::Select && m_quickSelecting) {
        m_quickSelecting = false;
        m_quickSelectSrcImage = QImage();
        m_quickSelectOriginal = QImage();
        m_doc->selection.setActive(!m_doc->selection.isEmpty());
        markSelectMaskDirty();
        pushSelectionGestureUndo("quick_select");
        update();
    }

    if (m_currentTool == Tool::Select && m_movingSelection) {
        m_movingSelection = false;
        m_doc->selection.setImage(m_selectMoveBefore.copy());
        m_doc->selection.translate(m_selectMoveCurrentDelta.x(), m_selectMoveCurrentDelta.y());
        m_doc->selection.setActive(!m_doc->selection.isEmpty());
        markSelectMaskDirty();
        if (m_controller) {
            QImage after = m_doc->selection.image().copy();
            bool afterActive = m_doc->selection.active();
            m_controller->history().push(std::make_unique<SelectionCommand>(
                m_doc, m_selectMoveBefore, after,
                true, afterActive, "move_selection"));
            emit m_controller->selectionChanged();
        }
        update();
    }

    if (m_currentTool == Tool::Select) {
        // While drawing a polygon, a button release must not tear down the
        // preview overlay or commit anything (the lasso is click-driven). When
        // not drawing, fall through so a move-selection gesture finishes
        // normally (overlay cleanup + state reset).
        if (m_selectType == SelectType::PolygonalLasso && m_polyLassoDrawing)
            return;

        if (m_selectDragOverlay)
            m_selectDragOverlay->finish();
        m_selectDragging = false;

        if ((m_selectType == SelectType::Lasso || m_selectType == SelectType::MagneticLasso) && m_lassoDrawing) {
            m_lassoDrawing = false;
            m_lassoCanClose = false;
            if (m_lassoPoints.size() >= 3) {
                m_doc->selection.setPolygon(m_lassoPoints, m_selectMode, m_selectAntiAlias);
                m_doc->selection.setActive(true);
                markSelectMaskDirty();
            }
            m_lassoPoints.clear();
            pushSelectionGestureUndo(m_selectType == SelectType::MagneticLasso
                                         ? "magnetic_lasso" : "lasso_select");
        } else if (m_selectType == SelectType::Rectangular || m_selectType == SelectType::Elliptical) {
            QRectF rubber = QRectF(m_selectStart, m_selectCurrent).normalized();
            if (rubber.width() >= 1.0 && rubber.height() >= 1.0) {
                if (m_selectType == SelectType::Rectangular)
                    m_doc->selection.setRect(rubber, m_selectMode, m_selectAntiAlias);
                else
                    m_doc->selection.setEllipse(rubber, m_selectMode, m_selectAntiAlias);
                m_doc->selection.setActive(true);
                markSelectMaskDirty();
            }
            // Also covers the click-without-drag Replace case, which cleared
            // the selection at mouse press (helper no-ops if nothing changed).
            pushSelectionGestureUndo(m_selectType == SelectType::Rectangular
                                         ? "select_rect" : "select_ellipse");
        }

        update();
    }
}


void CanvasView::mouseDoubleClickEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton) return;

    if (m_currentTool == Tool::Pen && m_penActive) {
        finishPenPath();
        return;
    }

    if (m_currentTool == Tool::Node) {
        double t = 0.5;
        const int segment = pathSegmentAtScreen(e->position(), &t);
        if (segment >= 0) {
            m_pathSelectedSegment = segment;
            commitPathMutation([segment, t](VectorPath& path) {
                return pathedit::insertNode(path, segment, t);
            });
        }
        return;
    }

    if (m_currentTool == Tool::Select && m_selectType == SelectType::PolygonalLasso
        && m_polyLassoDrawing) {
        QPointF docPos = screenToDocument(e->position());
        if ((e->modifiers() & Qt::ShiftModifier) && !m_polyLassoPoints.empty())
            docPos = constrainAngle45(m_polyLassoPoints.back(), docPos);
        if (m_polyLassoPoints.empty() || docPos != m_polyLassoPoints.back())
            m_polyLassoPoints.push_back(docPos);
        if (m_polyLassoPoints.size() >= 3)
            finalizePolyLasso();
        return;
    }

    // Double-click commits an in-progress distort/perspective transform.
    if (m_currentTool == Tool::Skew && m_distortActive) {
        commitDistort();
        return;
    }

    // Double-click inside crop area commits it
    if (m_currentTool == Tool::Crop && m_cropActive) {
        commitCropAction();
        return;
    }

    if (m_currentTool == Tool::Move) {
        int hitIndex = pickLayerAtScreenPos(e->position());
        auto* node = hitIndex >= 0 ? m_doc->nodeAt(hitIndex) : nullptr;
        if (node && node->layer && node->layer->textData) {
            emit objectEditRequested(hitIndex, textLayerCharAt(node, e->position()));
            return;
        }
        if (node && node->layer && node->layer->shapeData) {
            // The second press of a double click may already have armed a Move
            // gesture. No drag has happened yet; clear that gesture before the
            // Shape context takes over so mouse release cannot move the object.
            if (m_moving)
                setTool(Tool::Move);
            emit objectEditRequested(hitIndex, -1);
            return;
        }
        if (node && node->layer && node->layer->hasDirectlyEditablePixels()
            && !node->baseRenderImageSize().isEmpty()) {
            emit imagePrepareRequested(hitIndex);
            return;
        }

        // Not an editable object: double-click descends one level into the
        // group under the cursor, so its children become individually
        // selectable without being ungrouped.
        if (enterGroupAtScreenPos(e->position()))
            return;
    }

    if (m_currentTool == Tool::Text) {
        int hitIndex = pickLayerAtScreenPos(e->position());
        auto* node = hitIndex >= 0 ? m_doc->nodeAt(hitIndex) : nullptr;
        if (node && node->layer && node->layer->textData) {
            if (!node->canEditContent()) {
                m_controller->setActiveNode(hitIndex);
                emit m_controller->operationBlocked(
                    tr("The content of this text layer is locked."));
                update();
                return;
            }
            if (m_textToolState != TextToolState::Editing || m_textLayerIndex != hitIndex) {
                m_textLayerIndex = hitIndex;
                m_textBeforeSnapshot = *node->layer->textData;
                m_textBeforeTransform = node->transform;
                m_controller->setActiveNode(hitIndex);
                m_textToolState = TextToolState::Editing;
                m_textEditor.beginEdit(node->layer->textData.get());
            }
            const int charIndex = textLayerCharAt(node, e->position());
            m_textEditor.setCursorPos(charIndex);
            TextLayoutEngine engine;
            engine.setData(node->layer->textData.get());
            const int wordStart = engine.wordStart(charIndex);
            const int wordEnd = engine.wordEnd(charIndex);
            m_textEditor.setSelection(wordStart, wordEnd);
            m_textEditor.setCursorPos(wordEnd);
            rerenderTextLayer();
            updateToolCursor();
            return;
        }
    }

    if (m_currentTool == Tool::Move && m_freeTransformActive) {
        auto* node = freeTransformNode();
        const bool ftGroup = node && node->type == LayerTreeNode::Type::Group;
        QPolygonF corners;
        if (node && node->layer)
            corners = TransformController::cornersFromNode(node, m_doc->size);
        else if (ftGroup)
            corners = groupUnionCorners(node);
        if (corners.size() == 4) {
            QMatrix4x4 mvp;
            mvp.translate(m_doc->panOffset.x(), m_doc->panOffset.y());
            mvp.scale(m_doc->zoom);
            mvp.scale(m_canvasHalfExtents.x(), m_canvasHalfExtents.y());

            QPolygonF screenCorners;
            for (auto& p : corners) {
                QVector4D v = mvp * QVector4D(static_cast<float>(p.x()),
                                               static_cast<float>(p.y()), 0, 1);
                screenCorners << QPointF(v.x(), v.y());
            }

            QPointF mouseNdc(
                2.0f * static_cast<float>(e->position().x()) / width() - 1.0f,
                1.0f - 2.0f * static_cast<float>(e->position().y()) / height());
            if (screenCorners.containsPoint(mouseNdc, Qt::OddEvenFill)) {
                commitFreeTransform();
                return;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Unified pointer pipeline
// ---------------------------------------------------------------------------

void CanvasView::fillPointerCanvasCoords(PointerInputEvent& ev, Layer* layer) const
{
    // Single coordinate-conversion point shared by mouse and tablet. Both go
    // through the same screenToDocument / screenToImage path so zoom, pan, HiDPI
    // and the active-layer transform are resolved identically — the cursor and the
    // dab read the exact same numbers.
    ev.canvasPos = const_cast<CanvasView*>(this)->screenToDocument(ev.widgetPos);
    if (layer)
        ev.imagePos = const_cast<CanvasView*>(this)->screenToImage(ev.widgetPos, layer);
}

void CanvasView::logPointerInput(const PointerInputEvent& ev) const
{
    if (!m_inputDebug)
        return;
    static const char* kSource[] = {"Mouse", "TabletPen", "TabletEraser", "Touch", "Unknown"};
    static const char* kPhase[] = {"Enter", "Leave", "Hover", "Press", "Move", "Release", "Cancel"};
}

void CanvasView::dispatchSynthesizedMouse(const PointerInputEvent& ev, QEvent::Type type)
{
    // Build a QMouseEvent from the pen and run it through our own mouse handlers so
    // every non-paint tool reacts to the pen exactly as it does to the mouse —
    // without depending on the OS's (unreliable) synthetic mouse. m_synthesizing*
    // marks the re-entry so those handlers don't treat it as a duplicate to drop.
    Qt::MouseButton button = ev.button;
    Qt::MouseButtons buttons = ev.buttons;
    if (type == QEvent::MouseButtonPress) {
        // A pen "press" is the tip touching: model it as the left button so click
        // tools (Select, Crop, Zoom, Move, ...) behave as with a left-click.
        if (button == Qt::NoButton) button = Qt::LeftButton;
        buttons |= Qt::LeftButton;
    } else if (type == QEvent::MouseButtonRelease) {
        if (button == Qt::NoButton) button = Qt::LeftButton;
        buttons &= ~Qt::LeftButton;
    }

    QMouseEvent me(type, ev.widgetPos, ev.globalPos, button, buttons, ev.modifiers);

    m_synthesizingMouseFromTablet = true;
    switch (type) {
    case QEvent::MouseButtonPress:   mousePressEvent(&me); break;
    case QEvent::MouseMove:          mouseMoveEvent(&me); break;
    case QEvent::MouseButtonRelease: mouseReleaseEvent(&me); break;
    default: break;
    }
    m_synthesizingMouseFromTablet = false;
}

void CanvasView::tabletEvent(QTabletEvent* e)
{
    const PointerPhase phase = CanvasInputMapper::mapTabletPhase(e->type());
    PointerInputEvent ev = CanvasInputMapper::fromTabletEvent(e, phase);

    // A QMouseEvent transfers keyboard focus to the widget automatically; a
    // QTabletEvent does not. Without this the canvas never gains focus from the
    // pen, so canvas shortcuts (tool keys, etc.) stay dead until the
    // user deliberately clicks with the mouse. Grab focus as soon as the pen
    // touches or hovers the canvas. Guarded so we don't re-focus on every sample.
    if (!hasFocus()
        && (phase == PointerPhase::Press
            || phase == PointerPhase::Move
            || phase == PointerPhase::Hover
            || phase == PointerPhase::Enter)) {
        setFocus(Qt::MouseFocusReason);
    }

    // Tablet input is the source of truth while the pen is in use; record it so the
    // OS's own synthetic QMouseEvent twin is suppressed (see mouse path).
    auto* layer = m_doc ? m_doc->activeLayer() : nullptr;
    fillPointerCanvasCoords(ev, layer);
    m_inputState.noteTabletEvent(ev);

    if (phase == PointerPhase::Leave) {
        releaseTabletViewportCursor();
        m_inputState.noteTabletLeave();
        logPointerInput(ev);
        if (m_selectRadiusOverlay)
            m_selectRadiusOverlay->clear();
        update();
        e->accept();
        return;
    }

    updateToolCursor();
    syncTabletViewportCursor();

    if (!m_doc) {
        e->ignore();
        return;
    }

    // Non-paint tools keep their QMouseEvent logic; drive it from the pen by
    // synthesising the matching mouse event ourselves. This is the single root-cause
    // fix that makes Hand (incl. Space-pan), Move, Select, Crop, Gradient, Fill,
    // Eyedropper, Zoom, Text and Shape all respond to the pen. Space-pan is part of
    // mousePressEvent, so it just works through this path too.
    // Keep the override in sync with the live modifier state for the pen too (the
    // mouse path does this on every move); the pen has no mouse-move safety net.
    refreshTemporaryOverride();
    // Every tool runs its QMouseEvent logic: the pen is normalised into a
    // PointerInputEvent and re-emitted as a mouse event we build ourselves
    // (rather than trusting the OS-synthesised one, which some tablet drivers
    // do not deliver). No tool consumes the pen's own sensors since the brush
    // engine was removed, so there is no second dispatch path left.
    switch (phase) {
    case PointerPhase::Press:
        dispatchSynthesizedMouse(ev, QEvent::MouseButtonPress);
        break;
    case PointerPhase::Move:
    case PointerPhase::Hover:
        dispatchSynthesizedMouse(ev, QEvent::MouseMove);
        break;
    case PointerPhase::Release:
        dispatchSynthesizedMouse(ev, QEvent::MouseButtonRelease);
        break;
    default:
        // Proximity in/out carries no usable position on some drivers.
        logPointerInput(ev);
        break;
    }
    syncTabletViewportCursor();
    e->accept();
}

QPointF CanvasView::screenToImage(QPointF screenPos, Layer* layer)
{
    if (!layer) return {};
    float ndcX = 2.0f * static_cast<float>(screenPos.x()) / width() - 1.0f;
    float ndcY = 1.0f - 2.0f * static_cast<float>(screenPos.y()) / height();

    float invZoom = 1.0f / m_doc->zoom;
    float docNdcX = (ndcX - static_cast<float>(m_doc->panOffset.x())) * invZoom;
    float docNdcY = (ndcY - static_cast<float>(m_doc->panOffset.y())) * invZoom;

    float invHx = 1.0f / m_canvasHalfExtents.x();
    float invHy = 1.0f / m_canvasHalfExtents.y();
    float canvasNdcX = docNdcX * invHx;
    float canvasNdcY = docNdcY * invHy;

    const bool shapeMaskEdit = m_editingMask
        && layer->isShapeLayer()
        && !layer->maskImage.isNull();
    // Masked shapes never render through the sprite (shapeSpriteRenderable), so
    // mask coordinates must be mapped in layer-image space to stay in sync with
    // both the live GPU path and the CPU projection.
    const bool shapeSpriteActive = shapeMaskEdit
        && layer->shapeSpriteRenderable();
    const QTransform t = shapeSpriteActive
        ? layer->shapeCache.spriteTransform
        : (layer->owner ? layer->owner->accumulatedTransform() : QTransform());
    QTransform inv = t.inverted();
    qreal lx, ly;
    inv.map(canvasNdcX, canvasNdcY, &lx, &ly);

    const QSize imgSize = shapeSpriteActive
        ? layer->shapeCache.image.size()
        : (layer->rasterStorage.isEnabled()
            ? layer->rasterBaseSize()
            : layer->cpuImage.size());
    float imgX = (static_cast<float>(lx) + 1.0f) * 0.5f * imgSize.width();
    float imgY = (1.0f - static_cast<float>(ly)) * 0.5f * imgSize.height();
    const QPointF rawImagePos(imgX, imgY);

    if (shapeSpriteActive && imgSize.width() > 0 && imgSize.height() > 0) {
        imgX = static_cast<float>(layer->maskOrigin.x())
            + imgX * static_cast<float>(layer->maskImage.width())
                / static_cast<float>(imgSize.width());
        imgY = static_cast<float>(layer->maskOrigin.y())
            + imgY * static_cast<float>(layer->maskImage.height())
                / static_cast<float>(imgSize.height());
    }

    if (m_editingMask) {
        const bool isTiled = layer->rasterStorage.isEnabled();
        const QRect lb = isTiled ? layer->rasterStorage.logicalBounds() : QRect();
        const QRectF maskBounds(QPointF(layer->maskOrigin), QSizeF(layer->maskImage.size()));
    }

    return {imgX, imgY};
}

bool CanvasView::expandLayerToRect(LayerTreeNode* node, Layer* layer,
                                   const QRect& requiredLayerRect, QPoint* outOffset)
{
    if (outOffset) *outOffset = QPoint(0, 0);
    if (!layer || layer->cpuImage.isNull() || requiredLayerRect.isEmpty())
        return false;

    const QRect current(0, 0, layer->cpuImage.width(), layer->cpuImage.height());
    if (current.contains(requiredLayerRect))
        return false;

    makeCurrent();

    // Offset existing content shifts by when the canvas grows toward -x/-y (same
    // formula ensureWritableRect uses internally).
    const int offX = std::max(0, -requiredLayerRect.left());
    const int offY = std::max(0, -requiredLayerRect.top());

    QTransform adj;
    const bool expanded = layer->ensureWritableRect(requiredLayerRect, &adj);
    if (expanded) {
        if (m_gpuViewport) {
            m_gpuViewport->uploadLayerTextureCpu(layer);
            m_gpuViewport->setupLayerFBO(layer);
        }

        const int newW = layer->cpuImage.width();
        const int newH = layer->cpuImage.height();
        if (layer->tiledSystem) {
            layer->tileManager.resize(newW, newH);
            layer->tileManager.markAllDirty();
        }

        if (node && !adj.isIdentity())
            node->transform = adj * node->transform;

        // Grow the mask to match, preserving existing content at the same offset.
        if (!layer->maskImage.isNull()
            && layer->maskImage.size() != layer->cpuImage.size()) {
            if (m_controller)
                m_controller->syncLayerMaskFromGpu(layer);
            QImage newMask(newW, newH, QImage::Format_Grayscale8);
            newMask.fill(255);
            QPainter mp(&newMask);
            mp.drawImage(offX, offY, layer->maskImage);
            mp.end();
            layer->maskImage = newMask;
            if (m_controller)
                m_controller->syncLayerMaskToGpu(layer);
            if (m_gpuViewport)
                m_gpuViewport->setupMaskFBO(layer);
        }

        if (outOffset) *outOffset = QPoint(offX, offY);
    }

    doneCurrent();
    return expanded;
}

QPointF CanvasView::constrainedGradientPoint(QPointF start, QPointF current,
                                             Qt::KeyboardModifiers modifiers) const
{
    if (!(modifiers & Qt::ShiftModifier))
        return current;

    QPointF delta = current - start;
    const double length = std::hypot(delta.x(), delta.y());
    if (length < 1e-6)
        return current;

    constexpr double step = 3.14159265358979323846 / 12.0;
    const double angle = std::atan2(delta.y(), delta.x());
    const double snapped = std::round(angle / step) * step;
    return QPointF(start.x() + std::cos(snapped) * length,
                   start.y() + std::sin(snapped) * length);
}

void CanvasView::beginGradientDrag(QPointF screenPos)
{
    if (!m_doc || !m_controller)
        return;

    // The drag/overlay live in screen space, so they work before a target layer
    // exists. Image-space endpoints are (re)computed at apply time against the
    // layer that is active then — the current one, or one auto-created on commit.
    m_gradientDragging = true;
    m_gradientStartScreen = screenPos;
    m_gradientCurrentScreen = screenPos;
    if (auto* layer = m_doc->activeLayer()) {
        m_gradientStartImage = screenToImage(screenPos, layer);
        m_gradientCurrentImage = m_gradientStartImage;
    }
    if (m_gradientOverlay)
        m_gradientOverlay->setLine(m_gradientStartScreen, m_gradientCurrentScreen,
                                   m_gradientDefinition.kind);
    update();
}

void CanvasView::updateGradientDrag(QPointF screenPos, Qt::KeyboardModifiers modifiers)
{
    if (!m_gradientDragging || !m_doc)
        return;

    const QPointF constrainedScreen = constrainedGradientPoint(
        m_gradientStartScreen, screenPos, modifiers);
    QPointF overlayStart = m_gradientStartScreen;
    QPointF overlayEnd = constrainedScreen;
    if ((modifiers & Qt::AltModifier)
        && (m_gradientDefinition.kind == GradientKind::Linear
            || m_gradientDefinition.kind == GradientKind::Reflected)) {
        overlayStart = m_gradientStartScreen - (constrainedScreen - m_gradientStartScreen);
    }

    m_gradientCurrentScreen = constrainedScreen;
    // Image-space endpoint is only needed at apply; skip it when no layer yet.
    if (auto* layer = m_doc->activeLayer())
        m_gradientCurrentImage = screenToImage(constrainedScreen, layer);
    if (m_gradientOverlay)
        m_gradientOverlay->setLine(overlayStart, overlayEnd, m_gradientDefinition.kind);
    update();
}

void CanvasView::endGradientDrag(QPointF screenPos, Qt::KeyboardModifiers modifiers)
{
    if (!m_gradientDragging || !m_doc || !m_controller)
        return;

    const QPointF constrainedScreen = constrainedGradientPoint(
        m_gradientStartScreen, screenPos, modifiers);

    // Only a real drag applies a gradient (a bare click is a no-op). Gate in
    // screen space so this works before any target layer exists.
    const double screenDist = std::hypot(constrainedScreen.x() - m_gradientStartScreen.x(),
                                          constrainedScreen.y() - m_gradientStartScreen.y());

    // End the gesture before any auto-create: newLayer() emits activeLayerChanged,
    // whose handler cancels an in-progress gradient drag.
    m_gradientDragging = false;
    if (m_gradientOverlay)
        m_gradientOverlay->finish();

    if (screenDist >= 1.0 && ensurePaintTargetLayer(tr("Gradient"))) {
        // Recompute both endpoints against the layer that is active now (the
        // existing one, or the one just auto-created — which has an identity
        // transform, so screen→image maps to document space).
        if (auto* layer = m_doc->activeLayer()) {
            QPointF startImage = screenToImage(m_gradientStartScreen, layer);
            QPointF endImage = screenToImage(constrainedScreen, layer);
            if ((modifiers & Qt::AltModifier)
                && (m_gradientDefinition.kind == GradientKind::Linear
                    || m_gradientDefinition.kind == GradientKind::Reflected)) {
                startImage = startImage - (endImage - startImage);
            }
            const double distance = std::hypot(endImage.x() - startImage.x(),
                                               endImage.y() - startImage.y());
            if (distance >= 1.0) {
                GradientApplication application;
                application.definition = m_gradientDefinition;
                application.definition.normalize();
                application.startPoint = startImage;
                application.endPoint = endImage;
                application.blendMode = m_gradientBlendMode;
                application.opacity = m_gradientOpacity;
                m_controller->applyGradient(application);
            }
        }
        m_controller->history().endMacro();   // commit grouped undo (no-op if none)
    }

    update();
}

void CanvasView::cancelGradientDrag()
{
    m_gradientDragging = false;
    if (m_gradientOverlay)
        m_gradientOverlay->finish();
    updateToolCursor();
    update();
}

// Lock Transparent Pixels honoured at the call site (no render-path changes):
// a paint op may recolour pixels but must never alter their alpha. Copies the
// alpha channel of `before` back over `result` (matching geometry). Pixels that
// were fully transparent stay transparent — i.e. paint only lands where alpha>0.
static void restoreAlphaFromSnapshot(QImage& result, const QImage& before)
{
    if (result.isNull() || before.isNull() || result.size() != before.size())
        return;
    if (result.format() != QImage::Format_RGBA8888)
        result = result.convertToFormat(QImage::Format_RGBA8888);
    const QImage b = before.convertToFormat(QImage::Format_RGBA8888);
    const int w = result.width(), h = result.height();
    for (int y = 0; y < h; ++y) {
        uchar* rp = result.scanLine(y);
        const uchar* bp = b.constScanLine(y);
        for (int x = 0; x < w; ++x)
            rp[x * 4 + 3] = bp[x * 4 + 3];
    }
}

void CanvasView::fillBucket(QPointF screenPos)
{
    auto* node = m_doc->activeNode();
    auto* layer = m_doc->activeLayer();
    if (!node || !layer) return;
    if (!m_controller) return;

    if (layer->rasterStorage.isEnabled()) {
        layer->cpuImage = layer->compositeImage();
        layer->rasterStorage.clear();
        layer->textureOutdated = true;
    }

    QPointF imgPos = screenToImage(screenPos, layer);
    // floor (not truncate) so clicks outside the layer to the left/top map to the
    // correct negative pixel — needed before the layer is expanded below.
    int ix = static_cast<int>(std::floor(imgPos.x()));
    int iy = static_cast<int>(std::floor(imgPos.y()));

    QColor color = m_fillBucketColor;
    int tolerance = m_fillBucketTolerance;

    const bool hasSelection = m_doc->selection.active() && !m_doc->selection.isEmpty();

    // Snapshot BEFORE any expansion so undo restores the original pixels AND the
    // original transform (the expansion adjusts node->transform).
    QImage before = layer->cpuImage.copy();
    QTransform beforeT = node->transform;

    // A flood fill (no selection) can create content in transparent areas outside
    // the layer's current bounds: grow the layer's internal canvas to span the
    // document so the fill floods the whole visible area, then carry on at the
    // click point.
    // Transparency-locked layers must not gain opacity in empty areas, so skip.
    if (!hasSelection && !node->isTransparencyLocked()) {
        bool invOk = false;
        const QTransform inv = node->accumulatedTransform().inverted(&invOk);
        if (invOk) {
            const QSize docSize = m_doc->size;
            const QSize imgSize = layer->cpuImage.size();
            auto docToLayer = [&](double dx, double dy) {
                const double cnx = dx / std::max(1, docSize.width()) * 2.0 - 1.0;
                const double cny = 1.0 - dy / std::max(1, docSize.height()) * 2.0;
                qreal lx = 0.0, ly = 0.0;
                inv.map(cnx, cny, &lx, &ly);
                return QPointF((lx + 1.0) * 0.5 * imgSize.width(),
                               (1.0 - ly) * 0.5 * imgSize.height());
            };
            QPolygonF docPoly;
            docPoly << docToLayer(0, 0)
                    << docToLayer(docSize.width(), 0)
                    << docToLayer(docSize.width(), docSize.height())
                    << docToLayer(0, docSize.height());
            QRect required = QRect(0, 0, imgSize.width(), imgSize.height())
                                 .united(docPoly.boundingRect().toAlignedRect())
                                 .united(QRect(ix, iy, 1, 1));
            // Safety cap: a heavily down-scaled layer maps the document to a huge
            // layer-pixel area — don't request a gigantic buffer.
            constexpr int kMaxFillDim = 16384;
            if (required.width() <= kMaxFillDim && required.height() <= kMaxFillDim) {
                QPoint off;
                if (expandLayerToRect(node, layer, required, &off)) {
                    ix += off.x();
                    iy += off.y();
                }
            }
        }
    }

    int lw = layer->cpuImage.width();
    int lh = layer->cpuImage.height();
    if (ix < 0 || iy < 0 || ix >= lw || iy >= lh) return;

    cv::Mat cvImg = ImageEngine::toCvMatFast(layer->cpuImage);
    if (cvImg.empty()) return;

    if (hasSelection) {
        cv::Mat layerMask = m_controller->makeLayerMask(layer);
        cv::Mat filled(cvImg.size(), cvImg.type(),
            ImageEngine::qColorToScalar(color));
        if (!layerMask.empty())
            filled.copyTo(cvImg, layerMask);
        else
            cvImg = filled;
    } else {
        cv::Scalar cvColor = ImageEngine::qColorToScalar(color);
        cv::Mat result = ImageEngine::fillRegion(cvImg, ix, iy, cvColor,
            tolerance / 255.0f);
        cvImg = result;
    }

    if (cvImg.empty()) return;

    layer->cpuImage = ImageEngine::toQImageFast(cvImg);

    // Lock Transparent Pixels: fill recolours existing pixels but cannot create
    // opacity in transparent areas. (Expansion was skipped in this case, so the
    // snapshot still matches the current image size.)
    if (node->isTransparencyLocked())
        restoreAlphaFromSnapshot(layer->cpuImage, before);

    m_controller->markLayerDirty(layer);
    layer->textureOutdated = true;
    m_controller->syncLayerToGpu(layer);
    // Push manually (not pushLayerSnapshot) so the before/after transforms differ
    // when the layer was expanded — undo must restore the pre-expansion frame.
    m_controller->history().push(std::make_unique<FilterCommand>(
        m_doc, m_doc->activeFlatIndex,
        std::move(before), beforeT,
        layer->cpuImage.copy(), node->transform,
        tr("Fill Bucket")));
    emit m_controller->imageChanged();
    update();
}

// ── Selection Methods ────────────────────────────────────────

QPointF CanvasView::screenToDocument(QPointF screenPos)
{
    float ndcX = 2.0f * static_cast<float>(screenPos.x()) / width() - 1.0f;
    float ndcY = 1.0f - 2.0f * static_cast<float>(screenPos.y()) / height();

    float invZoom = 1.0f / m_doc->zoom;
    float docNdcX = (ndcX - static_cast<float>(m_doc->panOffset.x())) * invZoom;
    float docNdcY = (ndcY - static_cast<float>(m_doc->panOffset.y())) * invZoom;

    float invHx = 1.0f / m_canvasHalfExtents.x();
    float invHy = 1.0f / m_canvasHalfExtents.y();
    float canvasNdcX = docNdcX * invHx;
    float canvasNdcY = docNdcY * invHy;

    float docX = (canvasNdcX + 1.0f) * 0.5f * m_doc->size.width();
    float docY = (1.0f - canvasNdcY) * 0.5f * m_doc->size.height();

    return {docX, docY};
}

void CanvasView::updateMagneticEdgeMap()
{
    m_magneticEdgeReady = false;
    if (!m_doc || m_doc->size.isEmpty()) return;

    // Edge-detect the document composite in document space: the active layer
    // alone misses edges from other layers, reads stale pixels on tiled
    // layers, and its pixel grid distorts the snap radius once transformed.
    RenderContext ctx;
    ctx.document = m_doc;
    ctx.outputSize = m_doc->size;
    ctx.documentRect = QRectF(QPointF(0, 0), m_doc->size);
    ctx.targetType = RenderTargetType::Canvas;
    ctx.highQuality = true;
    QImage comp = DocumentCompositor::composite(m_doc, ctx);
    if (comp.isNull()) return;

    cv::Mat cvImg = ImageEngine::toCvMat(comp);
    if (cvImg.empty()) return;

    cv::Mat gray;
    cv::cvtColor(cvImg, gray, cv::COLOR_BGRA2GRAY);

    cv::Mat gradX, gradY;
    cv::Sobel(gray, gradX, CV_32F, 1, 0, 3);
    cv::Sobel(gray, gradY, CV_32F, 0, 1, 3);

    m_magneticEdgeW = gray.cols;
    m_magneticEdgeH = gray.rows;
    m_magneticEdgeMap.resize(m_magneticEdgeW * m_magneticEdgeH);

    float maxGrad = 0.0f;
    for (int y = 0; y < m_magneticEdgeH; ++y) {
        const float* gxRow = gradX.ptr<float>(y);
        const float* gyRow = gradY.ptr<float>(y);
        for (int x = 0; x < m_magneticEdgeW; ++x) {
            float g = std::sqrt(gxRow[x] * gxRow[x] + gyRow[x] * gyRow[x]);
            m_magneticEdgeMap[y * m_magneticEdgeW + x] = g;
            if (g > maxGrad) maxGrad = g;
        }
    }

    // Normalize to 0..1
    if (maxGrad > 0.001f) {
        for (auto& v : m_magneticEdgeMap)
            v /= maxGrad;
    }

    m_magneticEdgeReady = true;
}

QPointF CanvasView::documentToLayerImage(QPointF docPos, Layer* layer) const
{
    if (!m_doc || !layer || m_doc->size.width() <= 0 || m_doc->size.height() <= 0)
        return {};

    const QSize imgSize = layer->rasterStorage.isEnabled()
        ? layer->rasterBaseSize()
        : layer->cpuImage.size();
    if (imgSize.width() <= 0 || imgSize.height() <= 0)
        return {};

    const qreal canvasX = docPos.x() / static_cast<qreal>(m_doc->size.width()) * 2.0 - 1.0;
    const qreal canvasY = 1.0 - docPos.y() / static_cast<qreal>(m_doc->size.height()) * 2.0;

    const QTransform layerTransform = layer->owner ? layer->owner->accumulatedTransform() : QTransform();
    const QTransform inv = layerTransform.inverted();
    qreal layerX = 0.0;
    qreal layerY = 0.0;
    inv.map(canvasX, canvasY, &layerX, &layerY);

    return QPointF((layerX + 1.0) * 0.5 * imgSize.width(),
                   (1.0 - layerY) * 0.5 * imgSize.height());
}

QPointF CanvasView::layerImageToDocument(QPointF imagePos, Layer* layer) const
{
    if (!m_doc || !layer || m_doc->size.width() <= 0 || m_doc->size.height() <= 0)
        return {};

    const QSize imgSize = layer->rasterStorage.isEnabled()
        ? layer->rasterBaseSize()
        : layer->cpuImage.size();
    if (imgSize.width() <= 0 || imgSize.height() <= 0)
        return {};

    const qreal layerX = imagePos.x() / static_cast<qreal>(imgSize.width()) * 2.0 - 1.0;
    const qreal layerY = 1.0 - imagePos.y() / static_cast<qreal>(imgSize.height()) * 2.0;

    const QTransform layerTransform = layer->owner ? layer->owner->accumulatedTransform() : QTransform();
    qreal canvasX = 0.0;
    qreal canvasY = 0.0;
    layerTransform.map(layerX, layerY, &canvasX, &canvasY);

    return QPointF((canvasX + 1.0) * 0.5 * m_doc->size.width(),
                   (1.0 - canvasY) * 0.5 * m_doc->size.height());
}

QPointF CanvasView::snapToEdge(QPointF docPos)
{
    if (!m_magneticEdgeReady || !m_doc) return docPos;

    // The edge map is in document space; convert the screen-px search radius
    // to doc px so the magnet feels the same at any zoom.
    int cx = docPixelIndex(docPos.x());
    int cy = docPixelIndex(docPos.y());
    const float zoom = m_doc->zoom > 0.01f ? m_doc->zoom : 1.0f;
    int radius = std::max(1, static_cast<int>(std::round(m_magneticSearchRadius / zoom)));

    if (cx < 0 || cx >= m_magneticEdgeW || cy < 0 || cy >= m_magneticEdgeH)
        return docPos;

    float bestVal = -1.0f;
    int bestX = cx, bestY = cy;

    int x1 = std::max(0, cx - radius);
    int y1 = std::max(0, cy - radius);
    int x2 = std::min(m_magneticEdgeW - 1, cx + radius);
    int y2 = std::min(m_magneticEdgeH - 1, cy + radius);

    for (int y = y1; y <= y2; ++y) {
        for (int x = x1; x <= x2; ++x) {
            float g = m_magneticEdgeMap[y * m_magneticEdgeW + x];
            if (g > bestVal) {
                bestVal = g;
                bestX = x;
                bestY = y;
            }
        }
    }

    return QPointF(static_cast<qreal>(bestX), static_cast<qreal>(bestY));
}

QImage CanvasView::quickToolSourceImage(Layer* layer) const
{
    // compositeImage() folds rasterStorage tiles (the truth for tiled layers,
    // where cpuImage is stale) and falls back to a cpuImage copy otherwise.
    return layer ? layer->compositeImage() : QImage();
}

void CanvasView::pushSelectionGestureUndo(const char* name)
{
    if (!m_controller || !m_doc) return;
    QImage after = m_doc->selection.image().copy();
    bool afterActive = m_doc->selection.active();
    if (after == m_selectGestureBefore
        && afterActive == m_selectGestureBeforeActive)
        return;
    m_controller->history().push(std::make_unique<SelectionCommand>(
        m_doc, m_selectGestureBefore, after,
        m_selectGestureBeforeActive, afterActive, name));
    emit m_controller->selectionChanged();
}

void CanvasView::reprojectSelectionDragOverlay()
{
    if (!m_selectDragOverlay || m_currentTool != Tool::Select) return;

    if (m_selectDragging) {
        bool ellipse = m_selectType == SelectType::Elliptical;
        m_selectDragOverlay->beginRect(documentToScreen(m_selectStart), ellipse);
        m_selectDragOverlay->updateRect(documentToScreen(m_selectCurrent));
    } else if (m_lassoDrawing) {
        QVector<QPointF> pts;
        pts.reserve(static_cast<int>(m_lassoPoints.size()));
        for (const QPointF& p : m_lassoPoints)
            pts.push_back(documentToScreen(p));
        m_selectDragOverlay->setLassoPath(pts);
    } else if (m_polyLassoDrawing) {
        updatePolyLassoOverlay();
    } else if (m_movingSelection) {
        m_selectDragOverlay->setScreenRect(documentRectToScreen(
            m_selectMoveBoundsBefore.translated(m_selectMoveCurrentDelta)));
    }
}

QRect CanvasView::doQuickSelectDab(const QPointF& docPos)
{
    if (m_quickSelectSrcImage.isNull()) return {};

    auto* layer = m_doc->activeLayer();
    if (!layer) return {};

    int docW = m_doc->size.width();
    int docH = m_doc->size.height();
    int sw = m_quickSelectSrcImage.width();
    int sh = m_quickSelectSrcImage.height();
    const uchar* srcBits = m_quickSelectSrcImage.bits();

    // Compute inverse affine (doc-pixel → layer-pixel) if layer is transformed
    double inv00 = 1.0, inv01 = 0.0, inv02 = 0.0;
    double inv10 = 0.0, inv11 = 1.0, inv12 = 0.0;
    const QTransform lxf = layer->owner ? layer->owner->accumulatedTransform() : QTransform();
    bool hasTransform = (lxf.m11() != 1.0 || lxf.m22() != 1.0 ||
                         lxf.m31() != 0.0 || lxf.m32() != 0.0 ||
                         lxf.m12() != 0.0 || lxf.m21() != 0.0);
    if (hasTransform) {
        QTransform invT = lxf.inverted();
        inv00 = sw * invT.m11() / docW;  inv01 = -sw * invT.m21() / docH;
        inv02 = sw * 0.5 * (1.0 - invT.m11() + invT.m21() + invT.m31());
        inv10 = -sh * invT.m12() / docW;  inv11 = sh * invT.m22() / docH;
        inv12 = sh * 0.5 * (1.0 + invT.m12() - invT.m22() - invT.m32());
    }

    // Fold half a pixel into the translation so the map takes doc-pixel CENTRES
    // to layer space; flooring that is the layer pixel a doc pixel sits on. The
    // reads below used to round a corner-mapped coordinate instead, which is
    // half a layer pixel off as soon as the layer is scaled or rotated (exact
    // for an untransformed layer, where this is a no-op).
    const double inv02c = inv02 + 0.5 * (inv00 + inv01);
    const double inv12c = inv12 + 0.5 * (inv10 + inv11);

    // Dab center in doc-pixel coords
    int cx = docPixelIndex(docPos.x());
    int cy = docPixelIndex(docPos.y());
    int brushR = static_cast<int>(m_quickSelectSize * 0.5f);
    if (brushR < 1) brushR = 1;

    // Seed color: map dab center (doc-pixel) to layer pixel and read
    double seedLx = inv00 * cx + inv01 * cy + inv02c;
    double seedLy = inv10 * cx + inv11 * cy + inv12c;
    int seedLxI = std::clamp(docPixelIndex(seedLx), 0, sw - 1);
    int seedLyI = std::clamp(docPixelIndex(seedLy), 0, sh - 1);
    const uchar* sp = srcBits + (seedLyI * sw + seedLxI) * 4;
    int sR = sp[0], sG = sp[1], sB = sp[2], sA = sp[3];

    int mw = m_doc->selection.width();
    int mh = m_doc->selection.height();

    int x1 = std::clamp(cx - brushR, 0, docW - 1);
    int y1 = std::clamp(cy - brushR, 0, docH - 1);
    int x2 = std::clamp(cx + brushR, 0, docW - 1);
    int y2 = std::clamp(cy + brushR, 0, docH - 1);

    const int brushR2 = brushR * brushR;
    const bool intersect = m_selectMode == SelectMode::Intersect
                        && !m_quickSelectOriginal.isNull();

    for (int y = y1; y <= y2; ++y) {
        if (y >= mh) continue;
        const int dy = y - cy;
        uchar* maskRow = m_doc->selection.image().scanLine(y);
        const uchar* origRow = (intersect && y < m_quickSelectOriginal.height())
            ? m_quickSelectOriginal.constScanLine(y) : nullptr;
        for (int x = x1; x <= x2; ++x) {
            if (x >= mw) continue;
            // Restrict the dab footprint to a circle so the painted area matches
            // the circular radius cursor (was the full square bounding box).
            const int dx = x - cx;
            if (dx * dx + dy * dy > brushR2) continue;
            // Map doc-pixel to layer-pixel for color reading
            double lx = inv00 * x + inv01 * y + inv02c;
            double ly = inv10 * x + inv11 * y + inv12c;
            int lxI = std::clamp(docPixelIndex(lx), 0, sw - 1);
            int lyI = std::clamp(docPixelIndex(ly), 0, sh - 1);
            const uchar* px = srcBits + (lyI * sw + lxI) * 4;
            if (SelectionMask::colorMatches(px, sR, sG, sB, sA,
                                            m_quickSelectTolerance)) {
                if (m_selectMode == SelectMode::Subtract)
                    maskRow[x] = 0;
                else if (intersect)
                    maskRow[x] = origRow ? origRow[x] : 0;
                else
                    maskRow[x] = 255;
            }
        }
    }

    return QRect(x1, y1, x2 - x1 + 1, y2 - y1 + 1);
}



// ── Bounding Box / Transform ─────────────────────────────────



void CanvasView::bakeTextLayerResolution(LayerTreeNode* node)
{
    if (!node || !node->layer || !node->layer->textData) {
        return;
    }
    auto& td = *node->layer->textData;
    if (td.flowMode != TextFlowMode::Point || !m_doc) {
        return;
    }
    // Bake the layer's effective (WORLD) scale into the font so nested text inside
    // a scaled group re-renders crisp instead of scaling the raster cache. The
    // basis lengths are measured in VISUAL (document-pixel) space — canvas NDC
    // is anisotropic for non-square documents, so NDC lengths of a rotated
    // basis mix the aspect ratio into the "scale": a pure visual rotation would
    // read as scale ≠ 1, trigger a spurious bake, and distort the text (and
    // each later gesture would re-bake and compound it). Measured visually, a
    // rotation leaves the basis lengths unchanged and the bake is a no-op.
    const QTransform worldXf = node->accumulatedTransform();

    const int docW = std::max(1, m_doc->size.width());
    const int docH = std::max(1, m_doc->size.height());

    // Visual extents (in document pixels) the layer currently maps to, vs the
    // un-scaled baseline = the cpuImage's own pixel size.
    const double effW = std::hypot(worldXf.m11() * docW, worldXf.m12() * docH);
    const double effH = std::hypot(worldXf.m21() * docW, worldXf.m22() * docH);
    const double imgW = node->layer->cpuImage.width();
    const double imgH = node->layer->cpuImage.height();

    if (imgW < 1.0 || imgH < 1.0) {
        return;
    }

    const double scaleX = effW / imgW;
    const double scaleY = effH / imgH;
    const double scale = std::sqrt(scaleX * scaleY);
    if (std::abs(scale - 1.0) < 1e-4) {
        return;
    }

    for (int i = 0; i < (int)td.spans.size(); ++i) {
        td.spans[i].fontSize = std::max(1.0f, static_cast<float>(td.spans[i].fontSize * scale));
    }
    td.dirty = true;

    TextRenderer renderer;
    renderer.render(td, node->layer->cpuImage);

    // If layer has a mask, scale it to match the new cpuImage size
    auto* layer = node->layer.get();
    if (!layer->maskImage.isNull() && layer->maskImage.size() != layer->cpuImage.size()) {
        makeCurrent();
        if (layer->maskTextureId)
            m_controller->syncLayerMaskFromGpu(layer);
        doneCurrent();
        QImage newMask(layer->cpuImage.size(), QImage::Format_Grayscale8);
        newMask.fill(255);
        QPainter mp(&newMask);
        mp.setRenderHint(QPainter::SmoothPixmapTransform);
        mp.drawImage(QRect(QPoint(0,0), layer->cpuImage.size()), layer->maskImage);
        mp.end();
        layer->maskImage = newMask;
        layer->maskTextureOutdated = true;
    }

    fitTextLayerTransformToImage(node);

    node->layer->textureOutdated = true;
    node->invalidateEffects();
    // Refresh the display immediately (same as rerenderTextLayer): bump the
    // composition generation so the projection cache rebuilds and repaint.
    if (m_doc) ++m_doc->compositionGeneration;
    makeCurrent();
    syncLayersToGpu();
    doneCurrent();
    update();
}

bool CanvasView::bakeGroupVectorChildrenToComposite(
    LayerTreeNode* groupNode,
    const QString& cmdName,
    CompositeCommand& composite)
{
    // TODO - review
    if (!groupNode || groupNode->type != LayerTreeNode::Type::Group || !m_doc)
        return false;

    std::vector<int> textIdx;
    std::vector<TextLayerData> tdBefore;
    std::vector<QTransform> txfBefore;
    std::vector<int> shapeIdx;
    std::vector<ShapeData> shapeBefore;
    std::vector<QImage> shapeImgBefore;
    std::vector<QTransform> shapeXfBefore;

    const auto flat = m_doc->flatten();
    for (int i = 0; i < static_cast<int>(flat.size()); ++i) {
        auto* n = flat[i];
        if (!n || !n->layer) continue;
        bool inGroup = false;
        for (auto* p = n->parent; p; p = p->parent)
            if (p == groupNode) { inGroup = true; break; }
        if (!inGroup) continue;
        if (n->layer->textData
            && n->layer->textData->flowMode == TextFlowMode::Point) {
            textIdx.push_back(i);
            tdBefore.push_back(*n->layer->textData);
            txfBefore.push_back(n->transform);
        } else if (n->layer->shapeData) {
            shapeIdx.push_back(i);
            shapeBefore.push_back(*n->layer->shapeData);
            shapeImgBefore.push_back(n->layer->cpuImage.copy());
            shapeXfBefore.push_back(n->transform);
        }
    }

    if (textIdx.empty() && shapeIdx.empty())
        return false;

    for (int idx : textIdx) {
        if (auto* tn = m_doc->nodeAt(idx))
            bakeTextLayerResolution(tn);
    }
    std::vector<bool> shapeBaked(shapeIdx.size(), false);
    for (size_t i = 0; i < shapeIdx.size(); ++i)
        shapeBaked[i] =
            m_controller->bakeShapeLayerResolutionInPlace(shapeIdx[i]);

    for (size_t i = 0; i < textIdx.size(); ++i) {
        auto* tn = m_doc->nodeAt(textIdx[i]);
        if (!tn || !tn->layer || !tn->layer->textData) continue;
        composite.add(std::make_unique<TextEditCommand>(
            m_doc, textIdx[i], tdBefore[i], *tn->layer->textData,
            txfBefore[i], tn->transform, cmdName));
    }
    for (size_t i = 0; i < shapeIdx.size(); ++i) {
        if (!shapeBaked[i]) continue;
        auto* sn = m_doc->nodeAt(shapeIdx[i]);
        if (!sn || !sn->layer || !sn->layer->shapeData) continue;
        composite.add(std::make_unique<ModifyShapeCommand>(
            m_doc, shapeIdx[i], shapeBefore[i], *sn->layer->shapeData,
            shapeImgBefore[i], sn->layer->cpuImage,
            shapeXfBefore[i], sn->transform, cmdName));
    }

    // The bake mutated each child's content in place (text fontSize re-rendered,
    // shape geometry re-rasterised). The active node is the GROUP, so the
    // controller's commitTextEdit/bakeShapeTransform paths — which would have
    // emitted layerChanged for a directly-selected child — never ran. Notify the
    // UI per baked child so the options bar (text font size, etc.) reflects the
    // recalculated values, matching the directly-selected-layer behaviour.
    if (m_controller) {
        for (int idx : textIdx)
            emit m_controller->layerChanged(idx);
        for (size_t i = 0; i < shapeIdx.size(); ++i)
            if (shapeBaked[i])
                emit m_controller->layerChanged(shapeIdx[i]);
    }
    return true;
}

bool CanvasView::bakeVectorNodeToComposite(
    LayerTreeNode* node, int flatIndex,
    const QTransform& beforeTransform,
    const QString& cmdName,
    CompositeCommand& composite)
{
    if (!node || !node->layer || !m_doc || !m_controller)
        return false;

    // Point text: re-render at the new world scale (fontSize + cpuImage +
    // transform mutate together) and store a TextEditCommand restoring all three.
    if (node->layer->textData
        && node->layer->textData->flowMode == TextFlowMode::Point) {
        const TextLayerData tdBefore = *node->layer->textData;
        bakeTextLayerResolution(node);
        composite.add(std::make_unique<TextEditCommand>(
            m_doc, flatIndex, tdBefore, *node->layer->textData,
            beforeTransform, node->transform, cmdName));
        emit m_controller->layerChanged(flatIndex);
        return true;
    }

    // Shape: re-rasterise at the new world scale, storing a ModifyShapeCommand.
    if (node->layer->shapeData) {
        const ShapeData shapeBefore = *node->layer->shapeData;
        const QImage imgBefore = node->layer->cpuImage.copy();
        if (m_controller->bakeShapeLayerResolutionInPlace(flatIndex)) {
            composite.add(std::make_unique<ModifyShapeCommand>(
                m_doc, flatIndex, shapeBefore, *node->layer->shapeData,
                imgBefore, node->layer->cpuImage,
                beforeTransform, node->transform, cmdName));
            emit m_controller->layerChanged(flatIndex);
            return true;
        }
    }

    return false;
}

QPointF CanvasView::screenToCanvasNdc(QPointF screenPos) const
{
    float ndcX = 2.0f * static_cast<float>(screenPos.x()) / width() - 1.0f;
    float ndcY = 1.0f - 2.0f * static_cast<float>(screenPos.y()) / height();
    float invZoom = 1.0f / m_doc->zoom;
    float docNdcX = (ndcX - static_cast<float>(m_doc->panOffset.x())) * invZoom;
    float docNdcY = (ndcY - static_cast<float>(m_doc->panOffset.y())) * invZoom;
    float invHx = 1.0f / m_canvasHalfExtents.x();
    float invHy = 1.0f / m_canvasHalfExtents.y();
    return QPointF(docNdcX * invHx, docNdcY * invHy);
}

QPointF CanvasView::documentToScreen(QPointF docPos) const
{
    if (!m_doc || m_doc->size.width() <= 0 || m_doc->size.height() <= 0 || width() <= 0 || height() <= 0)
        return {};

    float canvasX = static_cast<float>(docPos.x()) / m_doc->size.width() * 2.0f - 1.0f;
    float canvasY = 1.0f - static_cast<float>(docPos.y()) / m_doc->size.height() * 2.0f;
    float ndcX = static_cast<float>(m_doc->panOffset.x())
               + m_doc->zoom * static_cast<float>(m_canvasHalfExtents.x()) * canvasX;
    float ndcY = static_cast<float>(m_doc->panOffset.y())
               + m_doc->zoom * static_cast<float>(m_canvasHalfExtents.y()) * canvasY;
    return QPointF((ndcX + 1.0f) * 0.5f * width(),
                   (1.0f - ndcY) * 0.5f * height());
}

QRectF CanvasView::documentRectToScreen(const QRectF& docRect) const
{
    QPointF topLeft = documentToScreen(docRect.topLeft());
    QPointF bottomRight = documentToScreen(docRect.bottomRight());
    return QRectF(topLeft, bottomRight).normalized();
}

// Grab width for an unfilled/open path's outline, in screen pixels: a hairline
// stroke has no area to click, so the hit test needs a constant on-screen
// tolerance. Converted to canvas units per call, which is what keeps it
// usable at every zoom level without the geometry itself depending on zoom.
static constexpr double kPathPickSlopPx = 4.0;
// How far the cursor may drift and still count as "the same spot" for
// Alt+click cycling through overlapping objects.
static constexpr double kOverlapCycleSlopPx = 3.0;

// `px` screen pixels as a length in canvas-NDC x units at the current zoom.
double CanvasView::screenLengthToCanvasNdcX(double px) const
{
    if (!m_doc || width() <= 0) return 0.0;
    const double zoom = std::max(1e-6f, m_doc->zoom);
    const double halfX = std::max(1e-6, static_cast<double>(m_canvasHalfExtents.x()));
    return (2.0 * px / width()) / (zoom * halfX);
}

int CanvasView::flatIndexOfNode(const LayerTreeNode* node) const
{
    if (!m_doc || !node) return -1;
    const auto flat = m_doc->flatten();
    for (int i = 0; i < static_cast<int>(flat.size()); ++i) {
        if (flat[i] == node) return i;
    }
    return -1;
}

std::vector<int> CanvasView::pickLayerStackAtScreenPos(QPointF screenPos,
                                                       bool tightToContent)
{
    std::vector<int> hits;
    if (!m_doc || m_doc->flatCount() == 0) return hits;

    const QPointF canvasPos = screenToCanvasNdc(screenPos);

    auto flat = m_doc->flatten();
    // Index 0 = topmost (inserted at roots.begin()), iterate forward, so the
    // returned stack reads front-to-back — which is the order "click again to
    // reach the object underneath" needs.
    for (int i = 0; i < static_cast<int>(flat.size()); ++i) {
        auto* node = flat[i];
        // Effective, not own: a layer inside a hidden or locked group is not
        // clickable even with its own toggles on (LayerTreeNode's inherited
        // container state).
        if (!node->isEffectivelyVisible()) continue;
        if (node->type != LayerTreeNode::Type::Layer) continue;
        if (!node->layer) continue;
        if (node->isPositionLocked()) continue;

        if (node->layer->shapeData) {
            const ShapeData& shape = *node->layer->shapeData;
            // shapegeom owns this transform chain — the renderer, CAM and this
            // hit test used to derive it separately, which is how "I can see
            // it but cannot click it" bugs happen.
            const QTransform localToNdc = shapegeom::localToNdc(
                *node, shape.transform.localToCanvas,
                objbounds::shapeNdcCentre(shape),
                node->layer->spriteFootprintPx(), m_doc->size);

            const QPainterPath path =
                localToNdc.map(ShapeVectorRenderer::buildPath(shape.path));
            bool hit = false;
            // Any closed subpath bounds a fillable area; the aggregate
            // VectorPath::closed flag says nothing about a compound path whose
            // first subpath happens to be open.
            if (pathops::hasClosedSubpath(shape.path))
                hit = path.contains(canvasPos);

            if (!hit) {
                // An unfilled or open path is only reachable by its outline, so
                // give it a minimum grab width in canvas units: a hairline
                // stroke would otherwise be unclickable at any zoom.
                const double strokeNdc = shape.style.strokeEnabled
                    ? std::max(0.0, shape.style.strokeWidth) : 0.0;
                const double grabNdc = std::max(
                    strokeNdc, screenLengthToCanvasNdcX(kPathPickSlopPx));
                QPainterPathStroker stroker;
                stroker.setWidth(grabNdc);
                stroker.setJoinStyle(Qt::RoundJoin);
                stroker.setCapStyle(shape.path.closed ? Qt::SquareCap : Qt::RoundCap);
                hit = stroker.createStroke(path).contains(canvasPos);
            }

            if (!hit)
                continue;
            hits.push_back(i);
            continue;
        }

        bool invertible = false;
        const QTransform inv = node->accumulatedTransform().inverted(&invertible);
        if (!invertible) continue;
        QPointF localPos = inv.map(canvasPos);
        if (localPos.x() < -1.0 || localPos.x() > 1.0 ||
            localPos.y() < -1.0 || localPos.y() > 1.0)
            continue;

        // By default a click anywhere inside the full layer image rect counts.
        // For auto-select we instead restrict the hit to the painted (dab)
        // bounds so a small stroke on a canvas-sized layer is picked by its
        // actual content — matching the transform outline rather than the
        // transparent padding out to the canvas edges.
        if (tightToContent) {
            const QSize baseSize = node->layer->rasterBaseSize();
            const QRect content = cachedLayerVisiblePixelBounds(node->layer.get());
            if (!content.isEmpty() && !baseSize.isEmpty()) {
                const double px = (localPos.x() + 1.0) * 0.5 * baseSize.width();
                const double py = (1.0 - localPos.y()) * 0.5 * baseSize.height();
                if (!QRectF(content).contains(px, py))
                    continue;
            }
        }

        hits.push_back(i);
    }
    return hits;
}

int CanvasView::pickLayerAtScreenPos(QPointF screenPos, bool tightToContent)
{
    const auto hits = pickLayerStackAtScreenPos(screenPos, tightToContent);
    return hits.empty() ? -1 : hits.front();
}

// ── Hierarchical selection ──────────────────────────────────────────────────
//
// A click says WHERE, the editing context says AT WHICH LEVEL. The leaf object
// under the cursor is only the starting point: what gets selected is that
// leaf's ancestor sitting directly inside Document::editingGroup(), so at the
// document root a click on a path three groups deep selects the outermost
// group, and inside that group the same click selects its own child. This is
// what makes a group behave as one object without ever needing to be
// ungrouped to edit its contents.
LayerTreeNode* CanvasView::resolveClickTarget(int leafFlatIndex, bool pierce) const
{
    if (!m_doc) return nullptr;
    auto* leaf = m_doc->nodeAt(leafFlatIndex);
    if (!leaf) return nullptr;
    // Ctrl+click addresses the object itself, ignoring every group above it.
    if (pierce) return leaf;

    auto* context = m_doc->editingGroup();
    auto* inside = leaf->ancestorInside(context);
    if (!inside) {
        // The click landed outside the group being edited, which in every
        // reference editor means leaving it: resolve from the document root
        // instead of selecting nothing.
        inside = leaf->rootAncestor();
    }
    // A Layer container is organization, not an object: it is traversed, never
    // returned. Descending one level per iteration keeps nested Layers working
    // and terminates, because each step lands strictly closer to the leaf.
    while (inside && inside != leaf && inside->isSelectionTransparent()) {
        auto* deeper = leaf->ancestorInside(inside);
        if (!deeper) break;
        inside = deeper;
    }
    return inside;
}

bool CanvasView::applyHierarchicalClick(QPointF screenPos,
                                        Qt::KeyboardModifiers mods)
{
    if (!m_doc || !m_controller) return false;

    const auto stack = pickLayerStackAtScreenPos(screenPos, true);
    if (stack.empty()) {
        // Empty canvas: a plain click leaves the current group, mirroring
        // Illustrator's "click outside to exit isolation".
        m_overlapCycleIndex = 0;
        return false;
    }

    // Alt+click walks DOWN the stack of things under the cursor, one object per
    // click, as long as the cursor stays put — the standard way to reach an
    // object buried under another.
    const bool cycle = (mods & Qt::AltModifier) != 0;
    if (cycle && QLineF(screenPos, m_overlapCycleAnchor).length() <= kOverlapCycleSlopPx)
        m_overlapCycleIndex = (m_overlapCycleIndex + 1) % static_cast<int>(stack.size());
    else
        m_overlapCycleIndex = 0;
    m_overlapCycleAnchor = screenPos;

    const int leafIndex = stack[std::min<std::size_t>(
        static_cast<std::size_t>(m_overlapCycleIndex), stack.size() - 1)];
    const bool pierce = (mods & Qt::ControlModifier) != 0 || cycle;
    auto* target = resolveClickTarget(leafIndex, pierce);
    if (!target) return false;

    const int targetIndex = flatIndexOfNode(target);
    if (targetIndex < 0) return false;

    if (mods & Qt::ShiftModifier) {
        // Shift toggles membership and must NOT move the editing context: the
        // user is building a set at the level they are already working at.
        m_controller->setMultiSelectNode(targetIndex, true);
        return true;
    }

    if (m_doc->isSelected(targetIndex) && m_doc->selectedFlatIndices.size() > 1) {
        // Clicking an already-selected member of a multi-selection starts a
        // move of the whole set rather than collapsing it to one object.
        if (m_doc->activeFlatIndex != targetIndex)
            m_doc->activeFlatIndex = targetIndex;
        return true;
    }

    // The editing context follows the selection inside setMultiSelectNode(),
    // so a Ctrl+click or Alt+click that landed outside the current group
    // leaves the next plain click answering at the level just reached.
    m_controller->setMultiSelectNode(targetIndex, false);
    return true;
}

// True when the click lands on CONTENT belonging to something already
// selected.
//
// This is what separates "start dragging the selection" from "select something
// else", and it has to ask about content rather than about the selection's
// bounding box: a group's box is the union of its children's, so it contains
// empty space, and a click in that empty space must still be able to reach an
// unrelated object sitting there — exactly what the pre-hierarchy code used
// its "clicked on group content" test for.
bool CanvasView::clickHitsSelection(QPointF screenPos)
{
    if (!m_doc) return false;
    const auto stack = pickLayerStackAtScreenPos(screenPos, true);
    for (int leafIndex : stack) {
        auto* leaf = m_doc->nodeAt(leafIndex);
        for (auto* walk = leaf; walk; walk = walk->parent) {
            const int idx = flatIndexOfNode(walk);
            if (idx >= 0 && m_doc->isSelected(idx))
                return true;
        }
    }
    return false;
}

// Double-click descends into the group under the cursor (or, when the click
// lands on a bare object, into the group that object belongs to), then selects
// the object inside it — one double-click, one level, like Illustrator.
bool CanvasView::enterGroupAtScreenPos(QPointF screenPos)
{
    if (!m_doc || !m_controller) return false;

    const int leafIndex = pickLayerAtScreenPos(screenPos, true);
    if (leafIndex < 0) return false;
    auto* leaf = m_doc->nodeAt(leafIndex);
    if (!leaf) return false;

    auto* context = m_doc->editingGroup();
    auto* next = leaf->ancestorInside(context);
    if (!next || !next->isSelectionContainer())
        return false;   // nothing deeper to enter here

    m_controller->enterGroup(flatIndexOfNode(next));
    // Select what was actually clicked, resolved at the new, deeper level.
    if (auto* inner = leaf->ancestorInside(next)) {
        const int innerIndex = flatIndexOfNode(inner);
        if (innerIndex >= 0)
            m_controller->setMultiSelectNode(innerIndex, false);
    }
    update();
    return true;
}

void CanvasView::setAutoSelect(bool enabled)
{
    m_autoSelect = enabled;
}

void CanvasView::setAutoSelectGroup(bool group)
{
    m_autoSelectGroup = group;
}

void CanvasView::setShowTransformControls(bool show)
{
    m_showTransformControls = show;
    updateSelectionAnimation();
    update();
}

void CanvasView::reloadRulerGuideSettings()
{
    if (m_rulerGuideOverlay)
        m_rulerGuideOverlay->reloadSettings();
    updateRulerGuideOverlay();
    update();
}

void CanvasView::updateRulerGuideOverlay()
{
    if (!m_rulerGuideOverlay)
        return;

    const bool overlayIsCanvasChild = (m_rulerGuideOverlay->parentWidget() == this);
    QWidget* overlayParent = m_rulerGuideOverlay->parentWidget();
    if (!overlayIsCanvasChild && overlayParent) {
        const auto& settings = m_rulerGuideOverlay->settings();
        const int rulerSize = settings.rulers.showRulers
            ? static_cast<int>(std::round(m_rulerGuideOverlay->effectiveRulerSize()))
            : 0;
        if (auto* layout = overlayParent->layout()) {
            QMargins margins = layout->contentsMargins();
            if (margins.left() != rulerSize || margins.top() != rulerSize
                || margins.right() != 0 || margins.bottom() != 0) {
                layout->setContentsMargins(rulerSize, rulerSize, 0, 0);
                layout->activate();
            }
        }
        m_rulerGuideOverlay->setGeometry(overlayParent->rect());
        m_rulerGuideOverlay->setViewportRect(geometry());
    } else {
        m_rulerGuideOverlay->setGeometry(rect());
        m_rulerGuideOverlay->setViewportRect(rect());
    }
    m_rulerGuideOverlay->setDocument(m_doc);
    m_rulerGuideOverlay->setCanvasHalfExtents(m_canvasHalfExtents);
    m_rulerGuideOverlay->setVisible(isVisible());
    m_rulerGuideOverlay->raise();
    if (snapDebugEnabled()) {
        qInfo().noquote()
            << "[Snap][overlay-layout]"
            << "canvasSize" << size()
            << "canvasGeometryInParent" << geometry()
            << "overlayGeometry" << m_rulerGuideOverlay->geometry()
            << "overlayParent" << overlayParent
            << "overlayIsCanvasChild" << overlayIsCanvasChild
            << "overlayVisible" << m_rulerGuideOverlay->isVisible()
            << "canvasVisible" << isVisible()
            << "halfExtents" << m_canvasHalfExtents
            << "zoom" << (m_doc ? m_doc->zoom : 0.0f)
            << "pan" << (m_doc ? m_doc->panOffset : QPointF());
    }
    if (m_eyedropperOverlay)
        m_eyedropperOverlay->raise();
    if (m_transformOverlay)
        m_transformOverlay->raise();
}

QPointF CanvasView::canvasToRulerOverlayPoint(QPointF canvasPos) const
{
    if (!m_rulerGuideOverlay || m_rulerGuideOverlay->parentWidget() == this)
        return canvasPos;

    QWidget* overlayParent = m_rulerGuideOverlay->parentWidget();
    if (!overlayParent)
        return canvasPos;

    const QPoint mapped = mapTo(overlayParent, canvasPos.toPoint());
    return QPointF(mapped);
}

bool CanvasView::beginGuideInteraction(QPointF screenPos)
{
    if (!m_doc || !m_controller || !m_rulerGuideOverlay)
        return false;

    const auto& settings = m_rulerGuideOverlay->settings();
    if (settings.rulers.showRulers && m_rulerGuideOverlay->hitHorizontalRuler(screenPos)) {
        QPointF doc = m_rulerGuideOverlay->screenToDocument(screenPos);
        m_guideDragging = true;
        m_guideCreating = true;
        m_guideDragIndex = -1;
        m_guideDragOrientation = GuideOrientation::Horizontal;
        m_guideDragCurrentPosition = std::clamp<qreal>(doc.y(), 0.0, m_doc->size.height());
        m_rulerGuideOverlay->setGuidePreview(m_guideDragOrientation, m_guideDragCurrentPosition, true);
        setCursor(Qt::SplitVCursor);
        return true;
    }

    if (settings.rulers.showRulers && m_rulerGuideOverlay->hitVerticalRuler(screenPos)) {
        QPointF doc = m_rulerGuideOverlay->screenToDocument(screenPos);
        m_guideDragging = true;
        m_guideCreating = true;
        m_guideDragIndex = -1;
        m_guideDragOrientation = GuideOrientation::Vertical;
        m_guideDragCurrentPosition = std::clamp<qreal>(doc.x(), 0.0, m_doc->size.width());
        m_rulerGuideOverlay->setGuidePreview(m_guideDragOrientation, m_guideDragCurrentPosition, true);
        setCursor(Qt::SplitHCursor);
        return true;
    }

    if (settings.guides.showGuides) {
        const int guideIndex = m_rulerGuideOverlay->hitGuide(screenPos);
        if (guideIndex >= 0) {
            const Guide guide = m_doc->guideManager.guideAt(guideIndex);
            m_rulerGuideOverlay->setSelectedGuideIndex(guideIndex);
            if (settings.guides.lockGuides)
                return true;

            m_guideDragging = true;
            m_guideCreating = false;
            m_guideDragIndex = guideIndex;
            m_guideDragOrientation = guide.orientation;
            m_guideDragStartPosition = guide.position;
            m_guideDragCurrentPosition = guide.position;
            m_rulerGuideOverlay->setGuidePreview(guide.orientation, guide.position, true);
            setCursor(guide.orientation == GuideOrientation::Vertical
                ? Qt::SplitHCursor : Qt::SplitVCursor);
            return true;
        }
    }

    return false;
}

void CanvasView::updateGuideInteraction(QPointF screenPos)
{
    if (!m_doc || !m_rulerGuideOverlay || !m_guideDragging)
        return;

    const QPointF doc = m_rulerGuideOverlay->screenToDocument(screenPos);
    if (m_guideDragOrientation == GuideOrientation::Vertical)
        m_guideDragCurrentPosition = std::clamp<qreal>(doc.x(), 0.0, m_doc->size.width());
    else
        m_guideDragCurrentPosition = std::clamp<qreal>(doc.y(), 0.0, m_doc->size.height());

    if (!m_guideCreating && m_guideDragIndex >= 0)
        m_doc->guideManager.moveGuide(m_guideDragIndex, m_guideDragCurrentPosition);

    m_rulerGuideOverlay->setGuidePreview(m_guideDragOrientation, m_guideDragCurrentPosition, true);
    update();
}

void CanvasView::finishGuideInteraction(QPointF screenPos)
{
    if (!m_doc || !m_controller || !m_rulerGuideOverlay || !m_guideDragging)
        return;

    const bool releasedOnCanvas = m_rulerGuideOverlay->isPointInCanvas(screenPos);

    if (m_guideCreating) {
        if (releasedOnCanvas)
            m_controller->addGuide(m_guideDragOrientation, m_guideDragCurrentPosition);
    } else if (m_guideDragIndex >= 0) {
        if (!releasedOnCanvas) {
            m_doc->guideManager.moveGuide(m_guideDragIndex, m_guideDragStartPosition);
            m_controller->removeGuide(m_guideDragIndex);
        } else {
            m_controller->moveGuide(m_guideDragIndex,
                                    m_guideDragCurrentPosition,
                                    m_guideDragStartPosition);
        }
    }

    m_guideDragging = false;
    m_guideCreating = false;
    m_guideDragIndex = -1;
    m_rulerGuideOverlay->clearGuidePreview();
    m_rulerGuideOverlay->setSelectedGuideIndex(-1);
    updateToolCursor();
    update();
}

bool CanvasView::updateGuideHover(QPointF screenPos)
{
    if (!m_doc || !m_rulerGuideOverlay || m_guideDragging)
        return false;

    const int guideIndex = m_rulerGuideOverlay->hitGuide(screenPos);
    m_rulerGuideOverlay->setSelectedGuideIndex(guideIndex);
    if (guideIndex < 0)
        return false;

    if (m_rulerGuideOverlay->settings().guides.lockGuides) {
        setCursor(Qt::ArrowCursor);
        return true;
    }

    const Guide guide = m_doc->guideManager.guideAt(guideIndex);
    setCursor(guide.orientation == GuideOrientation::Vertical
        ? Qt::SplitHCursor : Qt::SplitVCursor);
    return true;
}

QRect CanvasView::cachedLayerVisiblePixelBounds(const Layer* layer) const
{
    if (!layer)
        return {};

    const auto cached = m_snapVisiblePixelBoundsCache.find(layer);
    if (cached != m_snapVisiblePixelBoundsCache.end())
        return cached->second;

    if (layer->usesRasterStorage()) {
        QRect result = layer->rasterStorage.contentBounds();
        if (result.isEmpty())
            result = layer->rasterStorage.logicalBounds();
        m_snapVisiblePixelBoundsCache.emplace(layer, result);
        if (snapDebugEnabled()) {
            qInfo().noquote()
                << "[Snap][content-bounds]"
                << "layer" << layer
                << "rasterStorage" << true
                << "baseSize" << layer->rasterBaseSize()
                << "visiblePixels" << result;
        }
        return result;
    }

    if (layer->cpuImage.isNull())
        return {};

    const QImage& source = layer->cpuImage;
    const int width = source.width();
    const int height = source.height();
    QRect result;

    // Exact alpha scans happen once per drag gesture. Very large images fall
    // back to full bounds to avoid introducing stutter during interactive move.
    constexpr qint64 kMaxExactAlphaScanPixels = 16000000;
    const qint64 pixelCount = static_cast<qint64>(width) * static_cast<qint64>(height);
    if (width > 0 && height > 0 && pixelCount <= kMaxExactAlphaScanPixels) {
        QImage converted;
        const QImage* image = &source;
        const QImage::Format format = source.format();
        if (format != QImage::Format_ARGB32
            && format != QImage::Format_ARGB32_Premultiplied
            && format != QImage::Format_RGB32) {
            converted = source.convertToFormat(QImage::Format_ARGB32);
            image = &converted;
        }

        int minX = width;
        int minY = height;
        int maxX = -1;
        int maxY = -1;

        for (int y = 0; y < height; ++y) {
            const QRgb* row = reinterpret_cast<const QRgb*>(image->constScanLine(y));
            for (int x = 0; x < width; ++x) {
                if (qAlpha(row[x]) == 0)
                    continue;
                minX = std::min(minX, x);
                minY = std::min(minY, y);
                maxX = std::max(maxX, x);
                maxY = std::max(maxY, y);
            }
        }

        if (maxX >= minX && maxY >= minY)
            result = QRect(QPoint(minX, minY), QPoint(maxX, maxY));
    } else if (width > 0 && height > 0) {
        result = QRect(0, 0, width, height);
    }

    m_snapVisiblePixelBoundsCache.emplace(layer, result);
    if (snapDebugEnabled()) {
        qInfo().noquote()
            << "[Snap][content-bounds]"
            << "layer" << layer
            << "imageSize" << source.size()
            << "format" << static_cast<int>(source.format())
            << "visiblePixels" << result
            << "usedFullFallback" << (result == QRect(0, 0, width, height));
    }
    return result;
}

QPolygonF CanvasView::layerCanvasSnapCorners(const LayerTreeNode* node) const
{
    if (!node || !node->layer)
        return {};

    // A vector object's snap targets are the corners of the box the canvas
    // DRAWS, not of an alpha scan of its sprite. The scan measured the
    // rasterized ink — half a stroke plus the antialias fringe past the
    // geometry, quantized to the raster grid — so on a shape with a 2 mm
    // stroke the snap grabbed a point roughly 1 mm outside the selection box
    // it was shown on. One box: objbounds, via the oriented frame.
    if (node->layer->shapeData)
        return TransformController::cornersFromNode(node, m_doc ? m_doc->size : QSize());

    QPolygonF localCorners;
    const QRect visiblePixels = cachedLayerVisiblePixelBounds(node->layer.get());
    const QSize baseSize = node->layer->rasterBaseSize();

    if (!visiblePixels.isEmpty() && baseSize.width() > 0 && baseSize.height() > 0) {
        const qreal imageW = static_cast<qreal>(baseSize.width());
        const qreal imageH = static_cast<qreal>(baseSize.height());
        const qreal left = (static_cast<qreal>(visiblePixels.left()) / imageW) * 2.0 - 1.0;
        const qreal right = (static_cast<qreal>(visiblePixels.right() + 1) / imageW) * 2.0 - 1.0;
        const qreal top = 1.0 - (static_cast<qreal>(visiblePixels.top()) / imageH) * 2.0;
        const qreal bottom = 1.0 - (static_cast<qreal>(visiblePixels.bottom() + 1) / imageH) * 2.0;

        localCorners << QPointF(left, bottom)
                     << QPointF(right, bottom)
                     << QPointF(right, top)
                     << QPointF(left, top);
    } else {
        localCorners << QPointF(-1.0, -1.0)
                     << QPointF(1.0, -1.0)
                     << QPointF(1.0, 1.0)
                     << QPointF(-1.0, 1.0);
    }

    const QTransform transform = node->accumulatedTransform();
    QPolygonF corners;
    for (const QPointF& corner : localCorners)
        corners << transform.map(corner);
    if (snapDebugEnabled()) {
        qInfo().noquote()
            << "[Snap][layer-corners]"
            << "node" << node
            << "name" << (node ? node->name : QString())
            << "visiblePixels" << visiblePixels
            << "localCorners" << localCorners
            << "canvasCorners" << corners;
    }
    return corners;
}

QRectF CanvasView::nodeDocumentBounds(const LayerTreeNode* node) const
{
    if (!m_doc || !node || m_doc->size.isEmpty())
        return {};

    auto ndcToDocument = [this](const QPointF& ndc) {
        return QPointF((ndc.x() + 1.0) * 0.5 * m_doc->size.width(),
                       (1.0 - ndc.y()) * 0.5 * m_doc->size.height());
    };

    qreal minX = std::numeric_limits<qreal>::max();
    qreal minY = std::numeric_limits<qreal>::max();
    qreal maxX = std::numeric_limits<qreal>::lowest();
    qreal maxY = std::numeric_limits<qreal>::lowest();
    bool hasBounds = false;
    auto includePoint = [&](const QPointF& p) {
        const QPointF doc = ndcToDocument(p);
        minX = std::min(minX, doc.x());
        minY = std::min(minY, doc.y());
        maxX = std::max(maxX, doc.x());
        maxY = std::max(maxY, doc.y());
        hasBounds = true;
    };

    std::function<void(const LayerTreeNode*)> visit = [&](const LayerTreeNode* n) {
        if (!n || !n->visible)
            return;
        if (n->type == LayerTreeNode::Type::Layer && n->layer) {
            const QPolygonF corners = layerCanvasSnapCorners(n);
            for (const QPointF& corner : corners)
                includePoint(corner);
            return;
        }
        for (const auto& child : n->children)
            visit(child.get());
    };

    visit(node);
    if (!hasBounds)
        return {};
    return QRectF(QPointF(minX, minY), QPointF(maxX, maxY)).normalized();
}

QRectF CanvasView::currentTransformDocumentBounds() const
{
    if (!m_doc)
        return {};

    QRectF bounds;
    bool hasBounds = false;
    auto includeNode = [&](LayerTreeNode* node) {
        const QRectF nodeBounds = nodeDocumentBounds(node);
        if (nodeBounds.isNull() && nodeBounds.isEmpty())
            return;
        bounds = hasBounds ? bounds.united(nodeBounds) : nodeBounds;
        hasBounds = true;
    };

    if (m_transformState.mode == InteractionMode::Moving && !m_multiMoveIndices.empty()) {
        for (int idx : m_multiMoveIndices)
            includeNode(m_doc->nodeAt(idx));
    } else if ((m_transformState.mode == InteractionMode::Resizing
                || m_transformState.mode == InteractionMode::Rotating
                || m_transformState.mode == InteractionMode::Shearing)
               && !m_multiResizeIndices.empty()) {
        for (int idx : m_multiResizeIndices)
            includeNode(m_doc->nodeAt(idx));
    } else {
        includeNode(m_doc->activeNode());
    }

    return bounds.normalized();
}

QPointF CanvasView::documentDeltaFromScreenDelta(QPointF screenDelta) const
{
    if (!m_doc || m_doc->size.isEmpty() || width() <= 0 || height() <= 0)
        return {};

    const qreal zoom = std::max<qreal>(m_doc->zoom, 0.0001);
    const qreal halfX = std::max<qreal>(std::abs(m_canvasHalfExtents.x()), 0.0001);
    const qreal halfY = std::max<qreal>(std::abs(m_canvasHalfExtents.y()), 0.0001);
    const qreal canvasDx = (2.0 * screenDelta.x() / width()) / zoom / halfX;
    const qreal canvasDy = (-2.0 * screenDelta.y() / height()) / zoom / halfY;

    return QPointF(canvasDx * m_doc->size.width() * 0.5,
                   -canvasDy * m_doc->size.height() * 0.5);
}

QTransform CanvasView::transformWithDocumentDelta(const LayerTreeNode* node,
                                                  const QTransform& startTransform,
                                                  QPointF deltaDoc) const
{
    if (!m_doc || !node || m_doc->size.isEmpty())
        return startTransform;

    const qreal canvasDx = 2.0 * deltaDoc.x() / m_doc->size.width();
    const qreal canvasDy = -2.0 * deltaDoc.y() / m_doc->size.height();

    QTransform parentAccum;
    for (auto* p = node->parent; p; p = p->parent)
        parentAccum = parentAccum * p->transform;
    const QTransform invParent = parentAccum.inverted();
    const qreal localDx = invParent.m11() * canvasDx + invParent.m21() * canvasDy;
    const qreal localDy = invParent.m12() * canvasDx + invParent.m22() * canvasDy;

    QTransform t = startTransform;
    t.setMatrix(t.m11(), t.m12(), t.m13(),
                t.m21(), t.m22(), t.m23(),
                t.m31() + localDx, t.m32() + localDy, t.m33());
    return t;
}

void CanvasView::ensureSnapTargets()
{
    if (m_snapTargets || !m_doc || m_doc->size.isEmpty())
        return;

    std::vector<const LayerTreeNode*> excluded;
    auto exclude = [&](int idx) {
        if (idx < 0)
            return;
        if (const LayerTreeNode* node = m_doc->nodeAt(idx))
            excluded.push_back(node);
    };
    // Only what the gesture MOVES drops out. Creation tools move nothing, so
    // excluding the selection there would make the one object the user just
    // drew next to unsnappable; a node drag must exclude its own object,
    // because the index holds that path's PRE-DRAG geometry and the dragged
    // node's old position would otherwise pull it straight back.
    //
    // Measure is in the same class for the same reason, and the stakes are
    // higher: this index is also the GEOMETRY the measure probe crosses, so
    // excluding the selection would quietly make the selected object the one
    // thing the tool cannot measure.
    const Tool tool = effectiveTool();
    const bool movesNothing = tool == Tool::Shape || tool == Tool::Pen
                              || tool == Tool::Measure;
    if (!movesNothing) {
        for (int idx : m_doc->selectedFlatIndices)
            exclude(idx);
        exclude(m_doc->activeFlatIndex);
        for (int idx : m_snapMoveIndices)
            exclude(idx);
        for (int idx : m_multiMoveIndices)
            exclude(idx);
        for (int idx : m_multiResizeIndices)
            exclude(idx);
    }
    exclude(m_pathEditIndex);

    m_snapTargets = std::make_unique<snaptargets::SnapTargetIndex>(*m_doc, excluded);
    if (snapDebugEnabled()) {
        qInfo().noquote()
            << "[Snap][targets]"
            << "items" << m_snapTargets->items().size()
            << "excluded" << excluded.size()
            << "truncated" << m_snapTargets->truncated();
    }
}

SnapContext CanvasView::currentSnapContext(const RulerGuideSettings& settings)
{
    SnapContext context;
    if (!m_doc)
        return context;

    const QPointF origin = documentToScreen(QPointF(0.0, 0.0));
    const QPointF oneX = documentToScreen(QPointF(1.0, 0.0));
    const QPointF oneY = documentToScreen(QPointF(0.0, 1.0));

    context.documentSize = QSizeF(m_doc->size);
    context.resolutionDpi = m_doc->resolutionDpi;
    context.guides = m_doc->guideManager.guides();
    context.snapSettings = settings.snap;
    context.guideSettings = settings.guides;
    context.gridSettings = m_rulerGuideOverlay ? m_rulerGuideOverlay->gridSettings()
                                               : GridSettings::load();
    if (settings.snap.enabled && settings.snap.snapToObjects) {
        ensureSnapTargets();
        context.objects = m_snapTargets.get();
    }
    context.screenPixelsPerDocumentX = std::max<qreal>(0.0001, std::abs(oneX.x() - origin.x()));
    context.screenPixelsPerDocumentY = std::max<qreal>(0.0001, std::abs(oneY.y() - origin.y()));
    if (snapDebugEnabled()) {
        qInfo().noquote()
            << "[Snap][context]"
            << "documentSize" << context.documentSize
            << "originScreen" << origin
            << "oneXScreen" << oneX
            << "oneYScreen" << oneY
            << "pxPerDocX" << context.screenPixelsPerDocumentX
            << "pxPerDocY" << context.screenPixelsPerDocumentY
            << "enabled" << context.snapSettings.enabled
            << "canvasBounds" << context.snapSettings.snapToCanvasBounds
            << "canvasCenter" << context.snapSettings.snapToCanvasCenter
            << "guides" << context.snapSettings.snapToGuides
            << "guideCount" << context.guides.size()
            << "showGuides" << context.guideSettings.showGuides
            << "snapToGuides" << context.guideSettings.snapToGuides;
        for (const Guide& guide : context.guides) {
            qInfo().noquote()
                << "[Snap][context-guide]"
                << (guide.orientation == GuideOrientation::Vertical ? "vertical" : "horizontal")
                << "position" << guide.position
                << "id" << guide.id;
        }
    }
    return context;
}

void CanvasView::prepareSnapMoveBounds()
{
    updateCanvasRect();
    clearSnapBoundsCache();
    m_snapMoveIndices.clear();
    m_snapMoveStartTransforms.clear();
    m_snapMoveStartDocumentBounds = currentTransformDocumentBounds();
    m_snapMoveStartDocumentBoundsValid = !m_snapMoveStartDocumentBounds.isEmpty();

    if (m_multiMoveIndices.empty()) {
        if (m_doc && m_doc->activeFlatIndex >= 0) {
            if (auto* node = m_doc->activeNode()) {
                m_snapMoveIndices.push_back(m_doc->activeFlatIndex);
                m_snapMoveStartTransforms.push_back(node->transform);
            }
        }
    } else {
        const size_t count = std::min(m_multiMoveIndices.size(), m_multiMoveStartTransforms.size());
        for (size_t i = 0; i < count; ++i) {
            m_snapMoveIndices.push_back(m_multiMoveIndices[i]);
            m_snapMoveStartTransforms.push_back(m_multiMoveStartTransforms[i]);
        }
    }

    if (snapDebugEnabled()) {
        qInfo().noquote()
            << "[Snap][prepare-move]"
            << "valid" << m_snapMoveStartDocumentBoundsValid
            << "startBounds" << m_snapMoveStartDocumentBounds
            << "activeFlatIndex" << (m_doc ? m_doc->activeFlatIndex : -1)
            << "snapMoveCount" << m_snapMoveIndices.size()
            << "multiMoveCount" << m_multiMoveIndices.size()
            << "docSize" << (m_doc ? m_doc->size : QSize())
            << "canvasSize" << size()
            << "halfExtents" << m_canvasHalfExtents
            << "zoom" << (m_doc ? m_doc->zoom : 0.0f)
            << "pan" << (m_doc ? m_doc->panOffset : QPointF());
        for (size_t i = 0; i < m_snapMoveIndices.size(); ++i) {
            const QTransform& t = m_snapMoveStartTransforms[i];
            qInfo().noquote()
                << "[Snap][prepare-node]"
                << "idx" << m_snapMoveIndices[i]
                << "startTransform"
                << t.m11() << t.m12() << t.m21() << t.m22() << t.m31() << t.m32();
        }
    }
}

bool CanvasView::applySnapMoveFromStart(QPointF currentMouseScreen,
                                        Qt::KeyboardModifiers modifiers)
{
    if (!m_doc) {
        if (snapDebugEnabled())
            qInfo().noquote() << "[Snap][move] skipped: no document";
        clearSnapFeedback();
        return false;
    }

    updateCanvasRect();

    const QPointF proposedDeltaDoc =
        documentDeltaFromScreenDelta(currentMouseScreen - m_transformState.startMouseScreen);

    QPointF adjustedDeltaDoc = proposedDeltaDoc;
    SnapResult result;

    if (snapDebugEnabled()) {
        qInfo().noquote()
            << "[Snap][move]"
            << "mouseStart" << m_transformState.startMouseScreen
            << "mouseCurrent" << currentMouseScreen
            << "screenDelta" << (currentMouseScreen - m_transformState.startMouseScreen)
            << "proposedDeltaDoc" << proposedDeltaDoc
            << "boundsValidBefore" << m_snapMoveStartDocumentBoundsValid
            << "startBounds" << m_snapMoveStartDocumentBounds
            << "alt" << ((modifiers & Qt::AltModifier) != 0);
    }

    if (!m_snapMoveStartDocumentBoundsValid)
        prepareSnapMoveBounds();

    if (m_rulerGuideOverlay && m_snapMoveStartDocumentBoundsValid) {
        const auto& settings = m_rulerGuideOverlay->settings();
        if (snapDebugEnabled()) {
            qInfo().noquote()
                << "[Snap][move-settings]"
                << "snapEnabled" << settings.snap.enabled
                << "canvasBounds" << settings.snap.snapToCanvasBounds
                << "canvasCenter" << settings.snap.snapToCanvasCenter
                << "snapGuides" << settings.snap.snapToGuides
                << "tolerance" << settings.snap.toleranceScreenPx
                << "showIndicators" << settings.snap.showIndicators
                << "guideSnap" << settings.guides.snapToGuides
                << "showGuides" << settings.guides.showGuides;
        }
        if (!(modifiers & Qt::AltModifier) && settings.snap.enabled) {
            result = SnapEngine::snapMove(m_snapMoveStartDocumentBounds,
                                          proposedDeltaDoc,
                                          currentSnapContext(settings));
            adjustedDeltaDoc = result.adjustedDelta;
        }
    } else if (snapDebugEnabled()) {
        qInfo().noquote()
            << "[Snap][move] no snap engine call"
            << "overlay" << m_rulerGuideOverlay
            << "boundsValid" << m_snapMoveStartDocumentBoundsValid;
    }

    if (snapDebugEnabled()) {
        qInfo().noquote()
            << "[Snap][move-result]"
            << "snapped" << result.snapped()
            << "snappedX" << result.snappedX
            << "snappedY" << result.snappedY
            << "snapOffset" << result.snapOffset
            << "adjustedDeltaDoc" << adjustedDeltaDoc
            << "indicatorCount" << result.indicators.size();
    }

    QSet<int> appliedIndices;
    auto applyIndex = [&](int idx, const QTransform& startTransform) {
        if (appliedIndices.contains(idx))
            return;
        appliedIndices.insert(idx);
        auto* node = m_doc->nodeAt(idx);
        if (!node)
            return;
        const QTransform before = node->transform;
        const QTransform after = transformWithDocumentDelta(node, startTransform, adjustedDeltaDoc);
        node->transform = after;
        // Quantise the drag to whole document pixels (see snapNodeToPixelGrid):
        // the mouse delta is continuous, and leaving the layer on a fractional
        // offset makes both compositors resample it from here on. Applied every
        // frame, not only on release, so the live preview shows exactly the
        // pixels that get committed. Stable because `after` is always recomputed
        // from startTransform rather than accumulated.
        //
        // NOT applied once a snap has decided the position: a 10 mm grid line
        // or another object's node is almost never on a whole document pixel,
        // and rounding here would quietly undo the snap the user just made.
        if (!result.snapped())
            snapNodeToPixelGrid(node);
        if (snapDebugEnabled()) {
            qInfo().noquote()
                << "[Snap][apply-node]"
                << "idx" << idx
                << "beforeTx" << before.m31()
                << "beforeTy" << before.m32()
                << "startTx" << startTransform.m31()
                << "startTy" << startTransform.m32()
                << "afterTx" << after.m31()
                << "afterTy" << after.m32()
                << "gridTx" << node->transform.m31()
                << "gridTy" << node->transform.m32();
        }
    };

    const size_t moveCount = std::min(m_snapMoveIndices.size(), m_snapMoveStartTransforms.size());
    for (size_t i = 0; i < moveCount; ++i)
        applyIndex(m_snapMoveIndices[i], m_snapMoveStartTransforms[i]);

    if (moveCount == 0 && m_doc->activeFlatIndex >= 0)
        applyIndex(m_doc->activeFlatIndex, m_transformState.startTransform);

    if (m_multiResizeGroupBboxValid && multiOutlineMatchesSelection()
        && m_doc->size.width() > 0 && m_doc->size.height() > 0) {
        QPointF metric(std::max(1e-6, m_canvasHalfExtents.x() * std::max(1, size().width())),
                       std::max(1e-6, m_canvasHalfExtents.y() * std::max(1, size().height())));
        const qreal canvasDx = 2.0 * adjustedDeltaDoc.x() / m_doc->size.width();
        const qreal canvasDy = -2.0 * adjustedDeltaDoc.y() / m_doc->size.height();
        m_multiResizeGroupBboxCenter = QPointF(
            (m_multiResizeGroupStartCenterVis.x() / metric.x()) + canvasDx,
            (m_multiResizeGroupStartCenterVis.y() / metric.y()) + canvasDy);
    }

    if (result.snapped() && m_rulerGuideOverlay)
        m_rulerGuideOverlay->setSnapIndicators(result.indicators);
    else {
        if (snapDebugEnabled())
            qInfo().noquote() << "[Snap][move-result] clearing visual feedback";
        clearSnapFeedback();
    }

    if (m_freeTransformActive)
        m_freeTransformDirty = true;

    return result.snapped();
}

void CanvasView::translateNodeByDocumentDelta(LayerTreeNode* node, QPointF deltaDoc)
{
    if (!m_doc || !node || m_doc->size.isEmpty())
        return;
    if (std::abs(deltaDoc.x()) < 0.001 && std::abs(deltaDoc.y()) < 0.001)
        return;

    const qreal canvasDx = 2.0 * deltaDoc.x() / m_doc->size.width();
    const qreal canvasDy = -2.0 * deltaDoc.y() / m_doc->size.height();

    QTransform parentAccum;
    for (auto* p = node->parent; p; p = p->parent)
        parentAccum = parentAccum * p->transform;
    const QTransform invParent = parentAccum.inverted();
    const qreal localDx = invParent.m11() * canvasDx + invParent.m21() * canvasDy;
    const qreal localDy = invParent.m12() * canvasDx + invParent.m22() * canvasDy;

    QTransform t = node->transform;
    t.setMatrix(t.m11(), t.m12(), t.m13(),
                t.m21(), t.m22(), t.m23(),
                t.m31() + localDx, t.m32() + localDy, t.m33());
    node->transform = t;
}

void CanvasView::snapNodeToPixelGrid(LayerTreeNode* node)
{
    if (!m_doc || !node)
        return;

    // Why this exists: a move writes a continuous screen delta into the node
    // transform, so the layer lands on a fractional document offset and every
    // compositor — CPU projection and GPU preview alike — has to resample it.
    // The softness then persists for as long as the layer stays there, which is
    // why a single drag made a freshly pasted (sharp) layer blurry "forever".
    // GIMP never hits this because layer offsets are integers by construction
    // (gint, gimp_item_get_offset / gimp_item_translate).
    //
    // Only the translation is corrected, by at most half a pixel. A scaled or
    // rotated layer is resampled regardless, so for those this is neither a fix
    // nor a regression — their sharpness is a transform-quality problem.
    const QRectF bounds = nodeDocumentBounds(node);
    if (bounds.isNull() && bounds.isEmpty())
        return;

    const QPointF tl = bounds.topLeft();
    const QPointF correction(std::round(tl.x()) - tl.x(),
                             std::round(tl.y()) - tl.y());
    if (std::abs(correction.x()) < 1e-6 && std::abs(correction.y()) < 1e-6)
        return;

    translateNodeByDocumentDelta(node, correction);
}

bool CanvasView::resizeSnapFrameCorrection(const QTransform& newTransform,
                                           Qt::KeyboardModifiers modifiers,
                                           QTransform& correction)
{
    correction = QTransform();
    if (!m_doc || !m_rulerGuideOverlay || (modifiers & Qt::AltModifier)
        || m_transformState.mode != InteractionMode::Resizing
        || m_doc->size.isEmpty() || width() <= 0 || height() <= 0) {
        clearSnapFeedback();
        return false;
    }

    const auto& settings = m_rulerGuideOverlay->settings();
    if (!settings.snap.enabled) {
        clearSnapFeedback();
        return false;
    }

    float hx = 0.0f, hy = 0.0f;
    switch (m_transformState.activeHandle) {
    case HandlePosition::TopLeft:      hx = -1.0f; hy = -1.0f; break;
    case HandlePosition::Top:          hx =  0.0f; hy = -1.0f; break;
    case HandlePosition::TopRight:     hx =  1.0f; hy = -1.0f; break;
    case HandlePosition::Right:        hx =  1.0f; hy =  0.0f; break;
    case HandlePosition::BottomRight:  hx =  1.0f; hy =  1.0f; break;
    case HandlePosition::Bottom:       hx =  0.0f; hy =  1.0f; break;
    case HandlePosition::BottomLeft:   hx = -1.0f; hy =  1.0f; break;
    case HandlePosition::Left:         hx = -1.0f; hy =  0.0f; break;
    default:
        clearSnapFeedback();
        return false;
    }

    const QRectF bounds = currentTransformDocumentBounds();
    if (bounds.isEmpty()) {
        clearSnapFeedback();
        return false;
    }

    // The anchor lives in visual frame units; the dragged handle lives in
    // newTransform's canvas NDC. Convert both to document pixels, the space
    // SnapEngine resolves in.
    const QPointF metric(std::max(1e-6, m_canvasHalfExtents.x() * std::max(1, width())),
                         std::max(1e-6, m_canvasHalfExtents.y() * std::max(1, height())));
    const QPointF anchorVisual = m_transformState.anchorCanvas;
    const QPointF anchorDoc((anchorVisual.x() / metric.x() + 1.0) * 0.5 * m_doc->size.width(),
                            (1.0 - anchorVisual.y() / metric.y()) * 0.5 * m_doc->size.height());
    const QPointF handleNdc = newTransform.map(QPointF(hx, hy));
    const QPointF handleDoc((handleNdc.x() + 1.0) * 0.5 * m_doc->size.width(),
                            (1.0 - handleNdc.y()) * 0.5 * m_doc->size.height());

    const double c = std::cos(m_transformState.rotation);
    const double s = std::sin(m_transformState.rotation);
    const bool axisAligned = (std::abs(s) < 1e-4 || std::abs(c) < 1e-4)
                             && std::abs(m_transformState.shear) < 1e-4;
    const bool proportional = !(modifiers & Qt::ShiftModifier);

    ResizeSnapRequest request;
    request.bounds = bounds;
    request.anchorDoc = anchorDoc;
    request.handleDoc = handleDoc;
    request.startBounds = m_resizeStartDocBounds;
    request.axisAligned = axisAligned;
    request.proportional = proportional;

    const ResizeSnapResult snapped = SnapEngine::snapResize(request, currentSnapContext(settings));
    if (!snapped.snapped) {
        clearSnapFeedback();
        return false;
    }

    qreal kx = snapped.scaleX;
    qreal ky = snapped.scaleY;
    if (!proportional && axisAligned && std::abs(c) <= std::abs(s)) {
        kx = snapped.scaleY;
        ky = snapped.scaleX;
    }

    // Scale along the frame's own axes about the anchor, built in visual space
    // (where the rotation is true) and conjugated into canvas NDC.
    const QTransform rotate(c, s, -s, c, 0.0, 0.0);
    const QTransform unrotate(c, -s, s, c, 0.0, 0.0);
    const QTransform visual = QTransform::fromTranslate(-anchorVisual.x(), -anchorVisual.y())
                              * unrotate
                              * QTransform::fromScale(kx, ky)
                              * rotate
                              * QTransform::fromTranslate(anchorVisual.x(), anchorVisual.y());
    correction = QTransform::fromScale(metric.x(), metric.y())
                 * visual
                 * QTransform::fromScale(1.0 / metric.x(), 1.0 / metric.y());

    m_rulerGuideOverlay->setSnapIndicators(snapped.indicators);
    return true;
}

void CanvasView::clearSnapFeedback()
{
    if (m_rulerGuideOverlay)
        m_rulerGuideOverlay->clearSnapIndicators();
}

void CanvasView::clearSnapBoundsCache()
{
    m_snapVisiblePixelBoundsCache.clear();
    // The object index is the other per-gesture snap cache, and it is
    // invalidated by exactly the same events (gesture start/end, tool change,
    // document swap) — a stale one would offer references for geometry that
    // has already moved.
    m_snapTargets.reset();
}

QPointF CanvasView::snapDocumentPoint(QPointF documentPoint, Qt::KeyboardModifiers modifiers)
{
    if (!m_doc || !m_rulerGuideOverlay || (modifiers & Qt::AltModifier)) {
        clearSnapFeedback();
        return documentPoint;
    }
    const auto& settings = m_rulerGuideOverlay->settings();
    if (!settings.snap.enabled) {
        clearSnapFeedback();
        return documentPoint;
    }

    const SnapResult result = SnapEngine::snapPoint(documentPoint, currentSnapContext(settings));
    if (!result.snapped()) {
        clearSnapFeedback();
        return documentPoint;
    }
    m_rulerGuideOverlay->setSnapIndicators(result.indicators);
    return documentPoint + result.snapOffset;
}

QPointF CanvasView::snapScreenPoint(QPointF screenPos, Qt::KeyboardModifiers modifiers)
{
    if (!m_doc)
        return screenPos;
    const QPointF snapped = snapDocumentPoint(screenToDocument(screenPos), modifiers);
    return documentToScreen(snapped);
}

QPointF CanvasView::pathNodeSnapCorrection(const VectorPath& path, int commandIndex,
                                           const QPointF& delta)
{
    if (!m_doc || m_doc->size.isEmpty() || commandIndex < 0
        || commandIndex >= static_cast<int>(path.commands.size()))
        return {};

    const QPointF proposedLocal =
        pathedit::commandEndpoint(path.commands[static_cast<size_t>(commandIndex)]) + delta;
    const QPointF ndc = m_pathGestureLocalToCanvas.map(proposedLocal);
    const QPointF docPoint((ndc.x() + 1.0) * 0.5 * m_doc->size.width(),
                           (1.0 - ndc.y()) * 0.5 * m_doc->size.height());

    const QPointF snappedDoc = snapDocumentPoint(docPoint, QApplication::keyboardModifiers());
    if (QLineF(snappedDoc, docPoint).length() < 1e-9)
        return {};

    bool invertible = false;
    const QTransform inverse = m_pathGestureLocalToCanvas.inverted(&invertible);
    if (!invertible)
        return {};
    const QPointF snappedNdc(snappedDoc.x() / m_doc->size.width() * 2.0 - 1.0,
                             1.0 - snappedDoc.y() / m_doc->size.height() * 2.0);
    return inverse.map(snappedNdc) - proposedLocal;
}

QPointF CanvasView::snapCanvasNdcPoint(QPointF ndcPoint, Qt::KeyboardModifiers modifiers)
{
    if (!m_doc || m_doc->size.isEmpty())
        return ndcPoint;
    const QPointF docPoint((ndcPoint.x() + 1.0) * 0.5 * m_doc->size.width(),
                           (1.0 - ndcPoint.y()) * 0.5 * m_doc->size.height());
    const QPointF snapped = snapDocumentPoint(docPoint, modifiers);
    return QPointF(snapped.x() / m_doc->size.width() * 2.0 - 1.0,
                   1.0 - snapped.y() / m_doc->size.height() * 2.0);
}

static void alignLayerTransform(LayerTreeNode* node, const QPointF& canvasDelta)
{
    if (!node) return;
    // Convert the canvas-NDC delta into the PARENT's space — the node's local
    // translation lives in parent coordinates (same conversion as
    // transformWithDocumentDelta). The previous version unmapped through the
    // node's own transform, which works for root nodes but scales/rotates the
    // delta by the parent chain for children of transformed groups (align
    // moved nested layers by the wrong amount/direction).
    QTransform parentAccum;
    for (auto* p = node->parent; p; p = p->parent)
        parentAccum = parentAccum * p->transform;
    const QTransform invParent = parentAccum.inverted();
    const qreal localDx = invParent.m11() * canvasDelta.x()
                          + invParent.m21() * canvasDelta.y();
    const qreal localDy = invParent.m12() * canvasDelta.x()
                          + invParent.m22() * canvasDelta.y();
    QTransform t = node->transform;
    t.setMatrix(t.m11(), t.m12(), t.m13(),
                t.m21(), t.m22(), t.m23(),
                t.m31() + localDx, t.m32() + localDy, t.m33());
    node->transform = t;
}

static void computeAlignDelta(const QPolygonF& corners, int alignmentType,
                              float refMinX, float refMaxX,
                              float refMinY, float refMaxY,
                              float& dx, float& dy)
{
    float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f;
    for (auto& c : corners) {
        if (c.x() < minX) minX = static_cast<float>(c.x());
        if (c.x() > maxX) maxX = static_cast<float>(c.x());
        if (c.y() < minY) minY = static_cast<float>(c.y());
        if (c.y() > maxY) maxY = static_cast<float>(c.y());
    }
    dx = 0; dy = 0;
    switch (alignmentType) {
    case 0: dx = refMinX - minX;                          break; // Align Left
    case 1: dx = (refMinX + refMaxX - minX - maxX) * 0.5f; break; // Align Center H
    case 2: dx = refMaxX - maxX;                          break; // Align Right
    case 3: dy = refMaxY - maxY;                          break; // Align Top
    case 4: dy = (refMinY + refMaxY - minY - maxY) * 0.5f; break; // Align Middle V
    case 5: dy = refMinY - minY;                          break; // Align Bottom
    }
}

// Unions the visual corners of every descendant *leaf* layer of a group into
// an axis-aligned box (canvas NDC). Groups carry no pixels of their own, so the
// group's reference box for Align/Move is the aggregate of its children.
static void accumulateLeafCorners(const LayerTreeNode* node,
                                  const QSize& documentSize,
                                  float& minX, float& maxX,
                                  float& minY, float& maxY, bool& any)
{
    if (!node) return;
    for (const auto& child : node->children) {
        if (child->type == LayerTreeNode::Type::Group) {
            accumulateLeafCorners(child.get(), documentSize, minX, maxX, minY, maxY, any);
        } else if (child->layer) {
            const QPolygonF c = TransformController::cornersFromNode(child.get(), documentSize);
            for (const auto& p : c) {
                any = true;
                const float px = static_cast<float>(p.x());
                const float py = static_cast<float>(p.y());
                if (px < minX) minX = px;
                if (px > maxX) maxX = px;
                if (py < minY) minY = py;
                if (py > maxY) maxY = py;
            }
        }
    }
}

// Visual bounding-box corners of a node in canvas NDC. A plain layer reuses the
// existing per-node corners; a Group reports its aggregated child bounds so the
// whole group aligns/moves as a single entity while children keep their offsets.
static QPolygonF nodeAlignCorners(const LayerTreeNode* node,
                                  const QSize& documentSize)
{
    if (!node) return {};
    if (node->type != LayerTreeNode::Type::Group)
        return TransformController::cornersFromNode(node, documentSize);

    float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f;
    bool any = false;
    accumulateLeafCorners(node, documentSize, minX, maxX, minY, maxY, any);
    if (!any)
        return TransformController::cornersFromNode(node, documentSize);

    QPolygonF poly;
    poly << QPointF(minX, minY) << QPointF(maxX, minY)
         << QPointF(maxX, maxY) << QPointF(minX, maxY);
    return poly;
}

static void computeAlignRef(const Document* doc, bool fromSelection,
                            float& refMinX, float& refMaxX,
                            float& refMinY, float& refMaxY)
{
    if (fromSelection && doc->selectedFlatIndices.size() > 1) {
        auto* targetNode = doc->activeNode();
        if (targetNode && targetNode->canTransform()) {
            refMinX = 1e9f; refMaxX = -1e9f;
            refMinY = 1e9f; refMaxY = -1e9f;
            QPolygonF c = nodeAlignCorners(targetNode, doc->size);
            for (auto& p : c) {
                const float px = static_cast<float>(p.x());
                const float py = static_cast<float>(p.y());
                if (px < refMinX) refMinX = px;
                if (px > refMaxX) refMaxX = px;
                if (py < refMinY) refMinY = py;
                if (py > refMaxY) refMaxY = py;
            }
        } else {
            refMinX = -1.0f; refMaxX = 1.0f;
            refMinY = -1.0f; refMaxY = 1.0f;
        }
    } else {
        refMinX = -1.0f; refMaxX = 1.0f;
        refMinY = -1.0f; refMaxY = 1.0f;
    }
}

void CanvasView::doAlignLayer(int alignmentType)
{
    if (!m_controller || !m_doc) return;

    const bool toSelection = (m_alignTarget == 1);

    float refMinX, refMaxX, refMinY, refMaxY;
    computeAlignRef(m_doc, toSelection, refMinX, refMaxX, refMinY, refMaxY);

    const bool multiSelect = m_doc->selectedFlatIndices.size() > 1;

    if (multiSelect) {
        // Membership set used to drop nodes whose ancestor is also selected,
        // so a child isn't moved twice (once on its own, once via its group).
        QSet<LayerTreeNode*> selectedNodes;
        for (int idx : m_doc->selectedFlatIndices) {
            if (auto* node = m_doc->nodeAt(idx))
                selectedNodes.insert(node);
        }
        auto hasSelectedAncestor = [&selectedNodes](LayerTreeNode* node) -> bool {
            for (auto* p = node ? node->parent : nullptr; p; p = p->parent) {
                if (selectedNodes.contains(p))
                    return true;
            }
            return false;
        };

        // Top-level participants of the selection (groups included).
        std::vector<int> partIndices;
        std::vector<LayerTreeNode*> partNodes;
        for (int idx : m_doc->selectedFlatIndices) {
            auto* node = m_doc->nodeAt(idx);
            if (!node || !node->canTransform())
                continue;
            // Only spatial entities take part — adjustment/effect nodes have no
            // visual bounds and would otherwise pollute the combined box.
            if (node->type != LayerTreeNode::Type::Layer
                && node->type != LayerTreeNode::Type::Group)
                continue;
            if (hasSelectedAncestor(node))
                continue;
            // "Align to Selection" treats the active layer as the key object the
            // others align to, so the key itself stays put.
            if (toSelection && idx == m_doc->activeFlatIndex)
                continue;
            partIndices.push_back(idx);
            partNodes.push_back(node);
        }
        if (partNodes.empty()) { update(); return; }

        std::vector<int> indices;
        std::vector<QTransform> oldTransforms;
        std::vector<QTransform> newTransforms;

        if (toSelection) {
            // Key-object align: each participant aligns individually to the
            // active layer's bounds (legacy behavior, preserved).
            for (size_t i = 0; i < partNodes.size(); ++i) {
                auto* node = partNodes[i];
                QPolygonF corners = nodeAlignCorners(node, m_doc->size);
                float dx = 0, dy = 0;
                computeAlignDelta(corners, alignmentType,
                                  refMinX, refMaxX, refMinY, refMaxY, dx, dy);
                if (dx == 0.0f && dy == 0.0f)
                    continue;
                indices.push_back(partIndices[i]);
                oldTransforms.push_back(node->transform);
                alignLayerTransform(node, QPointF(dx, dy));
                newTransforms.push_back(node->transform);
            }
            // Participants moved by differing amounts, so the cached group
            // outline no longer describes them — drop it and let the live path
            // recompute from the new corners.
            if (!indices.empty())
                m_multiResizeGroupBboxValid = false;
        } else {
            // Align to Canvas: treat the whole selection as one entity. Compute
            // its combined bounding box, derive a single offset, and shift every
            // participant by that same offset so internal spacing is preserved.
            float cMinX = 1e9f, cMaxX = -1e9f, cMinY = 1e9f, cMaxY = -1e9f;
            for (auto* node : partNodes) {
                const QPolygonF corners = nodeAlignCorners(node, m_doc->size);
                for (const auto& p : corners) {
                    const float px = static_cast<float>(p.x());
                    const float py = static_cast<float>(p.y());
                    if (px < cMinX) cMinX = px;
                    if (px > cMaxX) cMaxX = px;
                    if (py < cMinY) cMinY = py;
                    if (py > cMaxY) cMaxY = py;
                }
            }
            QPolygonF combined;
            combined << QPointF(cMinX, cMinY) << QPointF(cMaxX, cMinY)
                     << QPointF(cMaxX, cMaxY) << QPointF(cMinX, cMaxY);

            float dx = 0, dy = 0;
            computeAlignDelta(combined, alignmentType,
                              refMinX, refMaxX, refMinY, refMaxY, dx, dy);
            if (dx == 0.0f && dy == 0.0f) { update(); return; }

            for (size_t i = 0; i < partNodes.size(); ++i) {
                auto* node = partNodes[i];
                indices.push_back(partIndices[i]);
                oldTransforms.push_back(node->transform);
                alignLayerTransform(node, QPointF(dx, dy));
                newTransforms.push_back(node->transform);
            }
            // The whole selection shifted by the same canvas offset, so keep the
            // cached group outline (and its rotation/size) following along.
            if (multiOutlineMatchesSelection()) {
                m_multiResizeGroupBboxCenter += QPointF(dx, dy);
                m_multiResizeGroupStartCenterVis = QPointF(
                    m_multiResizeGroupBboxCenter.x()
                        * std::max(1e-6, m_canvasHalfExtents.x() * std::max(1, size().width())),
                    m_multiResizeGroupBboxCenter.y()
                        * std::max(1e-6, m_canvasHalfExtents.y() * std::max(1, size().height())));
            }
        }

        if (!indices.empty())
            m_controller->setNodeTransforms(indices, newTransforms, oldTransforms);
        update();
        return;
    }

    // Single selection — a plain layer or a group (groups use aggregate bounds).
    auto* node = m_doc->activeNode();
    if (!node || !node->canTransform()) return;
    if (node->type != LayerTreeNode::Type::Layer
        && node->type != LayerTreeNode::Type::Group)
        return;

    QPolygonF corners = nodeAlignCorners(node, m_doc->size);

    float dx = 0, dy = 0;
    computeAlignDelta(corners, alignmentType,
                      refMinX, refMaxX, refMinY, refMaxY, dx, dy);
    if (dx == 0.0f && dy == 0.0f) return;

    QTransform oldTransform = node->transform;
    alignLayerTransform(node, QPointF(dx, dy));
    if (node->type == LayerTreeNode::Type::Group) {
        // Groups have no Layer, so they commit through the node-transform path.
        m_controller->setNodeTransforms({m_doc->activeFlatIndex},
                                        {node->transform}, {oldTransform});
    } else {
        m_controller->setLayerTransform(m_doc->activeFlatIndex,
                                        node->transform, &oldTransform);
    }
    update();
}

LayerTreeNode* CanvasView::freeTransformNode() const
{
    if (!m_doc || m_freeTransformFlatIndex < 0 || m_freeTransformFlatIndex >= m_doc->flatCount())
        return nullptr;
    return m_doc->nodeAt(m_freeTransformFlatIndex);
}

// ── Distort / Perspective (non-destructive smart layer) ──────────────────
//
// The warped pixels live in the layer's cpuImage and are composited through the
// normal affine pipeline (so masks/effects/blend/thumbnail/save keep working
// untouched). DistortData preserves the original pixels + editable quad so the
// warp can be re-edited at any time. The perspective never enters a transform.

bool CanvasView::activeLayerSupportsDistort() const
{
    if (!m_doc) return false;
    auto* node = m_doc->activeNode();
    if (!node || node->type != LayerTreeNode::Type::Layer || !node->layer)
        return false;
    if (node->isPositionLocked()) return false;
    // Text/shape/RAW keep their own non-destructive model; only raster or an
    // existing distort layer qualifies.
    if (!node->layer->hasDirectlyEditablePixels())
        return false;
    return !node->layer->compositeImage().isNull();
}

bool CanvasView::activeLayerHasDistort() const
{
    if (!m_doc) return false;
    auto* node = m_doc->activeNode();
    return node && node->layer && node->layer->distortData != nullptr;
}

void CanvasView::resetDistort()
{
    if (!m_doc || !m_controller) return;

    // When a session is open, target that layer; otherwise the active layer.
    const int flatIndex = m_distortActive ? m_distortFlatIndex
                                           : m_doc->activeFlatIndex;
    auto* node = m_doc->nodeAt(flatIndex);
    if (!node || !node->layer || !node->layer->distortData) return;
    Layer* layer = node->layer.get();
    DistortData& dd = *layer->distortData;

    // Already at the original shape — nothing to reset.
    if (dd.quad.toPolygon() == dd.sourceQuad.toPolygon())
        return;

    // Snapshot for a single undo step.
    QImage beforeImage = layer->cpuImage.copy();
    QTransform beforeTransform = node->transform;
    auto beforeData = std::make_shared<DistortData>(dd);

    // Reset the quad to the original and re-warp at full quality.
    dd.quad = dd.sourceQuad;
    if (m_distortActive && flatIndex == m_distortFlatIndex) {
        m_distortQuad = dd.quad;
        m_distortLastValidQuad = m_distortQuad;
        renderDistortLayer(/*highQuality=*/true);
        updateDistortOverlay();
    } else {
        // No live session: render through the same helper by briefly pointing
        // the session index at this layer (renderDistortLayer uses it).
        const int savedIdx = m_distortFlatIndex;
        m_distortFlatIndex = flatIndex;
        renderDistortLayer(/*highQuality=*/true);
        m_distortFlatIndex = savedIdx;
    }

    auto afterData = std::make_shared<DistortData>(dd);
    m_controller->history().push(std::make_unique<DistortCommand>(
        m_doc, flatIndex,
        std::move(beforeImage), beforeTransform, std::move(beforeData),
        layer->cpuImage.copy(), node->transform, std::move(afterData),
        tr("Reset Distort")));
    if (m_distortActive)
        ++m_distortSessionSteps;

    emit m_controller->layerChanged(flatIndex);
    emit m_controller->imageChanged();
    update();
    emit distortStateChanged();
}

// Convert a canvas-NDC point (as returned by cornersFromNode) to document px.
static QPointF canvasNdcToDocPx(const QPointF& ndc, const QSize& docSize)
{
    return QPointF((ndc.x() + 1.0) * 0.5 * docSize.width(),
                   (1.0 - ndc.y()) * 0.5 * docSize.height());
}

// Inverse of canvasNdcToDocPx: document px → canvas NDC.
static QPointF docPxToCanvasNdc(const QPointF& doc, const QSize& docSize)
{
    const double w = std::max(1, docSize.width());
    const double h = std::max(1, docSize.height());
    return QPointF(doc.x() / w * 2.0 - 1.0,
                   1.0 - doc.y() / h * 2.0);
}

// Remap a document-px quad through the change in node transform (oldXf → newXf).
// Used to keep the editable quad anchored to the layer after it was moved/scaled/
// rotated outside a distort session.
static TransformQuad remapQuadByTransformDelta(const TransformQuad& quad,
                                               const QTransform& oldXf,
                                               const QTransform& newXf,
                                               const QSize& docSize)
{
    bool ok = false;
    const QTransform oldInv = oldXf.inverted(&ok);
    if (!ok) return quad; // singular — leave as-is
    const QTransform remap = oldInv * newXf; // local-NDC stays fixed, world moves

    TransformQuad out;
    for (int i = 0; i < 4; ++i) {
        const QPointF ndc = docPxToCanvasNdc(quad[i], docSize);
        out[i] = canvasNdcToDocPx(remap.map(ndc), docSize);
    }
    return out;
}

// Warp `srcPm` (whose full rect maps onto `srcQuadDoc` in document px) into the
// quad `dstQuadDoc`. Returns the rendered RGBA image and its document-px origin.
// `srcPm` must be Format_RGBA8888_Premultiplied — resampling straight alpha
// bleeds the colour of transparent pixels into every soft edge as a dark fringe
// (the rule and the 8-bit trade-off are stated in engine/ImageEngine.hpp). The
// caller keeps the premultiplied copy so a live drag converts it only once.
// `highQuality` selects cubic (commit/idle) vs linear (live drag) interpolation.
// `previewScale` (≤1.0) renders into a proportionally smaller buffer for live
// drags — the GPU upsamples it to the same document footprint, so distorting a
// huge layer stays cheap. `outFootprint` reports the full document-px footprint
// the result covers (independent of the buffer's pixel size), used to place it.
static QImage warpDistort(const QImage& srcPm,
                          const TransformQuad& srcQuadDoc,
                          const TransformQuad& dstQuadDoc,
                          bool highQuality,
                          double previewScale,
                          QPoint* outOrigin,
                          QSize* outFootprint)
{
    if (srcPm.isNull() || !dstQuadDoc.isValid())
        return QImage();

    QRect dstBounds = dstQuadDoc.toPolygon().boundingRect().toAlignedRect();
    if (dstBounds.width() < 1 || dstBounds.height() < 1)
        return QImage();
    const int kMaxDim = 16384;
    if (dstBounds.width() > kMaxDim || dstBounds.height() > kMaxDim)
        return QImage();

    if (outOrigin) *outOrigin = dstBounds.topLeft();
    if (outFootprint) *outFootprint = dstBounds.size();

    // Buffer size = footprint × previewScale. The destination points are scaled
    // to match so the homography fills the (smaller) buffer; placement uses the
    // full document footprint, so the GPU upsamples the buffer to cover it.
    const double scale = std::clamp(previewScale, 0.001, 1.0);
    const int outW = std::max(1, qRound(dstBounds.width()  * scale));
    const int outH = std::max(1, qRound(dstBounds.height() * scale));
    const double sx = static_cast<double>(outW) / dstBounds.width();
    const double sy = static_cast<double>(outH) / dstBounds.height();

    const QImage srcRgba = srcPm.format() == QImage::Format_RGBA8888_Premultiplied
        ? srcPm : srcPm.convertToFormat(QImage::Format_RGBA8888_Premultiplied);

    // Source points: where srcQuadDoc lands in source-image pixels. srcQuadDoc
    // maps the image's full rect, so invert that rect→quad map and apply it to
    // the image corners — but since srcQuad is the image's own bounding mapping,
    // the source points are simply the image corners.
    std::vector<cv::Point2f> srcPts = {
        { 0.0f, 0.0f },
        { static_cast<float>(srcRgba.width()), 0.0f },
        { static_cast<float>(srcRgba.width()), static_cast<float>(srcRgba.height()) },
        { 0.0f, static_cast<float>(srcRgba.height()) }
    };
    auto rel = [&](const QPointF& p) {
        return cv::Point2f(static_cast<float>((p.x() - dstBounds.left()) * sx),
                           static_cast<float>((p.y() - dstBounds.top())  * sy));
    };
    std::vector<cv::Point2f> dstPts = {
        rel(dstQuadDoc.topLeft), rel(dstQuadDoc.topRight),
        rel(dstQuadDoc.bottomRight), rel(dstQuadDoc.bottomLeft)
    };

    cv::Mat H = cv::getPerspectiveTransform(srcPts, dstPts);
    cv::Mat srcMat(srcRgba.height(), srcRgba.width(), CV_8UC4,
                   const_cast<uchar*>(srcRgba.bits()),
                   static_cast<size_t>(srcRgba.bytesPerLine()));
    cv::Mat dstMat(outH, outW, CV_8UC4, cv::Scalar(0, 0, 0, 0));
    cv::warpPerspective(srcMat, dstMat, H,
                        cv::Size(outW, outH),
                        highQuality ? cv::INTER_CUBIC : cv::INTER_LINEAR,
                        cv::BORDER_CONSTANT, cv::Scalar(0, 0, 0, 0));

    // Back to straight alpha, the format cpuImage is in. Done through the
    // shared helper rather than Qt's conversion because cubic has negative
    // lobes: a channel can overshoot past alpha, and qUnpremultiply() assumes
    // it never does — it masks instead of clamping, so colour 255 at alpha 100
    // computes 651 and stores 651 & 0xff = 139, a dark speck on a white edge.
    // unpremultiplyInPlace() clamps colour to alpha first.
    ImageEngine::unpremultiplyInPlace(dstMat);

    QImage out(dstMat.data, dstMat.cols, dstMat.rows,
               static_cast<int>(dstMat.step), QImage::Format_RGBA8888);
    out = out.copy(); // detach from cv::Mat storage
    (void)srcQuadDoc; // srcQuad currently always == source image rect
    return out;
}

// Build the affine transform that places a result image covering the
// document-px footprint (size footprintDocPx, origin resultOrigin) at the
// correct spot on the canvas. The footprint is in document pixels and is
// independent of the image's own pixel resolution — a low-res preview buffer
// covers the same footprint and is upsampled by the GPU.
static QTransform placementTransform(const QSize& footprintDocPx,
                                     const QPoint& resultOrigin,
                                     const QSize& docSize)
{
    const int docW = std::max(1, docSize.width());
    const int docH = std::max(1, docSize.height());
    const double halfW = static_cast<double>(footprintDocPx.width()) / docW;
    const double halfH = static_cast<double>(footprintDocPx.height()) / docH;
    const double centerDocX = resultOrigin.x() + footprintDocPx.width() * 0.5;
    const double centerDocY = resultOrigin.y() + footprintDocPx.height() * 0.5;
    const double cx = centerDocX / docW * 2.0 - 1.0;
    const double cy = 1.0 - centerDocY / docH * 2.0;
    QTransform t;
    t.setMatrix(halfW, 0.0, 0.0,
                0.0, halfH, 0.0,
                cx, cy, 1.0);
    return t;
}

// Re-render the layer's cpuImage from its DistortData quad and reposition it.
// Shared by the live drag, commit, and (future) zoom refresh.
void CanvasView::renderDistortLayer(bool highQuality)
{
    auto* node = m_doc ? m_doc->nodeAt(m_distortFlatIndex) : nullptr;
    if (!node || !node->layer || !node->layer->distortData) return;
    Layer* layer = node->layer.get();
    DistortData& dd = *layer->distortData;

    QPoint origin;
    QImage warped;
    QSize footprint;
    if (dd.quad.toPolygon() == dd.sourceQuad.toPolygon()) {
        // Quad back at the original shape: use the source pixels verbatim (no
        // resample) so a reset restores full original quality.
        warped = dd.sourceImage;
        origin = dd.sourceQuad.toPolygon().boundingRect().toAlignedRect().topLeft();
        footprint = warped.size();
    } else {
        // Live drag (low quality) warps into a viewport-sized buffer so large
        // layers stay responsive; commit/idle (high quality) warps at full res.
        double previewScale = 1.0;
        if (!highQuality) {
            const QRect fp = dd.quad.toPolygon().boundingRect().toAlignedRect();
            previewScale = distortPreviewScale(fp);
        }
        if (m_distortPremulSource.isNull()
            || m_distortPremulKey != dd.sourceImage.cacheKey()) {
            m_distortPremulSource = dd.sourceImage.convertToFormat(
                QImage::Format_RGBA8888_Premultiplied);
            m_distortPremulKey = dd.sourceImage.cacheKey();
        }
        warped = warpDistort(m_distortPremulSource, dd.sourceQuad, dd.quad,
                             highQuality, previewScale, &origin, &footprint);
    }
    if (warped.isNull()) return;

    dd.resultOrigin = origin;
    if (layer->rasterStorage.isEnabled())
        layer->rasterStorage.clear();
    layer->cpuImage = warped;
    layer->tiledSystem = false;
    layer->tileManager.clear();
    layer->dirtyRegion.clear();
    layer->textureOutdated = true;
    layer->pendingGpuUpload = true;
    // placementTransform() positions the warped footprint in canvas NDC (the
    // quad lives in document pixels) — that's the layer's WORLD frame. Strip
    // the parent chain to store it as the LOCAL transform, otherwise a layer
    // nested in a transformed group gets the group transform applied twice.
    QTransform parentAccum;
    for (auto* p = node->parent; p; p = p->parent)
        parentAccum = parentAccum * p->transform;
    node->transform = placementTransform(footprint, origin, m_doc->size)
                      * parentAccum.inverted();
    // Record the WORLD transform the quad is consistent with, so a later move/
    // scale/rotate of the layer (or of an ancestor group) can be reconciled
    // when distort is re-entered.
    dd.quadTransform = node->accumulatedTransform();
    node->invalidateEffects();
    if (m_doc) ++m_doc->compositionGeneration;
}

// Choose the live-drag warp resolution: render no more pixels than the viewport
// actually shows (≈ on-screen zoom), with an absolute cap so even a fully
// zoomed-in huge layer stays bounded. The full-res cubic warp on release keeps
// the committed result crisp.
double CanvasView::distortPreviewScale(const QRect& footprintDoc) const
{
    const double footLong = std::max(footprintDoc.width(), footprintDoc.height());
    if (footLong <= 1.0) return 1.0;
    const QPointF a = documentToScreen(footprintDoc.topLeft());
    const QPointF b = documentToScreen(footprintDoc.bottomRight());
    const double screenLong = std::max(std::abs(b.x() - a.x()),
                                       std::abs(b.y() - a.y()));
    double scale = screenLong / footLong;              // ≈ on-screen scale
    constexpr double kMaxPreviewLongSide = 2048.0;     // absolute safety cap
    scale = std::min(scale, kMaxPreviewLongSide / footLong);
    return std::clamp(scale, 0.02, 1.0);
}

bool CanvasView::beginDistort(TransformMode mode)
{
    if (mode != TransformMode::Distort && mode != TransformMode::Perspective)
        return false;
    if (!m_doc || !m_controller) return false;
    if (!activeLayerSupportsDistort()) return false;

    if (m_currentTool != Tool::Skew)
        setTool(Tool::Skew);

    // Switching Distort↔Perspective mid-session keeps the current quad.
    if (m_distortActive && m_distortFlatIndex == m_doc->activeFlatIndex) {
        m_distortMode = mode;
        auto* n = m_doc->nodeAt(m_distortFlatIndex);
        if (n && n->layer && n->layer->distortData)
            n->layer->distortData->mode = mode;
        updateDistortOverlay();
        emit distortStateChanged();
        return true;
    }

    if (m_freeTransformActive)
        commitFreeTransform();

    auto* node = m_doc->activeNode();
    if (!node || !node->layer) return false;
    Layer* layer = node->layer.get();

    m_distortActive = true;
    m_distortDirty = false;
    m_distortMode = mode;
    m_distortFlatIndex = m_doc->activeFlatIndex;
    m_distortOriginalTransform = node->transform;
    m_distortDragCorner = -1;
    m_distortSessionSteps = 0;

    // Snapshot the pre-session layer state for undo/cancel. The expanded variant
    // also captures rasterStorage tiles that live OUTSIDE baseSize (a layer that
    // was grown past it) — compositeImage() would clip them to the
    // original layer rect, so the warp dropped them. srcBounds is the layer-pixel
    // rect the snapshot covers (origin may be negative / past baseSize).
    QRect srcBounds;
    m_distortBeforeImage = layer->compositeImageExpanded(&srcBounds)
                               .convertToFormat(QImage::Format_RGBA8888);
    m_distortBeforeData = layer->distortData
        ? std::make_shared<DistortData>(*layer->distortData) : nullptr;

    if (!layer->distortData) {
        // First time: create DistortData from the current pixels + visual quad.
        // sourceImage covers srcBounds (≥ baseSize), so map srcBounds' four corners
        // explicitly: layer pixels → layer NDC (relative to baseSize) → the layer's
        // WORLD (accumulated) transform → document px. Mapping the EXPANDED rect
        // (not the fixed ±1 base quad) makes the editable outline and the warp
        // source span the out-of-bounds dabs. The accumulated transform pulls in
        // the parent chain so a layer nested in a transformed group lands right.
        // Layer-local NDC has y=+1 at the image top and x=-1 at the left, so layer
        // pixel (0,0) is NDC(-1,+1); document y grows downward (canvasNdcToDocPx).
        auto dd = std::make_shared<DistortData>();
        dd->sourceImage = m_distortBeforeImage;
        dd->mode = mode;

        const QTransform xf = node->accumulatedTransform();
        const QSize docSize = m_doc->size;
        const QSize baseSize = layer->rasterBaseSize();
        const double bw = std::max(1, baseSize.width());
        const double bh = std::max(1, baseSize.height());
        auto pxToDoc = [&](double px, double py) {
            return canvasNdcToDocPx(
                xf.map(QPointF(px / bw * 2.0 - 1.0, 1.0 - py / bh * 2.0)), docSize);
        };
        const double l = srcBounds.left();
        const double t = srcBounds.top();
        const double r = srcBounds.left() + srcBounds.width();
        const double b = srcBounds.top() + srcBounds.height();
        dd->sourceQuad.topLeft     = pxToDoc(l, t);
        dd->sourceQuad.topRight    = pxToDoc(r, t);
        dd->sourceQuad.bottomRight = pxToDoc(r, b);
        dd->sourceQuad.bottomLeft  = pxToDoc(l, b);
        dd->quad = dd->sourceQuad;
        dd->resultOrigin = dd->sourceQuad.toPolygon().boundingRect()
                               .toAlignedRect().topLeft();
        dd->quadTransform = xf;
        layer->distortData = dd;
    } else {
        // Re-editing an existing distort layer. If the layer was moved/scaled/
        // rotated since the last distort session (directly or via a parent
        // group), its WORLD transform changed but the doc-px quads did not —
        // reconcile them so the outline tracks the layer's current position
        // instead of snapping it back on first drag.
        DistortData& dd = *layer->distortData;
        dd.mode = mode;
        const QTransform worldXf = node->accumulatedTransform();
        if (dd.quadTransform != worldXf) {
            dd.quad = remapQuadByTransformDelta(dd.quad, dd.quadTransform,
                                                worldXf, m_doc->size);
            dd.sourceQuad = remapQuadByTransformDelta(dd.sourceQuad, dd.quadTransform,
                                                      worldXf, m_doc->size);
            dd.quadTransform = worldXf;
        }
    }

    m_distortQuad = layer->distortData->quad;
    m_distortLastValidQuad = m_distortQuad;

    updateToolCursor();
    updateDistortOverlay();
    update();
    emit toolChanged(static_cast<int>(m_currentTool));
    emit distortStateChanged();
    return true;
}

QPolygonF CanvasView::distortQuadToScreen() const
{
    QPolygonF poly;
    poly << documentToScreen(m_distortQuad.topLeft)
         << documentToScreen(m_distortQuad.topRight)
         << documentToScreen(m_distortQuad.bottomRight)
         << documentToScreen(m_distortQuad.bottomLeft);
    return poly;
}

void CanvasView::updateDistortOverlay()
{
    if (!m_distortOverlay) return;
    if (!m_distortActive) { m_distortOverlay->finish(); return; }
    // The layer's cpuImage already shows the warp; the overlay only draws the
    // quad outline + corner handles on top.
    m_distortOverlay->setQuad(distortQuadToScreen(), m_distortDragCorner);
}

void CanvasView::distortMousePress(QMouseEvent* e)
{
    const QPolygonF screenQuad = distortQuadToScreen();
    const double grabRadius = 12.0;
    int best = -1;
    double bestDist = grabRadius * grabRadius;
    for (int i = 0; i < 4; ++i) {
        QPointF d = screenQuad[i] - e->position();
        double dist2 = d.x() * d.x() + d.y() * d.y();
        if (dist2 <= bestDist) {
            bestDist = dist2;
            best = i;
        }
    }
    if (best < 0) {
        m_distortDragCorner = -1;
        return;
    }

    m_distortDragCorner = best;
    m_distortDragStartQuad = m_distortQuad;
    m_distortDragStartCorner = m_distortQuad[best];
    m_distortAxisLocked = false;
    m_distortAxisHorizontal = true;
    if (m_distortMode == TransformMode::Perspective
        && (e->modifiers() & Qt::ShiftModifier)) {
        m_distortAxisLocked = true;
    }

    // Snapshot the layer state at the start of this drag so the whole drag can
    // be pushed as a single undo step when the handle is released.
    auto* node = m_doc ? m_doc->nodeAt(m_distortFlatIndex) : nullptr;
    if (node && node->layer) {
        m_distortDragBeforeImage = node->layer->cpuImage.copy();
        m_distortDragBeforeTransform = node->transform;
        m_distortDragBeforeData = node->layer->distortData
            ? std::make_shared<DistortData>(*node->layer->distortData) : nullptr;
    }
    updateDistortOverlay();
}

void CanvasView::distortMouseMove(QMouseEvent* e)
{
    if (m_distortDragCorner < 0) return;

    const QPointF mouseDoc = screenToDocument(e->position());
    const bool shift = e->modifiers() & Qt::ShiftModifier;

    TransformQuad candidate;
    if (m_distortMode == TransformMode::Perspective) {
        if (shift && !m_distortAxisLocked) {
            QPointF d = mouseDoc - m_distortDragStartCorner;
            m_distortAxisHorizontal = std::abs(d.x()) >= std::abs(d.y());
            m_distortAxisLocked = true;
        }
        candidate = TransformController::perspectiveDragCorner(
            m_distortDragStartQuad, m_distortDragCorner,
            m_distortDragStartCorner, mouseDoc,
            m_distortAxisLocked, m_distortAxisHorizontal);
    } else {
        candidate = TransformController::distortDragCorner(
            m_distortDragStartQuad, m_distortDragCorner,
            m_distortDragStartCorner, mouseDoc, shift);
    }

    if (candidate.isValid())
        m_distortLastValidQuad = candidate;
    else
        candidate = m_distortLastValidQuad;

    m_distortQuad = candidate;
    m_distortDirty = true;

    // Live, non-destructive re-warp (linear interpolation during drag).
    auto* node = m_doc ? m_doc->nodeAt(m_distortFlatIndex) : nullptr;
    if (node && node->layer && node->layer->distortData) {
        node->layer->distortData->quad = m_distortQuad;
        renderDistortLayer(/*highQuality=*/false);
    }
    updateDistortOverlay();
    update();
}

void CanvasView::distortMouseRelease(QMouseEvent* /*e*/)
{
    if (m_distortDragCorner < 0) return;

    // Final position: re-warp at full quality.
    auto* node = m_doc ? m_doc->nodeAt(m_distortFlatIndex) : nullptr;
    const bool moved = m_distortQuad.toPolygon() != m_distortDragStartQuad.toPolygon();
    if (node && node->layer && node->layer->distortData) {
        node->layer->distortData->quad = m_distortQuad;
        renderDistortLayer(/*highQuality=*/true);

        // Push this handle drag as its own undo step (before → after of this
        // single drag) so undo/redo replays each movement of the outline.
        if (moved && m_controller) {
            const QString name = m_distortMode == TransformMode::Perspective
                ? tr("Perspective") : tr("Distort");
            auto afterData = node->layer->distortData
                ? std::make_shared<DistortData>(*node->layer->distortData) : nullptr;
            m_controller->history().push(std::make_unique<DistortCommand>(
                m_doc, m_distortFlatIndex,
                m_distortDragBeforeImage, m_distortDragBeforeTransform,
                m_distortDragBeforeData,
                node->layer->cpuImage.copy(), node->transform, afterData, name));
            ++m_distortSessionSteps;
            m_distortDirty = true;
            if (m_controller) {
                emit m_controller->layerChanged(m_doc->activeFlatIndex);
                emit m_controller->imageChanged();
            }
        }
    }

    m_distortDragCorner = -1;
    m_distortDragBeforeImage = QImage();
    m_distortDragBeforeData = nullptr;
    updateDistortOverlay();
    update();
}

void CanvasView::commitDistort()
{
    if (!m_distortActive) return;

    auto* node = m_doc ? m_doc->nodeAt(m_distortFlatIndex) : nullptr;
    if (!node || !node->layer) { cancelDistort(); return; }

    // Each handle drag was already pushed as its own undo step on release, so
    // commit just leaves edit mode — nothing more to record. The layer stays a
    // re-editable distort layer.
    m_distortActive = false;
    m_distortDirty = false;
    m_distortFlatIndex = -1;
    m_distortDragCorner = -1;
    m_distortSessionSteps = 0;
    m_distortBeforeImage = QImage();
    m_distortBeforeData = nullptr;
    m_distortDragBeforeImage = QImage();
    m_distortDragBeforeData = nullptr;
    m_distortPremulSource = QImage();
    m_distortPremulKey = 0;
    if (m_distortOverlay) m_distortOverlay->finish();
    if (m_doc) ++m_doc->compositionGeneration;

    updateToolCursor();
    update();
    emit distortStateChanged();
}

void CanvasView::cancelDistort()
{
    if (!m_distortActive) return;

    // Each handle drag of this session was pushed as its own undo step. Roll
    // them back through history so the undo stack stays consistent (rather than
    // restoring pixels manually and leaving orphaned commands behind).
    const int stepsToUndo = m_distortSessionSteps;
    m_distortSessionSteps = 0;
    m_distortActive = false;
    m_distortDirty = false;
    m_distortFlatIndex = -1;
    m_distortDragCorner = -1;
    m_distortBeforeImage = QImage();
    m_distortBeforeData = nullptr;
    m_distortDragBeforeImage = QImage();
    m_distortDragBeforeData = nullptr;
    m_distortPremulSource = QImage();
    m_distortPremulKey = 0;
    if (m_distortOverlay) m_distortOverlay->finish();

    if (m_controller && stepsToUndo > 0) {
        for (int i = 0; i < stepsToUndo && m_controller->history().canUndo(); ++i)
            m_controller->history().undo();
        emit m_controller->historyChanged();
        emit m_controller->layerChanged(m_doc->activeFlatIndex);
        emit m_controller->imageChanged();
    }
    if (m_doc) ++m_doc->compositionGeneration;
    updateToolCursor();
    update();
    emit distortStateChanged();
}

bool CanvasView::beginFreeTransform()
{
    if (!m_doc || !m_controller) return false;
    if (m_doc->activeFlatIndex < 0 || m_doc->activeFlatIndex >= m_doc->flatCount()) return false;
    auto* node = m_doc->activeNode();
    const bool isGroup = node && node->type == LayerTreeNode::Type::Group;
    // Groups free-transform as a unit (applied to the group node, children
    // follow); raster/text/shape layers need a real layer.
    if (!node || (!isGroup && (node->type != LayerTreeNode::Type::Layer || !node->layer)))
        return false;
    if (node->isPositionLocked()) return false;

    if (m_freeTransformActive && m_freeTransformFlatIndex == m_doc->activeFlatIndex)
        return true;

    if (m_freeTransformActive)
        commitFreeTransform();

    if (m_currentTool != Tool::Move)
        setTool(Tool::Move);

    m_freeTransformActive = true;
    m_freeTransformDirty = false;
    m_freeTransformFlatIndex = m_doc->activeFlatIndex;
    m_freeTransformOriginal = node->transform;
    // Session capture: gestures during the session record every node they
    // touch (first-seen transform); the active node anchors the list.
    m_freeTransformSessionIndices.clear();
    m_freeTransformSessionStartTransforms.clear();
    m_freeTransformSessionIndices.push_back(m_freeTransformFlatIndex);
    m_freeTransformSessionStartTransforms.push_back(node->transform);
    if (node->layer && node->layer->textData) {
        m_textLayerIndex = m_freeTransformFlatIndex;
        m_textBeforeSnapshot = *node->layer->textData;
        m_textBeforeTransform = node->transform;
    }
    m_transformState.mode = InteractionMode::Idle;
    m_moving = false;
    if (m_transformOverlay)
        m_transformOverlay->setVisible(false);
    updateToolCursor();
    emit freeTransformStateChanged(true);
    emit activeTransformChanged();
    update();
    return true;
}

void CanvasView::commitFreeTransform()
{
    if (!m_freeTransformActive) return;

    auto* node = freeTransformNode();

    if (node && m_controller && m_freeTransformDirty) {
        bool isText = node->layer && node->layer->textData;
        bool isShape = node->layer && node->layer->shapeData;

        // Gestures during the session pushed nothing — consolidate here.
        // Text/shape commit through their own commands; every other touched
        // session node (active raster/group included) goes into one
        // NodeTransformCommand spanning session start → now.
        bool activeCommitted = false;
        if (auto* textData = node->layer ? node->layer->textData.get() : nullptr) {
            if (textData->flowMode == TextFlowMode::Paragraph) {
                resizeParagraphTextBoxToTransform(node, false);
            } else {
                bakeTextLayerResolution(node);
            }
            // commitTextEdit pushes nothing when the text data is unchanged
            // (pure move/rotate); the transform then commits via the batch.
            activeCommitted = m_controller->commitTextEdit(m_freeTransformFlatIndex,
                m_textBeforeSnapshot, m_textBeforeTransform);
        } else if (node->layer && node->layer->shapeData) {
            // Re-render at the new world scale/rotation so the shape stays crisp
            // (world-aware: correct for top-level and grouped shapes alike).
            m_controller->bakeShapeTransform(m_freeTransformFlatIndex,
                m_freeTransformOriginal);
            activeCommitted = true;
        } else if (node->type == LayerTreeNode::Type::Group) {
            // TODO - review
            auto composite = std::make_unique<CompositeCommand>(tr("Transform Group"));
            composite->add(std::make_unique<NodeTransformCommand>(
                m_doc, std::vector<int>{m_freeTransformFlatIndex},
                std::vector<QTransform>{m_freeTransformOriginal},
                std::vector<QTransform>{node->transform}, tr("Transform Group")));
            if (bakeGroupVectorChildrenToComposite(
                    node, tr("Transform Group"), *composite)) {
                m_controller->pushCommand(std::move(composite));
                activeCommitted = true;
            }
        }

        std::vector<int> indices;
        std::vector<QTransform> beforeXfs, afterXfs;
        for (size_t i = 0; i < m_freeTransformSessionIndices.size(); ++i) {
            const int idx = m_freeTransformSessionIndices[i];
            if (activeCommitted && idx == m_freeTransformFlatIndex)
                continue;
            auto* n = m_doc->nodeAt(idx);
            if (!n || n->transform == m_freeTransformSessionStartTransforms[i])
                continue;
            indices.push_back(idx);
            beforeXfs.push_back(m_freeTransformSessionStartTransforms[i]);
            afterXfs.push_back(n->transform);
        }
        if (!indices.empty())
            m_controller->setNodeTransforms(indices, afterXfs, beforeXfs);
    }

    m_freeTransformActive = false;
    m_freeTransformDirty = false;
    m_freeTransformFlatIndex = -1;
    m_freeTransformOriginal = QTransform();
    m_freeTransformSessionIndices.clear();
    m_freeTransformSessionStartTransforms.clear();
    m_transformState.mode = InteractionMode::Idle;
    m_moving = false;
    if (m_transformOverlay)
        m_transformOverlay->setVisible(false);
    updateToolCursor();
    emit freeTransformStateChanged(false);
    emit activeTransformChanged();
    update();
}

void CanvasView::cancelFreeTransform()
{
    if (!m_freeTransformActive) return;

    // Restore every node touched during the session (gestures pushed nothing
    // to the history, so this is a full cancel).
    for (size_t i = 0; i < m_freeTransformSessionIndices.size(); ++i) {
        if (auto* n = m_doc ? m_doc->nodeAt(m_freeTransformSessionIndices[i]) : nullptr)
            n->transform = m_freeTransformSessionStartTransforms[i];
    }

    // Paragraph text mutates its box live during resize gestures — restore the
    // begin-of-session text data and re-render so cancel is visually complete.
    auto* node = freeTransformNode();
    if (node && node->layer && node->layer->textData
        && !m_textBeforeSnapshot.spans.empty()
        && m_textLayerIndex == m_freeTransformFlatIndex) {
        *node->layer->textData = m_textBeforeSnapshot;
        node->layer->textData->dirty = true;
        TextRenderer renderer;
        renderer.render(*node->layer->textData, node->layer->cpuImage);
        node->layer->textureOutdated = true;
        node->invalidateEffects();
        makeCurrent();
        syncLayersToGpu();
        doneCurrent();
    }
    if (m_doc)
        ++m_doc->compositionGeneration;

    m_freeTransformActive = false;
    m_freeTransformDirty = false;
    m_freeTransformFlatIndex = -1;
    m_freeTransformOriginal = QTransform();
    m_freeTransformSessionIndices.clear();
    m_freeTransformSessionStartTransforms.clear();
    m_transformState.mode = InteractionMode::Idle;
    m_moving = false;
    if (m_transformOverlay)
        m_transformOverlay->setVisible(false);
    updateToolCursor();
    emit freeTransformStateChanged(false);
    emit activeTransformChanged();
    update();
}

HandleMode CanvasView::activeHandleMode() const
{
    if (m_handleMode == HandleMode::Scale)
        return HandleMode::Scale;
    // The mode belongs to a SELECTION, not to the view: selecting anything
    // else starts over on scale handles, which is both what Inkscape does and
    // what spares every selection path from having to reset it by hand.
    return m_handleModeSelection == multiSelectionSignature() ? HandleMode::Rotate
                                                              : HandleMode::Scale;
}

void CanvasView::setHandleModeForCurrentSelection(HandleMode mode)
{
    m_handleMode = mode;
    m_handleModeSelection = multiSelectionSignature();
}

void CanvasView::alignLeft()        { doAlignLayer(0); }
void CanvasView::alignCenterH()     { doAlignLayer(1); }
void CanvasView::alignRight()       { doAlignLayer(2); }
void CanvasView::alignTop()         { doAlignLayer(3); }
void CanvasView::alignMiddleV()     { doAlignLayer(4); }
void CanvasView::alignBottom()      { doAlignLayer(5); }

void CanvasView::setAlignTarget(int target) { m_alignTarget = target; }

bool CanvasView::applyTransformFromPanel(const QTransform& newTransform)
{
    if (!m_doc || !m_controller) return false;
    if (m_doc->activeFlatIndex < 0 || m_doc->activeFlatIndex >= m_doc->flatCount())
        return false;
    auto* node = m_doc->activeNode();
    if (!node || !node->canTransform())
        return false;
    if (node->isPositionLocked()) return false;
    if (newTransform == node->transform) return false;

    if (m_freeTransformActive) {
        node->transform = newTransform;
        m_freeTransformDirty = true;
        emit activeTransformChanged();
        update();
        return true;
    }

    // Open a one-shot transform session mirroring beginFreeTransform()'s capture,
    // but WITHOUT its UX side effects (tool switch, overlay toggle): the panel is
    // a numeric editor, not a canvas gesture. commitFreeTransform() then applies
    // the per-type baking (text font size, shape re-render) and pushes one undo.
    m_freeTransformActive = true;
    m_freeTransformDirty = true;
    m_freeTransformFlatIndex = m_doc->activeFlatIndex;
    m_freeTransformOriginal = node->transform;
    m_freeTransformSessionIndices.clear();
    m_freeTransformSessionStartTransforms.clear();
    m_freeTransformSessionIndices.push_back(m_freeTransformFlatIndex);
    m_freeTransformSessionStartTransforms.push_back(node->transform);
    if (node->layer && node->layer->textData) {
        m_textLayerIndex = m_freeTransformFlatIndex;
        m_textBeforeSnapshot = *node->layer->textData;
        m_textBeforeTransform = node->transform;
    }

    node->transform = newTransform;
    commitFreeTransform();
    return true;
}

bool CanvasView::applyWorldDeltaToSelection(const QTransform& worldDelta)
{
    if (!m_doc || !m_controller || worldDelta.isIdentity()) return false;

    // One canvas-NDC delta, applied to a whole multi-selection as a single
    // history entry. Each member converts the shared world delta into its own
    // parent frame (local' = local · P · M · P⁻¹), so objects living in
    // different — or differently scaled — groups all move by the same amount
    // on screen rather than by the same amount in their own local units.
    const auto indices = collectTransformableSelectedIndices(false);
    if (indices.empty()) return false;

    std::vector<int> applied;
    std::vector<QTransform> before;
    std::vector<QTransform> after;
    for (int idx : indices) {
        auto* node = m_doc->nodeAt(idx);
        if (!node || !node->canTransform()) continue;
        const QTransform parentAccum = node->parentAccumulatedTransform();
        bool invertible = false;
        const QTransform parentInv = parentAccum.inverted(&invertible);
        if (!invertible) continue;
        const QTransform newLocal =
            node->transform * parentAccum * worldDelta * parentInv;
        if (newLocal == node->transform) continue;
        applied.push_back(idx);
        before.push_back(node->transform);
        after.push_back(newLocal);
    }
    if (applied.empty()) return false;

    m_controller->setNodeTransforms(applied, after, before, tr("Transform"));
    invalidateMultiOutlineCache();
    syncLayersToGpu();
    update();
    return true;
}

bool CanvasView::activeIsSingleGroup() const
{
    if (!m_doc) return false;
    if (m_doc->selectedFlatIndices.size() > 1) return false;
    auto* node = m_doc->activeNode();
    return node && node->type == LayerTreeNode::Type::Group;
}

QTransform CanvasView::groupFrameTransform(const LayerTreeNode* group, bool* ok) const
{
    // Thin forwarder: the Properties panel needs the same number this box
    // shows, so the derivation lives in TransformController.
    return TransformController::groupFrameTransform(
        group, m_doc ? m_doc->size : QSize(), ok);
}

QPolygonF CanvasView::groupUnionCorners(const LayerTreeNode* group) const
{
    bool ok = false;
    const QTransform t = groupFrameTransform(group, &ok);
    if (!ok) return {};
    return TransformController::cornersFromTransform(t);
}

std::vector<int> CanvasView::collectTransformableSelectedIndices(bool requireLayer)
{
    std::vector<int> result;
    if (!m_doc) return result;

    // One flatten for both passes: this runs per gesture update, and nodeAt()
    // per selected index is O(selection × document).
    const auto flat = m_doc->flatten();
    const auto nodeOf = [&flat](int idx) -> LayerTreeNode* {
        return (idx >= 0 && idx < static_cast<int>(flat.size())) ? flat[idx]
                                                                 : nullptr;
    };

    QSet<LayerTreeNode*> selNodes;
    for (int idx : m_doc->selectedFlatIndices) {
        auto* mn = nodeOf(idx);
        if (mn && mn->canTransform())
            selNodes.insert(mn);
    }

    for (int idx : m_doc->selectedFlatIndices) {
        auto* mn = nodeOf(idx);
        if (!mn) continue;
        if (!mn->canTransform()) continue;
        if (mn->type != LayerTreeNode::Type::Group && !mn->layer) continue;
        if (requireLayer && !mn->layer) continue;

        bool ancestorSelected = false;
        for (auto* p = mn->parent; p; p = p->parent) {
            if (selNodes.contains(p)) { ancestorSelected = true; break; }
        }
        if (ancestorSelected) continue;

        result.push_back(idx);
    }
    return result;
}

void CanvasView::invalidateMultiOutlineCache()
{
    m_multiResizeGroupBboxValid = false;
    m_multiResizeGroupSelection.clear();
}

std::vector<int> CanvasView::multiSelectionSignature() const
{
    std::vector<int> signature;
    if (!m_doc) return signature;

    signature.reserve(m_doc->selectedFlatIndices.size());
    for (int idx : m_doc->selectedFlatIndices)
        signature.push_back(idx);
    std::sort(signature.begin(), signature.end());
    return signature;
}

bool CanvasView::multiOutlineMatchesSelection() const
{
    // Multi-selection only. A single active group does NOT use this cached-outline
    // path — its frame is recomputed fresh each frame (groupFrameTransform).
    return m_multiResizeGroupBboxValid
        && m_doc
        && m_doc->selectedFlatIndices.size() > 1
        && m_multiResizeGroupSelection == multiSelectionSignature();
}

void CanvasView::captureMultiResizeStartTransforms()
{
    if (!m_doc) return;
    m_multiResizeIndices.clear();
    m_multiResizeStartTransforms.clear();
    m_multiResizeStartParentAccums.clear();

    // Groups included (requireLayer=false) — they resize/rotate as units via
    // the same world-delta application the move path already uses.
    auto indices = collectTransformableSelectedIndices(false);
    for (int idx : indices) {
        auto* mn = m_doc->nodeAt(idx);
        if (!mn) continue;
        m_multiResizeIndices.push_back(idx);
        m_multiResizeStartTransforms.push_back(mn->transform);
        QTransform parentAccum;
        for (auto* p = mn->parent; p; p = p->parent)
            parentAccum = parentAccum * p->transform;
        m_multiResizeStartParentAccums.push_back(parentAccum);
    }
}

bool CanvasView::computeMultiSelectionBbox()
{
    m_multiResizeGroupBboxValid = false;
    m_multiResizeGroupSelection.clear();
    if (!m_doc || m_doc->selectedFlatIndices.size() <= 1)
        return false;

    // Axis-aligned union of every transformable participant — groups
    // contribute their aggregated child bounds (nodeAlignCorners), exactly
    // like the align tool, so a selection mixing layers and groups gets one
    // frame that covers everything the gesture will actually transform.
    float cMinX = 1e9f, cMaxX = -1e9f, cMinY = 1e9f, cMaxY = -1e9f;
    bool any = false;
    for (int idx : collectTransformableSelectedIndices(false)) {
        auto* sn = m_doc->nodeAt(idx);
        if (!sn) continue;
        const QPolygonF sc = nodeAlignCorners(sn, m_doc->size);
        for (const QPointF& cp : sc) {
            const float px = static_cast<float>(cp.x());
            const float py = static_cast<float>(cp.y());
            if (px < cMinX) cMinX = px;
            if (px > cMaxX) cMaxX = px;
            if (py < cMinY) cMinY = py;
            if (py > cMaxY) cMaxY = py;
            any = true;
        }
    }
    if (!any)
        return false;

    m_multiResizeGroupBboxCenter = QPointF((cMinX + cMaxX) * 0.5f,
                                           (cMinY + cMaxY) * 0.5f);
    m_multiResizeGroupBboxHw = (cMaxX - cMinX) * 0.5f;
    m_multiResizeGroupBboxHh = (cMaxY - cMinY) * 0.5f;
    m_multiResizeGroupBboxRotation = 0.0f;
    m_multiResizeGroupBboxShear = 0.0f;
    m_multiResizeGroupSelection = multiSelectionSignature();
    m_multiResizeGroupBboxValid = true;
    return true;
}

// ── Eyedropper Tool ─────────────────────────────────────────

void CanvasView::eyedropperSample(QPointF screenPos, Qt::MouseButton button,
                                   Qt::KeyboardModifiers modifiers)
{
    if (!m_doc) return;

    QColor color = eyedropperSampleColor(screenPos);
    if (!color.isValid()) return;

    bool setBackground = (button == Qt::RightButton)
                         || (modifiers & Qt::ControlModifier);

    if (setBackground)
        emit backgroundColorSampled(color);
    else
        emit colorSampled(color);
}

void CanvasView::updateEyedropperReadout(QPointF screenPos, const QColor& color)
{
    if (!m_eyedropperOverlay)
        return;
    if (!color.isValid()) {
        m_eyedropperOverlay->setVisible(false);
        return;
    }

    QString hex = color.name(QColor::HexRgb).toUpper();
    if (color.alpha() < 255)
        hex = color.name(QColor::HexArgb).toUpper();
    const QString text = QStringLiteral("%1\nRGB(%2, %3, %4)\nA: %5")
        .arg(hex)
        .arg(color.red())
        .arg(color.green())
        .arg(color.blue())
        .arg(color.alpha());
    m_eyedropperOverlay->setText(text);
    m_eyedropperOverlay->adjustSize();

    if (m_eyedropperSwatch) {
        auto* th = ThemeManager::instance()->current();
        QPixmap swatch(m_eyedropperSwatch->size());
        swatch.fill(Qt::transparent);
        QPainter sp(&swatch);
        const QRect sr = swatch.rect().adjusted(0, 0, -1, -1);
        // Paint the sample over the panel colour so a translucent pixel reads as
        // washed out rather than as a different, darker colour.
        sp.fillRect(sr, th->colorBackgroundPrimary);
        sp.fillRect(sr, color);
        sp.setPen(th->colorBorder);
        sp.drawRect(sr);
        sp.end();
        m_eyedropperSwatch->setPixmap(swatch);
        // Vertically centred against the right edge, inside the padding reserved
        // for it at construction.
        m_eyedropperSwatch->move(
            m_eyedropperOverlay->width() - m_eyedropperSwatch->width() - th->spaceSM,
            (m_eyedropperOverlay->height() - m_eyedropperSwatch->height()) / 2);
    }

    QPoint pos = screenPos.toPoint() + QPoint(16, 16);
    if (pos.x() + m_eyedropperOverlay->width() > width())
        pos.setX(screenPos.toPoint().x() - m_eyedropperOverlay->width() - 8);
    if (pos.y() + m_eyedropperOverlay->height() > height())
        pos.setY(screenPos.toPoint().y() - m_eyedropperOverlay->height() - 8);
    m_eyedropperOverlay->move(pos);
    m_eyedropperOverlay->setVisible(true);
}

void CanvasView::hideEyedropperReadout()
{
    m_eyedropperHovering = false;
    if (m_eyedropperOverlay)
        m_eyedropperOverlay->setVisible(false);
}

QColor CanvasView::eyedropperSampleColor(QPointF screenPos)
{
    if (!m_doc || m_doc->size.isEmpty()) return {};

    if (m_eyedropperSampleMode == SampleMode::Composite) {
        QImage fb = grabFramebuffer();
        const qreal dpr = devicePixelRatioF();
        const QPointF fbPos(screenPos.x() * dpr, screenPos.y() * dpr);
        return ColorSamplerService::sampleCompositeFramebuffer(
            fb, fbPos, m_eyedropperSampleSize);
    }

    // Current Layer mode
    auto* node = m_doc->activeNode();
    auto* layer = m_doc->activeLayer();
    if (!node || !layer || !node->visible) return {};
    if (node->type != LayerTreeNode::Type::Layer) return {};

    QPointF imgPos = screenToImage(screenPos, layer);
    // Same conversion ColorSamplerService::sampleLayer does internally, so the
    // bounds check and the sample can never disagree about the pixel.
    const int px = docPixelIndex(imgPos.x());
    const int py = docPixelIndex(imgPos.y());

    int lw = layer->cpuImage.width();
    int lh = layer->cpuImage.height();
    if (px < 0 || py < 0 || px >= lw || py >= lh) return {};

    return ColorSamplerService::sampleLayer(
        layer, imgPos, m_eyedropperSampleSize);
}

// ── Shape Tool ────────────────────────────────────────────

void CanvasView::setShapeType(int type)
{
    m_shapeToolType = static_cast<ShapeToolMode>(type);
}

void CanvasView::setShapeFillColor(const QColor& c)
{
    m_shapeFillColor = c;
}

void CanvasView::setShapeFillEnabled(bool enabled)
{
    m_shapeFillEnabled = enabled;
}

void CanvasView::setShapeStrokeColor(const QColor& c)
{
    m_shapeStrokeColor = c;
}

void CanvasView::setShapeStrokeEnabled(bool enabled)
{
    m_shapeStrokeEnabled = enabled;
}

void CanvasView::setShapeStrokeWidth(float w)
{
    m_shapeStrokeWidth = std::max(0.0f, w);
}

void CanvasView::setShapeOpacity(float opacity)
{
    m_shapeOpacity = std::clamp(opacity, 0.0f, 1.0f);
}

void CanvasView::setShapeCornerRadius(float r)
{
    m_shapeCornerRadius = std::max(0.0f, r);
}

void CanvasView::setShapeSides(int s)
{
    m_shapeSides = std::max(3, s);
}

void CanvasView::setShapeAntiAlias(bool aa)
{
    m_shapeAntiAlias = aa;
}

void CanvasView::setCustomShapeIcon(const ShapeIconInfo& icon)
{
    m_customShapeTemplateValid = false;
    m_customShapeError.clear();

    SvgShapeConverter converter;
    const SvgShapeConversionResult converted = converter.convertFromResource(icon.resourcePath);
    if (!converted.success) {
        m_customShapeError = converted.errorMessage;
        if (m_controller)
            emit m_controller->operationBlocked(m_customShapeError);
        return;
    }

    m_customShapeTemplate = converted.shapeData;
    m_customShapeTemplate.metadata.parameters.insert(QStringLiteral("sourceIconId"), icon.id);
    m_customShapeTemplate.metadata.parameters.insert(QStringLiteral("sourceIconName"), icon.name);
    m_customShapeTemplate.metadata.parameters.insert(QStringLiteral("sourceIconCategory"), icon.category);
    m_customShapeTemplate.metadata.parameters.insert(QStringLiteral("sourceResourcePath"), icon.resourcePath);
    m_customShapeTemplate.metadata.parametricEditable = false;
    m_customShapeTemplateValid = true;
    m_shapeToolType = ShapeToolMode::CustomShape;
}

void CanvasView::beginShapeDrag(QPointF ndcStart)
{
    if (m_shapeToolType == ShapeToolMode::CustomShape && !m_customShapeTemplateValid) {
        if (m_controller) {
            emit m_controller->operationBlocked(
                m_customShapeError.isEmpty()
                    ? tr("Select a custom shape first.")
                    : m_customShapeError);
        }
        return;
    }

    clearSnapBoundsCache();
    m_shapeDragging = true;
    m_shapeStartNdc = ndcStart;
    m_shapeCurrentNdc = ndcStart;
    if (m_shapePreviewOverlay)
        m_shapePreviewOverlay->finish();
}

void CanvasView::updateShapeDrag(QPointF ndcCurrent, Qt::KeyboardModifiers mods)
{
    if (!m_shapeDragging) return;
    m_shapeCurrentNdc = ndcCurrent;

    QPointF start = m_shapeStartNdc;
    QPointF current = ndcCurrent;
    bool shift = mods & Qt::ShiftModifier;
    bool alt = mods & Qt::AltModifier;

    if (m_shapeToolType == ShapeToolMode::Line) {
        if (shift) {
            QPointF d = current - start;
            double angle = std::atan2(d.y(), d.x());
            double snapped = std::round(angle / (M_PI / 4.0)) * (M_PI / 4.0);
            double len = std::hypot(d.x(), d.y());
            current = start + QPointF(len * std::cos(snapped), len * std::sin(snapped));
        }
    } else if (m_shapeToolType == ShapeToolMode::Polygon) {
        const QPointF center = start;
        QPointF d = current - start;
        double radius = std::hypot(d.x(), d.y());
        if (shift) {
            double angle = std::atan2(d.y(), d.x());
            double snapped = std::round(angle / (M_PI / 12.0)) * (M_PI / 12.0);
            current = start + QPointF(radius * std::cos(snapped), radius * std::sin(snapped));
        }
        radius = std::hypot((current - start).x(), (current - start).y());
        start = center - QPointF(radius, radius);
        current = center + QPointF(radius, radius);
    } else {
        QPointF topLeft = start;
        QPointF bottomRight = current;

        if (alt) {
            // Draw from center
            topLeft = start - (current - start);
            bottomRight = current;
        }

        if (shift) {
            QSizeF size(bottomRight.x() - topLeft.x(), bottomRight.y() - topLeft.y());
            float s = std::max(std::abs(static_cast<float>(size.width())),
                               std::abs(static_cast<float>(size.height())));
            float sx = size.width() >= 0 ? s : -s;
            float sy = size.height() >= 0 ? s : -s;
            bottomRight = QPointF(topLeft.x() + sx, topLeft.y() + sy);
        }

        QRectF r(topLeft, bottomRight);
        r = r.normalized();
        start = r.topLeft();
        current = r.bottomRight();
    }

    QColor fill = m_shapeFillColor;
    fill.setAlphaF(fill.alphaF() * m_shapeOpacity);
    QColor stroke = m_shapeStrokeColor;
    stroke.setAlphaF(stroke.alphaF() * m_shapeOpacity);
    m_shapePreviewData = makeShapeDataFromDrag(m_shapeToolType,
                                               start,
                                               current,
                                               fill,
                                               stroke,
                                               m_shapeStrokeWidth,
                                               m_shapeCornerRadius,
                                               m_shapeSides,
                                               m_shapeAntiAlias,
                                               m_shapeToolType == ShapeToolMode::CustomShape && m_customShapeTemplateValid
                                                   ? &m_customShapeTemplate
                                                   : nullptr,
                                               m_doc ? m_doc->size : QSize());
    m_shapePreviewData.style.fillEnabled = m_shapeFillEnabled;
    m_shapePreviewData.style.strokeEnabled = m_shapeStrokeEnabled;
    if (m_shapeToolType == ShapeToolMode::Line) {
        m_shapePreviewData.style.fillEnabled = false;
    }

    if (m_shapePreviewOverlay) {
        const float hx = static_cast<float>(m_canvasHalfExtents.x());
        const QTransform xf = ndcToScreenTransform();
        const qreal strokePx = m_shapePreviewData.style.strokeEnabled
            ? m_shapePreviewData.style.strokeWidth * hx * m_doc->zoom * width() * 0.5
            : 0.0;
        m_shapePreviewOverlay->setPreview(
            xf.map(ShapeRenderer::pathForShape(m_shapePreviewData)),
            m_shapePreviewData.style.fillEnabled ? m_shapePreviewData.style.fillColor : Qt::transparent,
            m_shapePreviewData.style.strokeEnabled ? m_shapePreviewData.style.strokeColor : Qt::transparent,
            strokePx,
            m_shapeAntiAlias);
    }

    update();
}

void CanvasView::endShapeDrag()
{
    if (!m_shapeDragging) return;
    updateShapeDrag(m_shapeCurrentNdc, QApplication::keyboardModifiers());
    ShapeData data = m_shapePreviewData;
    m_shapeDragging = false;
    if (m_shapePreviewOverlay)
        m_shapePreviewOverlay->finish();
    // Force any active modeless geometry preview to re-upload on the next
    // paintGL() now that the shared overlay is free again.
    m_geometryPreviewXf = QTransform();

    if (m_controller) {
        const LayerTreeNode* beforeActive = m_doc ? m_doc->activeNode() : nullptr;
        const int beforeCount = m_doc ? m_doc->flatCount() : 0;
        m_controller->createShapeLayer(data);
        const bool created = m_doc
            && (m_doc->flatCount() > beforeCount || m_doc->activeNode() != beforeActive);
        if (created)
            setTool(Tool::Move);
    }

    update();
}

void CanvasView::cancelShapeDrag()
{
    m_shapeDragging = false;
    if (m_shapePreviewOverlay)
        m_shapePreviewOverlay->finish();
    m_geometryPreviewXf = QTransform();
    update();
}

QTransform CanvasView::ndcToScreenTransform() const
{
    QTransform xf;
    if (!m_doc) return xf;
    const double hx = m_canvasHalfExtents.x();
    const double hy = m_canvasHalfExtents.y();
    // Y flips: canvas NDC is Y-up, widget pixels are Y-down.
    xf.setMatrix(width() * 0.5 * hx * m_doc->zoom, 0.0, 0.0,
                 0.0, -height() * 0.5 * hy * m_doc->zoom, 0.0,
                 (m_doc->panOffset.x() + 1.0) * width() * 0.5,
                 (1.0 - m_doc->panOffset.y()) * height() * 0.5,
                 1.0);
    return xf;
}

void CanvasView::setGeometryPreview(const std::vector<VectorPath>& ndcPaths)
{
    // Always record the latest preview so it appears as soon as a drag in
    // flight releases the shared overlay.
    m_geometryPreviewNdc = ndcPaths;
    m_geometryPreviewXf = QTransform();   // force the projection below to run
    // This is the overlay the shape tool draws its drag in, and a drag in
    // flight outranks a dialog's preview.
    if (m_shapeDragging) return;
    if (ndcPaths.empty()) {
        if (m_shapePreviewOverlay) m_shapePreviewOverlay->finish();
        return;
    }
    reprojectGeometryPreview();
}

void CanvasView::reprojectGeometryPreview()
{
    if (!m_shapePreviewOverlay || !m_doc || m_shapeDragging) return;
    if (m_geometryPreviewNdc.empty())
        return;

    const QTransform xf = ndcToScreenTransform();
    if (xf == m_geometryPreviewXf)
        return;   // the view has not moved since the overlay was last given a path
    m_geometryPreviewXf = xf;

    QPainterPath combined;
    combined.setFillRule(Qt::OddEvenFill);
    for (const VectorPath& path : m_geometryPreviewNdc)
        combined.addPath(pathops::toPainterPath(path));
    if (combined.isEmpty()) {
        m_shapePreviewOverlay->finish();
        return;
    }

    // Transparent when there is no theme to ask rather than a literal of its
    // own (AGENTS.md invariant 8): the overlay draws its own dashed outline on
    // top regardless, so the preview is still visible either way.
    QColor accent = Qt::transparent;
    if (auto* theme = ThemeManager::instance()->current())
        accent = theme->colorAccent;
    // No fill: the preview sits on top of the artwork it was derived from, and
    // a wash over that is exactly what hides the thing being judged.
    m_shapePreviewOverlay->setPreview(xf.map(combined),
                                      Qt::transparent, accent, 1.5, true);
}

void CanvasView::clearGeometryPreview()
{
    m_geometryPreviewNdc.clear();
    m_geometryPreviewXf = QTransform();
    if (m_shapeDragging) return;
    if (m_shapePreviewOverlay)
        m_shapePreviewOverlay->finish();
}

void CanvasView::renderShapePreview(QPainter& p, const QMatrix4x4& vm, float zoom)
{
    if (!m_shapeDragging) return;
    if (!m_doc || m_doc->size.isEmpty()) return;

    p.setRenderHint(QPainter::Antialiasing, m_shapeAntiAlias);

    double cw = m_doc->size.width();
    double ch = m_doc->size.height();

    // Build painter transform: screen pixel -> NDC
    QTransform xf;
    xf.scale(2.0 / width(), -2.0 / height());
    xf.translate(-width() * 0.5, -height() * 0.5);
    xf.scale(1.0 / zoom, 1.0 / zoom);
    xf.translate(-m_doc->panOffset.x(), -m_doc->panOffset.y());

    QPainterPath path = ShapeRenderer::pathForShape(m_shapePreviewData);

    // Apply view + canvas aspect transform to path
    QTransform canvasXf;
    canvasXf.scale(m_canvasHalfExtents.x(), m_canvasHalfExtents.y());
    path = canvasXf.map(path);

    p.save();
    p.setTransform(xf);

    if (m_shapePreviewData.path.closed && m_shapePreviewData.style.fillEnabled) {
        QColor fill = m_shapePreviewData.style.fillColor;
        fill.setAlpha(fill.alpha() / 2); // semi-transparent preview
        p.fillPath(path, fill);
    }
    if (m_shapePreviewData.style.strokeEnabled && m_shapePreviewData.style.strokeWidth > 0.0) {
        QPen pen(m_shapePreviewData.style.strokeColor);
        pen.setWidthF(m_shapePreviewData.style.strokeWidth);
        pen.setStyle(Qt::DashLine);
        p.strokePath(path, pen);
    }

    p.restore();
}

// ── Pen / Node tools ───────────────────────────────────────────────────────

ShapeData* CanvasView::activeEditableShape() const
{
    if (m_penActive)
        return const_cast<ShapeData*>(&m_penData);
    auto* node = m_doc ? m_doc->activeNode() : nullptr;
    return node && node->layer && node->layer->shapeData
        ? node->layer->shapeData.get() : nullptr;
}

QTransform CanvasView::activePathLocalToCanvas() const
{
    const ShapeData* data = activeEditableShape();
    if (!data)
        return {};
    if (m_penActive && m_pathEditIndex < 0)
        return data->transform.localToCanvas;

    const int index = m_penActive ? m_pathEditIndex
                                  : (m_doc ? m_doc->activeFlatIndex : -1);
    auto* node = m_doc ? m_doc->nodeAt(index) : nullptr;
    if (!node || !node->layer)
        return data->transform.localToCanvas;

    // shapegeom owns this formula; the overlay used to re-derive it inline.
    // `data` may be the Pen tool's in-progress shape rather than the node's
    // own, which is why the centre comes from `data` and the raster size from
    // the node.
    return shapegeom::localToNdc(*node, data->transform.localToCanvas,
                                 objbounds::shapeNdcCentre(*data),
                                 node->layer->spriteFootprintPx(), m_doc->size);
}

QPointF CanvasView::screenToActivePathLocal(QPointF screenPos) const
{
    if (!m_doc)
        return {};
    bool invertible = false;
    const QTransform inverse = activePathLocalToCanvas().inverted(&invertible);
    return invertible ? inverse.map(screenToCanvasNdc(screenPos)) : QPointF();
}

QPointF CanvasView::activePathLocalToScreen(QPointF localPos) const
{
    if (!m_doc || m_doc->size.isEmpty())
        return {};
    const QPointF canvas = activePathLocalToCanvas().map(localPos);
    const QPointF document((canvas.x() + 1.0) * 0.5 * m_doc->size.width(),
                           (1.0 - canvas.y()) * 0.5 * m_doc->size.height());
    return documentToScreen(document);
}

void CanvasView::markPathNonParametric(ShapeData& data) const
{
    data.metadata.presetId = QStringLiteral("path");
    data.metadata.parameters.clear();
    data.metadata.parametricEditable = false;
    pathedit::normalize(data.path);
}

void CanvasView::updatePathOverlay(QPointF previewScreen)
{
    if (!m_pathOverlay)
        return;
    if ((m_currentTool != Tool::Pen && m_currentTool != Tool::Node)
        || !m_doc || !activeEditableShape()) {
        m_pathOverlay->finish();
        return;
    }

    const ShapeData& data = *activeEditableShape();
    QPainterPath screenPath;
    QPainterPath selectedSegment;
    QPointF currentLocal;
    QPointF subpathStartLocal;
    bool haveCurrent = false;

    auto screen = [this](const QPointF& point) {
        return activePathLocalToScreen(point);
    };
    for (int i = 0; i < static_cast<int>(data.path.commands.size()); ++i) {
        const auto& command = data.path.commands[i];
        QPainterPath segment;
        switch (command.type) {
        case PathCommandType::MoveTo:
            currentLocal = command.p1;
            subpathStartLocal = command.p1;
            haveCurrent = true;
            screenPath.moveTo(screen(command.p1));
            break;
        case PathCommandType::LineTo:
            if (haveCurrent) {
                segment.moveTo(screen(currentLocal));
                segment.lineTo(screen(command.p1));
                screenPath.lineTo(screen(command.p1));
                currentLocal = command.p1;
            }
            break;
        case PathCommandType::QuadTo:
            if (haveCurrent) {
                segment.moveTo(screen(currentLocal));
                segment.quadTo(screen(command.p1), screen(command.p2));
                screenPath.quadTo(screen(command.p1), screen(command.p2));
                currentLocal = command.p2;
            }
            break;
        case PathCommandType::CubicTo:
            if (haveCurrent) {
                segment.moveTo(screen(currentLocal));
                segment.cubicTo(screen(command.p1), screen(command.p2), screen(command.p3));
                screenPath.cubicTo(screen(command.p1), screen(command.p2), screen(command.p3));
                currentLocal = command.p3;
            }
            break;
        case PathCommandType::ClosePath:
            if (haveCurrent) {
                segment.moveTo(screen(currentLocal));
                segment.lineTo(screen(subpathStartLocal));
                screenPath.closeSubpath();
                currentLocal = subpathStartLocal;
            }
            break;
        }
        if (i == m_pathSelectedSegment)
            selectedSegment = segment;
    }

    QPainterPath preview;
    if (m_currentTool == Tool::Pen && m_penActive
        && !m_penDraggingPoint && !data.path.commands.empty()) {
        const auto pathNodes = pathedit::nodes(data.path);
        if (!pathNodes.empty()) {
            const QPointF start = screen(pathNodes.back().anchor);
            const QPointF end = previewScreen.isNull()
                ? screen(m_penPreviewLocal) : previewScreen;
            preview.moveTo(start);
            if (m_penHasOutgoingHandle && m_penMode == 0)
                preview.cubicTo(screen(m_penOutgoingHandle), end, end);
            else
                preview.lineTo(end);
        }
    }

    QVector<PathOverlayNode> overlayNodes;
    for (const auto& node : pathedit::nodes(data.path)) {
        PathOverlayNode display;
        display.commandIndex = node.commandIndex;
        display.anchor = screen(node.anchor);
        display.incoming = screen(node.incoming);
        display.outgoing = screen(node.outgoing);
        display.hasIncoming = node.hasIncoming;
        display.hasOutgoing = node.hasOutgoing;
        display.type = node.type;
        overlayNodes.push_back(display);
    }
    m_pathOverlay->setPath(screenPath, selectedSegment, preview,
                           std::move(overlayNodes), m_pathSelectedNodes, true);
}

int CanvasView::pathNodeAtScreen(QPointF screenPos) const
{
    const ShapeData* data = activeEditableShape();
    if (!data)
        return -1;
    const auto pathNodes = pathedit::nodes(data->path);
    for (auto it = pathNodes.rbegin(); it != pathNodes.rend(); ++it) {
        if (QLineF(activePathLocalToScreen(it->anchor), screenPos).length() <= 7.0)
            return it->commandIndex;
    }
    return -1;
}

int CanvasView::pathHandleAtScreen(QPointF screenPos, int* side) const
{
    const ShapeData* data = activeEditableShape();
    if (!data)
        return -1;
    for (const auto& node : pathedit::nodes(data->path)) {
        if (std::find(m_pathSelectedNodes.begin(), m_pathSelectedNodes.end(),
                      node.commandIndex) == m_pathSelectedNodes.end())
            continue;
        if (node.hasIncoming
            && QLineF(activePathLocalToScreen(node.incoming), screenPos).length() <= 7.0) {
            if (side) *side = 0;
            return node.commandIndex;
        }
        if (node.hasOutgoing
            && QLineF(activePathLocalToScreen(node.outgoing), screenPos).length() <= 7.0) {
            if (side) *side = 1;
            return node.commandIndex;
        }
    }
    return -1;
}

int CanvasView::pathSegmentAtScreen(QPointF screenPos, double* t) const
{
    const ShapeData* data = activeEditableShape();
    if (!data)
        return -1;
    QPointF current;
    QPointF subpathStart;
    bool haveCurrent = false;
    int bestSegment = -1;
    double bestT = 0.5;
    double bestDistance = 8.0;

    auto cubic = [](const QPointF& p0, const QPointF& p1,
                    const QPointF& p2, const QPointF& p3, double u) {
        const double v = 1.0 - u;
        return p0 * (v * v * v) + p1 * (3.0 * v * v * u)
            + p2 * (3.0 * v * u * u) + p3 * (u * u * u);
    };
    auto quadratic = [](const QPointF& p0, const QPointF& p1,
                        const QPointF& p2, double u) {
        const double v = 1.0 - u;
        return p0 * (v * v) + p1 * (2.0 * v * u) + p2 * (u * u);
    };

    for (int i = 0; i < static_cast<int>(data->path.commands.size()); ++i) {
        const auto& command = data->path.commands[i];
        if (command.type == PathCommandType::MoveTo) {
            current = command.p1;
            subpathStart = current;
            haveCurrent = true;
            continue;
        }
        if (!haveCurrent)
            continue;
        QPointF end = current;
        if (command.type == PathCommandType::LineTo) end = command.p1;
        else if (command.type == PathCommandType::QuadTo) end = command.p2;
        else if (command.type == PathCommandType::CubicTo) end = command.p3;
        else if (command.type == PathCommandType::ClosePath) end = subpathStart;
        else continue;

        constexpr int kSamples = 32;
        for (int sample = 0; sample <= kSamples; ++sample) {
            const double u = static_cast<double>(sample) / kSamples;
            QPointF point;
            if (command.type == PathCommandType::CubicTo)
                point = cubic(current, command.p1, command.p2, command.p3, u);
            else if (command.type == PathCommandType::QuadTo)
                point = quadratic(current, command.p1, command.p2, u);
            else
                point = current * (1.0 - u) + end * u;
            const double distance = QLineF(activePathLocalToScreen(point), screenPos).length();
            if (distance < bestDistance) {
                bestDistance = distance;
                bestSegment = i;
                bestT = u;
            }
        }
        current = end;
    }
    if (t) *t = bestT;
    return bestSegment;
}

void CanvasView::setPenMode(int mode)
{
    m_penMode = mode == 1 ? 1 : 0;
}

void CanvasView::beginPenPoint(QPointF screenPos)
{
    if (!m_doc || !m_controller)
        return;

    clearSnapBoundsCache();
    screenPos = snapScreenPoint(screenPos, QApplication::keyboardModifiers());

    if (!m_penActive) {
        m_pathEditIndex = -1;
        auto* activeNode = m_doc->activeNode();
        const int hitNode = pathNodeAtScreen(screenPos);
        if (activeNode && activeNode->layer && activeNode->layer->shapeData
            && hitNode >= 0 && activeNode->canEditContent()) {
            const auto existingNodes = pathedit::nodes(activeNode->layer->shapeData->path);
            auto hit = std::find_if(existingNodes.begin(), existingNodes.end(), [hitNode](const pathedit::Node& node) {
                return node.commandIndex == hitNode;
            });
            if (hit != existingNodes.end() && hit->endpoint) {
                m_penData = *activeNode->layer->shapeData;
                if (hit->commandIndex == hit->subpathStart)
                    pathedit::reverse(m_penData.path);
                m_pathEditIndex = m_doc->activeFlatIndex;
                m_controller->beginShapeDataPreview(m_pathEditIndex);
                m_pathPreviewSession = true;
            }
        }

        if (m_pathEditIndex < 0) {
            m_penData = ShapeData();
            m_penData.path.closed = false;
            m_penData.style.fillColor = m_shapeFillColor;
            m_penData.style.fillEnabled = m_shapeFillEnabled;
            m_penData.style.strokeColor = m_shapeStrokeColor;
            m_penData.style.strokeEnabled = m_shapeStrokeEnabled;
            m_penData.style.strokeWidth = m_shapeStrokeWidth;
            m_penData.style.antiAlias = m_shapeAntiAlias;
            m_penData.transform.localToCanvas = QTransform();
            m_penData.metadata.presetId = QStringLiteral("path");
        }
        m_penActive = true;
        m_pathSelectedNodes.clear();
        m_pathSelectedSegment = -1;
    }

    const auto existingNodes = pathedit::nodes(m_penData.path);
    if (existingNodes.size() >= 2
        && QLineF(activePathLocalToScreen(existingNodes.front().anchor), screenPos).length() <= 7.0) {
        closePenPath();
        return;
    }

    const QPointF local = screenToActivePathLocal(screenPos);
    PathCommand command;
    if (m_penData.path.commands.empty()) {
        command.type = PathCommandType::MoveTo;
        command.p1 = local;
    } else if (m_penHasOutgoingHandle && m_penMode == 0) {
        command.type = PathCommandType::CubicTo;
        command.p1 = m_penOutgoingHandle;
        command.p2 = local;
        command.p3 = local;
    } else {
        command.type = PathCommandType::LineTo;
        command.p1 = local;
    }
    m_penData.path.commands.push_back(command);
    m_penData.path.nodeTypes.push_back(PathNodeType::Corner);
    pathedit::normalize(m_penData.path);
    m_penPressLocal = local;
    m_penPreviewLocal = local;
    m_penDraggingPoint = true;
    m_penHasOutgoingHandle = false;
    m_pathSelectedNodes = {static_cast<int>(m_penData.path.commands.size()) - 1};

    if (m_pathPreviewSession)
        m_controller->previewShapeData(m_penData);
    updatePathOverlay();
    updatePathContext();
}

void CanvasView::updatePenPoint(QPointF screenPos)
{
    if (!m_penActive || !m_penDraggingPoint || m_penData.path.commands.empty())
        return;
    const QPointF current = screenToActivePathLocal(screenPos);
    const QPointF handle = current - m_penPressLocal;
    if (m_penMode == 0 && std::hypot(handle.x(), handle.y()) > 1e-6) {
        const int index = static_cast<int>(m_penData.path.commands.size()) - 1;
        if (index > 0) {
            pathedit::setSegmentCurved(m_penData.path, index, true);
            auto& segment = m_penData.path.commands[index];
            if (segment.type == PathCommandType::CubicTo)
                segment.p2 = m_penPressLocal - handle;
        }
        if (index < static_cast<int>(m_penData.path.nodeTypes.size()))
            m_penData.path.nodeTypes[index] = PathNodeType::Smooth;
        m_penOutgoingHandle = m_penPressLocal + handle;
        m_penHasOutgoingHandle = true;
        pathedit::normalize(m_penData.path);
        if (m_pathPreviewSession)
            m_controller->previewShapeData(m_penData);
    }
    updatePathOverlay();
}

void CanvasView::endPenPoint()
{
    m_penDraggingPoint = false;
    if (m_pathPreviewSession)
        m_controller->previewShapeData(m_penData);
    updatePathOverlay();
    updatePathContext();
}

void CanvasView::finishPenPath()
{
    if (!m_penActive)
        return;
    clearSnapFeedback();
    m_penDraggingPoint = false;
    const auto pathNodes = pathedit::nodes(m_penData.path);
    if (pathNodes.size() < 2) {
        cancelPenPath();
        return;
    }
    markPathNonParametric(m_penData);
    const bool previewSession = m_pathPreviewSession;

    // createShapeLayer() selects the new layer and emits activeLayerChanged
    // synchronously. Clear the pen session first so that signal cannot re-enter
    // finishPenPath() and recursively create layers until the UI hangs.
    m_penActive = false;
    m_pathPreviewSession = false;
    m_pathEditIndex = -1;
    m_penHasOutgoingHandle = false;
    m_pathSelectedNodes.clear();

    if (previewSession) {
        m_controller->previewShapeData(m_penData);
        m_controller->endShapeDataPreview(true);
    } else if (m_controller) {
        m_controller->createShapeLayer(m_penData);
    }
    updatePathOverlay();
    updatePathContext();
    update();
}

void CanvasView::closePenPath()
{
    if (!m_penActive)
        return;
    const auto pathNodes = pathedit::nodes(m_penData.path);
    if (pathNodes.size() < 2)
        return;
    // ClosePath owns the final segment. Keeping it implicit avoids adding a
    // duplicate anchor at the first node, which would make node selection
    // ambiguous after reopening the file.
    m_penData.path.commands.push_back(PathCommand{PathCommandType::ClosePath, {}, {}, {}});
    m_penData.path.nodeTypes.push_back(PathNodeType::Corner);
    pathedit::normalize(m_penData.path);
    finishPenPath();
}

void CanvasView::cancelPenPath()
{
    if (m_pathPreviewSession && m_controller)
        m_controller->endShapeDataPreview(false);
    m_penActive = false;
    m_penDraggingPoint = false;
    m_pathPreviewSession = false;
    m_pathEditIndex = -1;
    m_penHasOutgoingHandle = false;
    m_pathSelectedNodes.clear();
    if (m_pathOverlay)
        m_pathOverlay->finish();
    updatePathOverlay();
    updatePathContext();
    update();
}

void CanvasView::removeLastPenPoint()
{
    if (!m_penActive || m_penData.path.commands.empty())
        return;
    while (!m_penData.path.commands.empty()
           && m_penData.path.commands.back().type == PathCommandType::ClosePath) {
        m_penData.path.commands.pop_back();
        if (!m_penData.path.nodeTypes.empty()) m_penData.path.nodeTypes.pop_back();
    }
    if (!m_penData.path.commands.empty()) {
        m_penData.path.commands.pop_back();
        if (!m_penData.path.nodeTypes.empty()) m_penData.path.nodeTypes.pop_back();
    }
    if (m_penData.path.commands.empty()) {
        cancelPenPath();
        return;
    }
    m_penHasOutgoingHandle = false;
    pathedit::normalize(m_penData.path);
    if (m_pathPreviewSession)
        m_controller->previewShapeData(m_penData);
    updatePathOverlay();
    updatePathContext();
}

void CanvasView::beginNodeInteraction(QPointF screenPos,
                                      Qt::KeyboardModifiers modifiers)
{
    if (!m_doc || !m_controller)
        return;
    // Hit testing still uses the RAW cursor: snapping decides where a node
    // lands, never what the click grabs.
    clearSnapBoundsCache();
    auto* node = m_doc->activeNode();
    if (!node || !node->layer || !node->layer->shapeData) {
        const int hitLayer = pickLayerAtScreenPos(screenPos, true);
        auto* hitNode = hitLayer >= 0 ? m_doc->nodeAt(hitLayer) : nullptr;
        if (hitNode && hitNode->layer && hitNode->layer->shapeData) {
            m_controller->setActiveNode(hitLayer);
            node = hitNode;
        }
    }
    if (!node || !node->layer || !node->layer->shapeData || !node->canEditContent()) {
        updatePathContext();
        return;
    }

    int handleSide = -1;
    const int handleNode = pathHandleAtScreen(screenPos, &handleSide);
    if (handleNode >= 0) {
        m_pathGestureBefore = *node->layer->shapeData;
        m_pathGestureLocalToCanvas = activePathLocalToCanvas();
        m_pathDragNode = handleNode;
        m_pathDragHandleSide = handleSide;
        m_pathHandleDragging = true;
        m_pathGestureChanged = false;
        m_controller->beginShapeDataPreview(m_doc->activeFlatIndex);
        return;
    }

    const int hitNode = pathNodeAtScreen(screenPos);
    if (hitNode >= 0) {
        auto selected = std::find(m_pathSelectedNodes.begin(), m_pathSelectedNodes.end(), hitNode);
        if (modifiers & Qt::ShiftModifier) {
            if (selected == m_pathSelectedNodes.end())
                m_pathSelectedNodes.push_back(hitNode);
            else
                m_pathSelectedNodes.erase(selected);
        } else if (selected == m_pathSelectedNodes.end()) {
            m_pathSelectedNodes = {hitNode};
        }
        m_pathSelectedSegment = -1;
        if (!m_pathSelectedNodes.empty()) {
            m_pathGestureBefore = *node->layer->shapeData;
            m_pathGestureLocalToCanvas = activePathLocalToCanvas();
            bool invertible = false;
            const QTransform inverse = m_pathGestureLocalToCanvas.inverted(&invertible);
            m_pathDragStartLocal = invertible
                ? inverse.map(screenToCanvasNdc(screenPos)) : QPointF();
            m_pathDragNode = hitNode;
            m_pathNodeDragging = true;
            m_pathGestureChanged = false;
            m_controller->beginShapeDataPreview(m_doc->activeFlatIndex);
        }
        updatePathOverlay();
        updatePathContext();
        return;
    }

    double segmentT = 0.5;
    const int segment = pathSegmentAtScreen(screenPos, &segmentT);
    if (segment < 0) {
        m_pathSelectedSegment = -1;
        m_boxSelecting = true;
        m_boxSelectStart = screenToCanvasNdc(screenPos);
        m_boxSelectCurrent = m_boxSelectStart;
        update();
        return;
    }

    m_pathSelectedSegment = segment;
    if (!(modifiers & Qt::ShiftModifier))
        m_pathSelectedNodes.clear();
    updatePathOverlay();
    updatePathContext();
}

void CanvasView::updateNodeInteraction(QPointF screenPos)
{
    if ((!m_pathNodeDragging && !m_pathHandleDragging) || !m_controller || !m_doc)
        return;
    bool invertible = false;
    const QTransform inverse = m_pathGestureLocalToCanvas.inverted(&invertible);
    if (!invertible)
        return;
    const QPointF local = inverse.map(screenToCanvasNdc(screenPos));
    ShapeData data = m_pathGestureBefore;
    bool changed = false;
    if (m_pathNodeDragging) {
        QPointF delta = local - m_pathDragStartLocal;
        // Snap the DRAGGED ANCHOR, not the cursor: the grab offset would
        // otherwise sit between the node and the reference it lands on, so the
        // node would stop short of every target by however far off-centre the
        // click was.
        delta += pathNodeSnapCorrection(data.path, m_pathDragNode, delta);
        changed = pathedit::moveNodes(data.path, m_pathSelectedNodes, delta);
    } else {
        clearSnapFeedback();
        changed = pathedit::setHandle(data.path, m_pathDragNode,
            m_pathDragHandleSide == 0 ? pathedit::HandleSide::Incoming
                                      : pathedit::HandleSide::Outgoing,
            local);
    }
    if (!changed)
        return;
    markPathNonParametric(data);
    m_controller->previewShapeData(data);
    m_pathGestureChanged = true;
    updatePathOverlay();
    update();
}

void CanvasView::endNodeInteraction()
{
    if (!m_pathNodeDragging && !m_pathHandleDragging)
        return;
    clearSnapFeedback();
    m_pathNodeDragging = false;
    m_pathHandleDragging = false;
    m_pathDragNode = -1;
    m_pathDragHandleSide = -1;
    if (m_controller)
        m_controller->endShapeDataPreview(m_pathGestureChanged);
    m_pathGestureChanged = false;
    updatePathOverlay();
    updatePathContext();
    update();
}

void CanvasView::cancelNodeInteraction()
{
    if (m_controller && (m_pathNodeDragging || m_pathHandleDragging))
        m_controller->endShapeDataPreview(false);
    clearSnapFeedback();
    m_pathNodeDragging = false;
    m_pathHandleDragging = false;
    m_pathDragNode = -1;
    m_pathDragHandleSide = -1;
    m_pathGestureChanged = false;
    updatePathOverlay();
    updatePathContext();
    update();
}

bool CanvasView::commitPathMutation(const std::function<bool(VectorPath&)>& mutate)
{
    if (!m_doc || !m_controller)
        return false;
    const int index = m_doc->activeFlatIndex;
    auto* node = m_doc->nodeAt(index);
    if (!node || !node->layer || !node->layer->shapeData)
        return false;
    ShapeData data = *node->layer->shapeData;
    if (!mutate(data.path))
        return false;
    markPathNonParametric(data);
    m_controller->modifyShapeLayer(index, data);
    updatePathOverlay();
    updatePathContext();
    update();
    return true;
}

void CanvasView::insertPathNode()
{
    const int segment = m_pathSelectedSegment;
    if (segment < 0)
        return;
    if (commitPathMutation([segment](VectorPath& path) {
            return pathedit::insertNode(path, segment, 0.5);
        })) {
        m_pathSelectedNodes.clear();
        m_pathSelectedSegment = -1;
        updatePathOverlay();
    }
}

void CanvasView::removeSelectedPathNodes()
{
    const auto selected = m_pathSelectedNodes;
    if (selected.empty())
        return;
    if (commitPathMutation([selected](VectorPath& path) {
            return pathedit::removeNodes(path, selected);
        })) {
        m_pathSelectedNodes.clear();
        m_pathSelectedSegment = -1;
        updatePathOverlay();
    }
}

void CanvasView::setSelectedPathNodeType(int type)
{
    const auto selected = m_pathSelectedNodes;
    if (selected.empty() || type < 0 || type > 3)
        return;
    commitPathMutation([selected, type](VectorPath& path) {
        return pathedit::setNodeType(path, selected,
                                     static_cast<PathNodeType>(type));
    });
}

void CanvasView::convertSelectedPathSegment(bool curved)
{
    const int segment = m_pathSelectedSegment;
    if (segment < 0)
        return;
    commitPathMutation([segment, curved](VectorPath& path) {
        return pathedit::setSegmentCurved(path, segment, curved);
    });
}

void CanvasView::toggleSelectedPathClosed()
{
    commitPathMutation([](VectorPath& path) {
        return pathedit::toggleClosed(path);
    });
}

void CanvasView::splitSelectedPath()
{
    if (m_pathSelectedNodes.size() != 1)
        return;
    const int node = m_pathSelectedNodes.front();
    if (commitPathMutation([node](VectorPath& path) {
            return pathedit::splitAtNode(path, node);
        })) {
        m_pathSelectedNodes.clear();
        updatePathOverlay();
    }
}

void CanvasView::joinSelectedPathNodes()
{
    if (m_pathSelectedNodes.size() != 2)
        return;
    const int first = m_pathSelectedNodes[0];
    const int second = m_pathSelectedNodes[1];
    if (commitPathMutation([first, second](VectorPath& path) {
            return pathedit::joinEndpoints(path, first, second);
        })) {
        m_pathSelectedNodes.clear();
        updatePathOverlay();
    }
}

void CanvasView::reverseSelectedPath()
{
    if (commitPathMutation([](VectorPath& path) {
            return pathedit::reverse(path);
        })) {
        m_pathSelectedNodes.clear();
        m_pathSelectedSegment = -1;
        updatePathOverlay();
    }
}

void CanvasView::updatePathContext()
{
    const ShapeData* data = activeEditableShape();
    const bool hasPath = data && pathedit::nodes(data->path).size() >= 2;
    bool canJoin = false;
    if (hasPath && m_pathSelectedNodes.size() == 2) {
        int endpoints = 0;
        for (const auto& node : pathedit::nodes(data->path)) {
            if (node.endpoint
                && std::find(m_pathSelectedNodes.begin(), m_pathSelectedNodes.end(),
                             node.commandIndex) != m_pathSelectedNodes.end())
                ++endpoints;
        }
        if (endpoints == 2) {
            VectorPath probe = data->path;
            canJoin = pathedit::joinEndpoints(probe, m_pathSelectedNodes[0],
                                              m_pathSelectedNodes[1]);
        }
    }
    emit pathContextChanged(hasPath, !m_pathSelectedNodes.empty(),
                            m_pathSelectedSegment >= 0, canJoin,
                            m_penActive, m_penActive && hasPath);
}

// ── Measure tool ────────────────────────────────────────────────────────────
//
// The ephemeral half of a measuring toolkit: a probe the user drags across the
// canvas that reports its own length and, more usefully, every place it CROSSES
// geometry and how far apart those crossings are (transform/MeasureProbe.hpp).
// Nothing is created, nothing is edited, and no undo entry exists — which is
// what lets it run over a locked layer or a selection that must not be
// disturbed.
//
// The work is split across two clocks on purpose. recomputeMeasurement() walks
// the document's geometry and is called only when an endpoint or an option
// changes; updateMeasureOverlay() merely projects that answer to screen px and
// runs every frame, so a zoom or a pan moves the probe without re-solving a
// single intersection.

namespace {

// How far (screen px) the cursor may sit from an endpoint and still grab it.
constexpr double kMeasureKnotGrabPx = 9.0;
// Ctrl constrains the probe to these increments. Measuring something that
// ought to be axis-aligned is the common case, and a probe a fraction of a
// degree off reads a length that is subtly wrong rather than obviously wrong.
constexpr double kMeasureAngleStepDeg = 15.0;
// How far a label sits off the probe, so text never lies on the line it
// annotates.
constexpr double kMeasureLabelOffsetPx = 11.0;

// Holds `point` at its distance from `anchor` but rotates it onto the nearest
// multiple of `stepDeg`. Document space; the step set is symmetric, so the
// downward Y axis does not change the answer.
QPointF constrainToAngleStep(const QPointF& anchor, const QPointF& point, double stepDeg)
{
    const double dx = point.x() - anchor.x();
    const double dy = point.y() - anchor.y();
    const double length = std::hypot(dx, dy);
    if (length < 1e-9)
        return point;
    const double step = stepDeg * M_PI / 180.0;
    const double snapped = std::round(std::atan2(dy, dx) / step) * step;
    return anchor + QPointF(std::cos(snapped) * length, std::sin(snapped) * length);
}

} // namespace

void CanvasView::setMeasureOptions(const measure::Options& options)
{
    m_measureOptions = options;
    // A re-measure, not just a re-label: minSpanLength decides which gaps earn
    // a label, and the unit decides what that threshold even means.
    recomputeMeasurement();
    updateMeasureOverlay();
}

void CanvasView::clearMeasurement()
{
    m_measureStartDoc.reset();
    m_measureEndDoc.reset();
    m_measureResult = measure::Result{};
    m_measureHover = measure::HoverInfo{};
    m_measureDragging = false;
    m_measureDragKnot = -1;
    if (m_measureOverlay)
        m_measureOverlay->clear();
    clearSnapFeedback();
}

int CanvasView::measureKnotAtScreen(QPointF screenPos) const
{
    if (!m_measureStartDoc || !m_measureEndDoc || m_measureDragging)
        return -1;
    const double toStart = QLineF(screenPos, documentToScreen(*m_measureStartDoc)).length();
    const double toEnd = QLineF(screenPos, documentToScreen(*m_measureEndDoc)).length();
    if (toStart > kMeasureKnotGrabPx && toEnd > kMeasureKnotGrabPx)
        return -1;
    return toStart <= toEnd ? 0 : 1;
}

void CanvasView::beginMeasureProbe(QPointF screenPos, Qt::KeyboardModifiers modifiers)
{
    if (!m_doc)
        return;

    // A fresh gesture gets a fresh index: the document may have changed since
    // the last one, and a crossing drawn over geometry that has since moved is
    // worse than no crossing at all.
    clearSnapBoundsCache();

    // Grabbing an end of a finished measurement ADJUSTS it, leaving the other
    // end where it was. That is the whole reason the probe outlives the drag
    // that created it: a reading can be corrected without re-aiming both ends.
    const int knot = measureKnotAtScreen(screenPos);
    if (knot >= 0) {
        m_measureDragKnot = knot;
        m_measureDragging = true;
        updateMeasureProbe(screenPos, modifiers);
        return;
    }

    const QPointF startDoc = snapDocumentPoint(screenToDocument(screenPos), modifiers);
    m_measureStartDoc = startDoc;
    m_measureEndDoc = startDoc;
    m_measureDragKnot = 1;
    m_measureDragging = true;
    m_measureHover = measure::HoverInfo{};
    recomputeMeasurement();
    updateMeasureOverlay();
}

void CanvasView::updateMeasureProbe(QPointF screenPos, Qt::KeyboardModifiers modifiers)
{
    if (!m_doc || !m_measureStartDoc || !m_measureEndDoc)
        return;

    const QPointF anchor = m_measureDragKnot == 0 ? *m_measureEndDoc : *m_measureStartDoc;
    const QPointF raw = screenToDocument(screenPos);
    QPointF moved;
    if (modifiers & Qt::ControlModifier) {
        // Angle constraint REPLACES object snapping rather than running after
        // it: snapping to a node and then rotating off it would honour
        // neither, and the user asking for 45° has said which one they meant.
        moved = constrainToAngleStep(anchor, raw, kMeasureAngleStepDeg);
        clearSnapFeedback();
    } else {
        moved = snapDocumentPoint(raw, modifiers);
    }

    if (m_measureDragKnot == 0)
        m_measureStartDoc = moved;
    else
        m_measureEndDoc = moved;

    recomputeMeasurement();
    updateMeasureOverlay();
}

void CanvasView::endMeasureProbe()
{
    m_measureDragging = false;
    m_measureDragKnot = -1;
    clearSnapFeedback();

    // A click that never dragged is a cancel, not a zero-length measurement:
    // two knots stacked on one spot with no reading between them is just
    // litter the user then has to clear.
    if (!m_measureResult.valid)
        clearMeasurement();
    else
        updateMeasureOverlay();
}

void CanvasView::recomputeMeasurement()
{
    if (!m_doc || !m_measureStartDoc || !m_measureEndDoc) {
        m_measureResult = measure::Result{};
        return;
    }
    // Built unconditionally, NOT through the snap path: object snapping is a
    // user preference, while the geometry the probe crosses is the question
    // being asked. Turning snapping off must not blind the tool.
    ensureMeasureTargets();
    m_measureResult = measure::probe(m_snapTargets.get(),
                                     *m_measureStartDoc, *m_measureEndDoc,
                                     m_doc->resolutionDpi, m_measureOptions);
}

void CanvasView::ensureMeasureTargets()
{
    if (!m_doc)
        return;
    // Everywhere else the object index is a per-GESTURE cache: every begin*
    // builds it and every button release drops it. Measuring is the one
    // consumer that reads it while merely HOVERING — for as long as the user
    // leaves the cursor on the canvas, with no press to retire it — so it is
    // also the one consumer that has to notice the document changing
    // underneath it. An undo, or an edit from a panel, would otherwise leave
    // crossings drawn over geometry that has since moved.
    //
    // Rebuilding on a generation change also guarantees the probe never reads
    // an index another tool built WITH exclusions, which would silently make
    // the selected object the one thing the tool cannot measure.
    if (m_snapTargets && m_measureTargetsGeneration != m_doc->compositionGeneration)
        clearSnapBoundsCache();
    m_measureTargetsGeneration = m_doc->compositionGeneration;
    ensureSnapTargets();
}

void CanvasView::updateMeasureHover(QPointF screenPos)
{
    if (!m_doc)
        return;
    m_measureHoverScreen = screenPos;

    // An endpoint under the cursor takes priority over the read-out: the
    // cursor has to say "this is grabbable" before the user tries it.
    const int knot = measureKnotAtScreen(screenPos);
    setViewportCursor(knot >= 0 ? QCursor(Qt::SizeAllCursor)
                                : m_cursors[static_cast<int>(Tool::Measure)]);

    ensureMeasureTargets();
    m_measureHover = measure::hover(m_snapTargets.get(), screenToDocument(screenPos),
                                    m_doc->resolutionDpi, m_measureOptions);
    updateMeasureOverlay();
}

void CanvasView::updateMeasureOverlay()
{
    if (!m_measureOverlay)
        return;
    if (m_currentTool != Tool::Measure) {
        m_measureOverlay->clear();
        return;
    }

    MeasureDrawData data;

    if (m_measureResult.valid) {
        data.hasProbe = true;
        data.start = documentToScreen(m_measureResult.start);
        data.end = documentToScreen(m_measureResult.end);
        data.showKnots = !m_measureDragging;

        const QLineF probe(data.start, data.end);
        const double probeLength = probe.length();
        // The label normal is derived in SCREEN space. The document's own
        // normal would be squeezed by the canvas's anisotropic NDC mapping
        // (§A.3.2), which drifts text onto the line it labels at some zooms.
        const QPointF normal = probeLength > 1e-6
            ? QPointF(-probe.dy() / probeLength, probe.dx() / probeLength)
            : QPointF(0.0, -1.0);
        // Counter-clockwise AS SEEN, which is what MeasureOverlay rotates by;
        // screen Y grows downward, hence the negated dy.
        const double labelAngle = std::atan2(-probe.dy(), probe.dx()) * 180.0 / M_PI;

        for (const measure::Crossing& crossing : m_measureResult.crossings)
            data.crossings.push_back(documentToScreen(crossing.point));

        // Per-gap readings on one side of the probe…
        for (const measure::Span& span : m_measureResult.spans) {
            if (!span.labelled)
                continue;
            const QPointF middle = (documentToScreen(span.a) + documentToScreen(span.b)) / 2.0;
            data.labels.push_back({measure::format(span.length, m_measureOptions),
                                   middle + normal * kMeasureLabelOffsetPx,
                                   labelAngle, false});
        }

        // …and the totals on the other, so the two families never collide.
        // The angle rides along with the total rather than getting its own
        // label by the arc: one placement to get right, and no second copy of
        // the arc's "is the probe long enough to annotate" threshold, which
        // lives in the overlay.
        QString total = measure::format(m_measureResult.length, m_measureOptions);
        if (m_measureOptions.showAngle)
            total += QStringLiteral("  ")
                     + measure::formatAngle(m_measureResult.angleDeg, m_measureOptions);
        data.labels.push_back({total, probe.center() - normal * kMeasureLabelOffsetPx,
                               labelAngle, true});

        if (m_measureResult.hasBetween) {
            const QPointF first = documentToScreen(m_measureResult.crossings.front().point);
            const QPointF last = documentToScreen(m_measureResult.crossings.back().point);
            data.labels.push_back({tr("↔ %1").arg(measure::format(m_measureResult.between,
                                                                  m_measureOptions)),
                                   (first + last) / 2.0
                                       - normal * (kMeasureLabelOffsetPx + 16.0),
                                   labelAngle, true});
        }

        if (m_measureOptions.showDeltas) {
            data.hasDeltas = true;
            // The right-angle corner is a DOCUMENT-space construction (the
            // probe's end over the probe's start), so it survives a rotated
            // or anisotropic view the way a screen-space corner would not.
            data.deltaCorner = documentToScreen(QPointF(m_measureResult.end.x(),
                                                        m_measureResult.start.y()));
            data.labels.push_back({measure::format(m_measureResult.dx, m_measureOptions),
                                   (data.start + data.deltaCorner) / 2.0
                                       + QPointF(0.0, kMeasureLabelOffsetPx),
                                   0.0, false});
            data.labels.push_back({measure::format(m_measureResult.dy, m_measureOptions),
                                   (data.deltaCorner + data.end) / 2.0
                                       + QPointF(kMeasureLabelOffsetPx, 0.0),
                                   0.0, false});
        }

        data.hasAngle = m_measureOptions.showAngle;
        data.angleDeg = m_measureResult.angleDeg;
    }

    // Suppressed mid-drag: while the probe is being aimed, its own labels are
    // the answer, and a read-out about whatever happens to be under the
    // cursor would be chasing the pointer across them.
    if (m_measureHover.valid && !m_measureDragging) {
        QStringList lines;
        lines << (m_measureHover.name.isEmpty() ? tr("Object") : m_measureHover.name);
        lines << tr("W %1   H %2")
                     .arg(measure::format(m_measureHover.width, m_measureOptions),
                          measure::format(m_measureHover.height, m_measureOptions));
        lines << tr("X %1   Y %2")
                     .arg(measure::format(m_measureHover.x, m_measureOptions),
                          measure::format(m_measureHover.y, m_measureOptions));
        if (m_measureHover.hasPathLength)
            lines << tr("Outline %1")
                         .arg(measure::format(m_measureHover.pathLength, m_measureOptions));
        data.infoLines = lines;
        data.infoAnchor = m_measureHoverScreen;
    }

    m_measureOverlay->setData(data);
}

// ── Go To Position tool ─────────────────────────────────────────────────────
//
// Go To Position (as is common in industry-standard laser software): click the workspace and the head travels to the
// matching spot on the bed, at the Machine panel's jog speed. The canvas IS
// the work space (document (0, 0) is
// where the bed rectangle starts -- see MainWindow::syncCanvasWorkArea), so
// the whole mapping is screenToDocument() followed by units::pxToUm(), and
// the device's own orientation (origin corner, inverted or swapped axes) is
// applied once, far below, by the same MachineView a compiled job goes
// through.
//
// Nothing here touches the Document, and nothing here decides whether the
// machine may be driven: a click leaves as goToPositionRequested() and the
// composition root answers it. The two strings this tool shows come back from
// there via setGoToPositionStatus(), so the renderer labels the gate it does
// not own -- see the header.

std::optional<geometry::PointUm> CanvasView::goToPositionTargetAt(QPointF screenPos)
{
    if (!m_doc || m_doc->resolutionDpi <= 0.0)
        return std::nullopt;
    const QPointF docPos = screenToDocument(screenPos);
    return geometry::PointUm{units::pxToUm(docPos.x(), m_doc->resolutionDpi),
                             units::pxToUm(docPos.y(), m_doc->resolutionDpi)};
}

void CanvasView::setGoToPositionStatus(const QString& blockedReason, const QString& caution)
{
    if (m_goToBlockedReason == blockedReason && m_goToCaution == caution)
        return;
    m_goToBlockedReason = blockedReason;
    m_goToCaution = caution;
    if (m_currentTool == Tool::GoToPosition)
        updateGoToPositionOverlay();
}

void CanvasView::noteGoToPositionSent(geometry::PointUm workUm)
{
    m_goToSentWork = workUm;
    if (m_currentTool == Tool::GoToPosition)
        updateGoToPositionOverlay();
}

void CanvasView::clearGoToPositionTarget()
{
    m_goToSentWork.reset();
    // Esc, with the tool still selected: only the history goes. The reticle
    // belongs to the cursor, which is still over the canvas aiming at
    // something -- setTool() assigns m_currentTool before it calls this, so
    // the other case really is "the tool was left".
    if (m_currentTool == Tool::GoToPosition) {
        updateGoToPositionOverlay();
        return;
    }
    m_goToAimScreen.reset();
    if (m_goToOverlay)
        m_goToOverlay->clear();
}

void CanvasView::updateGoToPositionOverlay()
{
    if (!m_goToOverlay)
        return;
    if (!m_doc || m_doc->resolutionDpi <= 0.0) {
        m_goToOverlay->clear();
        return;
    }

    const auto workToScreen = [this](geometry::PointUm work) {
        return documentToScreen(QPointF(units::umToPx(work.x, m_doc->resolutionDpi),
                                        units::umToPx(work.y, m_doc->resolutionDpi)));
    };

    GoToPositionDrawData data;
    if (m_goToSentWork) {
        data.hasSent = true;
        data.sent = workToScreen(*m_goToSentWork);
    }

    std::optional<geometry::PointUm> target;
    if (m_goToAimScreen)
        target = goToPositionTargetAt(*m_goToAimScreen);
    if (target) {
        data.hasAim = true;
        data.aim = *m_goToAimScreen;
        // The one thing this tool judges for itself, because it already holds
        // the answer: the usable area pushed into setWorkArea() is the same
        // rect MainWindow re-tests the click against (and the same one
        // JobValidator keeps a job inside), so the label and the refusal read
        // one fact rather than two.
        const bool offBed = m_workArea.visible && !m_workArea.usableUm.isEmpty()
            && !m_workArea.usableUm.contains(*target);
        data.blocked = offBed || !m_goToBlockedReason.isEmpty();
        data.infoLines << tr("X %1 mm   Y %2 mm")
                              .arg(units::umToMm(target->x), 0, 'f', 2)
                              .arg(units::umToMm(target->y), 0, 'f', 2);
        // The machine's state first when both apply: being disconnected is
        // why the click does nothing, and the point being off the bed is only
        // the next problem after that.
        if (!m_goToBlockedReason.isEmpty())
            data.infoLines << m_goToBlockedReason;
        else if (offBed)
            data.infoLines << tr("Outside the machine's work area");
        else if (!m_goToCaution.isEmpty())
            data.infoLines << m_goToCaution;
    }

    m_goToOverlay->setData(data);
}
