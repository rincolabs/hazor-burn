#include "SimulatorTransport.hpp"

#include "machine/simulator/SimulatorEngine.hpp"

SimulatorTransport::SimulatorTransport(QObject* parent) : ITransport(parent) {}

SimulatorTransport::~SimulatorTransport()
{
    close();
}

// Opens optimistically and reports the outcome asynchronously, which is the
// one shape available across a thread boundary: whether the firmware can be
// had at all is a question only the engine's thread can answer. A refusal
// (an offline Preview holds the one instance) or a failure to boot arrives as
// failed() and is turned into disconnected() below -- which GrblSession
// already treats as "this connection is over, here is why".
bool SimulatorTransport::open(const TransportConfig& /*config*/)
{
    // Nothing in TransportConfig applies: there is no port, host or baud rate
    // to honour. The firmware's own settings live in its EEPROM file, which
    // the engine owns.
    if (m_open)
        return true;

    SimulatorEngine& engine = SimulatorEngine::instance();

    m_pendingWrites.clear();
    m_ready = false;
    // Queued by construction (the engine is on another thread), so none of
    // these can re-enter this function.
    m_outputConnection = connect(&engine, &SimulatorEngine::bytesReceived,
                                 this, &ITransport::bytesReceived);
    m_readyConnection = connect(&engine, &SimulatorEngine::ready,
                                this, &SimulatorTransport::onEngineReady);
    m_failedConnection = connect(&engine, &SimulatorEngine::failed,
                                 this, &SimulatorTransport::onEngineFailed);

    m_open = true;
    // Boots it, or -- for a firmware a previous session left up -- re-states
    // its readiness, which is what onEngineReady() is waiting for.
    SimulatorEngine::requestStart();

    return true;
}

void SimulatorTransport::close()
{
    if (!m_open)
        return;

    m_open = false;
    m_ready = false;
    m_pendingWrites.clear();
    disconnect(m_outputConnection);
    disconnect(m_readyConnection);
    disconnect(m_failedConnection);
    // Powers the virtual controller down, the way closing the port on a board
    // that loses power would: the next open() gets a fresh boot, banner and
    // all, rather than a controller holding state from a previous job. Posted
    // to the engine's thread, and ordered there against the requestStart() of
    // any immediately following reconnect, because both go down the same queue.
    SimulatorEngine::requestStop();

    emit disconnected(QStringLiteral("closed"));
}

bool SimulatorTransport::isOpen() const
{
    return m_open;
}

qint64 SimulatorTransport::write(const QByteArray& data)
{
    if (!m_open)
        return -1;

    if (!m_ready) {
        m_pendingWrites.append(data);
        return data.size();
    }

    return SimulatorEngine::instance().write(data);
}

void SimulatorTransport::onEngineReady()
{
    if (!m_open)
        return;

    m_ready = true;
    flushPending();
}

// The engine could not hand the firmware over, or it died bringing it up.
// Reported as a dropped link rather than as a bare transportError: a
// transport error leaves GrblSession polling out its whole connect timeout,
// while disconnected() ends the attempt now and carries the reason to the
// operator. Both go out, in that order, so a listener watching only for
// errors still sees one.
void SimulatorTransport::onEngineFailed(const QString& reason)
{
    if (!m_open)
        return;

    m_open = false;
    m_ready = false;
    m_pendingWrites.clear();
    disconnect(m_outputConnection);
    disconnect(m_readyConnection);
    disconnect(m_failedConnection);

    emit transportError(reason);
    emit disconnected(reason);
}

void SimulatorTransport::flushPending()
{
    if (!m_open || m_pendingWrites.isEmpty())
        return;

    const QByteArray pending = std::move(m_pendingWrites);
    m_pendingWrites.clear();
    SimulatorEngine::instance().write(pending);
}

// writeRealtime() is deliberately NOT overridden. ITransport's bypass lane
// exists because a serial port's kernel FIFO has no priority channel, so a `!`
// can sit behind up to a flow-control window of job bytes. Here the firmware
// pulls bytes straight out of the ring and recognises realtime commands as it
// receives them, ahead of its line buffer -- the same place real grblHAL does.
// There is no queue in front of it to skip, so the base class's "send it down
// the regular channel" is already the fastest path.
