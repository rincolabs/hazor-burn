#pragma once

#include "machine/profile/TransportConfig.hpp"

#include <QObject>
#include <QByteArray>
#include <QString>

// Coarse reason a transport failed to open or dropped (feat-discovery-machine.md
// §4's "permission denied / porta ocupada / dispositivo indisponível" --
// distinguishing these is what lets the Add Machine wizard tell the user
// WHAT to fix instead of just "could not connect").
enum class TransportErrorKind { Unknown, PermissionDenied, Busy, NotFound, Disconnected };

// Bytes and connection lifecycle only — knows nothing about lasers, G-code,
// or any particular controller family (CAM-ARCHITECTURE.md §C.8). The same
// transport kind serves different controller families (TCP: GRBL and
// Ruida) and the same family serves different transports (GRBL: serial,
// TCP), which is exactly why protocol/flow-control (IDeviceSession, phase
// 1's GrblSession) is layered on TOP of this instead of folded into it.
class ITransport : public QObject {
    Q_OBJECT

public:
    explicit ITransport(QObject* parent = nullptr) : QObject(parent) {}
    ~ITransport() override = default;

    virtual bool open(const TransportConfig& config) = 0;
    virtual void close() = 0;
    virtual bool isOpen() const = 0;
    virtual qint64 write(const QByteArray& data) = 0;

    // PUTS A BURST ON THE WIRE, ONCE, after the caller has finished queuing
    // it. write() only hands the bytes to the transport; this is what asks
    // the transport to stop sitting on them.
    //
    // The split exists because the two kinds of caller want opposite things.
    // A single command (`$I`, a jog, a console line) is request/response with
    // a watchdog on the other side, so it must leave immediately -- those go
    // out through write()+flush() together. A JOB, though, writes 1-N lines
    // in one pass of GrblSession::pumpJobStream(), and flushing each of them
    // separately is one syscall and one kernel wake per G-code line at the
    // rate a raster retires them. So the pump writes the whole burst and
    // calls this exactly once on its way out.
    //
    // Default no-op: a transport with no buffer of its own (MockTransport)
    // has nothing to flush, and the call must stay free there.
    virtual void flush() {}

    // Classifies the error behind the most recent transportError/disconnected
    // signal. Default Unknown for transports that have no finer-grained
    // reason to offer (e.g. MockTransport, TcpTransport today).
    virtual TransportErrorKind lastErrorKind() const { return TransportErrorKind::Unknown; }

    // Out-of-band write for protocols with a bypass lane (GRBL realtime
    // bytes, which must skip the flow-control window entirely — §B.12).
    //
    // What "bypass" means here, precisely, because the earlier wording
    // promised more than any real transport can deliver: these bytes skip
    // the APPLICATION's queueing (IDeviceSession's character-counting
    // window — GrblSession never puts them in m_forwardBuffer) and are
    // handed to the link and flushed immediately, ahead of anything the
    // transport itself is still holding. They cannot skip bytes the OS or
    // the device driver has already accepted: a serial port's kernel FIFO
    // has no priority lane, so the worst-case delay for a `!` or a 0x18 is
    // one flow-control window of job bytes already in flight — ~127 bytes,
    // about 11 ms at 115200 baud. That bound is what makes a feed hold
    // usable; an unbounded app-side queue would not be.
    //
    // Defaults to the regular channel for a transport with nothing extra to
    // offer (MockTransport records the two lanes separately so a test can
    // tell them apart).
    virtual qint64 writeRealtime(const QByteArray& data) { return write(data); }

signals:
    void bytesReceived(QByteArray data);
    void disconnected(QString reason);
    void transportError(QString message);
};
