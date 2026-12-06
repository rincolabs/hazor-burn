#include "DeviceConsoleLog.hpp"

#include <algorithm>
#include <chrono>

namespace {

// Deliberately not QTime::currentTime() / QDateTime::currentMSecsSinceEpoch():
// the first resolves the LOCAL time zone, which glibc does behind a global
// lock (__tz_convert), once per protocol line, on the device thread, inside
// grbl's flow control. This is a CLOCK_REALTIME read through the vDSO -- no
// syscall, no lock -- and the zone conversion happens once per line that is
// actually drawn, on the UI thread.
qint64 nowMs()
{
    using namespace std::chrono;
    return static_cast<qint64>(
        duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count());
}

} // namespace

DeviceConsoleLog::DeviceConsoleLog(int capacity)
    : m_ring(static_cast<size_t>(std::max(1, capacity)))
{
}

const DeviceConsoleLog::Event& DeviceConsoleLog::at(quint64 sequence) const
{
    return m_ring[static_cast<size_t>(sequence % m_ring.size())];
}

quint64 DeviceConsoleLog::oldestLocked() const
{
    const quint64 cap = m_ring.size();
    const quint64 wrapped = m_head > cap ? m_head - cap : 0;
    return std::max(wrapped, m_oldestValid);
}

DeviceConsoleLog::PollSummary DeviceConsoleLog::pollSummary() const
{
    QMutexLocker locker(&m_mutex);
    return PollSummary{m_head, m_errorCount};
}

quint64 DeviceConsoleLog::head() const
{
    QMutexLocker locker(&m_mutex);
    return m_head;
}

quint64 DeviceConsoleLog::oldest() const
{
    QMutexLocker locker(&m_mutex);
    return oldestLocked();
}

quint64 DeviceConsoleLog::dropped() const
{
    QMutexLocker locker(&m_mutex);
    return m_dropped;
}

int DeviceConsoleLog::size() const
{
    QMutexLocker locker(&m_mutex);
    return static_cast<int>(m_head - oldestLocked());
}

int DeviceConsoleLog::errorCount() const
{
    QMutexLocker locker(&m_mutex);
    return m_errorCount;
}

// O(1) and silent. The slot being overwritten is the one being evicted, so
// its error (if any) leaves the count with it -- the badge then reports
// what the log can still show rather than a total that drifts away from it.
void DeviceConsoleLog::pushLocked(DeviceConsoleMessageKind kind, QByteArrayView text,
                                  qint64 timestampMs)
{
    const quint64 cap = m_ring.size();
    Event& slot = m_ring[static_cast<size_t>(m_head % cap)];
    // The slot about to be overwritten holds sequence m_head - cap, and
    // that is a real eviction only if a reader could still have asked for
    // it: after a clear() the slot is blank and nothing is being lost.
    const bool evicting = m_head >= cap && (m_head - cap) >= m_oldestValid;
    if (evicting) {
        if (slot.kind == DeviceConsoleMessageKind::Error) --m_errorCount;
        ++m_dropped;
    }

    slot.sequence = m_head;
    slot.timestampMs = timestampMs;
    slot.kind = kind;
    // assign() rather than a fresh QByteArray: a slot nobody is holding a
    // copy of keeps the buffer it already has, so once the ring has filled
    // a stream of `ok`s allocates NOTHING at all. (A reader that copied the
    // event out shares the buffer, and the assign detaches -- which is the
    // same allocation the old code did unconditionally.)
    slot.text.assign(text);
    if (kind == DeviceConsoleMessageKind::Error) ++m_errorCount;
    ++m_head;
}

void DeviceConsoleLog::push(DeviceConsoleMessageKind kind, QByteArrayView text)
{
    // Read before the lock: the clock is the one part of a push that does
    // not need mutual exclusion, and keeping it outside shortens the window
    // a reader can block the device thread for.
    const qint64 timestampMs = nowMs();
    QMutexLocker locker(&m_mutex);
    pushLocked(kind, text, timestampMs);
}

void DeviceConsoleLog::push(DeviceConsoleMessageKind kind, const QString& text)
{
    const QByteArray utf8 = text.toUtf8();
    const qint64 timestampMs = nowMs();
    QMutexLocker locker(&m_mutex);
    pushLocked(kind, utf8, timestampMs);
}

quint64 DeviceConsoleLog::clear()
{
    QMutexLocker locker(&m_mutex);

    // The ring keeps its capacity; only the contents and the counters go.
    // m_head is NOT rewound: a reader holding a cursor must not have it
    // land back inside live data, and a sequence number that never repeats
    // is what makes that impossible.
    for (Event& event : m_ring) event = Event{};
    m_dropped = 0;
    m_errorCount = 0;
    m_oldestValid = m_head;
    return m_head;
}

std::vector<DeviceConsoleLog::Event> DeviceConsoleLog::readFromLocked(quint64& cursor,
                                                                      quint64* lost,
                                                                      int maxCount) const
{
    const quint64 first = oldestLocked();
    quint64 missed = 0;
    if (cursor < first) {
        missed = first - cursor;
        cursor = first;
    }
    if (lost) *lost = missed;

    std::vector<Event> out;
    if (cursor >= m_head) return out;
    // Capped so one tick of a reader that fell a long way behind cannot
    // hold the mutex -- and with it the device thread's next push() -- for
    // thousands of copies. What is left stays in the ring and comes back on
    // the reader's next call.
    const quint64 available = m_head - cursor;
    const quint64 take = maxCount > 0
        ? std::min<quint64>(available, static_cast<quint64>(maxCount)) : available;
    const quint64 last = cursor + take;
    out.reserve(static_cast<size_t>(take));
    for (quint64 sequence = cursor; sequence < last; ++sequence)
        out.push_back(at(sequence));
    cursor = last;
    return out;
}

std::vector<DeviceConsoleLog::Event> DeviceConsoleLog::readFrom(quint64& cursor, quint64* lost,
                                                                int maxCount) const
{
    QMutexLocker locker(&m_mutex);
    return readFromLocked(cursor, lost, maxCount);
}

std::vector<DeviceConsoleLog::Event> DeviceConsoleLog::snapshot() const
{
    QMutexLocker locker(&m_mutex);
    quint64 cursor = 0;
    // The whole retained window by definition -- a cap here would silently
    // truncate the redraw it exists for.
    return readFromLocked(cursor, nullptr, 0);
}
