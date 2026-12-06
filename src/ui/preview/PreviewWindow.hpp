#pragma once

#include "cam/Toolpath.hpp"
#include "machine/profile/MachineProfile.hpp"
#include "machine/simulation/SimulationTimeline.hpp"

#include <QDialog>
#include <QElapsedTimer>
#include <QStringList>
#include <memory>

class MachineViewport;
class QComboBox;
class QLabel;
class QPushButton;
class QSlider;
class QTimer;

// THE PREVIEW: a job's execution, pre-calculated and played back.
//
// Offline by definition. It connects to nothing, sends nothing anywhere and
// leaves the selected machine alone; what it plays is a timeline produced by
// running the job through the embedded firmware far faster than real time, so a
// half-hour job is navigable in full within seconds, in either direction.
//
// There are no machine controls here, not even Start: playing a timeline is not
// running a machine. Those belong to the Machine panel.
//
// It opens with its timeline already in hand -- the waiting happens in front of
// a progress dialog (PreviewController), not in an empty window -- and closing
// it releases the timeline, because a long job's timeline is tens of megabytes
// and nothing is playing it any more.
class PreviewWindow : public QDialog {
    Q_OBJECT

public:
    explicit PreviewWindow(QWidget* parent = nullptr);

    void setMachine(const MachineProfile& profile);
    void setPlannedPath(std::shared_ptr<const cam::Toolpath> toolpath);
    // The stock on the bed, in work-space micrometres.
    void setMaterial(const QRectF& materialUm);

    void setTimeline(std::shared_ptr<const sim::SimulationTimeline> timeline);
    // Something the user should know that did not stop the preview (a problem
    // the app put right by itself, say).
    void setNotes(const QStringList& notes);
    // What is on screen is a picture of a job that no longer exists (the
    // operations were edited). The timeline goes rather than being played on:
    // a preview of a different job is worse than none.
    void markStale(const QString& reason);

signals:
    // The window is going away: whoever is feeding it should stop.
    void closed();

protected:
    void closeEvent(QCloseEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    void applyTheme();
    void setupUi();
    void tick();
    void play();
    void pause();
    void restart();
    void seekTo(double seconds);
    void updateTransport();
    void updateClock();
    double speedFactor() const;

    MachineViewport* m_viewport = nullptr;
    QPushButton* m_playButton = nullptr;
    QPushButton* m_stopButton = nullptr;
    QComboBox* m_speedBox = nullptr;
    QSlider* m_slider = nullptr;
    QLabel* m_clockLabel = nullptr;
    QLabel* m_statusLabel = nullptr;
    QTimer* m_frameTimer = nullptr;

    // Held only so it outlives the viewport's use of it.
    std::shared_ptr<const cam::Toolpath> m_toolpath;
    std::shared_ptr<const sim::SimulationTimeline> m_timeline;
    double m_seconds = 0.0;
    bool m_playing = false;
    // Wall time between frames, so playback speed is independent of how often
    // the widget happens to be redrawn.
    QElapsedTimer m_wallClock;
    bool m_sliderHeld = false;
    QString m_summary;
};
