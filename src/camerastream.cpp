#include "camerastream.h"

#include "streamargs.h"

#include <QCoreApplication>
#include <QDebug>
#include <QFile>
#include <QImage>
#include <QRandomGenerator>

namespace {

// 2 s, 4 s, 8 s, 16 s, then every 30 s. Long enough not to hammer a camera that
// is rebooting, short enough that a camera that comes back is on screen again
// before the user wonders whether the app noticed.
constexpr int kFirstRetryMs = 2000;
constexpr int kMaxRetryMs = 30000;
// A camera that has sent nothing for this long is not paused -- it is gone.
constexpr int kStaleMs = 15000;
constexpr int kStatsMs = 500;
constexpr int kFpsWindowMs = 2000;
// A stream must stay live this long before the retry ladder resets.
constexpr qint64 kStableLiveMs = 5000;
// Grace after SIGTERM before SIGKILL, then the SIGKILL repeat interval while
// a child ignores everything.
constexpr int kTerminateGraceMs = 400;
constexpr int kKillRetryMs = 1000;

}  // namespace

CameraStream::CameraStream(QObject *parent)
    : QObject(parent)
{
    m_retryTimer.setSingleShot(true);
    connect(&m_retryTimer, &QTimer::timeout, this, &CameraStream::spawn);

    m_killTimer.setSingleShot(true);
    connect(&m_killTimer, &QTimer::timeout, this, [this] {
        if (m_process.state() == QProcess::NotRunning) {
            m_stopping = false;
            m_killSent = false;
            return;
        }
        // Still here after the grace period (or after a previous SIGKILL):
        // insist, and keep insisting once a second until the exit arrives.
        // onFinished stops this timer and decides what happens next.
        m_process.kill();
        m_killSent = true;
        m_killTimer.start(kKillRetryMs);
    });

    m_staleTimer.setSingleShot(true);
    m_staleTimer.setInterval(kStaleMs);
    connect(&m_staleTimer, &QTimer::timeout, this, [this] {
        if (m_process.state() == QProcess::NotRunning)
            return;
        // Either the connection is stuck (ffmpeg is still trying) or a live
        // stream has gone silent without closing. Both are cleared the same way:
        // take the process down and let the retry path start a fresh one.
        m_stderrLine = m_state == State::Live ? tr("stream went quiet")
                                              : tr("no answer from the camera");
        m_killing = true;
        m_pendingStart = false;
        m_stopping = true;
        m_killSent = true;
        m_process.kill();
        m_killTimer.start(kKillRetryMs);
        scheduleRetry(m_stderrLine);
    });

    m_statsTimer.setInterval(kStatsMs);
    connect(&m_statsTimer, &QTimer::timeout, this, [this] {
        // Prune as well as emit: without this a stream that goes quiet keeps
        // showing its last fps (and resolution) until the stale watchdog
        // fires, looking live while it is frozen.
        const bool hadFrames = !m_frameTimes.isEmpty();
        pruneFrameTimes(m_clock.isValid() ? m_clock.elapsed() : 0);
        if (hadFrames)
            emit statsChanged();
    });

    connect(&m_process, &QProcess::readyReadStandardOutput, this, [this] {
        const QByteArray chunk = m_process.readAllStandardOutput();
        // Draining above is enough for a child already being taken down:
        // its remaining frames belong to the old incarnation.
        if (m_killing)
            return;
        const QVector<QByteArray> frames = m_parser.feed(chunk);
        // Decode only the newest frame in the batch. After any stall the pipe
        // holds a backlog of stale frames; decoding and painting every one of
        // them is pure waste and grows the display latency instead of
        // draining it. The skipped ones still count toward fps.
        for (int i = 0; i < frames.size(); ++i) {
            if (i + 1 < frames.size()) {
                recordFrameTime(m_clock.isValid() ? m_clock.elapsed() : 0);
                continue;
            }
            const QImage image = QImage::fromData(frames.at(i), "JPG");
            if (!image.isNull())
                onFrame(image);
        }
    });
    connect(&m_process, &QProcess::readyReadStandardError, this, &CameraStream::onStandardError);
    connect(&m_process, &QProcess::finished, this, &CameraStream::onFinished);
    connect(&m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return;
        m_killTimer.stop();
        m_pendingStart = false;
        m_stopping = false;
        m_killSent = false;
        m_killing = false;
        scheduleRetry(tr("ffmpeg could not be started — is it installed?"));
    });
}

CameraStream::~CameraStream()
{
    m_wantRunning = false;
    m_pendingStart = false;
    cancelRetry();
    m_staleTimer.stop();
    m_statsTimer.stop();
    // The kill timer must not fire into a half-destroyed object. Destruction
    // is the one place a synchronous wait remains: there is no event loop
    // left to deliver the asynchronous exit to.
    m_killTimer.stop();
    // Disconnect before the wait below: QProcess::waitForFinished() emits
    // finished(), so without this onFinished() re-enters while the object is
    // being torn down -- the "quits fine unless something is playing" crash of
    // this app family. The flags above already make every handler bail; this is
    // what makes them unreachable in the first place.
    m_process.disconnect(this);
    m_killTimer.disconnect(this);
    m_retryTimer.disconnect(this);
    m_staleTimer.disconnect(this);
    m_statsTimer.disconnect(this);
    if (m_process.state() != QProcess::NotRunning) {
        m_killing = true;
        m_process.terminate();
        if (!m_process.waitForFinished(400)) {
            m_process.kill();
            m_process.waitForFinished(1000);
        }
    }
}

QString CameraStream::state() const
{
    switch (m_state) {
    case State::Idle:
        return QStringLiteral("idle");
    case State::Connecting:
        return QStringLiteral("connecting");
    case State::Live:
        return QStringLiteral("live");
    case State::Retrying:
        return QStringLiteral("retrying");
    case State::Stopped:
        return QStringLiteral("stopped");
    }
    return QStringLiteral("idle");
}

QString CameraStream::resolution() const
{
    if (m_lastFrame.isNull())
        return QString();
    return QStringLiteral("%1×%2").arg(m_lastFrame.width()).arg(m_lastFrame.height());
}

void CameraStream::configure(const Camera &camera)
{
    const bool nameChangedNow = camera.name != m_camera.name;
    const bool urlChangedNow = camera.url != m_camera.url;
    stop();
    m_camera = camera;
    if (nameChangedNow)
        emit nameChanged();
    if (urlChangedNow)
        emit urlChanged();
}

void CameraStream::start()
{
    m_wantRunning = true;
    m_attempt = 0;
    cancelRetry();
    if (m_process.state() != QProcess::NotRunning) {
        // The old child is still running (restart, or a camera that changed
        // under a live stream). QProcess::start would silently do nothing
        // here, so ask for the exit and let onFinished spawn the replacement
        // -- without blocking the GUI thread on waitForFinished.
        clearFrame();
        setState(State::Connecting);
        setDetail(tr("connecting…"));
        terminateProcess(true);
        return;
    }
    m_pendingStart = false;
    if (!StreamArgs::usable(m_camera.url)) {
        m_state = State::Idle;
        setDetail(tr("no stream URL — press C to add one"));
        emit stateChanged();
        return;
    }
    spawn();
}

void CameraStream::stop()
{
    m_wantRunning = false;
    cancelRetry();
    m_staleTimer.stop();
    m_statsTimer.stop();
    if (m_process.state() == QProcess::NotRunning) {
        m_pendingStart = false;
        m_stopping = false;
        m_killSent = false;
        m_killTimer.stop();
        if (m_state != State::Idle)
            setState(State::Stopped);
        return;
    }
    // Asynchronous: say so now, drop the picture now, and let onFinished
    // swallow the exit whenever it arrives (the kill timer escalates in the
    // meantime). Frames the dying child still emits are ignored (onFrame
    // refuses while m_killing).
    clearFrame();
    setState(State::Stopped);
    terminateProcess(false);
}

void CameraStream::terminateProcess(bool startAfter)
{
    m_pendingStart = startAfter;
    if (m_process.state() == QProcess::NotRunning) {
        m_stopping = false;
        m_killSent = false;
        if (startAfter && m_wantRunning)
            spawn();
        return;
    }
    m_killing = true;
    if (!m_stopping) {
        m_stopping = true;
        m_killSent = false;
        m_process.terminate();
        m_killTimer.start(kTerminateGraceMs);
    } else if (!m_killTimer.isActive()) {
        // An earlier escalation already ran its course but the child is
        // somehow still here; resume pressing it.
        m_killTimer.start(m_killSent ? kKillRetryMs : kTerminateGraceMs);
    }
}

void CameraStream::restart()
{
    clearFrame();
    start();
}

void CameraStream::spawn()
{
    if (!m_wantRunning)
        return;
    if (m_process.state() != QProcess::NotRunning) {
        // A previous child is still exiting (retry timer fired while a
        // SIGKILL is in flight). Starting now would be a silent no-op and
        // strand the stream in "connecting" with no process; defer to its
        // finished signal instead.
        clearFrame();
        setState(State::Connecting);
        setDetail(tr("connecting…"));
        terminateProcess(true);
        return;
    }
    if (!StreamArgs::usable(m_camera.url)) {
        m_state = State::Idle;
        setDetail(tr("no stream URL — press C to add one"));
        emit stateChanged();
        return;
    }

    m_parser.reset();
    m_stderrLine.clear();
    m_stderrBuffer.clear();
    m_frameTimes.clear();
    m_fps = 0.0;
    m_liveSinceMs = -1;
    clearFrame();
    m_clock.start();
    setState(State::Connecting);
    setDetail(tr("connecting…"));
    m_staleTimer.start();
    m_statsTimer.start();

    m_process.start(QStringLiteral("ffmpeg"),
                    StreamArgs::ffmpeg(m_camera.url, m_camera.transport));
    // QProcess starts asynchronously; a start failure arrives as
    // errorOccurred(FailedToStart), handled in the constructor.
}

void CameraStream::onFinished(int exitCode, QProcess::ExitStatus status)
{
    Q_UNUSED(exitCode)
    Q_UNUSED(status)
    // A final unterminated stderr line is still the best explanation of the
    // exit; process it before deciding what the exit means.
    flushStderrBuffer();
    m_killTimer.stop();
    m_staleTimer.stop();
    m_statsTimer.stop();

    const bool startAfter = m_pendingStart;
    m_pendingStart = false;
    m_stopping = false;
    m_killSent = false;

    if (m_killing) {
        // Either stop(), start(), a spawn() that found the old child still
        // exiting, or the stale watchdog asked for this. A pending start
        // (restart, reconfigure) spawns the replacement now; anything else
        // was already decided by whoever asked (stopped, or retry scheduled).
        m_killing = false;
        if (startAfter && m_wantRunning)
            spawn();
        return;
    }
    if (!m_wantRunning) {
        setState(State::Stopped);
        return;
    }

    QString why = m_stderrLine;
    if (why.isEmpty())
        why = tr("stream ended");
    scheduleRetry(why);
}

void CameraStream::onStandardError()
{
    const QByteArray chunk = m_process.readAllStandardError();
    if (chunk.isEmpty())
        return;

    // Buffer until a newline arrives: readyRead chunk boundaries are
    // arbitrary, and committing a partial line as "the error" made the tile
    // flicker through fragments. Everything but the last segment is a whole
    // line; the rest stays buffered (flushStderrBuffer takes it at exit).
    m_stderrBuffer += QString::fromUtf8(chunk);
    const QStringList lines = m_stderrBuffer.split(QLatin1Char('\n'));
    m_stderrBuffer = lines.last();
    for (int i = 0; i + 1 < lines.size(); ++i)
        processStderrLine(lines.at(i));
}

void CameraStream::flushStderrBuffer()
{
    if (m_stderrBuffer.trimmed().isEmpty()) {
        m_stderrBuffer.clear();
        return;
    }
    const QString line = m_stderrBuffer;
    m_stderrBuffer.clear();
    processStderrLine(line);
}

void CameraStream::processStderrLine(const QString &rawLine)
{
    QString line = rawLine.trimmed();
    if (line.isEmpty())
        return;
    // A stopping/stopped stream's dying words are not status. (The chunk has
    // still been drained by the caller, so the pipe cannot fill.)
    if (!m_wantRunning)
        return;
    // The muxer's "nothing was written" line is a consequence of a failed
    // input, never the cause; keeping it would hide "Connection refused".
    if (line.contains(QLatin1String("Nothing was written into output file")))
        return;
    // ffmpeg writes "Opening '…' for reading" style lines that carry the
    // URL's credentials. Nothing from this process reaches the window before
    // the password is gone.
    line = StreamArgs::redact(line);
    // ffmpeg prefixes most lines with a context tag ("[in#0 @ 0x...] ",
    // "[tcp @ 0x...] "): drop it, both for readability and so the wrapper
    // stripping below can see the actual start of the message.
    if (line.startsWith(QLatin1Char('['))) {
        const int contextEnd = line.indexOf(QStringLiteral("] "));
        if (contextEnd > 0)
            line.remove(0, contextEnd + 2);
    }
    // Drop the wrapper ffmpeg puts around the real cause.
    for (const QString &prefix : {QStringLiteral("Error opening input files: "),
                                  QStringLiteral("Error opening input file "),
                                  QStringLiteral("Error opening input: "),
                                  QStringLiteral("Error opening output file: "),
                                  QStringLiteral("Error opening output files: ")}) {
        if (line.startsWith(prefix)) {
            line.remove(0, prefix.size());
            break;
        }
    }
    // "Decoding requested, but no decoder found for: hevc" names the codec and
    // never the fix; this is the one ffmpeg build difference (Fedora's
    // ffmpeg-free carries an H.264 decoder but no HEVC one) a camera can walk
    // into, so the tile says what to do instead of echoing it.
    line = StreamArgs::explainFailure(line);
    if (line.size() > 180)
        line = line.left(177) + QStringLiteral("…");
    // ffmpeg follows the real cause with a bare "Error opening output files:
    // Invalid argument"; letting it through would replace the diagnosis above --
    // which is how "no decoder found for: hevc" was being lost.
    if (StreamArgs::isGenericWrapper(line) && !m_stderrLine.isEmpty())
        return;
    m_stderrLine = line;
    // Warnings while the picture is fine are not status: showing them would make
    // a working camera look broken. They only become the detail text when the
    // stream is not live.
    if (m_state != State::Live)
        setDetail(m_stderrLine);
}

void CameraStream::onFrame(const QImage &frame)
{
    // Frames from a child we are stopping (restart/reconfigure/stop) belong
    // to the old incarnation; letting one through would resurrect a stopped
    // stream as live for the grace period.
    if (!m_wantRunning || m_killing)
        return;

    m_lastFrame = frame;
    m_retryDelayMs = 0;

    const qint64 now = m_clock.isValid() ? m_clock.elapsed() : 0;
    if (m_liveSinceMs < 0)
        m_liveSinceMs = now;
    // Only a *sustained* stream earns a fresh ladder. Resetting on the first
    // frame let a camera that yields one frame and dies loop at 2 s forever.
    if (now - m_liveSinceMs >= kStableLiveMs)
        m_attempt = 0;

    if (m_state != State::Live) {
        setState(State::Live);
        setDetail(QString());
    }
    m_staleTimer.start();

    recordFrameTime(now);
    emit frameReady(frame);
}

void CameraStream::recordFrameTime(qint64 nowMs)
{
    m_frameTimes.append(nowMs);
    pruneFrameTimes(nowMs);
}

int CameraStream::retryDelayMs(int attempt, double jitterFraction)
{
    const int step = qBound(1, attempt, 5) - 1;
    const int base = qMin(kMaxRetryMs, kFirstRetryMs << step);
    const double fraction = jitterFraction < 0.0
        ? QRandomGenerator::global()->generateDouble()
        : qBound(0.0, jitterFraction, 1.0);
    // ±20% around the nominal step, still capped at the 30 s ceiling. The
    // jitter exists because a power cut drops every camera at once; without
    // it they would all retry in lockstep every 30 s, forever, in a neat
    // little thundering herd.
    const int jittered = int(qRound(base * (0.8 + 0.4 * fraction)));
    return qMin(kMaxRetryMs, jittered);
}

void CameraStream::scheduleRetry(const QString &why)
{
    if (!m_wantRunning || m_retryTimer.isActive())
        return;

    m_staleTimer.stop();
    m_statsTimer.stop();
    clearFrame();
    m_fps = 0.0;
    emit statsChanged();

    ++m_attempt;
    m_retryDelayMs = retryDelayMs(m_attempt);
    m_liveSinceMs = -1;

    setState(State::Retrying);
    const int retrySeconds = qMax(1, int(qRound(m_retryDelayMs / 1000.0)));
    const QString line = why.trimmed().isEmpty()
        ? tr("no signal — retrying in %1 s").arg(retrySeconds)
        : tr("%1 — retrying in %2 s").arg(why).arg(retrySeconds);
    setDetail(line);
    m_retryTimer.start(m_retryDelayMs);
}

void CameraStream::clearFrame()
{
    if (m_lastFrame.isNull())
        return;
    m_lastFrame = QImage();
    // The view paints whatever it was last handed; clearing only our own copy
    // would leave the frozen picture on screen under the "no signal" text.
    emit frameReady(m_lastFrame);
}

void CameraStream::pruneFrameTimes(qint64 nowMs)
{
    while (!m_frameTimes.isEmpty() && nowMs - m_frameTimes.first() > kFpsWindowMs)
        m_frameTimes.removeFirst();
    m_fps = 0.0;
    if (m_frameTimes.size() >= 2) {
        const qint64 span = m_frameTimes.last() - m_frameTimes.first();
        if (span > 0)
            m_fps = (m_frameTimes.size() - 1) * 1000.0 / double(span);
    }
}

void CameraStream::setState(State state)
{
    if (m_state == state)
        return;
    m_state = state;
    emit stateChanged();
}

void CameraStream::setDetail(const QString &detail)
{
    if (m_detail == detail)
        return;
    m_detail = detail;
    emit detailChanged();
}

void CameraStream::cancelRetry()
{
    if (m_retryTimer.isActive())
        m_retryTimer.stop();
}
