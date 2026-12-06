#include "camerastream.h"

#include "streamargs.h"

#include <QCoreApplication>
#include <QDebug>
#include <QFile>
#include <QImage>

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

}  // namespace

CameraStream::CameraStream(QObject *parent)
    : QObject(parent)
{
    m_retryTimer.setSingleShot(true);
    connect(&m_retryTimer, &QTimer::timeout, this, &CameraStream::spawn);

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
        m_process.kill();
        scheduleRetry(m_stderrLine);
    });

    m_statsTimer.setInterval(kStatsMs);
    connect(&m_statsTimer, &QTimer::timeout, this, [this] {
        if (!m_frameTimes.isEmpty())
            emit statsChanged();
    });

    connect(&m_process, &QProcess::readyReadStandardOutput, this, [this] {
        const QByteArray chunk = m_process.readAllStandardOutput();
        const QVector<QByteArray> frames = m_parser.feed(chunk);
        for (const QByteArray &jpeg : frames) {
            const QImage image = QImage::fromData(jpeg, "JPG");
            if (!image.isNull())
                onFrame(image);
        }
    });
    connect(&m_process, &QProcess::readyReadStandardError, this, &CameraStream::onStandardError);
    connect(&m_process, &QProcess::finished, this, &CameraStream::onFinished);
    connect(&m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return;
        m_process.kill();
        m_killing = false;
        scheduleRetry(tr("ffmpeg could not be started — is it installed?"));
    });
}

CameraStream::~CameraStream()
{
    m_wantRunning = false;
    cancelRetry();
    m_staleTimer.stop();
    if (m_process.state() != QProcess::NotRunning) {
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
        // start() would be silently ignored while the old child is running, so
        // stop it here and let onFinished swallow the exit.
        m_killing = true;
        m_process.terminate();
        if (!m_process.waitForFinished(400)) {
            m_process.kill();
            m_process.waitForFinished(1000);
        }
        m_killing = false;
    }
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
        if (m_state != State::Idle)
            setState(State::Stopped);
        return;
    }
    m_killing = true;
    m_process.terminate();
    if (!m_process.waitForFinished(400)) {
        m_process.kill();
        m_process.waitForFinished(1000);
    }
    m_killing = false;
    setState(State::Stopped);
}

void CameraStream::restart()
{
    m_lastFrame = QImage();
    emit frameReady(m_lastFrame);
    start();
}

void CameraStream::spawn()
{
    if (!m_wantRunning)
        return;
    if (!StreamArgs::usable(m_camera.url)) {
        m_state = State::Idle;
        setDetail(tr("no stream URL — press C to add one"));
        emit stateChanged();
        return;
    }

    m_parser.reset();
    m_stderrLine.clear();
    m_frameTimes.clear();
    m_fps = 0.0;
    m_lastFrame = QImage();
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
    m_staleTimer.stop();
    m_statsTimer.stop();
    if (m_killing) {
        // Either stop(), start() or the stale watchdog asked for this; each of
        // those decides what happens next, so the exit itself means nothing.
        m_killing = false;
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
    const QString text = QString::fromUtf8(chunk);
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (int i = 0; i < lines.size(); ++i) {
        QString line = lines.at(i).trimmed();
        if (line.isEmpty())
            continue;
        // The muxer's "nothing was written" line is a consequence of a failed
        // input, never the cause; keeping it would hide "Connection refused".
        if (line.contains(QLatin1String("Nothing was written into output file")))
            continue;
        // ffmpeg writes "Opening '…' for reading" style lines that carry the
        // URL's credentials. Nothing from this process reaches the window before
        // the password is gone.
        line = StreamArgs::redact(line);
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
        if (line.size() > 180)
            line = line.left(177) + QStringLiteral("…");
        m_stderrLine = line;
    }
    // Warnings while the picture is fine are not status: showing them would make
    // a working camera look broken. They only become the detail text when the
    // stream is not live.
    if (m_state != State::Live)
        setDetail(m_stderrLine);
}

void CameraStream::onFrame(const QImage &frame)
{
    m_lastFrame = frame;
    m_retryDelayMs = 0;
    if (m_attempt != 0) {
        m_attempt = 0;
    }
    if (m_state != State::Live) {
        setState(State::Live);
        setDetail(QString());
    }
    m_staleTimer.start();

    const qint64 now = m_clock.isValid() ? m_clock.elapsed() : 0;
    m_frameTimes.append(now);
    while (!m_frameTimes.isEmpty() && now - m_frameTimes.first() > kFpsWindowMs)
        m_frameTimes.removeFirst();
    if (m_frameTimes.size() >= 2) {
        const qint64 span = m_frameTimes.last() - m_frameTimes.first();
        if (span > 0)
            m_fps = (m_frameTimes.size() - 1) * 1000.0 / double(span);
    }

    emit frameReady(frame);
}

int CameraStream::retryDelayMs(int attempt)
{
    const int step = qBound(1, attempt, 5) - 1;
    return qMin(kMaxRetryMs, kFirstRetryMs << step);
}

void CameraStream::scheduleRetry(const QString &why)
{
    if (!m_wantRunning || m_retryTimer.isActive())
        return;

    m_staleTimer.stop();
    m_statsTimer.stop();
    m_lastFrame = QImage();
    m_fps = 0.0;
    emit statsChanged();

    ++m_attempt;
    m_retryDelayMs = retryDelayMs(m_attempt);

    setState(State::Retrying);
    const QString line = why.trimmed().isEmpty()
        ? tr("no signal — retrying in %1 s").arg(m_retryDelayMs / 1000)
        : tr("%1 — retrying in %2 s").arg(why).arg(m_retryDelayMs / 1000);
    setDetail(line);
    m_retryTimer.start(m_retryDelayMs);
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
