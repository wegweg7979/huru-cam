#pragma once

#include <QByteArray>
#include <QVector>

// Pulls whole JPEG frames out of the byte stream ffmpeg's mjpeg muxer writes.
//
// Why a pipe of JPEGs rather than Qt Multimedia: Qt's multimedia module needs its
// -devel package at build time, and its ffmpeg backend hides the RTSP transport
// choice that decides whether a camera works at all over Wi-Fi. Driving ffmpeg
// ourselves makes `-rtsp_transport tcp`, the low-delay flags and the reconnect
// policy ours. The price is that a pipe has no frame boundaries, so this class
// finds them by hand: SOI (FF D8) to EOI (FF D9).
//
// Only ffd8..ffd9 is enough for ffmpeg's MJPEG output -- there are no embedded
// thumbnails, which is the one thing that would put a second EOI inside a frame.
class MjpegParser {
public:
    // A camera that dies mid-frame must not grow the buffer forever. Anything
    // past this means the stream is not MJPEG at all, so the oldest bytes go.
    static constexpr int kMaxBuffer = 8 * 1024 * 1024;

    // Appends `chunk` and returns every frame that is now complete.
    QVector<QByteArray> feed(const QByteArray &chunk);

    void reset();

    int buffered() const { return int(m_buffer.size()); }

    // Bytes dropped because a single frame exceeded kMaxBuffer. Non-zero means
    // the input is not the MJPEG stream we expect; the UI never shows this, but
    // the tests prove the cap really caps.
    int dropped() const { return m_dropped; }

private:
    QByteArray m_buffer;
    int m_dropped = 0;
};
