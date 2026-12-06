#include "SerialTransport.hpp"

#include "DeviceDiscovery.hpp"

#include <QSerialPort>

SerialTransport::SerialTransport(QObject* parent)
    : ITransport(parent)
    , m_port(std::make_unique<QSerialPort>())
{
    connect(m_port.get(), &QSerialPort::readyRead, this, &SerialTransport::onReadyRead);
    // QSerialPort::errorOccurred fires NoError too on some platforms when a
    // pending error is cleared — only a real error is worth surfacing, and
    // only once (disconnected), not as a stream of transportError spam.
    connect(m_port.get(), &QSerialPort::errorOccurred, this,
            [this](QSerialPort::SerialPortError error) {
        if (error == QSerialPort::NoError) return;
        // Errors raised while we are deliberately tearing the port down
        // (close() sets this) are the teardown itself, not a fault the
        // session should report as a device error.
        if (m_closing) return;
        if (error == QSerialPort::UnsupportedOperationError && m_configuringLines) return;
        const QString message = m_port->errorString();
        emit transportError(message);
        const bool lostOpenPort = error == QSerialPort::ResourceError
            || error == QSerialPort::DeviceNotFoundError
#ifdef Q_OS_WIN
            // Unplugging a CH340/usbser adapter while open on Windows can
            // surface as ERROR_ACCESS_DENIED (PermissionError) on an active
            // handle instead of ResourceError.
            || (error == QSerialPort::PermissionError && m_port->isOpen())
#endif
            ;
        if (lostOpenPort) {
            close();
            emit disconnected(message);
        }
    });
}

// Destructor defined here (not = default in the header) so ~QSerialPort()
// only needs to be a complete type in this translation unit, matching
// unique_ptr's usual forward-declaration rule.
SerialTransport::~SerialTransport()
{
    m_closing = true;
    if (m_port) m_port->disconnect(this);
}

bool SerialTransport::open(const TransportConfig& config)
{
    if (m_port->isOpen())
        close();

    m_port->setPortName(normalizeSerialPortLocation(config.serialPort));

    // Spell the framing out rather than relying on QSerialPort's defaults:
    // 8N1 with no handshake is what GRBL expects and what LaserGRBL's
    // UsbSerial wrapper sets explicitly. NoFlowControl matters most --
    // a port left in hardware-handshake mode simply never transmits when
    // the board does not drive CTS, which looks exactly like "the machine
    // never answered".
    m_port->setBaudRate(config.baudRate);
    m_port->setDataBits(QSerialPort::Data8);
    m_port->setParity(QSerialPort::NoParity);
    m_port->setStopBits(QSerialPort::OneStop);
    m_port->setFlowControl(QSerialPort::NoFlowControl);

    if (!m_port->open(QIODevice::ReadWrite)) {
        emit transportError(m_port->errorString());
        return false;
    }

    // Re-apply after open: on Unix the settings above are only pushed to
    // termios at open time, and a driver that rejected one of them before
    // the fd existed would otherwise be left on whatever the previous user
    // of the device node configured.
    m_port->setBaudRate(config.baudRate);
    m_port->setFlowControl(QSerialPort::NoFlowControl);

#ifdef Q_OS_WIN
    // On Linux the kernel raises DTR and RTS automatically on tty open; on
    // Windows usbser.sys leaves DTR low after open()/NoFlowControl, which
    // makes native USB-CDC controllers (STM32/RP2040 grblHAL, ESP32-S3 USB,
    // etc.) drop all TX until the host asserts DTR. Setting DTR first and
    // then RTS matches Linux's steady state (both high) without ever passing
    // through the ESP32 two-transistor bootloader edge (EN rising while IO0
    // is low).
    m_configuringLines = true;
    m_port->setDataTerminalReady(true);
    m_port->setRequestToSend(true);
    if (m_port->error() == QSerialPort::UnsupportedOperationError)
        m_port->clearError();
    m_configuringLines = false;
#endif

    // Whatever the previous owner of this device node left in the kernel
    // buffers is not ours, and a half-line of it would be prepended to the
    // board's first real reply (GrblSession splits on '\n', so one stale
    // fragment corrupts the welcome banner and the handshake reads as
    // "connected but unrecognized"). LaserGRBL discards both directions on
    // open for the same reason.
    m_port->clear(QSerialPort::AllDirections);

    // On POSIX, DTR/RTS are deliberately NOT touched here. Linux raises both
    // when a tty is opened, which is what resets an Arduino-class board (DTR
    // through the auto-reset capacitor) -- unavoidable, and handled by
    // GrblSession waiting the board out instead. Clearing them afterwards
    // would be worse, not better: on an ESP32 the two lines drive EN and
    // GPIO0 through the standard two-transistor circuit, where both
    // asserted is the quiet state and changing only one of them (Qt has no
    // atomic "set both" call) is precisely the edge that forces a reset or
    // drops the chip into its bootloader.
    return true;
}

void SerialTransport::close()
{
    if (!m_port->isOpen()) return;
    m_closing = true;
    m_port->clear(QSerialPort::AllDirections);
    m_port->close();
    m_closing = false;
    emit disconnected(QStringLiteral("closed"));
}

bool SerialTransport::isOpen() const
{
    return m_port->isOpen();
}

// Queues the bytes and nothing else. QSerialPort would otherwise only push
// them out on the next event-loop turn, which is why there is a flush() --
// but WHEN to flush belongs to the caller, not here: a single command flushes
// itself immediately, while a job's burst of G-code lines is flushed once at
// the end of GrblSession::pumpJobStream() instead of once per line (see
// ITransport::flush()).
qint64 SerialTransport::write(const QByteArray& data)
{
    if (!m_port->isOpen()) return -1;
    return m_port->write(data);
}

void SerialTransport::flush()
{
    if (!m_port->isOpen()) return;
    m_port->flush();
}

// GRBL's realtime bytes ('!', '~', '?', 0x18) are single characters the
// firmware acts on from its serial ISR, outside the line buffer -- so the
// only thing this layer owes them is to not sit on them. ITransport's
// writeRealtime() was never overridden here, which left the separation it
// documents implemented by MockTransport alone, i.e. by the tests: a Stop
// in production went out through exactly the same path as a job line.
//
// The override is honest about what it can do (see ITransport's comment):
// it hands the bytes to QSerialPort ahead of any further job lines and
// flushes, so the only queue left in front of them is the kernel's --
// bounded by the flow-control window, ~11 ms at 115200. What it deliberately
// does NOT do is clear Qt's pending write buffer: the job bytes already
// there have been counted against grbl's RX window, and dropping them
// mid-line would leave the controller holding half a command.
//
// NOR DOES IT WAIT FOR THE BYTES TO LEAVE. It used to, with
// waitForBytesWritten(10) -- and that wait was the single most expensive
// thing on the device thread. While a job streams, the kernel's TX buffer is
// full of G-code essentially all the time, so the wait ran to its deadline
// on nearly every `?`: 10 ms per status poll in which readyRead could not be
// serviced and no further job line could be written, which at 115200 baud is
// most of a GRBL planner's worth of motion. It also made QSerialPort raise
// TimeoutError synchronously from inside the wait, so our own expired
// deadline had to be filtered out of errorOccurred to stop it reaching the
// operator as "Operation timed out" once a second. flush() alone hands the
// byte to the kernel, which is as far as this layer can take it anyway; a
// realtime byte that really did not arrive is the ack watchdog's to notice.
qint64 SerialTransport::writeRealtime(const QByteArray& data)
{
    if (!m_port->isOpen()) return -1;
    const qint64 written = m_port->write(data);
    m_port->flush();
    return written;
}

void SerialTransport::onReadyRead()
{
    emit bytesReceived(m_port->readAll());
}

TransportErrorKind SerialTransport::lastErrorKind() const
{
    switch (m_port->error()) {
        case QSerialPort::DeviceNotFoundError:
            return TransportErrorKind::NotFound;
        case QSerialPort::PermissionError:
#ifdef Q_OS_WIN
            // On Windows, CreateFileW on a COM port already held open by
            // another process fails with ERROR_ACCESS_DENIED, which Qt maps
            // to PermissionError with a locale-dependent OS string ("Access
            // is denied.", "Acesso negado.", ...). Standard users do not
            // need group permissions to open USB COM ports on Windows, so
            // PermissionError on open indicates the port is busy.
            return TransportErrorKind::Busy;
#else
            // Qt collapses two distinct OS conditions into one enum value
            // on Linux: no permission on the device node, and the device
            // node already held open by another process/session. Both
            // surface as PermissionError; errorString() is the only way
            // left to tell them apart.
            if (m_port->errorString().contains(QStringLiteral("lock"), Qt::CaseInsensitive)
                || m_port->errorString().contains(QStringLiteral("already"), Qt::CaseInsensitive)
                || m_port->errorString().contains(QStringLiteral("busy"), Qt::CaseInsensitive))
                return TransportErrorKind::Busy;
            return TransportErrorKind::PermissionDenied;
#endif
        case QSerialPort::ResourceError:
            return TransportErrorKind::Disconnected;
        default:
            return TransportErrorKind::Unknown;
    }
}
