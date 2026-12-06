#include <QBuffer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QTemporaryDir>
#include <QtTest>

#include "camerahub.h"
#include "camerastore.h"
#include "camerastream.h"
#include "mjpegparser.h"
#include "streamargs.h"

namespace {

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

    void retryBackoffIsBounded()
    {
        QCOMPARE(CameraStream::retryDelayMs(1), 2000);
        QCOMPARE(CameraStream::retryDelayMs(2), 4000);
        QCOMPARE(CameraStream::retryDelayMs(3), 8000);
        QCOMPARE(CameraStream::retryDelayMs(4), 16000);
        QCOMPARE(CameraStream::retryDelayMs(5), 30000);
        QCOMPARE(CameraStream::retryDelayMs(60), 30000);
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
};

QTEST_MAIN(HuruCamTests)
#include "huru-cam_tests.moc"
