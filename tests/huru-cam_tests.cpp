#include <QBuffer>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

#include <cstdio>
#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

#include "camerahub.h"
#include "camerastore.h"
#include "camerastream.h"
#include "cli.h"
#include "mjpegparser.h"
#include "streamargs.h"
#include "theme.h"

namespace {

// The CLI writes through QTextStream(stdout), so a test captures the C stdout
// rather than a stream it does not own: freopen the path, run, then restore the
// saved descriptor. The terminal itself is untouched.
class StdoutCapture
{
public:
    explicit StdoutCapture(const QString &path) : m_path(path)
    {
        std::fflush(stdout);
        m_saved = ::dup(STDOUT_FILENO);
        std::freopen(m_path.toLocal8Bit().constData(), "w", stdout);
    }

    QString read()
    {
        std::fflush(stdout);
        if (m_saved >= 0) {
            ::dup2(m_saved, STDOUT_FILENO);
            ::close(m_saved);
            m_saved = -1;
        }
        QFile file(m_path);
        if (!file.open(QIODevice::ReadOnly))
            return QString();
        return QString::fromUtf8(file.readAll());
    }

private:
    QString m_path;
    int m_saved = -1;
};

bool writeTextFile(const QString &path, const QByteArray &contents)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
        return false;
    return file.write(contents) == contents.size();
}

QByteArray jpeg(int width, int height, const QColor &colour)
{
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(colour);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "JPG");
    return bytes;
}

}  // namespace

class HuruCamTests : public QObject {
    Q_OBJECT

private slots:
    void parserFindsFramesAcrossChunks()
    {
        const QByteArray first = jpeg(40, 30, Qt::red);
        const QByteArray second = jpeg(64, 48, Qt::blue);

        // Three chunks: the first frame is split mid-JPEG, and the second arrives
        // together with the tail of the first.
        MjpegParser parser;
        QVector<QByteArray> frames = parser.feed(first.left(37));
        QCOMPARE(frames.size(), 0);
        frames = parser.feed(first.mid(37) + second.left(11));
        QCOMPARE(frames.size(), 1);
        QCOMPARE(frames.first(), first);

        frames = parser.feed(second.mid(11));
        QCOMPARE(frames.size(), 1);
        QCOMPARE(frames.first(), second);
        QCOMPARE(parser.buffered(), 0);
    }

    void parserIgnoresGarbageBeforeAFrame()
    {
        const QByteArray frame = jpeg(32, 32, Qt::green);
        MjpegParser parser;
        QVector<QByteArray> frames = parser.feed(QByteArray("not a jpeg at all") + frame);
        QCOMPARE(frames.size(), 1);
        QCOMPARE(frames.first(), frame);
        QCOMPARE(parser.dropped(), 0);
    }

    void parserDropsRunawayBuffer()
    {
        MjpegParser parser;
        QByteArray header("\xFF\xD8", 2);
        QByteArray junk(MjpegParser::kMaxBuffer + 1024, 'x');
        parser.feed(header + junk);
        // A frame that never ends must not pin the buffer forever.
        QVERIFY(parser.buffered() == 0);
        QVERIFY(parser.dropped() > 0);
    }

    void redactHidesThePassword()
    {
        const QString url = QStringLiteral("rtsp://admin:hunter2@192.168.1.50:554/stream1");
        const QString quiet = StreamArgs::redact(url);
        QVERIFY(!quiet.contains(QStringLiteral("hunter2")));
        QVERIFY(quiet.contains(QStringLiteral("admin")));
        QVERIFY(quiet.contains(QStringLiteral("192.168.1.50")));
        QVERIFY(StreamArgs::redact(url).count(QStringLiteral(":")) == url.count(QStringLiteral(":")));
        // No credentials at all: untouched, because the rest of a URL is not ours
        // to rewrite.
        QCOMPARE(StreamArgs::redact(QStringLiteral("rtsp://192.168.1.50/stream1")),
                 QStringLiteral("rtsp://192.168.1.50/stream1"));
    }

    void redactHidesPasswordsAnywhereInALine()
    {
        // ffmpeg's own error lines carry the URL mid-sentence, after words
        // like "Error opening input file" (measured against ffmpeg 8). An
        // anchored-at-start pattern leaves those passwords fully visible.
        QCOMPARE(StreamArgs::redact(
                     QStringLiteral("Error opening input file rtsp://admin:hunter2@192.168.1.50/stream1.")),
                 QStringLiteral("Error opening input file rtsp://admin:***@192.168.1.50/stream1."));
        QCOMPARE(StreamArgs::redact(QStringLiteral(
                     "[tcp @ 0x1] Opening 'rtsp://admin:hunter2@cam/stream1' for reading")),
                 QStringLiteral("[tcp @ 0x1] Opening 'rtsp://admin:***@cam/stream1' for reading"));

        // Every credential in the string, not just the first.
        const QString both = StreamArgs::redact(
            QStringLiteral("rtsp://a:one@h1/x rtsp://b:two@h2/y"));
        QVERIFY(!both.contains(QStringLiteral("one")));
        QVERIFY(!both.contains(QStringLiteral("two")));
        QCOMPARE(both.count(QStringLiteral("***")), 2);

        // An unencoded "@" in the password: the whole password goes, not just
        // the part before the inner "@".
        QCOMPARE(StreamArgs::redact(QStringLiteral("rtsp://admin:p@ss@host/stream1")),
                 QStringLiteral("rtsp://admin:***@host/stream1"));

        // An "@" in the path is not credentials and stays alone.
        QCOMPARE(StreamArgs::redact(QStringLiteral("rtsp://192.168.1.50/stream@2")),
                 QStringLiteral("rtsp://192.168.1.50/stream@2"));
    }

    void ffmpegArgumentsForRtsp()
    {
        const QStringList tcp = StreamArgs::ffmpeg(
            QStringLiteral("rtsp://user:secret@cam/stream"), QStringLiteral("tcp"));
        QVERIFY(tcp.contains(QStringLiteral("-rtsp_transport")));
        QCOMPARE(tcp.at(tcp.indexOf(QStringLiteral("-rtsp_transport")) + 1),
                 QStringLiteral("tcp"));
        QVERIFY(tcp.contains(QStringLiteral("-fflags")));
        QVERIFY(tcp.contains(QStringLiteral("mjpeg")));
        QVERIFY(tcp.contains(QStringLiteral("yuvj420p")));
        QCOMPARE(tcp.last(), QStringLiteral("pipe:1"));

        // min(iw/ih) is what stops a small camera being upscaled to fill the
        // box: bare scale=1280:720 turns 320x240 into 960x720 (measured).
        QCOMPARE(tcp.at(tcp.indexOf(QStringLiteral("-vf")) + 1),
                 QStringLiteral("scale='min(1280,iw)':'min(720,ih)':"
                                "force_original_aspect_ratio=decrease:"
                                "force_divisible_by=2,fps=15"));
        const QStringList small = StreamArgs::ffmpeg(
            QStringLiteral("rtsp://cam/stream"), QStringLiteral("tcp"), 640, 360, 10);
        QCOMPARE(small.at(small.indexOf(QStringLiteral("-vf")) + 1),
                 QStringLiteral("scale='min(640,iw)':'min(360,ih)':"
                                "force_original_aspect_ratio=decrease:"
                                "force_divisible_by=2,fps=10"));

        const QStringList udp = StreamArgs::ffmpeg(
            QStringLiteral("rtsp://cam/stream"), QStringLiteral("udp"));
        QCOMPARE(udp.at(udp.indexOf(QStringLiteral("-rtsp_transport")) + 1),
                 QStringLiteral("udp"));
    }

    void ffmpegArgumentsForNonRtsp()
    {
        // ffmpeg refuses the input when rtsp_transport is passed to another
        // demuxer (measured), so a lavfi test camera must not get it -- and lavfi
        // itself needs -f lavfi, not a lavfi: protocol.
        const QStringList args = StreamArgs::ffmpeg(
            QStringLiteral("lavfi:testsrc2=size=1280x720:rate=15"), QStringLiteral("tcp"));
        QVERIFY(!args.contains(QStringLiteral("-rtsp_transport")));
        QVERIFY(!args.contains(QStringLiteral("-timeout")));
        // nobuffer makes a local/file input read nothing (measured), so it must
        // not be passed to a test pattern either.
        QVERIFY(!args.contains(QStringLiteral("-fflags")));
        QVERIFY(args.contains(QStringLiteral("-re")));
        QCOMPARE(args.at(args.indexOf(QStringLiteral("-i")) - 1), QStringLiteral("lavfi"));
        QCOMPARE(args.at(args.indexOf(QStringLiteral("-i")) + 1),
                 QStringLiteral("testsrc2=size=1280x720:rate=15"));
    }

    void alternateInputsAreUsable()
    {
        QVERIFY(StreamArgs::usable(QStringLiteral("rtsp://cam/stream")));
        QVERIFY(StreamArgs::usable(QStringLiteral("lavfi:testsrc2=size=320x180")));
        QVERIFY(!StreamArgs::usable(QString()));
        QVERIFY(!StreamArgs::usable(QStringLiteral("   ")));
    }

    void storeRoundTripsEveryField()
    {
        QVector<Camera> cameras;
        cameras.append({QStringLiteral("Front door"),
                        QStringLiteral("rtsp://admin:p%40ss@192.168.1.50:554/stream1"),
                        QStringLiteral("udp")});
        cameras.append({QStringLiteral("Garage \"side\""),
                        QStringLiteral("rtsp://192.168.1.51/stream2"), QStringLiteral("tcp")});

        const QString text = CameraStore::serialize(cameras);
        const QVector<Camera> parsed = CameraStore::parse(text);
        QCOMPARE(parsed.size(), 2);
        QCOMPARE(parsed.at(0).name, cameras.at(0).name);
        QCOMPARE(parsed.at(0).url, cameras.at(0).url);
        QCOMPARE(parsed.at(0).transport, QStringLiteral("udp"));
        QCOMPARE(parsed.at(1).name, cameras.at(1).name);
        QCOMPARE(parsed.at(1).url, cameras.at(1).url);
    }

    void storeToleratesHandEdits()
    {
        const QString text = QStringLiteral(
            "# my cameras\n"
            "[[camera]]\n"
            "name = \"Gate\"   # by the road\n"
            "url = \"rtsp://cam/gate\"\n"
            "future_option = \"ignored\"\n"
            "\n"
            "[[camera]]\n"
            "name = \"Shed\"\n"
            "transport = \"UDP\"\n");
        const QVector<Camera> parsed = CameraStore::parse(text);
        QCOMPARE(parsed.size(), 2);
        QCOMPARE(parsed.at(0).name, QStringLiteral("Gate"));
        QCOMPARE(parsed.at(0).url, QStringLiteral("rtsp://cam/gate"));
        QCOMPARE(parsed.at(0).transport, QStringLiteral("tcp"));
        QCOMPARE(parsed.at(1).transport, QStringLiteral("udp"));
        QVERIFY(!parsed.at(1).configured());
    }

    void storeToleratesTomlVariants()
    {
        // Things hand editors routinely do that used to lose cameras
        // silently: a BOM, a comment on the header line, single-quoted
        // literal strings, and \t-style escapes in double-quoted strings.
        const QString text = QStringLiteral(
            "\uFEFF[[camera]] # front door\n"
            "name = 'Gate \\n literal'\n"
            "url = 'rtsp://cam/gate'\n"
            "transport = 'udp'\n"
            "\n"
            "[[ camera ]] # shed\n"
            "name = \"Shed\\tpath\" # the \"east\" path\n"
            "url = \"rtsp://cam/shed\"\n");
        const QVector<Camera> parsed = CameraStore::parse(text);
        QCOMPARE(parsed.size(), 2);
        // Literal strings take backslashes verbatim...
        QCOMPARE(parsed.at(0).name, QStringLiteral("Gate \\n literal"));
        QCOMPARE(parsed.at(0).url, QStringLiteral("rtsp://cam/gate"));
        QCOMPARE(parsed.at(0).transport, QStringLiteral("udp"));
        // ...while basic strings decode their escapes.
        QCOMPARE(parsed.at(1).name, QStringLiteral("Shed\tpath"));
        QCOMPARE(parsed.at(1).url, QStringLiteral("rtsp://cam/shed"));

        // And our own writer escapes control characters so they round-trip
        // instead of spraying raw newlines into the file.
        QVector<Camera> cameras;
        cameras.append({QStringLiteral("A\tB\nC"), QStringLiteral("rtsp://cam/x"),
                        QStringLiteral("tcp")});
        const QVector<Camera> roundTripped = CameraStore::parse(CameraStore::serialize(cameras));
        QCOMPARE(roundTripped.size(), 1);
        QCOMPARE(roundTripped.at(0).name, cameras.at(0).name);
    }

    void storeSeedsAndProtectsTheFile()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("config/cameras.toml");
        CameraStore store(path);

        const QVector<Camera> first = store.load();
        QCOMPARE(first.size(), 2);
        QVERIFY(QFile::exists(path));

        const QFileInfo info(path);
        const QFile::Permissions permissions = info.permissions();
        QVERIFY(permissions.testFlag(QFile::ReadOwner));
        QVERIFY(permissions.testFlag(QFile::WriteOwner));
        QVERIFY(!permissions.testFlag(QFile::ReadGroup));
        QVERIFY(!permissions.testFlag(QFile::ReadOther));

        QVector<Camera> edited = first;
        edited[0].url = QStringLiteral("rtsp://cam/front");
        QVERIFY(store.save(edited));
        QCOMPARE(store.load().at(0).url, QStringLiteral("rtsp://cam/front"));
    }

    void storeLoadLeavesAnUnreadablePathAlone()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        // A directory where the config file should be: exists, never readable
        // as a file. The old load() treated any open failure as a first run
        // and seeded over the path; now it must report and leave it alone.
        const QString path = dir.filePath("cameras.toml");
        QVERIFY(QDir().mkpath(path));
        CameraStore store(path);
        QVERIFY(store.load().isEmpty());
        QVERIFY(!store.lastError().isEmpty());
        QVERIFY(QFileInfo(path).isDir());

        // The hub surfaces the same error instead of silently showing an
        // empty wall.
        CameraHub hub(store);
        QCOMPARE(hub.rowCount(), 0);
        QVERIFY(!hub.configError().isEmpty());

        // And a write-only regular file keeps its bytes: load() must not
        // replace it with the seeded defaults.
        const QString contents = QStringLiteral(
            "[[camera]]\nname = \"Gate\"\nurl = \"rtsp://cam/gate\"\ntransport = \"tcp\"\n");
        const QString filePath = dir.filePath("real.toml");
        QVERIFY(writeTextFile(filePath, contents.toUtf8()));
        QVERIFY(QFile::setPermissions(filePath, QFile::WriteOwner));
        CameraStore limited(filePath);
        const QVector<Camera> seen = limited.load();
        QVERIFY(QFile::setPermissions(filePath, QFile::ReadOwner | QFile::WriteOwner));
        // A privileged test runner (root) reads write-only files anyway; the
        // directory case above still covers the guard there.
        const bool privileged = seen.size() == 1 && limited.lastError().isEmpty();
        if (!privileged) {
            QVERIFY(seen.isEmpty());
            QVERIFY(!limited.lastError().isEmpty());
            QFile after(filePath);
            QVERIFY(after.open(QIODevice::ReadOnly | QIODevice::Text));
            QCOMPARE(QString::fromUtf8(after.readAll()), contents);
        }
    }

    void themeFollowsColourChanges()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString state = dir.path();
        const QString current = state + QStringLiteral("/current/theme");
        QVERIFY(QDir().mkpath(current));
        const QString colorsPath = current + QStringLiteral("/colors.toml");
        QVERIFY(writeTextFile(colorsPath,
                              "accent = \"#112233\"\nbackground = \"banana\"\n"));

        // "true" as the hyprctl stand-in: exits 0 with no output, so the
        // rounding poll finds no "int" and leaves the radius alone.
        Theme theme(current, state, nullptr, QStringLiteral("true"));
        QCOMPARE(theme.accent(), QStringLiteral("#112233"));
        // An unparseable colour falls back instead of reaching QML.
        QCOMPARE(theme.background(), QStringLiteral("#1a1b26"));

        QSignalSpy changed(&theme, &Theme::changed);
        QVERIFY(changed.isValid());
        QVERIFY(writeTextFile(colorsPath, "accent = \"#445566\"\n"));

        // The watcher -> debounce -> reload path. This is the regression test
        // for the watcher having never been connected to anything.
        QVERIFY(changed.wait(3000));
        QCOMPARE(theme.accent(), QStringLiteral("#445566"));
    }

    void retryBackoffIsBounded()
    {
        // Mid-jitter (fraction 0.5) is exactly the nominal ladder.
        QCOMPARE(CameraStream::retryDelayMs(1, 0.5), 2000);
        QCOMPARE(CameraStream::retryDelayMs(2, 0.5), 4000);
        QCOMPARE(CameraStream::retryDelayMs(3, 0.5), 8000);
        QCOMPARE(CameraStream::retryDelayMs(4, 0.5), 16000);
        QCOMPARE(CameraStream::retryDelayMs(5, 0.5), 30000);
        QCOMPARE(CameraStream::retryDelayMs(60, 0.5), 30000);

        // ±20% jitter, still capped at 30 s (not 36 s) at the top step.
        QCOMPARE(CameraStream::retryDelayMs(1, 0.0), 1600);
        QCOMPARE(CameraStream::retryDelayMs(1, 1.0), 2400);
        QCOMPARE(CameraStream::retryDelayMs(5, 0.0), 24000);
        QCOMPARE(CameraStream::retryDelayMs(5, 1.0), 30000);

        // The random path (no fraction supplied) stays inside those bounds.
        const int nominal[] = {2000, 4000, 8000, 16000, 30000, 30000};
        for (int attempt = 1; attempt <= 6; ++attempt) {
            const int base = nominal[attempt - 1];
            const int floorMs = qMin(30000, int(base * 0.8));
            for (int roll = 0; roll < 50; ++roll) {
                const int delay = CameraStream::retryDelayMs(attempt);
                QVERIFY(delay >= floorMs);
                QVERIFY(delay <= 30000);
            }
        }
    }

    void streamStopDoesNotBlockOnAChildThatIgnoresTerm()
    {
        // A stand-in "ffmpeg" that ignores SIGTERM and never produces a
        // frame. stop() used to terminate()+waitForFinished() on the GUI
        // thread -- 400 ms minimum here, over a second if the kill then
        // failed -- so this asserts the asynchronous contract: stop()
        // returns at once and reports Stopped, and the exit (when the
        // destructor's final SIGKILL lands) is swallowed quietly.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString script = dir.filePath("ffmpeg");
        QVERIFY(writeTextFile(script, "#!/bin/sh\ntrap '' TERM\nwhile :; do sleep 1; done\n"));
        QVERIFY(QFile::setPermissions(
            script, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));

        const QByteArray oldPath = qgetenv("PATH");
        qputenv("PATH", dir.path().toUtf8() + ":" + oldPath);
        {
            CameraStream stream;
            Camera camera;
            camera.name = QStringLiteral("Fake");
            camera.url = QStringLiteral("rtsp://cam/stream");
            stream.configure(camera);
            stream.start();
            QCOMPARE(stream.state(), QStringLiteral("connecting"));

            QElapsedTimer timer;
            timer.start();
            stream.stop();
            QVERIFY(timer.elapsed() < 300);
            QCOMPARE(stream.state(), QStringLiteral("stopped"));
            // ~CameraStream runs at the end of this scope.
        }
        qputenv("PATH", oldPath);
    }

    void hubAppliesAndSavesTheCameraList()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        CameraStore store(dir.filePath("cameras.toml"));
        CameraHub hub(store);

        // A fresh store seeds two empty slots, and the hub shows both.
        QCOMPARE(hub.rowCount(), 2);
        QCOMPARE(hub.configuredCount(), 0);

        QVariantList rows;
        rows.append(QVariantMap{{QStringLiteral("name"), QStringLiteral("Gate")},
                                {QStringLiteral("url"), QString()},
                                {QStringLiteral("transport"), QStringLiteral("udp")}});
        QVERIFY(hub.apply(rows));
        QCOMPARE(hub.rowCount(), 1);
        QCOMPARE(hub.data(hub.index(0), CameraHub::NameRole).toString(), QStringLiteral("Gate"));
        QCOMPARE(hub.data(hub.index(0), CameraHub::StateRole).toString(), QStringLiteral("idle"));
        QVERIFY(hub.stream(0) != nullptr);
        QVERIFY(hub.stream(1) == nullptr);

        // What the pane saved is what the file holds, transport included.
        const QVector<Camera> onDisk = CameraStore(store.path()).load();
        QCOMPARE(onDisk.size(), 1);
        QCOMPARE(onDisk.at(0).name, QStringLiteral("Gate"));
        QCOMPARE(onDisk.at(0).transport, QStringLiteral("udp"));
    }

    void hubReusesUnchangedStreams()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        CameraStore store(dir.filePath("cameras.toml"));
        CameraHub hub(store);
        QCOMPARE(hub.rowCount(), 2);

        QObject *firstBefore = hub.stream(0);
        QObject *secondBefore = hub.stream(1);
        QVERIFY(firstBefore != nullptr && secondBefore != nullptr);

        // Row 0 identical to the seeded camera; row 1 changes only its
        // transport (still no URL, so no ffmpeg is spawned by the test).
        QVariantList rows;
        rows.append(QVariantMap{{QStringLiteral("name"), QStringLiteral("Camera 1")},
                                {QStringLiteral("url"), QString()},
                                {QStringLiteral("transport"), QStringLiteral("tcp")}});
        rows.append(QVariantMap{{QStringLiteral("name"), QStringLiteral("Camera 2")},
                                {QStringLiteral("url"), QString()},
                                {QStringLiteral("transport"), QStringLiteral("udp")}});
        QVERIFY(hub.apply(rows));

        // The untouched row keeps the very same stream object (and thus its
        // process, frame and wiring); the changed row got a fresh one.
        QCOMPARE(hub.stream(0), firstBefore);
        QVERIFY(hub.stream(1) != secondBefore);
        QCOMPARE(hub.data(hub.index(1), CameraHub::TransportRole).toString(),
                 QStringLiteral("udp"));
    }

    void streamDecodesATestPattern()
    {
        // The rest of the suite asserts the ffmpeg argv as strings; nothing proved
        // the argv decodes. This starts the real child against a test pattern and
        // waits for frames, which is the net under the four measured pipeline
        // rules (-f lavfi -i <expr>, -re for non-network inputs, no -fflags
        // nobuffer there, and a frame size that survives the scale filter).
        if (QStandardPaths::findExecutable(QStringLiteral("ffmpeg")).isEmpty())
            QSKIP("ffmpeg is not installed; the decode path cannot be exercised");

        CameraStream stream;
        Camera camera;
        camera.name = QStringLiteral("Pattern");
        camera.url = QStringLiteral("lavfi:testsrc2=size=320x180:rate=15");
        stream.configure(camera);

        int frames = 0;
        int width = 0;
        int height = 0;
        QObject::connect(&stream, &CameraStream::frameReady, &stream,
                         [&frames, &width, &height](const QImage &frame) {
                             if (frame.isNull())
                                 return;
                             if (frames == 0) {
                                 width = frame.width();
                                 height = frame.height();
                             }
                             ++frames;
                         });

        stream.start();
        // A read-only predicate: QTRY evaluates the expression more than once.
        QTRY_VERIFY_WITH_TIMEOUT(frames > 0, 8000);
        QCOMPARE(stream.state(), QStringLiteral("live"));
        QCOMPARE(width, 320);
        QCOMPARE(height, 180);
        // More than one frame proves the child keeps streaming, not just starting.
        QTRY_VERIFY_WITH_TIMEOUT(frames >= 3, 5000);
        stream.stop();
        QCOMPARE(stream.state(), QStringLiteral("stopped"));
    }

    void cliQueriesDoNotSeedAConfig()
    {
        // A read-only query run by cron -- or by another user whose HOME has no
        // huru-cam in it -- must not create the camera file. Only the window
        // seeds it, through load().
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("cfg/cameras.toml");
        CameraStore store(path);

        StdoutCapture listText(dir.filePath("list.txt"));
        QCOMPARE(Cli::list(store, false), 0);
        QVERIFY(listText.read().contains(QStringLiteral("(no cameras configured)")));
        QVERIFY(!QFileInfo::exists(path));

        StdoutCapture checkText(dir.filePath("check.txt"));
        QCOMPARE(Cli::check(store, 2, false), 0);
        QVERIFY(checkText.read().contains(QStringLiteral("(no cameras configured)")));
        QVERIFY(!QFileInfo::exists(path));

        StdoutCapture checkJson(dir.filePath("check.json"));
        QCOMPARE(Cli::check(store, 2, true), 0);
        QCOMPARE(checkJson.read().trimmed(), QStringLiteral("[]"));
        QVERIFY(!QFileInfo::exists(path));

        // The window's own path still seeds, which is what makes the two empty
        // slots survive a restart.
        QCOMPARE(store.load().size(), 2);
        QVERIFY(QFileInfo::exists(path));
    }

    void hubDestroysReplacedStreamsOnlyAfterTheReset()
    {
        // ~CameraStream terminates its ffmpeg child and waits for the exit. Doing
        // that between beginResetModel and endResetModel left the model mid-reset
        // for as long as the child took, so the order here is the assertion.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        CameraStore store(dir.filePath("cameras.toml"));
        CameraHub hub(store);
        QCOMPARE(hub.rowCount(), 2);

        QObject *doomed = hub.stream(0);
        QVERIFY(doomed != nullptr);

        bool resetDone = false;
        bool destroyedBeforeReset = false;
        bool replaced = false;
        QObject::connect(&hub, &QAbstractItemModel::modelReset, &hub,
                         [&resetDone] { resetDone = true; });
        QObject::connect(doomed, &QObject::destroyed, &hub, [&] {
            replaced = true;
            if (!resetDone)
                destroyedBeforeReset = true;
        });

        QVariantList rows;
        rows.append(QVariantMap{{QStringLiteral("name"), QStringLiteral("Renamed")},
                                {QStringLiteral("url"), QString()},
                                {QStringLiteral("transport"), QStringLiteral("tcp")}});
        rows.append(QVariantMap{{QStringLiteral("name"), QStringLiteral("Camera 2")},
                                {QStringLiteral("url"), QString()},
                                {QStringLiteral("transport"), QStringLiteral("tcp")}});
        QVERIFY(hub.apply(rows));

        QVERIFY(replaced);
        QVERIFY(!destroyedBeforeReset);
    }

    void snapshotSkipsCamerasWithoutAPicture()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        CameraStore store(dir.filePath("cameras.toml"));
        CameraHub hub(store);

        // Nothing has decoded a frame, so there is nothing honest to save.
        QVERIFY(hub.snapshotAll().isEmpty());
        QVERIFY(hub.snapshotCamera(0).isEmpty());
    }

    // --- the CLI faces (huru-cam list / check): what scripts and cron use ------

    void cliListShowsTheCamerasWithoutPasswords()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        CameraStore store(dir.filePath("cameras.toml"));
        QVector<Camera> cameras = store.load();  // seeds two empty slots
        cameras[0].name = QStringLiteral("Gate");
        cameras[0].url = QStringLiteral("rtsp://admin:hunter2@cam/stream1");
        QVERIFY(store.save(cameras));

        StdoutCapture text(dir.filePath("list.txt"));
        QCOMPARE(Cli::list(store, false), 0);
        const QString listing = text.read();
        QVERIFY(listing.contains(QStringLiteral("Gate")));
        QVERIFY(listing.contains(QStringLiteral("(no url)")));
        // The window is not the only place a password must not surface.
        QVERIFY(!listing.contains(QStringLiteral("hunter2")));

        StdoutCapture json(dir.filePath("list.json"));
        QCOMPARE(Cli::list(store, true), 0);
        const QString jsonText = json.read();
        QVERIFY(!jsonText.contains(QStringLiteral("hunter2")));
        const QJsonArray rows = QJsonDocument::fromJson(jsonText.toUtf8())
                                    .object()
                                    .value(QStringLiteral("cameras"))
                                    .toArray();
        QCOMPARE(rows.size(), 2);
        QCOMPARE(rows.at(0).toObject().value(QStringLiteral("configured")).toBool(), true);
        QCOMPARE(rows.at(1).toObject().value(QStringLiteral("configured")).toBool(), false);
    }

    void cliCheckIgnoresSlotsWithoutAnAddress()
    {
        // The default config is two empty slots, and `check`'s exit code is the
        // whole contract a script waits on: counting an unused slot as a failure
        // made it exit 1 forever, on a fresh install.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        CameraStore store(dir.filePath("cameras.toml"));
        QCOMPARE(store.load().size(), 2);

        StdoutCapture text(dir.filePath("check.txt"));
        QCOMPARE(Cli::check(store, 2, false), 0);
        const QString listing = text.read();
        QVERIFY(listing.contains(QStringLiteral("unused")));
        QVERIFY(!listing.contains(QStringLiteral("fail")));

        StdoutCapture json(dir.filePath("check.json"));
        QCOMPARE(Cli::check(store, 2, true), 0);
        const QJsonArray rows = QJsonDocument::fromJson(json.read().toUtf8()).array();
        QCOMPARE(rows.size(), 2);
        for (const QJsonValue &row : rows) {
            QCOMPARE(row.toObject().value(QStringLiteral("status")).toString(),
                     QStringLiteral("unused"));
            QCOMPARE(row.toObject().value(QStringLiteral("configured")).toBool(), false);
            QVERIFY(!row.toObject().contains(QStringLiteral("error")));
        }
    }

    void cliCheckFailsForAnUnreachableCamera()
    {
        if (QStandardPaths::findExecutable(QStringLiteral("ffprobe")).isEmpty())
            QSKIP("ffprobe is not installed; the probe path cannot be exercised");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        CameraStore store(dir.filePath("cameras.toml"));
        QVector<Camera> cameras;
        Camera camera;
        camera.name = QStringLiteral("Nowhere");
        // Port 9 (discard) is closed here, so the failure is immediate and the
        // test needs no camera and no network.
        camera.url = QStringLiteral("rtsp://127.0.0.1:9/none");
        cameras.append(camera);
        QVERIFY(store.save(cameras));

        StdoutCapture text(dir.filePath("check.txt"));
        QCOMPARE(Cli::check(store, 2, false), 1);
        QVERIFY(text.read().contains(QStringLiteral("fail")));
    }

    void explainFailureNamesTheMissingDecoder()
    {
        // Captured from Fedora 45's ffmpeg-free 9.0.3 decoding an HEVC file:
        //   [vist#0:0/hevc @ 0x55...] Decoding requested, but no decoder found for: hevc
        // CameraStream drops the "[tag] " prefix first, so this is the line it
        // hands over. The point is that the tile stops echoing a codec name and
        // says what to install instead.
        const QString explained = StreamArgs::explainFailure(
            QStringLiteral("Decoding requested, but no decoder found for: hevc"));
        QVERIFY(explained.contains(QStringLiteral("HEVC")));
        QVERIFY(explained.contains(QStringLiteral("H.264")));
        QVERIFY(explained.contains(QStringLiteral("RPM Fusion")));

        // Everything else passes through untouched: this is a diagnosis for one
        // build difference, not a log filter.
        const QStringList passthrough{
            QStringLiteral("Connection refused"),
            QStringLiteral("401 Unauthorized"),
            QStringLiteral("Error opening input files: Invalid argument"),
        };
        for (const QString &line : passthrough)
            QCOMPARE(StreamArgs::explainFailure(line), line);
    }

    void pickFailureLinePrefersTheCauseOverTheWrapper()
    {
        // Exactly what ffmpeg-free prints for a stream it cannot decode: the
        // actionable line first, then a bare wrapper. Taking the last line threw
        // the diagnosis away, in the tile and in `huru-cam probe` alike.
        const QStringList captured{
            QStringLiteral("Decoding requested, but no decoder found for: hevc"),
            QStringLiteral("Error opening output files: Invalid argument"),
        };
        const QString picked = StreamArgs::pickFailureLine(captured);
        QVERIFY(picked.contains(QStringLiteral("HEVC")));
        QVERIFY(!picked.contains(QStringLiteral("Invalid argument")));

        // A batch of nothing but wrappers still has to say something.
        QCOMPARE(StreamArgs::pickFailureLine({QStringLiteral("Error opening output files: Invalid argument")}),
                 QStringLiteral("Error opening output files: Invalid argument"));

        // An ordinary failure is not swallowed by the rule.
        QCOMPARE(StreamArgs::pickFailureLine({QStringLiteral("Opening 'rtsp://cam/x' for reading"),
                                              QStringLiteral("Error opening input files: Connection refused")}),
                 QStringLiteral("Error opening input files: Connection refused"));

        QVERIFY(StreamArgs::isGenericWrapper(
            QStringLiteral("Error opening output files: Invalid argument")));
        QVERIFY(!StreamArgs::isGenericWrapper(
            QStringLiteral("Error opening output file /x.png: Permission denied")));
        QVERIFY(!StreamArgs::isGenericWrapper(QStringLiteral("Connection timed out")));
    }
};

QTEST_MAIN(HuruCamTests)
#include "huru-cam_tests.moc"
