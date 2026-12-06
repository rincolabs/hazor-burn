#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QMetaType>
#include <QMutex>
#include <QString>

#include <vector>

// Declared here rather than in IDeviceSession.hpp (where it used to live)
// because the log is what a line is FOR, and the session's header includes
// this one to reach it.
enum class DeviceConsoleMessageKind { Sent, Response, Info, Error };

// THE DEVICE'S PROTOCOL TRAFFIC AS TELEMETRY: a bounded ring the session
// WRITES and a view READS on its own clock.
//
// Why this is a buffer and not one more signal. A raster job produces a
// line and an `ok` per pixel -- hundreds a second -- and every synchronous
// observer of that lane is a brake on the machine, because the observer
// sits INSIDE grbl's flow control: GrblSession::handleLine() reports a line
// before it reaches popForwardBufferFront(), so the next G-code line does
// not leave the port until every connected slot has returned. A console
// that re-laid out its QTextDocument there once took a live raster from
// ~100 lines/s down to 2.5, starved the controller's planner, and left the
// head dwelling 0.1 mm at a time with the laser still commanded on.
//
// So the contract is inverted and bounded. push() is O(1), allocates only
// the line itself -- and once the ring has filled, usually not even that
// (see push()) -- and calls nobody. Capacity is fixed, and the OLDEST
// events are dropped when a reader cannot keep up -- counted, so the
// reader can say how many it missed instead of silently showing a lie. A
// console is allowed to lose lines; a laser is not allowed to stall.
//
// NOTHING HERE FORMATS ANYTHING. An entry is epoch milliseconds plus the
// UTF-8 bytes that arrived, because both of the conversions this used to do
// per line -- QTime::currentTime() (a timezone resolution, which on glibc
// takes a global lock) and UTF-8 -> UTF-16 -- are work the device thread
// was doing on behalf of a view that is usually closed. Both now happen on
// the UI thread, for the twenty lines actually on screen.
//
// Deliberately NOT a QObject: a model with a signal on it grows slots, and
// a slot on this is the very thing the buffer exists to prevent. Readers
// poll (see ConsolePanel) -- a view that is not on screen then costs
// nothing at all.
//
// THREADS. The session writes from the device thread (DeviceLink) while a
// view reads from the UI thread, and the application pushes its own notices
// (a refusal, "Disconnected") from the UI thread as well -- two producers
// and a consumer, so the ring needs a lock. A mutex rather than a lock-free
// SPSC ring because every critical section on the WRITER side is the O(1)
// push above: it can be blocked only by a reader mid-copy, and every read
// is bounded -- pollSummary() copies nothing, readFrom() takes at most
// kMaxReadBatch entries per call, and the one copy proportional to the
// capacity is the snapshot() a panel takes when it is shown. Swapping a
// brake for a lock would miss the point of this class; a few microseconds
// of mutual exclusion is not one.
class DeviceConsoleLog {
public:
    struct Event {
        quint64 sequence = 0;
        // Milliseconds since the Unix epoch, from std::chrono's
        // system_clock -- a vDSO read with no syscall and no lock, unlike
        // the QTime::currentTime() this used to be. Turned into a clock
        // reading by whoever draws it.
        qint64 timestampMs = 0;
        DeviceConsoleMessageKind kind = DeviceConsoleMessageKind::Info;
        // UTF-8, the encoding the wire uses. Half the memory of the QString
        // this used to be, and -- the point -- no transcode on the device
        // thread for a line nobody may ever read.
        QByteArray text;
    };

    // What a reader that may be OFF SCREEN needs, and nothing else: how far
    // the log has got and how many errors it still holds. One lock, no
    // copies, no allocation -- so a closed ConsolePanel's 10 Hz tick costs
    // two loads instead of a batch of events it would throw away.
    struct PollSummary {
        quint64 head = 0;
        int errorCount = 0;
    };

    // The default matches what the console used to keep, so a job's worth
    // of traffic still fits the window an operator scrolls back through.
    explicit DeviceConsoleLog(int capacity = 5000);

    // How many entries one readFrom() may hand back. A burst bigger than
    // this is drained over several ticks instead of holding m_mutex -- and
    // with it the device thread -- for the whole copy.
    static constexpr int kMaxReadBatch = 512;

    // THE HOT OVERLOAD: the bytes as they arrived, no QString anywhere.
    void push(DeviceConsoleMessageKind kind, QByteArrayView text);
    // Exactly the one above. Spelled out because a QByteArray converts
    // implicitly to BOTH QByteArrayView and QString, so without an exact
    // match for it `push(kind, someByteArray)` is ambiguous -- and the
    // caller that writes it means the byte path every time.
    void push(DeviceConsoleMessageKind kind, const QByteArray& text)
    {
        push(kind, QByteArrayView(text));
    }
    // For the application's own notices, which are composed as text.
    void push(DeviceConsoleMessageKind kind, const QString& text);
    // Clears the retained window and returns the post-clear cursor (m_head at
    // the moment of clear) under the same lock, so a caller does not race a
    // second lock to learn where the next read starts.
    quint64 clear();

    PollSummary pollSummary() const;

    // One past the newest event -- where a reader that wants only what
    // happens from now on starts its cursor.
    quint64 head() const;
    // Oldest event still readable. A cursor below this has missed
    // something -- either the ring wrapped past it or the log was cleared.
    quint64 oldest() const;
    // Total events evicted before any reader asked for them; monotonic.
    quint64 dropped() const;
    // Fixed at construction, so this one needs no lock.
    int capacity() const { return static_cast<int>(m_ring.size()); }
    int size() const;
    // Errors among the events STILL HELD, so a badge counts what the log
    // can actually show.
    int errorCount() const;

    // Everything from `cursor` on that is still held, oldest first, with
    // `cursor` advanced past it -- at most `maxCount` entries, so a caller
    // that is behind catches up over several calls. `lost` (optional) is how
    // many events fell out of the ring between `cursor` and what came back.
    std::vector<Event> readFrom(quint64& cursor, quint64* lost = nullptr,
                                int maxCount = kMaxReadBatch) const;
    // The whole retained window, for a reader that has to draw from
    // scratch (a filter change, a panel just shown).
    std::vector<Event> snapshot() const;

private:
    // Both assume the caller holds m_mutex -- readFrom() and snapshot()
    // share one read, and oldest() is called from inside it.
    const Event& at(quint64 sequence) const;
    quint64 oldestLocked() const;
    std::vector<Event> readFromLocked(quint64& cursor, quint64* lost, int maxCount) const;
    // The one writer, shared by both push() overloads.
    void pushLocked(DeviceConsoleMessageKind kind, QByteArrayView text, qint64 timestampMs);

    // Guards everything below. Mutable so the const readers can take it.
    mutable QMutex m_mutex;

    std::vector<Event> m_ring; // indexed by sequence % capacity
    quint64 m_head = 0;        // total ever pushed; sequence numbers never repeat
    // Where the readable window starts because of a clear(), as opposed to
    // because the ring wrapped. clear() cannot rewind m_head without
    // landing a reader's cursor back inside live data, so it moves this
    // instead -- see clear().
    quint64 m_oldestValid = 0;
    quint64 m_dropped = 0;
    int m_errorCount = 0;
};

Q_DECLARE_METATYPE(DeviceConsoleMessageKind)
