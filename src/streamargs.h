#pragma once

#include <QString>
#include <QStringList>

// The ffmpeg command line for one camera, plus the two small rules that keep a
// camera's URL out of logs and error text.
namespace StreamArgs {

// ffmpeg input arguments for `url`, decoding to MJPEG on stdout.
//
// The RTSP transport flag is added ONLY for rtsp:// / rtsps:// inputs: ffmpeg
// treats it as a private option of the RTSP demuxer and refuses the input when
// another demuxer is used ("Option rtsp_transport not found"), which makes test
// inputs such as lavfi:/file paths impossible otherwise.
QStringList ffmpeg(const QString &url, const QString &transport, int maxWidth = 1280,
                   int maxHeight = 720, int fps = 15);

// ffprobe arguments that report the first video stream as JSON.
QStringList ffprobe(const QString &url, const QString &transport, int timeoutSeconds = 8);

// The URL without its password, safe for a status line, a journal line or an
// errored ffmpeg line echoed into the window. Cameras are usually addressed as
// rtsp://admin:secret@host/..., so this is not cosmetic. Works anywhere in the
// string, not just at the start: ffmpeg's own error lines carry the URL
// mid-sentence, after "Error opening input file " and the like.
QString redact(const QString &url);

// "rtsp", "lavfi", "file", "" -- lowercased scheme, for the transport decision.
QString scheme(const QString &url);

// True when the URL can be handed to ffmpeg as an input at all (non-empty).
bool usable(const QString &url);

}  // namespace StreamArgs
