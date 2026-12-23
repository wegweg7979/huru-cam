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

// ffmpeg's "no decoder found for: <codec>" rewritten into a sentence that says
// what to install. Fedora's ffmpeg (ffmpeg-free) decodes H.264 through
// libopenh264 but carries no HEVC decoder at all, and a current camera hands out
// H.265 by default -- so this is the one build difference a user hits in
// practice, and ffmpeg's own wording names the codec but never the fix. Every
// other line is returned unchanged: this is a diagnosis, not a log filter.
// Static and pure so it is tested against strings ffmpeg actually printed.
QString explainFailure(const QString &line);

// True for the "Error opening output file(s): …" lines that only restate a
// failure an earlier line already named. Measured: a codec the build cannot
// decode prints "Decoding requested, but no decoder found for: hevc" and then
// "Error opening output files: Invalid argument" -- showing the second hides the
// only actionable sentence.
bool isGenericWrapper(const QString &line);

// The one line to show from a batch of stderr lines: the first diagnosed one
// (explainFailure), else the last line that is not a generic wrapper. The tile
// and `huru-cam probe` both pick this way, so the same failure reads the same in
// the window and on the command line.
QString pickFailureLine(const QStringList &lines);

// "rtsp", "lavfi", "file", "" -- lowercased scheme, for the transport decision.
QString scheme(const QString &url);

// True when the URL can be handed to ffmpeg as an input at all (non-empty).
bool usable(const QString &url);

}  // namespace StreamArgs
