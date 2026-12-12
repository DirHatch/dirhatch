// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QByteArray>

#include <optional>

namespace dirhatch {

// Same limit as the core. Larger data must be sent in pages.
inline constexpr qsizetype MaxFrameSize = 16 * 1024 * 1024;

// Prefixes payload with its size as a 4-byte big-endian integer.
QByteArray encodeFrame(const QByteArray &payload);

// Splits a byte stream back into frames. Feed it with append() and take
// complete frames with next().
class FrameDecoder
{
public:
    void append(const QByteArray &data);

    // Returns the next complete frame, or nothing if more data is needed or
    // the stream is broken.
    std::optional<QByteArray> next();

    // True after a frame larger than MaxFrameSize was announced. The stream
    // cannot be trusted after that.
    bool hasError() const { return m_error; }

private:
    QByteArray m_buffer;
    bool m_error = false;
};

} // namespace dirhatch
