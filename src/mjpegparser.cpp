#include "mjpegparser.h"

namespace {

constexpr char kMarkerHigh = char(0xFF);
constexpr char kSoiLow = char(0xD8);
constexpr char kEoiLow = char(0xD9);

// Index of the two-byte marker at or after `from`, or -1.
int findMarker(const QByteArray &buffer, char low, int from)
{
    const int last = buffer.size() - 2;
    for (int i = qMax(0, from); i <= last; ++i) {
        if (buffer.at(i) == kMarkerHigh && buffer.at(i + 1) == low)
            return i;
    }
    return -1;
}

}  // namespace

QVector<QByteArray> MjpegParser::feed(const QByteArray &chunk)
{
    QVector<QByteArray> frames;
    if (!chunk.isEmpty())
        m_buffer.append(chunk);

    while (true) {
        // Everything before the first SOI is noise (or a half marker); drop it so
        // the buffer always begins at a frame boundary.
        const int start = findMarker(m_buffer, kSoiLow, 0);
        if (start < 0) {
            // Keep a trailing 0xFF: it may be the first half of the next SOI.
            const bool trailingHigh = !m_buffer.isEmpty()
                && m_buffer.at(m_buffer.size() - 1) == kMarkerHigh;
            m_buffer = m_buffer.right(trailingHigh ? 1 : 0);
            break;
        }
        if (start > 0)
            m_buffer.remove(0, start);

        const int end = findMarker(m_buffer, kEoiLow, 2);
        if (end < 0) {
            // A frame is in flight. A camera that never finishes one must not
            // grow the buffer forever.
            if (m_buffer.size() > kMaxBuffer) {
                m_dropped += m_buffer.size();
                m_buffer.clear();
            }
            break;
        }

        frames.append(m_buffer.left(end + 2));
        m_buffer.remove(0, end + 2);
    }

    return frames;
}

void MjpegParser::reset()
{
    m_buffer.clear();
    m_dropped = 0;
}
