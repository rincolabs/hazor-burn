#include "PreviewWindow.hpp"

#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"
#include "ui/viewport/MachineViewport.hpp"

#include <QCloseEvent>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>

namespace {

constexpr int kFrameIntervalMs = 33;
// The slider is a position in the timeline, not a count of anything: a fixed
// tick count keeps its feel identical for a one-minute and a one-hour job.
constexpr int kSliderTicks = 2000;

QString clock(double seconds)
{
    const int total = static_cast<int>(seconds + 0.5);

    return QStringLiteral("%1:%2")
        .arg(total / 60, 2, 10, QLatin1Char('0'))
        .arg(total % 60, 2, 10, QLatin1Char('0'));
}

} // namespace

PreviewWindow::PreviewWindow(QWidget* parent) : QDialog(parent)
{
    setWindowTitle(tr("Preview"));
    setModal(false);
    resize(900, 660);

    setupUi();
    applyTheme();
    updateTransport();
    updateClock();
}

void PreviewWindow::setupUi()
{
    m_viewport = new MachineViewport(this);

    m_playButton = new QPushButton(tr("Play"), this);
    m_stopButton = new QPushButton(tr("Stop"), this);

    m_speedBox = new QComboBox(this);
    for (const double factor : {0.25, 0.5, 1.0, 2.0, 4.0, 8.0, 16.0})
        m_speedBox->addItem(tr("%1×").arg(factor), factor);
    m_speedBox->setCurrentIndex(2);

    m_slider = new QSlider(Qt::Horizontal, this);
    m_slider->setRange(0, kSliderTicks);

    m_clockLabel = new QLabel(this);
    m_statusLabel = new QLabel(this);

    auto* transport = new QHBoxLayout;
    transport->addWidget(m_playButton);
    transport->addWidget(m_stopButton);
    transport->addWidget(m_slider, 1);
    transport->addWidget(m_clockLabel);
    transport->addWidget(m_speedBox);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(m_viewport, 1);
    layout->addWidget(m_statusLabel);
    layout->addLayout(transport);

    m_frameTimer = new QTimer(this);
    m_frameTimer->setInterval(kFrameIntervalMs);
    connect(m_frameTimer, &QTimer::timeout, this, &PreviewWindow::tick);

    connect(m_playButton, &QPushButton::clicked, this, [this]() {
        if (m_playing) pause(); else play();
    });
    connect(m_stopButton, &QPushButton::clicked, this, &PreviewWindow::restart);

    // Pressing the slider takes the clock away from playback and gives it to
    // the user; releasing hands it back wherever they left it.
    connect(m_slider, &QSlider::sliderPressed, this, [this]() { m_sliderHeld = true; });
    connect(m_slider, &QSlider::sliderReleased, this, [this]() {
        m_sliderHeld = false;
        m_wallClock.restart();
    });
    connect(m_slider, &QSlider::valueChanged, this, [this](int value) {
        if (!m_timeline) return;
        const double seconds = m_timeline->duration() * value / kSliderTicks;
        // Seeking is a lookup, not a replay: scrubbing backwards costs exactly
        // what scrubbing forwards does.
        if (std::abs(seconds - m_seconds) > 1e-6)
            seekTo(seconds);
    });
    connect(m_speedBox, &QComboBox::currentIndexChanged, this, [this](int) {
        m_wallClock.restart();
    });
}

void PreviewWindow::setMachine(const MachineProfile& profile)
{
    setWindowTitle(tr("Preview — %1").arg(profile.name));
    m_viewport->setMachine(profile);
}

void PreviewWindow::setPlannedPath(std::shared_ptr<const cam::Toolpath> toolpath)
{
    m_toolpath = std::move(toolpath);
    if (m_toolpath)
        m_viewport->setPlannedPath(*m_toolpath);
}

void PreviewWindow::setMaterial(const QRectF& materialUm)
{
    m_viewport->setMaterial(materialUm);
}


void PreviewWindow::setTimeline(std::shared_ptr<const sim::SimulationTimeline> timeline)
{
    m_timeline = std::move(timeline);
    m_seconds = 0.0;

    m_viewport->setTimeline(m_timeline);

    if (m_timeline && !m_timeline->isEmpty()) {
        const double burnedMm = m_timeline->burnedDistanceUm() / static_cast<double>(units::kMicronPerMm);
        const double totalMm = m_timeline->travelledDistanceUm() / static_cast<double>(units::kMicronPerMm);
        m_summary = tr("Estimated %1 — %2 mm burned of %3 mm travelled")
                        .arg(clock(m_timeline->duration()))
                        .arg(burnedMm, 0, 'f', 0)
                        .arg(totalMm, 0, 'f', 0);
    } else {
        m_summary = tr("Nothing to preview");
    }
    m_statusLabel->setText(m_summary);

    updateTransport();
    seekTo(0.0);
    play();
}

void PreviewWindow::setNotes(const QStringList& notes)
{
    if (notes.isEmpty())
        return;

    m_statusLabel->setText(m_summary.isEmpty() ? notes.join(QStringLiteral("  "))
                                               : m_summary + QStringLiteral("  •  ")
                                                     + notes.join(QStringLiteral("  ")));
}

void PreviewWindow::markStale(const QString& reason)
{
    pause();
    m_timeline.reset();
    m_toolpath.reset();
    m_viewport->clearJob();
    m_seconds = 0.0;
    m_summary.clear();
    m_statusLabel->setText(reason);
    updateTransport();
    updateClock();
}

void PreviewWindow::closeEvent(QCloseEvent* event)
{
    // Closing has to actually stop things: the frame timer, and -- through
    // closed() -- any calculation still running for this window. A long job's
    // timeline is tens of megabytes, and nothing is going to play it again.
    pause();
    m_timeline.reset();
    m_toolpath.reset();
    m_viewport->clearJob();
    m_seconds = 0.0;
    updateTransport();
    updateClock();

    emit closed();
    QDialog::closeEvent(event);
}

void PreviewWindow::hideEvent(QHideEvent* event)
{
    // A hidden window must not keep asking for frames (nor keep the playback
    // clock running against wall time it cannot draw).
    pause();
    QDialog::hideEvent(event);
}

double PreviewWindow::speedFactor() const
{
    const QVariant data = m_speedBox->currentData();

    return data.isValid() ? data.toDouble() : 1.0;
}

void PreviewWindow::play()
{
    if (!m_timeline || m_timeline->isEmpty())
        return;

    // Playing from the end means playing again.
    if (m_seconds >= m_timeline->duration())
        m_seconds = 0.0;

    m_playing = true;
    m_wallClock.restart();
    m_frameTimer->start();
    updateTransport();
}

void PreviewWindow::pause()
{
    m_playing = false;
    m_frameTimer->stop();
    updateTransport();
}

void PreviewWindow::restart()
{
    pause();
    seekTo(0.0);
}

void PreviewWindow::seekTo(double seconds)
{
    if (!m_timeline)
        return;

    m_seconds = std::clamp(seconds, 0.0, m_timeline->duration());
    m_viewport->seek(m_seconds);

    if (!m_sliderHeld && m_timeline->duration() > 0.0) {
        const int value = static_cast<int>(m_seconds / m_timeline->duration() * kSliderTicks);
        QSignalBlocker blocker(m_slider);
        m_slider->setValue(value);
    }

    updateClock();
}

void PreviewWindow::tick()
{
    if (!m_playing || !m_timeline || m_sliderHeld)
        return;

    const double elapsed = m_wallClock.restart() / 1000.0;
    seekTo(m_seconds + elapsed * speedFactor());

    if (m_seconds >= m_timeline->duration())
        pause();
}

void PreviewWindow::updateTransport()
{
    const bool playable = m_timeline && !m_timeline->isEmpty();

    m_playButton->setEnabled(playable);
    m_stopButton->setEnabled(playable);
    m_slider->setEnabled(playable);
    m_speedBox->setEnabled(playable);
    m_playButton->setText(m_playing ? tr("Pause") : tr("Play"));
}

void PreviewWindow::updateClock()
{
    const double duration = m_timeline ? m_timeline->duration() : 0.0;

    m_clockLabel->setText(QStringLiteral("%1 / %2").arg(clock(m_seconds), clock(duration)));
}

void PreviewWindow::applyTheme()
{
    const Theme* theme = ThemeManager::instance()->current();

    setStyleSheet(QStringLiteral("PreviewWindow { background: %1; }").arg(theme->colorSurface.name()));

    const QString secondary = QStringLiteral("color: %1;").arg(theme->colorTextSecondary.name());
    m_statusLabel->setStyleSheet(secondary);
    m_clockLabel->setStyleSheet(secondary);
}
