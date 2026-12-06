#pragma once

#include "GrblSettings.hpp"
#include "machine/controller/IDeviceSession.hpp"
#include "machine/profile/MachineProfile.hpp"

#include <QObject>
#include <QString>
#include <QTimer>
#include <memory>
#include <vector>

class ITransport;
class GrblSession;

// Why an attempt did not end in a validated handshake
// (feat-discovery-machine.md §4) -- distinguishing these is what lets the
// wizard tell the user what to actually fix (grant a permission, close the
// other program, replug the device) instead of a bare "could not connect".
enum class GrblIdentifyFailureReason { Timeout, PermissionDenied, Busy, NotFound, Disconnected, Unknown };

struct GrblIdentifyResult {
    bool ok = false;
    int baudRate = 0;
    FirmwareInfo firmware;                   // only meaningful when ok
    ControllerSettingsSnapshot settings;      // the curated, persisted subset -- only meaningful when ok
    // The last "?" reply this attempt saw (feat-discovery-machine.md
    // §3's "Consultar status usando ?") -- GrblSession already polls this
    // continuously from the moment the port opens (its own handshake IS a
    // status report arriving), so this is free to capture, not a new
    // command. Idle/Disconnected default when ok is false.
    MachineStatus status;
    // Every $n=v this attempt actually read (feat-discovery-machine.md §3:
    // "preservar outras configurações retornadas para uso futuro, sem
    // exigir que todas sejam interpretadas") -- Step 3's Motion/Travel &
    // Homing groups ($110/$111/$120/$121/$20/$21/$22/$23) read this
    // directly instead of MachineProfile, since those are display-only
    // facts about the live controller, never persisted on the profile.
    GrblSettings rawSettings;
    GrblIdentifyFailureReason failureReason = GrblIdentifyFailureReason::Timeout;
    QString failureDetail; // raw transport error text, for an expandable details area
};

// Drives a disposable SerialTransport + GrblSession through the REAL
// handshake across a fixed baud-rate list to identify a GRBL controller on
// one serial port (feat-discovery-machine.md §4) -- reuses GrblSession's
// own handshake and flow control, never a parallel protocol
// implementation. A port successfully OPENING is not identification --
// only GrblSession reaching HandshakeStage::Validated (ConnectionState::
// Ready) counts.
//
// One-shot per start(): a second start() call cancels whatever is in
// flight first. The probe session/transport are always disposed once this
// settles (success or failure) -- the real, long-lived connection used by
// the rest of the app is a fresh GrblSession built later through
// MachineController/GrblBackend, never this one, so there is exactly one
// owner of the port at any time.
class GrblIdentifier : public QObject {
    Q_OBJECT

public:
    explicit GrblIdentifier(QObject* parent = nullptr);
    ~GrblIdentifier() override;

    // §4: "priorizar 115200 para GRBL 1.1 e contemplar taxas antigas
    // compatíveis, como 9600".
    static std::vector<int> defaultBaudRates() { return {115200, 9600}; }

    // 3s was not enough: opening the port resets the board (Linux raises
    // DTR/RTS) and the session soft-resets it again, so an ESP32 bringing
    // up WiFi can be silent for several seconds before its first word.
    void start(const QString& serialPort, std::vector<int> baudRates = defaultBaudRates(),
               int perAttemptTimeoutMs = 6000);
    void cancel();
    bool isRunning() const { return m_session != nullptr; }

signals:
    void attemptStarted(int baudRate);
    void succeeded(GrblIdentifyResult result);
    void failed(GrblIdentifyResult result); // every baud rate exhausted, or a non-baud-specific open failure

private:
    void tryNextBaudRate();
    void scheduleNextBaudRate();
    void teardownAttempt();
    void finishSuccessfulAttempt();
    void onStatusChanged();
    void onDeviceError(MachineError error);
    void onTimeout();

    QString m_serialPort;
    std::vector<int> m_baudRates;
    std::size_t m_nextBaudIndex = 0;
    int m_perAttemptTimeoutMs = 6000;

    ITransport* m_transport = nullptr; // Qt-parented onto m_session, not owned directly
    std::unique_ptr<GrblSession> m_session;
    // Latest "?" reply for the attempt in flight, reset at the start of
    // each one -- see GrblIdentifyResult::status.
    MachineStatus m_lastStatus;
    QTimer m_attemptTimer;
    // The kernel needs a moment to release a tty before it can be reopened;
    // closing and immediately reopening the same node fails as "busy".
    QTimer m_reopenTimer;
    // Hard cap once the machine has answered and m_attemptTimer is off, so
    // a board that validates and then goes quiet cannot hang the wizard.
    QTimer m_overallTimer;
};
