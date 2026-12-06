#pragma once

#include "ITransport.hpp"

// The virtual machine's "link": the grblHAL firmware compiled into this
// application (src/machine/simulator/), reached through function calls and two
// byte rings instead of a wire.
//
// Being an ITransport is the whole design. GrblSession, GrblStatusParser,
// GrblCompiler, the Spooler and MachineController cannot tell this apart from
// a serial port, so the virtual machine runs the real controller stack rather
// than a parallel simulation of it -- and every response it reports was
// produced by the firmware, not synthesised here.
//
// THREADS. This object is constructed on, and lives on, the device thread
// (machine::DeviceLink) along with its session; SimulatorEngine lives on its
// own `hazor-sim-bridge` thread. So nothing here touches the engine directly
// except write(), which the engine serialises: powering the firmware up and
// down goes through SimulatorEngine::requestStart()/requestStop(), which post
// to the bridge thread, and the answers come back as the queued signals
// ready() and failed(). Deliberately no blocking-queued call in either
// direction -- a transport is not worth a deadlock, and stopping the firmware
// is the one call that can take seconds.
//
// The MAIN thread is on neither end of this any more. bytesReceived() travels
// bridge -> device, so the window's repaint is no longer in the way of the
// virtual machine's own `ok`s.
class SimulatorTransport : public ITransport {
    Q_OBJECT

public:
    explicit SimulatorTransport(QObject* parent = nullptr);
    ~SimulatorTransport() override;

    bool open(const TransportConfig& config) override;
    void close() override;
    bool isOpen() const override;
    qint64 write(const QByteArray& data) override;

private:
    void onEngineReady();
    void onEngineFailed(const QString& reason);
    void flushPending();

    QMetaObject::Connection m_outputConnection;
    QMetaObject::Connection m_readyConnection;
    QMetaObject::Connection m_failedConnection;
    // Bytes the session wrote while the firmware was still booting. Opening a
    // real serial port does not mean the board behind it has finished booting
    // either; holding them here means the session's conversation starts
    // against a controller that is actually listening, instead of racing the
    // settings the engine writes to bring it up.
    QByteArray m_pendingWrites;
    bool m_open = false;
    // The firmware has reported itself provisioned and listening. Kept HERE
    // rather than read off the engine: the engine's startup state belongs to
    // the engine's thread, and ready() is the one fact this side needs.
    bool m_ready = false;
};
