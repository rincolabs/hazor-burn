#include "MockTransport.hpp"

#include <algorithm>

MockTransport::MockTransport(QObject* parent)
    : ITransport(parent)
{}

bool MockTransport::open(const TransportConfig& config)
{
    m_lastOpenConfig = config;
    m_open = true;
    return true;
}

void MockTransport::close()
{
    if (!m_open) return;
    m_open = false;
    emit disconnected(QStringLiteral("closed"));
}

bool MockTransport::isOpen() const
{
    return m_open;
}

qint64 MockTransport::write(const QByteArray& data)
{
    if (!m_open) return -1;
    if (m_writeStalled) return 0;
    const qint64 accepted = m_maxWriteBytes > 0
        ? std::min<qint64>(m_maxWriteBytes, data.size())
        : data.size();
    m_sentData.append(data.left(accepted));
    return accepted;
}

void MockTransport::flush()
{
    if (!m_open) return;
    ++m_flushCount;
}

qint64 MockTransport::writeRealtime(const QByteArray& data)
{
    if (!m_open) return -1;
    m_sentRealtimeData.append(data);
    return data.size();
}

void MockTransport::clearSent()
{
    m_sentData.clear();
    m_sentRealtimeData.clear();
    m_flushCount = 0;
}

void MockTransport::simulateReceive(const QByteArray& data)
{
    if (!m_open) return;
    emit bytesReceived(data);
}

void MockTransport::simulateDisconnect(const QString& reason)
{
    m_open = false;
    emit disconnected(reason);
}

void MockTransport::simulateError(const QString& message)
{
    emit transportError(message);
}
