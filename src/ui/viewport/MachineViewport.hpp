#pragma once

#include "cam/Toolpath.hpp"
#include "geometry/PointUm.hpp"
#include "machine/profile/MachineProfile.hpp"
#include "machine/simulation/SimulationTimeline.hpp"
#include "ui/viewport/MachineViewportTheme.hpp"

#include <QBrush>
#include <QImage>
#include <QPen>
#include <QPixmap>
#include <QPolygonF>
#include <QVector>
#include <QWidget>
#include <memory>
#include <unordered_map>

class AppCheckBox;
class AppComboBox;

// THE ONE PICTURE OF A MACHINE WORKING.
//
// The bed, the work area, the material, the job's trajectory, what the beam has
// burned so far and where the head is. Shared by the Preview, the virtual
// machine's window and the live monitor, because the drawing does not depend on
// where the numbers came from -- only the feeder does.
//
// Two feeders, deliberately different in kind:
//
//   setTimeline()/seek()  a pre-calculated run, where the whole burn is known
//                         up front, so "what has happened by now" is a prefix
//                         of it and seeking backwards is free.
//   setHeadPosition()     telemetry arriving as it happens, where the burn can
//                         only accumulate.
//
// Drawing cost does not scale with the job. The bed, the planned path and the
// images are painted once into a backdrop pixmap, and the burn grows into a
// second one a few segments at a time -- so a frame costs two blits and
// whatever happened since the last frame, not a walk over a job that can be
// millions of segments long. A frame that re-mapped the whole trajectory was
// what made playing a raster preview slower the further it got.
class MachineViewport : public QWidget {
    Q_OBJECT

public:
    explicit MachineViewport(QWidget* parent = nullptr);

    void setMachine(const MachineProfile& profile);
    void setPlannedPath(const cam::Toolpath& toolpath);
    // The stock being cut, in work-space micrometres. A null rect draws none.
    void setMaterial(const QRectF& materialUm);

    void setTimeline(std::shared_ptr<const sim::SimulationTimeline> timeline);
    void seek(double seconds);

    void setHeadPosition(geometry::PointUm workPosition);
    // Whether the beam is commanded on. Only what is burned is recorded.
    void setLaserOn(bool on);
    void clearTrail();
    // Back to a bare bed: no trajectory, no timeline, no burn, no head. What a
    // finished run has to leave behind so the next one does not inherit it.
    void clearJob();

    void setViewTheme(viewporttheme::Id id);
    // The job drawn at planned strength, ahead of the beam: the trajectory and
    // the images it will engrave. Off leaves only what has actually burned.
    void setOverlayVisible(bool visible);

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    // Work-space micrometres to widget pixels, bed fitted and centred.
    QTransform workToWidget() const;
    // The header strip's height, and where the work area starts below it.
    int barHeight() const;
    int topInset() const;
    const viewporttheme::Palette& theme() const;
    // The ink is built against a palette, so a theme change has to rebuild it.
    void recolourRasters();
    void pruneRasterInkCache();
    QPen burnPen(double power) const;
    const QPixmap& bedTexture(const QRectF& bedPx) const;
    void closeOpenBurn();
    void rebuildTimelineRuns();
    void invalidateBackdrop();
    void invalidateBurn();
    void paintBackdrop();
    void paintBurnUpTo(std::size_t reached);
    void paintRasters(QPainter& painter, const QTransform& transform);

    // One contiguous stretch of beam-on motion out of a timeline. Its points
    // map onto segments [startSegment, endSegment] one for one, which is what
    // makes drawing the burn up to an instant a prefix rather than a walk from
    // zero: point i belongs to segment startSegment + i - 1.
    struct BurnRun {
        QPolygonF points;
        // The commanded power of each segment, 0..1: powers[i] is what the
        // beam was at going from points[i] to points[i + 1]. Kept because a
        // contour scored at 15% and one cut at 100% are the same geometry.
        QVector<double> powers;
        std::size_t startSegment = 0;
        std::size_t endSegment = 0;
    };

    // A raster operation's own picture, which is the only honest way to preview
    // one: the scan lines a raster is made of are a quarter of a millimetre
    // apart and modulated per pixel, so drawn as polylines they are a solid
    // block -- indistinguishable from a Fill, which is exactly what the preview
    // used to show. `ink` is the DITHERED result the machine will burn, so what
    // is on screen is the image as processed, not the source bitmap.
    struct RasterLayer {
        QImage intensity;      // raster pixel grid, burn intensity as grey
        QImage ink;            // the same grid, inked in the viewport's theme
        QRectF rectUm;         // the image's extent in work space
        geometry::PointUm originUm;
        double stepXUm = 0.0;
        double stepYUm = 0.0;
        int columns = 0;
        int rows = 0;
        double overscanUm = 0.0;
        bool alongRows = true; // the scan runs across columns, advancing by row
        double power = 0.0;    // the operation's power, 0..1
        // Whether the byte per pixel is a per-sample power or a dither dot.
        // The two burn differently -- see recolourRasters().
        bool modulated = false;
        // The LIT pixel extent. A scan never leaves it -- blank margins are
        // skipped entirely -- and the cut that follows an engraving sits on the
        // image's border, a whole scan line outside it. That gap is what tells
        // the two apart; see rebuildTimelineRuns(). Max < min: nothing lit.
        int minLitColumn = 0;
        int maxLitColumn = -1;
        int minLitRow = 0;
        int maxLitRow = -1;
        // WHEN this image is engraved, as a stretch of the timeline being
        // played: the segments the scan occupies, and their instants. All zero
        // until a timeline arrives. A stretch rather than the image's box,
        // because something else may cross the same area at another time --
        // see rebuildTimelineRuns(). firstSegment reaches back over the
        // beam-on rapid that walks the head in; startSeconds does not, so the
        // reveal still begins with the first scanned pixel.
        std::size_t firstSegment = 0;
        std::size_t lastSegment = 0;
        double startSeconds = 0.0;
        double endSeconds = 0.0;
        // The cached widget-resolution rendering, rebuilt with the backdrop.
        QPixmap scaled;
    };

    // THE EXPENSIVE HALF OF A RasterLayer, KEYED ON THE BUFFER IT CAME FROM.
    //
    // Building `intensity` walks every pixel of the dithered raster -- a
    // photo at 254 dpi is millions of them -- and setPlannedPath() is called
    // again on every re-validation and on every jog while Start From is
    // Current Position. In all of those the shared_ptr is the SAME buffer,
    // merely placed somewhere else: `originUm` moved, the pixels did not. So
    // the downscale and the lit extent are cached and the repeat is O(1).
    //
    // Expiry is the weak_ptr's: the entry survives exactly as long as the
    // plan that owns the pixels. The raw pointer is only a lookup key and is
    // never dereferenced -- a freed raster whose address a new one reuses
    // fails the lock() == source test below and is recomputed.
    struct CachedRasterInk {
        std::weak_ptr<const cam::DitheredRaster> source;
        QImage intensity;
        int minLitColumn = 0;
        int maxLitColumn = -1;
        int minLitRow = 0;
        int maxLitRow = -1;
    };

    MachineProfile m_profile;
    QRectF m_material;

    viewporttheme::Id m_theme = viewporttheme::Id::Light;
    bool m_overlay = true;
    AppComboBox* m_themeBox = nullptr;
    AppCheckBox* m_overlayBox = nullptr;
    mutable QPixmap m_texture;

    QVector<QPolygonF> m_cuts;
    QVector<QPolygonF> m_travels;
    std::vector<RasterLayer> m_rasters;
    // Pruned of expired entries at the top of every setPlannedPath(), so it
    // holds at most the rasters of the plans still alive.
    std::unordered_map<const cam::DitheredRaster*, CachedRasterInk> m_rasterInk;

    std::shared_ptr<const sim::SimulationTimeline> m_timeline;
    std::vector<BurnRun> m_runs;
    double m_seconds = 0.0;
    std::size_t m_reached = 0;
    // The stretch the head is in the middle of. The burn layer only ever holds
    // whole segments, and a merged cruise can be a hundred millimetres long, so
    // without this the burn visibly lags behind the head it is coming out of.
    QPointF m_edgeFrom;
    double m_edgePower = 0.0;
    bool m_edgeVisible = false;

    // One polyline per time the beam was on; a rapid between two cuts is a
    // gap, not a line, so the burn drawn is the burn the job produces.
    QVector<QPolygonF> m_burns;
    QPolygonF m_openBurn;
    int m_burnPoints = 0;
    bool m_laserOn = false;
    geometry::PointUm m_head;
    bool m_hasHead = false;

    // The bed, the work area, the material, the planned trajectory and the
    // raster images at planned strength: everything that only changes when the
    // job or the window does.
    QPixmap m_backdrop;
    bool m_backdropDirty = true;
    // What the beam has burned, in widget pixels, drawn once per segment and
    // never again. m_burnDrawnTo is how far into the timeline it has been
    // taken; a seek backwards is the only thing that throws it away.
    QPixmap m_burnLayer;
    std::size_t m_burnDrawnTo = 0;
    bool m_burnDirty = true;
    // The same prefix bookkeeping for the live feeder, where the burn grows a
    // point at a time into the run that is still open.
    std::size_t m_liveOpenDrawn = 0;
};
