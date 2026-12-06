#include "MachineViewport.hpp"

#include "cam/raster/DitheredRaster.hpp" // RasterSeg only forward-declares it
#include "machine/profile/MachineHardware.hpp"
#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"
#include "ui/AppCheckBox.hpp"
#include "ui/AppComboBox.hpp"

#include <QHBoxLayout>
#include <QLineF>
#include <QPainter>
#include <QSettings>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <algorithm>
#include <array>
#include <cmath>

namespace {

constexpr int kMarginPx = 16;
// The header strip holding the view's controls: padding around them, and the
// gap between the two. It is a row of its own ABOVE the work area, in the
// application's colours -- the bed must not have widgets sitting on it.
constexpr int kBarPaddingPx = 6;
constexpr int kBarSpacingPx = 8;
constexpr int kMaxBurnPoints = 200000;
// How faint the trajectory and the images are before the beam has reached
// them: present enough to see where the job goes, quiet enough that the burn
// growing over them is what the eye follows.
constexpr double kPlannedOpacity = 0.35;
// The longest side a raster's on-screen copy is kept at. Above this the extra
// pixels cannot be drawn, and the image is a third of a gigabyte of ARGB.
constexpr int kMaxInkPixels = 1600;

// How far off its own grid a scan is still recognised as one
// (rebuildTimelineRuns). The cross figure is the tight one -- it is what keeps
// a cut running along the image's border out of the scan -- and has to cover
// only the step quantisation of the trace, a fraction of a line interval. The
// along figure is loose because that axis discriminates nothing: the scan
// deliberately runs past both ends of the image to turn the head around.
constexpr double kCrossSlackLines = 0.4;
constexpr double kAlongSlackPixels = 1.0;
// A line interval of tolerance before motion counts as going BACK over the
// engraving. One line is the step the scan itself takes.
constexpr double kCrossBacktrackLines = 1.0;
// How far off the straight run-in a segment may sit and still be part of it.
constexpr double kApproachToleranceUm = 100.0;
// How close two segments' power has to be to be drawn as one stroke.
constexpr double kPowerBandTolerance = 1.0 / 255.0;
constexpr auto kOverlaySettingsKey = "machineViewport/overlay";

QPointF toF(geometry::PointUm point)
{
    return QPointF(static_cast<double>(point.x), static_cast<double>(point.y));
}

// How dark the material goes at a given commanded power.
double burnDepth(double power, const viewporttheme::Palette& palette)
{
    const double p = std::clamp(power, 0.0, 1.0);

    return palette.burnResponseGamma == 1.0 ? p : std::pow(p, palette.burnResponseGamma);
}

QColor lerp(const QColor& from, const QColor& to, double t)
{
    const double k = std::clamp(t, 0.0, 1.0);

    return QColor(static_cast<int>(from.red() + (to.red() - from.red()) * k + 0.5),
                  static_cast<int>(from.green() + (to.green() - from.green()) * k + 0.5),
                  static_cast<int>(from.blue() + (to.blue() - from.blue()) * k + 0.5));
}

// Where the raster's stretch really begins: one step before its first scanned
// pixel, at the rapid that walks the head in.
//
// That rapid is beam-ON in the trace and burns nothing. GrblCompiler enables
// the laser at S0 before the scan's first sample precisely so a dithered image
// does not sync the planner at every pixel gap (beginRasterMode), which leaves
// the approach indistinguishable from a cut by the laser flag alone -- and the
// burn layer drew it as a line from wherever the previous operation ended to
// the image's corner. It is one straight move, so it is recovered by walking
// back over the segments that lie on it and close on its end.
std::size_t approachStart(const std::vector<sim::TimelineSegment>& segments,
                          std::size_t scanStart, std::size_t notBefore)
{
    const QPointF target = toF(segments[scanStart].from);

    std::size_t entry = scanStart;
    while (entry > notBefore) {
        const sim::TimelineSegment& segment = segments[entry - 1];
        if (!segment.laserOn)
            break;

        const QPointF a = toF(segment.from);
        const QPointF b = toF(segment.to);
        const QPointF step = b - a;
        const double length = std::hypot(step.x(), step.y());
        if (length <= 0.0)
            break;
        if (std::abs(step.x() * (target.y() - a.y()) - step.y() * (target.x() - a.x())) / length
            > kApproachToleranceUm) {
            break;
        }
        if (QLineF(a, target).length() <= QLineF(b, target).length())
            break;

        --entry;
    }

    return entry;
}

} // namespace

MachineViewport::MachineViewport(QWidget* parent) : QWidget(parent)
{
    setMinimumSize(360, 300);

    m_theme = viewporttheme::stored();
    m_overlay = QSettings().value(QLatin1String(kOverlaySettingsKey), true).toBool();

    m_overlayBox = new AppCheckBox(tr("Overlay"), this);
    m_overlayBox->setChecked(m_overlay);
    m_overlayBox->setToolTip(tr("Show the job ahead of the beam"));
    m_overlayBox->setFocusPolicy(Qt::NoFocus);

    m_themeBox = new AppComboBox(this);
    for (const viewporttheme::Palette& entry : viewporttheme::all())
        m_themeBox->addItem(entry.name, static_cast<int>(entry.id));
    m_themeBox->setCurrentIndex(m_themeBox->findData(static_cast<int>(m_theme)));
    m_themeBox->setToolTip(tr("Work area appearance"));
    m_themeBox->setFocusPolicy(Qt::NoFocus);

    auto* bar = new QHBoxLayout;
    bar->addStretch(1);
    bar->addWidget(m_overlayBox);
    bar->addSpacing(kBarSpacingPx);
    bar->addWidget(m_themeBox);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(kMarginPx, kBarPaddingPx, kMarginPx, kMarginPx);
    layout->setSpacing(0);
    layout->addLayout(bar);
    layout->addStretch(1);

    connect(m_themeBox, &AppComboBox::currentIndexChanged, this, [this](int index) {
        if (index < 0)
            return;
        const auto id = static_cast<viewporttheme::Id>(m_themeBox->itemData(index).toInt());
        setViewTheme(id);
        viewporttheme::store(id);
    });
    connect(m_overlayBox, &AppCheckBox::toggled, this, [this](bool checked) {
        setOverlayVisible(checked);
        QSettings().setValue(QLatin1String(kOverlaySettingsKey), checked);
    });
    // Only the header follows the application's theme, and it is baked into
    // the backdrop.
    connect(ThemeManager::instance(), &ThemeManager::themeChanged,
            this, &MachineViewport::invalidateBackdrop);
}

void MachineViewport::setOverlayVisible(bool visible)
{
    if (m_overlay == visible)
        return;

    m_overlay = visible;
    invalidateBackdrop();

    if (m_overlayBox) {
        const QSignalBlocker blocker(m_overlayBox);
        m_overlayBox->setChecked(visible);
    }
}

void MachineViewport::setViewTheme(viewporttheme::Id id)
{
    if (m_theme == id)
        return;

    m_theme = id;
    m_texture = QPixmap();
    recolourRasters();
    invalidateBackdrop();
    invalidateBurn();

    if (m_themeBox) {
        const QSignalBlocker blocker(m_themeBox);
        m_themeBox->setCurrentIndex(m_themeBox->findData(static_cast<int>(id)));
    }
}

const viewporttheme::Palette& MachineViewport::theme() const
{
    return viewporttheme::byId(m_theme);
}

int MachineViewport::barHeight() const
{
    int content = 0;
    if (m_themeBox)
        content = std::max(content, m_themeBox->sizeHint().height());
    if (m_overlayBox)
        content = std::max(content, m_overlayBox->sizeHint().height());

    return content + 2 * kBarPaddingPx;
}

int MachineViewport::topInset() const
{
    return barHeight() + kMarginPx;
}

void MachineViewport::setMachine(const MachineProfile& profile)
{
    m_profile = profile;
    invalidateBackdrop();
    invalidateBurn();
}

void MachineViewport::setMaterial(const QRectF& materialUm)
{
    m_material = materialUm;
    invalidateBackdrop();
}

void MachineViewport::setPlannedPath(const cam::Toolpath& toolpath)
{
    m_cuts.clear();
    m_travels.clear();
    m_rasters.clear();

    // The pixels of a plan that has been dropped are gone; their downscale
    // has nothing left to serve.
    pruneRasterInkCache();

    QPolygonF run;
    auto flushRun = [this, &run]() {
        if (run.size() > 1)
            m_cuts.push_back(run);
        run.clear();
    };

    for (const cam::SegmentRecord& record : toolpath.segments) {
        if (const auto* line = std::get_if<cam::LineSeg>(&record.geom)) {
            // Chain consecutive lines so a contour is one polyline, not N.
            if (run.isEmpty() || run.back() != toF(line->a)) {
                flushRun();
                run << toF(line->a);
            }
            run << toF(line->b);
        } else if (const auto* arc = std::get_if<cam::ArcSeg>(&record.geom)) {
            if (run.isEmpty() || run.back() != toF(arc->a)) {
                flushRun();
                run << toF(arc->a);
            }
            run << toF(arc->mid) << toF(arc->b);
        } else if (const auto* travel = std::get_if<cam::TravelSeg>(&record.geom)) {
            flushRun();
            QPolygonF hop;
            hop << toF(travel->a) << toF(travel->b);
            m_travels.push_back(hop);
        } else if (const auto* raster = std::get_if<cam::RasterSeg>(&record.geom)) {
            flushRun();
            if (!raster->source || raster->source->width <= 0 || raster->source->height <= 0)
                continue;

            const cam::DitheredRaster& source = *raster->source;
            const double power = record.settings.value < toolpath.settings.size()
                                     ? std::clamp(toolpath.settings[record.settings.value].power01,
                                                  0.0, 1.0)
                                     : 1.0;

            RasterLayer layer;
            layer.originUm = raster->origin;
            layer.stepXUm = static_cast<double>(raster->stepX);
            layer.stepYUm = static_cast<double>(raster->stepY);
            layer.columns = source.width;
            layer.rows = source.height;
            layer.overscanUm = static_cast<double>(raster->overscan);
            layer.alongRows = raster->method == ScanMethod::HorizontalBidirectional
                              || raster->method == ScanMethod::HorizontalUnidirectional;

            const QPointF a = toF(raster->origin);
            const QPointF b(a.x() + layer.stepXUm * source.width,
                            a.y() + layer.stepYUm * source.height);
            layer.rectUm = QRectF(a, b).normalized();

            layer.power = power;
            layer.modulated = raster->modulated;

            // The buffer as the compiler will burn it, untouched: what the byte
            // MEANS depends on the mode and what it looks like depends on the
            // power, and both are applied in recolourRasters().
            //
            // ONCE PER BUFFER, not once per call. Everything below is a
            // function of the PIXELS alone -- not of where the image sits,
            // not of the power -- so a plan that was only moved (a
            // re-validation, a jog with Start From = Current Position) reuses
            // it instead of walking millions of pixels on the UI thread
            // again. See CachedRasterInk.
            CachedRasterInk& cached = m_rasterInk[raster->source.get()];
            if (cached.source.lock() != raster->source) {
                // Averaged down to kMaxInkPixels on the long side first. A
                // photo at 254 dpi is thousands of pixels across and no screen
                // can show them -- and averaging is what makes a DITHERED
                // image read as the grey it encodes, exactly as distance does
                // on the material.
                const int stride = std::max(1, (std::max(source.width, source.height)
                                                + kMaxInkPixels - 1) / kMaxInkPixels);
                const int inkW = std::max(1, (source.width + stride - 1) / stride);
                const int inkH = std::max(1, (source.height + stride - 1) / stride);

                QImage intensity(inkW, inkH, QImage::Format_Grayscale8);
                // The lit extent falls out of the same walk the ink costs, and
                // rebuildTimelineRuns() needs it to recognise the scan: a blank
                // margin is never traversed, so the scan's own box is this one.
                int minLitX = source.width;
                int maxLitX = -1;
                int minLitY = source.height;
                int maxLitY = -1;
                for (int y = 0; y < inkH; ++y) {
                    uchar* row = intensity.scanLine(y);
                    for (int x = 0; x < inkW; ++x) {
                        int sum = 0;
                        int count = 0;
                        for (int sy = y * stride; sy < std::min((y + 1) * stride, source.height); ++sy) {
                            for (int sx = x * stride; sx < std::min((x + 1) * stride, source.width); ++sx) {
                                const int value = source.at(sx, sy);
                                sum += value;
                                ++count;
                                if (value != 0) {
                                    minLitX = std::min(minLitX, sx);
                                    maxLitX = std::max(maxLitX, sx);
                                    minLitY = std::min(minLitY, sy);
                                    maxLitY = std::max(maxLitY, sy);
                                }
                            }
                        }
                        row[x] = static_cast<uchar>(count > 0 ? sum / count : 0);
                    }
                }
                cached.source = raster->source;
                cached.intensity = std::move(intensity);
                cached.minLitColumn = minLitX;
                cached.maxLitColumn = maxLitX;
                cached.minLitRow = minLitY;
                cached.maxLitRow = maxLitY;
            }

            // Shared, not copied: QImage is copy-on-write and recolourRasters()
            // reads `intensity` to produce `ink` without writing to it.
            layer.intensity = cached.intensity;
            layer.minLitColumn = cached.minLitColumn;
            layer.maxLitColumn = cached.maxLitColumn;
            layer.minLitRow = cached.minLitRow;
            layer.maxLitRow = cached.maxLitRow;

            m_rasters.push_back(std::move(layer));
        } else {
            flushRun();
        }
    }
    flushRun();

    recolourRasters();
    invalidateBackdrop();
    invalidateBurn();
}

// The image as it will come off the machine: the operation's power through
// the material's burn curve, with the byte per pixel read the way the mode
// that produced it meant it.
//
// A binary dither and a modulated grayscale put different things in the same
// byte. Dither fires every dot at the operation's full power, so the grey is
// dot COVERAGE -- the marks are all equally dark and only their density
// varies, which is why the colour is constant and only alpha follows the
// pixel. Grayscale scales the power itself per sample, so the pixel moves
// along the scorch-to-char ramp. Reading coverage as depth made a dithered
// photo's mid-tones charcoal-coloured, which is not what it burns.
//
// 256 entries cover every value a byte can hold, so the per-pixel work is a
// lookup and a theme change does not walk a megapixel of std::pow.
void MachineViewport::recolourRasters()
{
    const viewporttheme::Palette& palette = theme();

    for (RasterLayer& layer : m_rasters) {
        if (layer.intensity.isNull())
            continue;

        const double fullDepth = burnDepth(layer.power, palette);

        std::array<QRgb, 256> lut{};
        for (int value = 0; value < 256; ++value) {
            const double pixel = value / 255.0;
            const double depth = layer.modulated ? burnDepth(layer.power * pixel, palette)
                                                 : fullDepth;
            const double alpha = layer.modulated ? depth : pixel * fullDepth;
            const QColor ink = lerp(palette.burnFaint, palette.burnFull, depth);
            lut[value] = qPremultiply(qRgba(ink.red(), ink.green(), ink.blue(),
                                            static_cast<int>(alpha * 255.0 + 0.5)));
        }

        const int inkW = layer.intensity.width();
        const int inkH = layer.intensity.height();
        layer.ink = QImage(inkW, inkH, QImage::Format_ARGB32_Premultiplied);

        for (int y = 0; y < inkH; ++y) {
            const uchar* source = layer.intensity.constScanLine(y);
            auto* row = reinterpret_cast<QRgb*>(layer.ink.scanLine(y));
            for (int x = 0; x < inkW; ++x)
                row[x] = lut[source[x]];
        }

        layer.scaled = QPixmap();
    }
}

// What a stretch of beam-on motion leaves behind at the power it was
// commanded at. A cut at a fifth of the power is a fifth of the way along the
// ramp and a fifth as opaque -- drawing it as the full-strength line the
// contour next to it gets is showing a burn the machine will not make.
QPen MachineViewport::burnPen(double power) const
{
    const viewporttheme::Palette& palette = theme();
    const double depth = burnDepth(power, palette);

    QColor ink = lerp(palette.burnFaint, palette.burnFull, depth);
    ink.setAlphaF(depth);

    return QPen(ink, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
}

void MachineViewport::setTimeline(std::shared_ptr<const sim::SimulationTimeline> timeline)
{
    m_timeline = std::move(timeline);
    m_seconds = 0.0;
    m_reached = 0;
    m_burns.clear();
    m_openBurn.clear();
    m_burnPoints = 0;
    m_laserOn = false;
    m_hasHead = false;
    rebuildTimelineRuns();
    invalidateBurn();
}

// Which stretch of the timeline each raster image is burned in, and which of
// the timeline's own segments belong to it.
//
// A raster's scan lines must not also be drawn as burn polylines: they are a
// line interval apart, so they fill their own bounding box solid -- the "a
// raster looks like a Fill" bug this whole path exists to stop. The image is
// the burn, and these are the segments it replaces.
//
// The timeline carries no operation tag (it is reconstructed from the
// firmware's stepper trace, which knows only steps and time), so the stretch
// has to be recognised from the motion itself. What identifies a scan, and
// nothing else, is the CROSS axis: it advances one line at a time and never
// goes back, and it stays inside the LIT pixel rows -- a blank margin is never
// traversed. The ordinary "engrave the photo, then cut it out" job puts the cut
// on the image's border, a whole scan line outside that band, and any cut
// crossing the middle of the image doubles back.
//
// Picking the longest contiguous stretch instead, by the image's BOX alone, was
// the bug this replaces: the cut's contour is inside the box too, so the
// stretch ran on past the engraving and swallowed the cut. The cut then painted
// nothing (it counted as the raster's own scan lines) and the finished
// engraving un-painted itself, because the image was still being revealed from
// a head that had moved on to tracing an outline.
void MachineViewport::rebuildTimelineRuns()
{
    m_runs.clear();
    for (RasterLayer& layer : m_rasters) {
        layer.startSeconds = 0.0;
        layer.endSeconds = 0.0;
        layer.firstSegment = 0;
        layer.lastSegment = 0;
    }
    if (!m_timeline)
        return;

    const std::vector<sim::TimelineSegment>& segments = m_timeline->segments();

    // m_rasters is in toolpath order, which IS execution order, so a cursor
    // that only moves forward is what keeps two images from claiming the same
    // stretch -- and what makes the answer independent of the order the user
    // happened to put the operations in.
    std::size_t searchFrom = 0;
    for (RasterLayer& layer : m_rasters) {
        const std::size_t notBefore = searchFrom;
        if (layer.maxLitColumn < layer.minLitColumn || layer.maxLitRow < layer.minLitRow)
            continue; // nothing lit: this image produces no motion at all

        const double crossStep = layer.alongRows ? layer.stepYUm : layer.stepXUm;
        const double alongStep = layer.alongRows ? layer.stepXUm : layer.stepYUm;
        if (crossStep == 0.0 || alongStep == 0.0)
            continue;

        const double crossOrigin = layer.alongRows ? static_cast<double>(layer.originUm.y)
                                                   : static_cast<double>(layer.originUm.x);
        const double alongOrigin = layer.alongRows ? static_cast<double>(layer.originUm.x)
                                                   : static_cast<double>(layer.originUm.y);
        const double minCross = layer.alongRows ? layer.minLitRow : layer.minLitColumn;
        const double maxCross = layer.alongRows ? layer.maxLitRow : layer.maxLitColumn;
        const double alongCount = layer.alongRows ? layer.columns : layer.rows;
        const double overscanLines = layer.overscanUm / std::abs(alongStep);

        // In the image's own grid, sign-agnostic: the steps carry the direction
        // the image is laid out in, so dividing by them lands in line/pixel
        // space whichever way round it is.
        const auto crossOf = [&](geometry::PointUm point) {
            const double value = layer.alongRows ? static_cast<double>(point.y)
                                                 : static_cast<double>(point.x);
            return (value - crossOrigin) / crossStep;
        };
        const auto onGrid = [&](geometry::PointUm point) {
            const double cross = crossOf(point);
            const double value = layer.alongRows ? static_cast<double>(point.x)
                                                 : static_cast<double>(point.y);
            const double along = (value - alongOrigin) / alongStep;
            return cross >= minCross - kCrossSlackLines && cross <= maxCross + kCrossSlackLines
                   && along >= -1.0 - overscanLines - kAlongSlackPixels
                   && along <= alongCount + overscanLines + kAlongSlackPixels;
        };

        std::size_t bestStart = 0;
        std::size_t bestLength = 0;
        std::size_t runStart = 0;
        std::size_t runLength = 0;
        double reachedLine = 0.0;

        for (std::size_t i = notBefore; i < segments.size(); ++i) {
            if (!onGrid(segments[i].from) || !onGrid(segments[i].to)) {
                runLength = 0;
                continue;
            }

            const double from = crossOf(segments[i].from);
            const double to = crossOf(segments[i].to);
            // Back towards a line already scanned: whatever this is, it is not
            // the scan, so the stretch restarts here rather than growing.
            if (runLength > 0 && std::min(from, to) < reachedLine - kCrossBacktrackLines)
                runLength = 0;
            if (runLength == 0) {
                runStart = i;
                reachedLine = std::max(from, to);
            } else {
                reachedLine = std::max(reachedLine, std::max(from, to));
            }
            ++runLength;

            if (runLength > bestLength) {
                bestLength = runLength;
                bestStart = runStart;
            }
        }

        if (bestLength < 2)
            continue;

        const std::size_t lastSegment = bestStart + bestLength - 1;
        layer.firstSegment = approachStart(segments, bestStart, notBefore);
        layer.lastSegment = lastSegment;
        layer.startSeconds = segments[bestStart].startSeconds;
        layer.endSeconds = segments[lastSegment].endSeconds;
        searchFrom = lastSegment + 1;
    }

    const auto belongsToRaster = [this](std::size_t index) {
        for (const RasterLayer& layer : m_rasters) {
            if (layer.endSeconds > layer.startSeconds
                && index >= layer.firstSegment && index <= layer.lastSegment) {
                return true;
            }
        }
        return false;
    };

    BurnRun current;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        const sim::TimelineSegment& segment = segments[i];

        if (!segment.laserOn || belongsToRaster(i)) {
            if (current.points.size() > 1)
                m_runs.push_back(current);
            current = BurnRun{};
            continue;
        }

        if (current.points.isEmpty()) {
            current.points << toF(segment.from);
            current.startSegment = i;
        }
        current.points << toF(segment.to);
        current.powers << segment.power;
        current.endSegment = i;
    }
    if (current.points.size() > 1)
        m_runs.push_back(current);
}

void MachineViewport::seek(double seconds)
{
    if (!m_timeline)
        return;

    m_seconds = seconds;

    const sim::TimelineState state = m_timeline->stateAt(seconds);
    m_head = state.pos;
    m_hasHead = true;
    m_laserOn = state.laserOn;
    // Seeking backwards is the only thing the burn layer cannot grow into.
    if (state.segmentIndex < m_reached)
        invalidateBurn();
    m_reached = state.segmentIndex;

    const std::vector<sim::TimelineSegment>& segments = m_timeline->segments();
    m_edgeVisible = false;
    if (state.laserOn && state.segmentIndex < segments.size()) {
        const std::size_t index = state.segmentIndex;
        const bool onImage = std::any_of(
            m_rasters.begin(), m_rasters.end(), [index](const RasterLayer& layer) {
                return layer.endSeconds > layer.startSeconds
                       && index >= layer.firstSegment && index <= layer.lastSegment;
            });
        if (!onImage) {
            m_edgeFrom = toF(segments[index].from);
            m_edgePower = segments[index].power;
            m_edgeVisible = true;
        }
    }

    update();
}

void MachineViewport::setHeadPosition(geometry::PointUm workPosition)
{
    m_head = workPosition;
    m_hasHead = true;

    if (m_laserOn) {
        const QPointF point = toF(workPosition);
        if (m_openBurn.isEmpty() || m_openBurn.back() != point) {
            m_openBurn << point;
            ++m_burnPoints;
        }
        // A memory cap, not an eraser: the pixels of a dropped run stay on the
        // burn layer until something invalidates it.
        while (m_burnPoints > kMaxBurnPoints && !m_burns.isEmpty()) {
            m_burnPoints -= m_burns.front().size();
            m_burns.removeFirst();
        }
    }

    update();
}

void MachineViewport::setLaserOn(bool on)
{
    if (m_laserOn == on) return;
    m_laserOn = on;
    // The beam going off ends that burn: the next one must not be joined to
    // it across the rapid in between.
    if (!on) closeOpenBurn();
    update();
}

void MachineViewport::closeOpenBurn()
{
    if (m_openBurn.size() > 1) m_burns.push_back(m_openBurn);
    else m_burnPoints -= m_openBurn.size();
    m_openBurn.clear();
    // The closed run is already on the layer; the next open one starts fresh.
    m_liveOpenDrawn = 0;
}

void MachineViewport::clearTrail()
{
    m_burns.clear();
    m_openBurn.clear();
    m_burnPoints = 0;
    m_liveOpenDrawn = 0;
    m_laserOn = false;
    m_hasHead = false;
    invalidateBurn();
}

void MachineViewport::pruneRasterInkCache()
{
    for (auto it = m_rasterInk.begin(); it != m_rasterInk.end();) {
        if (it->second.source.expired()) it = m_rasterInk.erase(it);
        else ++it;
    }
}

void MachineViewport::clearJob()
{
    m_timeline.reset();
    m_runs.clear();
    m_edgeVisible = false;
    m_cuts.clear();
    m_travels.clear();
    m_rasters.clear();
    pruneRasterInkCache();
    m_seconds = 0.0;
    m_reached = 0;
    invalidateBackdrop();
    clearTrail();
}

void MachineViewport::invalidateBackdrop()
{
    m_backdropDirty = true;
    update();
}

void MachineViewport::invalidateBurn()
{
    m_burnDirty = true;
    m_burnDrawnTo = 0;
    update();
}

void MachineViewport::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    // Both caches are in widget pixels.
    m_backdropDirty = true;
    m_burnDirty = true;
    m_burnDrawnTo = 0;
}

QTransform MachineViewport::workToWidget() const
{
    const double bedW = static_cast<double>(std::max<units::Micron>(m_profile.hardware.bed.widthUm, 1));
    const double bedH = static_cast<double>(std::max<units::Micron>(m_profile.hardware.bed.heightUm, 1));
    const double top = topInset();
    const double availW = std::max(1, width() - 2 * kMarginPx);
    const double availH = std::max(1.0, height() - top - kMarginPx);
    const double scale = std::min(availW / bedW, availH / bedH);

    QTransform transform;
    transform.translate((width() - bedW * scale) / 2.0, top + (availH - bedH * scale) / 2.0);
    transform.scale(scale, scale);

    return transform;
}

// The bed photographed, cropped to cover its rectangle rather than stretched
// into it: a squashed grain is the one thing that gives a texture away. Null
// for a flat theme, and cached because the backdrop is the only thing that
// draws it.
const QPixmap& MachineViewport::bedTexture(const QRectF& bedPx) const
{
    const viewporttheme::Palette& palette = theme();
    const qreal dpr = devicePixelRatioF();
    const QSize wanted = (bedPx.size() * dpr).toSize();

    if (palette.texture.isEmpty() || wanted.isEmpty()) {
        m_texture = QPixmap();
        return m_texture;
    }
    if (!m_texture.isNull() && m_texture.size() == wanted)
        return m_texture;

    const QPixmap source(palette.texture);
    if (source.isNull()) {
        m_texture = QPixmap();
        return m_texture;
    }

    m_texture = source.scaled(wanted, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation)
                    .copy(QRect(QPoint(0, 0), wanted));
    m_texture.setDevicePixelRatio(dpr);

    return m_texture;
}

void MachineViewport::paintBackdrop()
{
    const viewporttheme::Palette& palette = theme();
    const qreal dpr = devicePixelRatioF();

    m_backdrop = QPixmap(size() * dpr);
    m_backdrop.setDevicePixelRatio(dpr);
    m_backdrop.fill(palette.backdrop);

    QPainter painter(&m_backdrop);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

    const QTransform transform = workToWidget();
    const QRectF bed(0.0, 0.0,
                     static_cast<double>(std::max<units::Micron>(m_profile.hardware.bed.widthUm, 1)),
                     static_cast<double>(std::max<units::Micron>(m_profile.hardware.bed.heightUm, 1)));

    const QRectF bedPx = transform.mapRect(bed);
    const QRectF materialPx = m_material.isNull() ? QRectF() : transform.mapRect(m_material);
    const QPixmap& texture = bedTexture(bedPx);

    // Bed and material come out of one photograph, anchored on the bed, so the
    // grain runs straight through the board instead of restarting at its edge.
    // The bed is the darker of the two: a machine's base under a fresh sheet.
    if (texture.isNull()) {
        painter.fillRect(bedPx, palette.bed);
    } else {
        painter.drawPixmap(bedPx.topLeft(), texture);
        if (palette.bedShade > 0)
            painter.fillRect(bedPx, QColor(0, 0, 0, palette.bedShade));
    }
    painter.setPen(QPen(palette.bedBorder, 1.0));
    painter.drawRect(bedPx);

    if (!materialPx.isNull()) {
        if (texture.isNull()) {
            painter.fillRect(materialPx, palette.material);
        } else {
            painter.save();
            painter.setClipRect(materialPx);
            painter.drawPixmap(bedPx.topLeft(), texture);
            painter.restore();
        }
        painter.setPen(QPen(palette.materialBorder, 1.0, Qt::DashLine));
        painter.drawRect(materialPx);
    }

    const MachineOriginMarker marker = machineOriginMarker(m_profile.hardware, m_profile.user);
    painter.setPen(QPen(palette.axes, 1.0));
    painter.drawLine(transform.map(toF(marker.home)), transform.map(toF(marker.xAxisTip)));
    painter.drawLine(transform.map(toF(marker.home)), transform.map(toF(marker.yAxisTip)));

    if (m_overlay) {
        painter.setPen(QPen(palette.travel, 1.0, Qt::DotLine));
        for (const QPolygonF& hop : m_travels)
            painter.drawPolyline(transform.map(hop));

        painter.setPen(QPen(palette.planned, 1.4));
        for (const QPolygonF& run : m_cuts)
            painter.drawPolyline(transform.map(run));
    }

    // Each image at widget resolution once, so a frame only ever blits it.
    // Built even with the overlay off, because paintRasters() reveals the
    // BURNED part out of the same pixmap.
    for (RasterLayer& layer : m_rasters) {
        const QRectF target = transform.mapRect(layer.rectUm);
        const QSize pixels(std::max(1, qRound(target.width())), std::max(1, qRound(target.height())));
        layer.scaled = QPixmap::fromImage(
            layer.ink.scaled(pixels * dpr, Qt::IgnoreAspectRatio, Qt::SmoothTransformation));
        layer.scaled.setDevicePixelRatio(dpr);

        if (!m_overlay)
            continue;
        painter.setOpacity(kPlannedOpacity);
        painter.drawPixmap(target.topLeft(), layer.scaled);
        painter.setOpacity(1.0);
    }

    painter.setPen(palette.text);
    painter.drawText(rect().adjusted(kMarginPx / 2, barHeight() + kMarginPx / 4, 0, 0),
                     Qt::AlignTop | Qt::AlignLeft,
                     tr("%1 × %2 mm")
                         .arg(units::umToMm(m_profile.hardware.bed.widthUm), 0, 'f', 0)
                         .arg(units::umToMm(m_profile.hardware.bed.heightUm), 0, 'f', 0));

    // The header LAST, over anything the scene might have reached into it
    // with. It is the application's row, not the work area's: it carries real
    // controls, so it follows the app theme while the bed below it never does.
    const Theme* app = ThemeManager::instance()->current();
    const QRectF bar(0.0, 0.0, width(), barHeight());
    painter.fillRect(bar, app->colorSurface);
    painter.setPen(QPen(app->colorBorder, 1.0));
    painter.drawLine(bar.bottomLeft(), bar.bottomRight());

    m_backdropDirty = false;
}

// Grows the burn layer from where it was left to `reached`. Only the segments
// in between are drawn, which is what keeps a frame's cost independent of how
// long the job is.
void MachineViewport::paintBurnUpTo(std::size_t reached)
{
    const qreal dpr = devicePixelRatioF();

    bool fresh = false;
    if (m_burnDirty || m_burnLayer.size() != size() * dpr) {
        m_burnLayer = QPixmap(size() * dpr);
        m_burnLayer.setDevicePixelRatio(dpr);
        m_burnLayer.fill(Qt::transparent);
        m_burnDirty = false;
        m_burnDrawnTo = 0;
        m_liveOpenDrawn = 0;
        fresh = true;
    }

    const bool grew = m_timeline ? reached > m_burnDrawnTo
                                 : m_liveOpenDrawn < static_cast<std::size_t>(m_openBurn.size());
    if (!fresh && !grew)
        return;

    const QTransform transform = workToWidget();

    QPainter painter(&m_burnLayer);
    painter.setRenderHint(QPainter::Antialiasing, true);

    // The drawn prefix is [0, m_burnDrawnTo) in segments, so a frame draws
    // only what happened since the last one. Point i of a run is the start of
    // its segment startSegment + i.
    if (m_timeline) {
        for (const BurnRun& burn : m_runs) {
            if (burn.startSegment >= reached)
                break; // runs are in execution order; the rest is in the future
            if (burn.endSegment < m_burnDrawnTo)
                continue; // already on the layer

            const std::size_t first = std::max(m_burnDrawnTo, burn.startSegment);
            const std::size_t last = std::min(reached - 1, burn.endSegment);
            if (last < first)
                continue;

            // Split at every change of power. The timeline has already merged
            // segments that share one, so a constant-power contour is still a
            // single polyline and nothing is paid for the common case.
            std::size_t from = first;
            while (from <= last) {
                const auto powerAt = [&burn](std::size_t index) {
                    return burn.powers.value(static_cast<qsizetype>(index - burn.startSegment));
                };
                const double power = powerAt(from);
                std::size_t to = from;
                while (to < last && std::abs(powerAt(to + 1) - power) < kPowerBandTolerance)
                    ++to;

                const QPolygonF part =
                    burn.points.mid(static_cast<qsizetype>(from - burn.startSegment),
                                    static_cast<qsizetype>(to - from) + 2);
                if (part.size() > 1) {
                    painter.setPen(burnPen(power));
                    painter.drawPolyline(transform.map(part));
                }
                from = to + 1;
            }
        }
        m_burnDrawnTo = reached;
        return;
    }

    // Live telemetry: a run is drawn while it is still OPEN, point by point as
    // the reports arrive, so closing it adds nothing. Only a layer that was
    // just thrown away (a resize, a new job) has to go back over the closed
    // ones.
    // Telemetry reports a beam that is on or off and never how hard, so a live
    // burn is drawn at full strength. It is the one feeder that cannot be
    // honest about power.
    painter.setPen(burnPen(1.0));

    if (fresh) {
        for (const QPolygonF& burn : m_burns) {
            if (burn.size() > 1)
                painter.drawPolyline(transform.map(burn));
        }
    }

    if (static_cast<std::size_t>(m_openBurn.size()) > m_liveOpenDrawn) {
        const qsizetype from = m_liveOpenDrawn > 0 ? static_cast<qsizetype>(m_liveOpenDrawn) - 1 : 0;
        const QPolygonF part = m_openBurn.mid(from);
        if (part.size() > 1)
            painter.drawPolyline(transform.map(part));
        m_liveOpenDrawn = static_cast<std::size_t>(m_openBurn.size());
    }
}

// The burned part of each raster image, revealed the way the head scans it:
// whole rows behind it, the row it is on up to the head itself.
void MachineViewport::paintRasters(QPainter& painter, const QTransform& transform)
{
    if (m_rasters.empty() || !m_timeline)
        return;

    for (const RasterLayer& layer : m_rasters) {
        if (layer.scaled.isNull() || layer.endSeconds <= layer.startSeconds)
            continue;
        if (m_seconds <= layer.startSeconds)
            continue;

        const QRectF target = transform.mapRect(layer.rectUm);
        if (m_seconds >= layer.endSeconds) {
            painter.drawPixmap(target.topLeft(), layer.scaled);
            continue;
        }

        // Where the head sits on the image's own pixel grid, which is
        // sign-agnostic: stepX/stepY carry the direction the image is laid
        // out in, so dividing by them lands in column/row space either way.
        const double column = layer.stepXUm != 0.0
                                  ? (static_cast<double>(m_head.x - layer.originUm.x)) / layer.stepXUm
                                  : 0.0;
        const double row = layer.stepYUm != 0.0
                               ? (static_cast<double>(m_head.y - layer.originUm.y)) / layer.stepYUm
                               : 0.0;

        const bool inside = column >= -1.0 && column <= layer.columns + 1.0
                            && row >= -1.0 && row <= layer.rows + 1.0;
        // Outside its own image the head says nothing about how far the scan
        // got, so the fraction of the stretch that has played stands in.
        const double played = (m_seconds - layer.startSeconds)
                              / (layer.endSeconds - layer.startSeconds);

        const double acrossTotal = layer.alongRows ? layer.columns : layer.rows;
        const double downTotal = layer.alongRows ? layer.rows : layer.columns;
        const double down = inside ? (layer.alongRows ? row : column) : played * downTotal;
        const double across = inside ? (layer.alongRows ? column : row) : acrossTotal;

        const double downFraction = std::clamp(down / std::max(downTotal, 1.0), 0.0, 1.0);
        const double acrossFraction = std::clamp(across / std::max(acrossTotal, 1.0), 0.0, 1.0);

        // Two clip rectangles in widget space: everything the scan has
        // finished, plus the line it is on.
        QRegion clip;
        if (layer.alongRows) {
            const double done = target.height() * downFraction;
            const double line = target.height() / std::max(downTotal, 1.0);
            clip = QRegion(QRectF(target.left(), target.top(), target.width(), done).toAlignedRect());
            clip += QRectF(target.left(), target.top() + done,
                           target.width() * acrossFraction, line).toAlignedRect();
        } else {
            const double done = target.width() * downFraction;
            const double line = target.width() / std::max(downTotal, 1.0);
            clip = QRegion(QRectF(target.left(), target.top(), done, target.height()).toAlignedRect());
            clip += QRectF(target.left() + done, target.top(),
                           line, target.height() * acrossFraction).toAlignedRect();
        }

        painter.save();
        painter.setClipRegion(clip, Qt::IntersectClip);
        painter.drawPixmap(target.topLeft(), layer.scaled);
        painter.restore();
    }
}

void MachineViewport::paintEvent(QPaintEvent*)
{
    if (m_backdropDirty || m_backdrop.size() != size() * devicePixelRatioF())
        paintBackdrop();
    paintBurnUpTo(m_reached);

    QPainter painter(this);
    painter.drawPixmap(0, 0, m_backdrop);

    // The engraving goes UNDER the burn layer. An image is a filled area and a
    // cut is a line over it -- the cut that frees an engraved part runs along
    // its border, and painting the image last buried it in its own ink.
    const QTransform transform = workToWidget();
    painter.setRenderHint(QPainter::Antialiasing, true);
    // A job placed outside the bed still maps somewhere, and the header is not
    // part of the picture it may land on.
    painter.setClipRect(QRect(0, barHeight(), width(), height() - barHeight()));
    paintRasters(painter, transform);

    painter.drawPixmap(0, 0, m_burnLayer);

    if (m_edgeVisible && m_hasHead) {
        painter.setPen(burnPen(m_edgePower));
        painter.drawLine(transform.map(m_edgeFrom), transform.map(toF(m_head)));
    }

    if (m_hasHead) {
        const viewporttheme::Palette& palette = theme();
        const QPointF head = transform.map(toF(m_head));
        painter.setPen(QPen(palette.head, 1.5));
        painter.setBrush(palette.head);
        painter.drawEllipse(head, 4.0, 4.0);
        painter.setBrush(Qt::NoBrush);
        painter.drawEllipse(head, 10.0, 10.0);
    }
}
