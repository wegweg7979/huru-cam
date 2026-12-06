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
    Q_PROPERTY(QString name READ name NOTIFY nameChanged)
    Q_PROPERTY(QString url READ url NOTIFY urlChanged)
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

    QImage lastFrame() const { return m_lastFrame; }

    // Begin connecting (and keep reconnecting). Called by the hub for every
    // camera; a camera with no URL stays Idle and says so.
    void start();
    void stop();

    // 2 s, 4 s, 8 s, 16 s, then every 30 s. `attempt` is 1-based. Static so the
    // schedule is a tested rule rather than a number buried in a timer.
    static int retryDelayMs(int attempt);

public slots:
    void restart();

signals:
    void nameChanged();
    void urlChanged();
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

    int m_attempt = 0;
    int m_retryDelayMs = 0;
    QElapsedTimer m_clock;
    QVector<qint64> m_frameTimes;
    QImage m_lastFrame;
    double m_fps = 0.0;
    bool m_wantRunning = false;
    // Set when this class itself is taking the process down (stop, restart, the
    // stale watchdog): the resulting `finished` must not schedule a retry.
    bool m_killing = false;
    QString m_stderrLine;
};
