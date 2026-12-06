#pragma once

#include "ITransport.hpp"

// An in-memory transport with no I/O at all — the test double every GRBL/
// spooler/emulator test (phase 1 G.5, E.1) runs against instead of real
// hardware (AGENTS.md §1 / CAM-ARCHITECTURE.md §H). open()/close() just flip
// a flag; write() appends to a log a test can inspect; simulateReceive()
// lets a test (or, later, the MeerK40t emulator harness) push bytes back as
// if a device sent them.
class MockTransport : public ITransport {
    Q_OBJECT

public:
    explicit MockTransport(QObject* parent = nullptr);

    bool open(const TransportConfig& config) override;
    void close() override;
    bool isOpen() const override;
    qint64 write(const QByteArray& data) override;
    void flush() override;
    qint64 writeRealtime(const QByteArray& data) override;

    // Everything written since the last clearSent(), in call order — what a
    // GRBL/G-code golden-output test asserts against.
    const QByteArray& sentData() const { return m_sentData; }
    // Tracked separately from sentData(): a protocol session asserting its
    // realtime bytes (GRBL's '!'/'~'/'?') skipped the normal flow-control
    // window needs to see the two channels apart, not interleaved.
    const QByteArray& sentRealtimeData() const { return m_sentRealtimeData; }
    void clearSent();

    const TransportConfig& lastOpenConfig() const { return m_lastOpenConfig; }

    // How many times flush() has been called since the last clearSent(). A
    // session that flushed once per G-code line rather than once per burst
    // (ITransport::flush()) is a performance regression nothing else can
    // see, so this is how a test holds it.
    int flushCount() const { return m_flushCount; }

    // A PORT WHOSE KERNEL BUFFER IS FULL. 0 (the default) accepts every
    // write whole; anything else caps one write at that many bytes and
    // returns the short count, which is exactly what QSerialPort::write()
    // does under a saturated TX buffer and what GrblSession::pumpJobStream()
    // has to survive without corrupting its flow-control accounting.
    void setMaxWriteBytes(qint64 bytes) { m_maxWriteBytes = bytes; }
    // A COMPLETELY WEDGED PORT: write() returns 0 while remaining open.
    void setWriteStalled(bool stalled) { m_writeStalled = stalled; }

    // Test/emulator-harness-only entry points — a real transport's
    // equivalent is actual bytes arriving on the wire.
    void simulateReceive(const QByteArray& data);
    void simulateDisconnect(const QString& reason);
    void simulateError(const QString& message);

private:
    bool m_open = false;
    TransportConfig m_lastOpenConfig;
    QByteArray m_sentData;
    QByteArray m_sentRealtimeData;
    int m_flushCount = 0;
    qint64 m_maxWriteBytes = 0;
    bool m_writeStalled = false;
};
