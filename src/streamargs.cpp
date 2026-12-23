#include "streamargs.h"

#include <QRegularExpression>
#include <QUrl>

namespace {

bool isRtsp(const QString &scheme)
{
    return scheme == QLatin1String("rtsp") || scheme == QLatin1String("rtsps");
}

}  // namespace

QString StreamArgs::scheme(const QString &url)
{
    const int separator = url.indexOf(QStringLiteral("://"));
    if (separator > 0)
        return url.left(separator).toLower();
    // ffmpeg also accepts a bare path (a file) and pseudo-inputs such as
    // "lavfi:testsrc2=...", neither of which has a scheme separator.
    return QString();
}

bool StreamArgs::usable(const QString &url)
{
    const QString trimmed = url.trimmed();
    return !trimmed.isEmpty() && trimmed != QLatin1String("rtsp://");
}

QStringList StreamArgs::ffmpeg(const QString &url, const QString &transport, int maxWidth,
                               int maxHeight, int fps)
{
    QStringList arguments{
        QStringLiteral("-hide_banner"),
        QStringLiteral("-nostdin"),
        // Only the errors: a camera that is down prints a line we can show, and
        // the banner would otherwise be the last line the parser sees.
        QStringLiteral("-loglevel"), QStringLiteral("error"),
    };

    const QString kind = scheme(url);
    const bool rtsp = isRtsp(kind);
    // "Never buffer" is what makes a live view live, but on a local file it makes
    // ffmpeg read nothing at all (measured: zero frames, empty output) -- so it
    // belongs to network inputs only, not to test patterns or files.
    const bool network = rtsp || kind == QLatin1String("http") || kind == QLatin1String("https")
        || kind == QLatin1String("rtmp") || kind == QLatin1String("rtmps");
    if (network) {
        arguments << QStringLiteral("-fflags") << QStringLiteral("nobuffer")
                  << QStringLiteral("-flags") << QStringLiteral("low_delay");
    }

    if (rtsp) {
        // TCP survives Wi-Fi; UDP is the camera's default and drops frames on a
        // busy link. The socket timeout keeps a dead host from hanging forever.
        arguments << QStringLiteral("-rtsp_transport")
                  << (transport.compare(QLatin1String("udp"), Qt::CaseInsensitive) == 0
                          ? QStringLiteral("udp")
                          : QStringLiteral("tcp"))
                  << QStringLiteral("-timeout") << QStringLiteral("10000000");
    }

    // ffmpeg does not route "lavfi:expr" through a protocol: the lavfi demuxer is
    // selected with -f and takes the bare expression. That is how a test pattern
    // stands in for a camera, so it has to work everywhere a camera URL does.
    const bool lavfi = url.trimmed().startsWith(QLatin1String("lavfi:"));
    // A file or test pattern decodes as fast as the CPU allows, which is not what
    // a camera does; -re paces it to its own frame rate so a test camera behaves
    // like the real thing (and the fps readout means something).
    if (!network)
        arguments << QStringLiteral("-re");
    arguments << (lavfi ? QStringLiteral("-f") : QStringLiteral("-i"));
    if (lavfi) {
        arguments << QStringLiteral("lavfi") << QStringLiteral("-i")
                  << url.trimmed().mid(6);
    } else {
        arguments << url.trimmed();
    }
    // Video only. A security camera's audio is either absent or noise, and
    // decoding it would cost frames.
    arguments << QStringLiteral("-an") << QStringLiteral("-sn") << QStringLiteral("-dn");

    // Down-scale before encoding: a 4K camera would otherwise hand this app 25
    // MB per frame to decode and upload. min(iw/ih) keeps a small camera at its
    // native size -- a bare scale=1280:720 with decrease would *upscale* a
    // 320x240 doorbell to 960x720 (measured), tripling the pixels for nothing.
    // force_divisible_by=2 keeps the MJPEG encoder's yuvj420p happy on odd
    // camera dimensions, and fps caps a 30 fps camera at a rate a monitoring
    // wall actually needs.
    const QString scale = QStringLiteral(
        "scale='min(%1,iw)':'min(%2,ih)':force_original_aspect_ratio=decrease:"
        "force_divisible_by=2,fps=%3")
                              .arg(maxWidth)
                              .arg(maxHeight)
                              .arg(fps);
    arguments << QStringLiteral("-vf") << scale
              << QStringLiteral("-q:v") << QStringLiteral("5")
              << QStringLiteral("-c:v") << QStringLiteral("mjpeg")
              // Cameras hand us limited-range yuv420p, and ffmpeg's MJPEG encoder
              // refuses it ("Non full-range YUV is non-standard") -- which shows
              // up as an encoder that opens and then encodes zero frames. Forcing
              // the JPEG colour range is what makes a real camera's H.264 decode.
              << QStringLiteral("-pix_fmt") << QStringLiteral("yuvj420p")
              << QStringLiteral("-f") << QStringLiteral("mjpeg")
              << QStringLiteral("pipe:1");
    return arguments;
}

QStringList StreamArgs::ffprobe(const QString &url, const QString &transport, int timeoutSeconds)
{
    QStringList arguments{
        QStringLiteral("-hide_banner"),
        QStringLiteral("-v"), QStringLiteral("error"),
    };

    if (isRtsp(scheme(url))) {
        arguments << QStringLiteral("-rtsp_transport")
                  << (transport.compare(QLatin1String("udp"), Qt::CaseInsensitive) == 0
                          ? QStringLiteral("udp")
                          : QStringLiteral("tcp"))
                  << QStringLiteral("-timeout")
                  << QString::number(qMax(1, timeoutSeconds) * 1000000);
    }

    arguments << QStringLiteral("-select_streams") << QStringLiteral("v:0")
              << QStringLiteral("-show_entries")
              << QStringLiteral("stream=codec_name,width,height,avg_frame_rate")
              << QStringLiteral("-of") << QStringLiteral("json")
              << url.trimmed();
    return arguments;
}

QString StreamArgs::redact(const QString &url)
{
    // Locate every "scheme://user:password@" anywhere in the string and replace
    // the password with "***", keeping the user. QUrl would be tidier but it
    // normalises the rest of the URL (paths, query), and this string may be
    // ffmpeg error text rather than a URL at all ("Error opening input file
    // rtsp://admin:secret@host/..." -- measured), so the match must not be
    // anchored to the start. The authority segment is greedy up to the last
    // "@" before the first "/", so a password containing an unencoded "@"
    // ("p@ss") is hidden whole instead of leaking its tail.
    static const QRegularExpression credentials(
        QStringLiteral(R"re(([A-Za-z][A-Za-z0-9+.-]*://)([^/\s'"]*)@)re"));

    QString redacted;
    int last = 0;
    QRegularExpressionMatchIterator matches = credentials.globalMatch(url);
    while (matches.hasNext()) {
        const QRegularExpressionMatch match = matches.next();
        redacted.append(url.mid(last, match.capturedStart() - last));
        const QString userInfo = match.captured(2);
        const int colon = userInfo.indexOf(QLatin1Char(':'));
        redacted.append(match.captured(1));
        redacted.append(colon < 0 ? userInfo
                                  : userInfo.left(colon) + QStringLiteral(":***"));
        redacted.append(QLatin1Char('@'));
        last = match.capturedEnd();
    }
    redacted.append(url.mid(last));
    return redacted;
}

QString StreamArgs::explainFailure(const QString &line)
{
    // Captured from Fedora 45's ffmpeg-free (9.0.3) decoding an HEVC file:
    //   [vist#0:0/hevc @ 0x55...] Decoding requested, but no decoder found for: hevc
    // (CameraStream drops the "[tag] " prefix before it gets here.) The word
    // "hevc" is the only actionable part of that line, and only if you already
    // know which ffmpeg builds carry the decoder.
    static const QRegularExpression missingDecoder(
        QStringLiteral(R"re(no decoder found for:?\s*([A-Za-z0-9_]+))re"));
    const QRegularExpressionMatch match = missingDecoder.match(line);
    if (!match.hasMatch())
        return line;
    return QStringLiteral(
               "this ffmpeg has no %1 decoder — set the camera to H.264 or install a "
               "full ffmpeg (RPM Fusion)")
        .arg(match.captured(1).toUpper());
}

bool StreamArgs::isGenericWrapper(const QString &line)
{
    // Only the two errno-shaped tails are generic. "Error opening output file
    // /x.png: Permission denied" is a real cause and must be shown.
    if (!line.startsWith(QLatin1String("Error opening output file")))
        return false;
    return line.contains(QLatin1String("Invalid argument"))
        || line.contains(QLatin1String("Nothing was written"));
}

QString StreamArgs::pickFailureLine(const QStringList &lines)
{
    QString last;
    QString lastAny;
    for (const QString &raw : lines) {
        const QString line = raw.trimmed();
        if (line.isEmpty())
            continue;
        lastAny = line;
        const QString explained = explainFailure(line);
        if (explained != line)
            return explained;
        if (!isGenericWrapper(line))
            last = line;
    }
    // A batch made only of wrappers still needs one line to show.
    return last.isEmpty() ? lastAny : last;
}
