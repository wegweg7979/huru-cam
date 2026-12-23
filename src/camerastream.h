#pragma once

#include <QElapsedTimer>
#include <QImage>
#include <QObject>
#include <QProcess>
#include <QTimer>
#include <QVector>

#include "camerastore.h"
#include "mjpegparser.h"

// One camera's live picture.
//
// This is a supervisor, not a decoder: ffmpeg is a child process decoding the
// camera to MJPEG on stdout, and this class turns those JPEGs into QImages and
// keeps the child alive. A security camera is a device that goes away -- Wi-Fi
// drops, the camera reboots, somebody pulls the PoE cable -- so the states are
// explicit and the reconnect is a backoff rather than a single retry.
class CameraStream : public QObject {
    Q_OBJECT
    // Read, not watched: a stream's camera is set once, before the tile that
    // shows it exists (the hub reuses the stream when the camera did not
    // change), so there is nothing to notify. No NOTIFY on purpose.
    Q_PROPERTY(QString name READ name)
    Q_PROPERTY(QString url READ url)
    // idle | connecting | live | retrying | stopped
    Q_PROPERTY(QString state READ state NOTIFY stateChanged)
    Q_PROPERTY(QString detail READ detail NOTIFY detailChanged)
    Q_PROPERTY(bool live READ live NOTIFY stateChanged)
    Q_PROPERTY(double fps READ fps NOTIFY statsChanged)
    Q_PROPERTY(QString resolution READ resolution NOTIFY statsChanged)

public:
    enum class State { Idle, Connecting, Live, Retrying, Stopped };
    Q_ENUM(State)

    explicit CameraStream(QObject *parent = nullptr);
    ~CameraStream() override;

    void configure(const Camera &camera);

    QString name() const { return m_camera.name; }
    QString url() const { return m_camera.url; }
    QString state() const;
    QString detail() const { return m_detail; }
    bool live() const { return m_state == State::Live; }
    double fps() const { return m_fps; }
    QString resolution() const;

    // Invokable so a freshly created tile can seed itself with the frame the
    // stream already holds (the hub reuses unchanged streams across a model
    // reset; without this the tile would blank until the next frame).
    Q_INVOKABLE QImage lastFrame() const { return m_lastFrame; }

    // Begin connecting (and keep reconnecting). Called by the hub for every
    // camera; a camera with no URL stays Idle and says so.
    void start();
    void stop();

    // Nominally 2 s, 4 s, 8 s, 16 s, then every 30 s, with ±20% jitter (capped
    // at 30 s) so cameras that dropped together do not all retry in lockstep
    // forever. `attempt` is 1-based. A jitter fraction in [0, 1] may be passed
    // for deterministic tests; negative means "roll one". Static so the
    // schedule is a tested rule rather than a number buried in a timer.
    static int retryDelayMs(int attempt, double jitterFraction = -1.0);

public slots:
    void restart();

signals:
    void stateChanged();
    void detailChanged();
    void statsChanged();
    void frameReady(const QImage &frame);

private:
    void spawn();
    void onFinished(int exitCode, QProcess::ExitStatus status);
    void onStandardError();
    void onFrame(const QImage &frame);
    void scheduleRetry(const QString &why);
    // Asks the child to exit (SIGTERM, then repeated SIGKILL if it lingers)
    // and records what happens next, without ever blocking the caller: when
    // the exit arrives, onFinished spawns again if `startAfter` was set.
    void terminateProcess(bool startAfter);
    void processStderrLine(const QString &rawLine);
    void flushStderrBuffer();
    void recordFrameTime(qint64 nowMs);
    // Drops the held frame *and* tells the view, so a dead camera's last
    // picture cannot linger on screen looking live.
    void clearFrame();
    // Prunes frame timestamps older than the fps window and recomputes m_fps
    // (0 once the stream has gone quiet, however briefly).
    void pruneFrameTimes(qint64 nowMs);
    void setState(State state);
    void setDetail(const QString &detail);
    void cancelRetry();

    Camera m_camera;
    State m_state = State::Idle;
    QString m_detail;

    QProcess m_process;
    MjpegParser m_parser;
    QTimer m_retryTimer;
    QTimer m_staleTimer;
    QTimer m_statsTimer;
    // Escalates a stop that the child ignores: SIGTERM first, then SIGKILL
    // repeated until the exit actually arrives.
    QTimer m_killTimer;

    int m_attempt = 0;
    // When the current run first went live (on m_clock's scale), or -1. The
    // retry ladder only resets after the stream has been stable this long --
    // one stray frame must not teach a flapping camera to hammer us at 2 s.
    qint64 m_liveSinceMs = -1;
    QElapsedTimer m_clock;
    QVector<qint64> m_frameTimes;
    QImage m_lastFrame;
    double m_fps = 0.0;
    bool m_wantRunning = false;
    // Set when this class itself is taking the process down (stop, restart, the
    // stale watchdog): the resulting `finished` must not schedule a retry.
    bool m_killing = false;
    // A start requested while the old child is still exiting; onFinished
    // spawns the replacement instead of dropping the request on the floor
    // (QProcess::start on a running process is a silent no-op).
    bool m_pendingStart = false;
    bool m_stopping = false;   // SIGTERM sent, exit not yet arrived
    bool m_killSent = false;   // SIGKILL sent at least once
    QString m_stderrLine;
    // Bytes of stderr not yet ended by a newline. Chunk boundaries are
    // arbitrary; committing a partial line made the detail text flicker with
    // fragments, so lines are only processed whole (flushStderrBuffer handles
    // a final unterminated line when the process exits).
    QString m_stderrBuffer;
};
