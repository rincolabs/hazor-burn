#pragma once

#include "ITransport.hpp"

#include <memory>

class QSerialPort;

// A thin ITransport adapter over QSerialPort (CAM-ARCHITECTURE.md §C.8,
// §D.1) — GRBL's primary transport (§B.12). Owns no protocol knowledge:
// GrblSession (phase 1, not yet built) reads bytesReceived() and decides
// what they mean.
class SerialTransport : public ITransport {
    Q_OBJECT

public:
    explicit SerialTransport(QObject* parent = nullptr);
    ~SerialTransport() override;

    bool open(const TransportConfig& config) override;
    void close() override;
    bool isOpen() const override;
    qint64 write(const QByteArray& data) override;
    void flush() override;
    qint64 writeRealtime(const QByteArray& data) override;
    TransportErrorKind lastErrorKind() const override;

private:
    void onReadyRead();

    std::unique_ptr<QSerialPort> m_port;
    // Set only for the duration of close(): closing a port raises
    // errorOccurred on some drivers, and reporting our own teardown as a
    // transport fault made every deliberate disconnect look like a failure.
    bool m_closing = false;
    // Set only while asserting DTR/RTS on Windows after open(): some virtual
    // COM drivers reject modem-control ioctls with UnsupportedOperationError,
    // which is harmless and must not surface as a transport fault.
    bool m_configuringLines = false;
};
