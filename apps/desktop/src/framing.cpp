// SPDX-License-Identifier: MPL-2.0

#include "framing.h"

#include <QtEndian>

namespace dirhatch {

QByteArray encodeFrame(const QByteArray &payload)
{
    Q_ASSERT(payload.size() <= MaxFrameSize);
    QByteArray frame(4, Qt::Uninitialized);
    qToBigEndian<quint32>(static_cast<quint32>(payload.size()), frame.data());
    frame.append(payload);
    return frame;
}

void FrameDecoder::append(const QByteArray &data)
{
    if (!m_error)
        m_buffer.append(data);
}

std::optional<QByteArray> FrameDecoder::next()
{
    if (m_error || m_buffer.size() < 4)
        return std::nullopt;
    const quint32 size = qFromBigEndian<quint32>(m_buffer.constData());
    if (size > MaxFrameSize) {
        m_error = true;
        m_buffer.clear();
        return std::nullopt;
    }
    if (m_buffer.size() < 4 + qsizetype(size))
        return std::nullopt;
    QByteArray frame = m_buffer.mid(4, size);
    m_buffer.remove(0, 4 + size);
    return frame;
}

} // namespace dirhatch
