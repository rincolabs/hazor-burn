#pragma once

#include "MotionTrace.hpp"
#include "machine/profile/VirtualMachine.hpp"

#include <QByteArray>
#include <QMutex>
#include <QObject>
#include <QString>
#include <QTimer>
#include <atomic>
#include <vector>

// THE EMBEDDED grblHAL FIRMWARE, as a Qt object.
//
// Owns the lifecycle of the firmware compiled into the application
// (hazor_sim.h / grblhal_sim_lib) and carries GRBL bytes across the boundary
// between the firmware's own threads and Qt's. GrblSession does the talking,
// exactly as it does over a serial port -- which is what lets the virtual
// machine reuse the real controller stack instead of a second implementation
// of it.
//
// SINGLETON, because the firmware is one. grblHAL keeps its state in globals
// (one `hal`, one `sys`, one set of peripherals), so a second concurrent
// instance would corrupt the first rather than run beside it.
//
// Threads: the firmware runs on two native threads created by the C layer (its
// own main loop, and the simulated hardware clock that drives its ISRs).
// Neither ever touches a Qt object -- output arrives on the simulator thread
// and is handed to this object's thread as a queued call, so bytesReceived() is
// always emitted on the thread that owns this engine.
//
// AND THAT THREAD IS ITS OWN: `hazor-sim-bridge`, created by instance() and
// joined at QCoreApplication::aboutToQuit. Not the main thread, and not
// "whichever one asked first" -- both were wrong for the same two reasons:
//
//   THE BYTE LANE. drain() runs on this object's thread, so every `ok` the
//   firmware produced used to travel sim thread -> MAIN UI THREAD -> device
//   thread. A stalled main thread delayed the virtual machine's whole
//   conversation, and the window's own repaint was in the way of its own
//   machine. Now the hand-off is bridge -> device and the UI is not on the
//   path at all.
//
//   stop(). hazor_sim_stop() waits for the firmware's two native threads to
//   leave their loops -- up to 3 SECONDS if one of them is wedged
//   (hazor_sim.c). On the main thread that is a frozen window every time the
//   operator disconnects the virtual machine. Here it is three seconds of a
//   thread nothing is drawing from.
//
// So the boundary is:
//
//   requestStart()/requestStop()   callable from any thread; they post to the
//                                  bridge thread, because start/stop drive
//                                  QTimers and the startup state machine.
//   write()                        callable from any thread; serialised, so the
//                                  rx ring still sees one producer at a time.
//   setMachineProfile()            callable from any thread; the profile is
//                                  behind its own mutex, because the UI picks
//                                  the machine while the bridge boots it.
//   everything else                the bridge thread only.
//
// Both signals cross a thread boundary by construction, so both are queued:
// bytesReceived() to the device thread (SimulatorTransport) and motion() to
// the main one (MachineController) -- the latter 30 times a second with a
// batch of samples, which is the cadence a window redraws at anyway.
class SimulatorEngine : public QObject {
    Q_OBJECT

public:
    // Who the firmware currently belongs to. There is one instance, so there is
    // one owner: either the connected virtual machine or an offline Preview
    // calculation. A second claim is refused rather than served -- that refusal
    // is what keeps a Preview from disturbing a machine that is already
    // running, and what keeps a connecting machine from cutting a calculation
    // off midway.
    enum class Owner { None, Operational, Offline };

    // Asks for start()/stop() ON THIS OBJECT'S OWN THREAD, from any thread --
    // how the device thread's SimulatorTransport powers the firmware up and
    // down. Neither has an answer worth blocking for: a failure to start comes
    // back as failed(), readiness as ready().
    static void requestStart();
    static void requestStop();

    static bool claim(Owner owner);
    static void relinquish(Owner owner);
    static Owner currentOwner();

    static SimulatorEngine& instance();

    // Which machine the firmware should come up as: its travel limits, rates
    // and acceleration are written to the controller at boot. Preview sets the
    // profile of the machine the JOB targets, so a simulated run obeys the same
    // envelope and the same feed ceiling the real one would; left alone, the
    // firmware comes up as the Hazor Virtual Machine itself. Takes effect on
    // the next start().
    //
    // Called from the UI thread (MainWindow, when a machine is activated) and
    // read on the bridge thread, so it is under a mutex rather than posted:
    // a queued write would race the requestStart() that follows it down a
    // DIFFERENT queue -- the device thread's -- and the firmware would boot
    // against the previous machine's envelope.
    void setMachineProfile(const MachineProfile& profile);

    // Claims the firmware for the operational machine, boots it and brings it
    // up to the machine m_profile describes. Returns false if it could not be
    // started at all, or if an offline calculation holds it; readiness is
    // reported later by ready(), because booting takes about a second of
    // simulated time and blocking the UI thread for it is not an option.
    bool start();
    // Stops it through the firmware's own drain-then-idle path. Idempotent.
    void stop();
    bool isRunning() const;
    // True once the firmware has booted AND been provisioned, i.e. once it is
    // safe for a session to start its own conversation with it. For a caller
    // on this object's thread; everyone else learns it from ready(), which
    // start() re-emits for a firmware that was already up.
    bool isReady() const { return m_state == State::Ready; }

    // Host -> firmware, as if the bytes arrived on the UART. Callable from any
    // thread: the rx ring behind it is single-producer, and m_writeMutex is
    // what keeps it that way now that the session writes from the device
    // thread while provisioning writes from this one.
    qint64 write(const QByteArray& data);

signals:
    // One or more complete response lines from the firmware. Never carries the
    // boot banner or the provisioning replies -- those belong to bringing the
    // controller up, not to the session's conversation with it.
    void bytesReceived(QByteArray data);
    // Motion the firmware has produced, drained on this engine's own timer
    // while it is running and broadcast to whoever is drawing it. Views stay
    // smooth on this while the controller is polled once a second, and they
    // ask the machine for nothing to get it.
    //
    // PUSHED rather than pulled because the trace is one single-consumer
    // ring: two windows taking from it would each get half a run, and the
    // other half would be a hole neither could explain. Draining HERE also
    // means the ring is emptied whether or not anything is watching, which a
    // window that only drains while it exists cannot promise.
    void motion(const std::vector<MotionSample>& samples);
    void ready();
    void failed(QString reason);

private:
    // The bridge thread owns this object's lifetime and has to be able to
    // build it.
    friend class SimulatorEngineHost;

    explicit SimulatorEngine(QObject* parent = nullptr);
    ~SimulatorEngine() override;

    // Booting: waiting for the firmware's welcome banner, which is the first
    // sign it is answering at all. Provisioning: its settings have been sent
    // and their replies are still coming back.
    enum class State { Stopped, Booting, Provisioning, Ready };

    // Invoked on the simulator thread by the C layer; schedules drain().
    static void onOutputReady(void* user);
    void drain();
    void drainMotion();
    // m_profile behind m_profileMutex, for the two places that need it off
    // the setter's thread.
    MachineProfile machineProfile() const;
    // Consumes firmware output while the controller is being brought up, and
    // returns true once it is Ready.
    void advanceStartup(const QByteArray& chunk);
    void sendProvisioning();
    void finishStartup();

    // Guarded by m_profileMutex -- see setMachineProfile().
    MachineProfile m_profile = machine::virtualMachineProfile();
    mutable QMutex m_profileMutex;

    State m_state = State::Stopped;
    // Firmware output seen during startup: the banner and the settings
    // replies, which are counted here and then dropped.
    QByteArray m_startupBuffer;
    int m_provisioningRepliesPending = 0;
    // Startup cannot be allowed to hang the virtual machine: a settings line a
    // future core revision answers differently would otherwise leave it
    // Provisioning forever.
    //
    // BOTH ARE PARENTED TO THIS OBJECT, which is what carries them onto the
    // bridge thread: moveToThread() takes an object's CHILDREN with it, and a
    // member QTimer with no parent would have stayed behind on the thread
    // instance() happened to be called from -- where start()/stop() on it is
    // "timers cannot be started from another thread" and the motion feed
    // never ticks.
    QTimer m_startupTimeout{this};
    // Drives drainMotion(); runs only while the firmware does.
    QTimer m_motionTimer{this};

    // Collapses a burst of completed lines into one queued drain: every line
    // the firmware finishes would otherwise post its own event, and a running
    // job completes a line per `ok`. drain() empties the ring whole, so the
    // extra events would be no-ops anyway.
    std::atomic<bool> m_drainQueued{false};

    // Serialises host -> firmware writes (see write()). Not a lock around the
    // whole engine: it covers the one call that two threads legitimately make,
    // plus m_acceptingWrites so stop() can close the gate before calling
    // hazor_sim_stop() without holding the mutex across the 3-second join.
    QMutex m_writeMutex;
    bool m_acceptingWrites = false;
};

// motion() is emitted on the bridge thread and received on the main one, so
// Qt has to be able to copy a batch of samples through its event queue.
Q_DECLARE_METATYPE(std::vector<MotionSample>)
