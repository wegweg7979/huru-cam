#include "cli.h"

#include "streamargs.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QTextStream>
#include <QRunnable>
#include <QThreadPool>
#include <QUrl>

#include <utility>
#include <vector>

namespace {

struct ProbeResult {
    bool ok = false;
    QString codec;
    int width = 0;
    int height = 0;
    double fps = 0.0;
    QString error;
};

double parseRate(const QString &rate)
{
    const QStringList parts = rate.split(QLatin1Char('/'));
    if (parts.size() == 2 && parts.at(1).toDouble() > 0)
        return parts.at(0).toDouble() / parts.at(1).toDouble();
    return rate.toDouble();
}

ProbeResult probeWithFfmpeg(const QString &url, int timeoutSeconds)
{
    ProbeResult result;
    QProcess process;
    QStringList arguments{
        QStringLiteral("-hide_banner"), QStringLiteral("-nostdin"),
        QStringLiteral("-loglevel"), QStringLiteral("info"),
        QStringLiteral("-f"), QStringLiteral("lavfi"),
        QStringLiteral("-i"), url.mid(6),
        QStringLiteral("-frames:v"), QStringLiteral("2"),
        QStringLiteral("-f"), QStringLiteral("null"), QStringLiteral("-"),
    };
    process.start(QStringLiteral("ffmpeg"), arguments);
    if (!process.waitForStarted(3000)) {
        result.error = QObject::tr("ffmpeg is not installed (or would not start)");
        return result;
    }
    if (!process.waitForFinished((qMax(1, timeoutSeconds) + 3) * 1000)) {
        process.kill();
        process.waitForFinished(2000);
        result.error = QObject::tr("no answer in %1 s").arg(timeoutSeconds);
        return result;
    }

    // ffprobe carries no libavfilter, so a lavfi test input can only be checked by
    // ffmpeg itself. Its info line is the only place the size and rate appear.
    const QString errorText = QString::fromUtf8(process.readAllStandardError());
    static const QRegularExpression streamLine(
        QStringLiteral(R"(Video:\s*([A-Za-z0-9_]+).*?(\d+)x(\d+).*?(\d+(?:\.\d+)?) fps)"));
    const QRegularExpressionMatch match = streamLine.match(errorText);
    if (process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0
        && match.hasMatch()) {
        result.ok = true;
        result.codec = match.captured(1);
        result.width = match.captured(2).toInt();
        result.height = match.captured(3).toInt();
        result.fps = match.captured(4).toDouble();
        return result;
    }

    const QString picked = StreamArgs::pickFailureLine(errorText.split(QLatin1Char('\n')));
    result.error = picked.isEmpty() ? QObject::tr("the test input did not decode") : picked;
    return result;
}

ProbeResult probeUrl(const QString &url, const QString &transport, int timeoutSeconds)
{
    ProbeResult result;

    if (url.startsWith(QLatin1String("lavfi:")))
        return probeWithFfmpeg(url, timeoutSeconds);

    QProcess process;
    process.start(QStringLiteral("ffprobe"),
                  StreamArgs::ffprobe(url, transport, timeoutSeconds));
    if (!process.waitForStarted(3000)) {
        result.error = QObject::tr("ffprobe is not installed (or would not start)");
        return result;
    }

    const int budget = (qMax(1, timeoutSeconds) + 3) * 1000;
    if (!process.waitForFinished(budget)) {
        process.kill();
        process.waitForFinished(2000);
        result.error = QObject::tr("no answer in %1 s").arg(timeoutSeconds);
        return result;
    }

    const QByteArray output = process.readAllStandardOutput();
    // ffmpeg prefixes its complaint with the input it could not open, and probe
    // already prints the camera's name or URL. Keep the last line (the cause) and
    // drop that prefix so the message is one sentence, not the URL twice.
    // Redaction is per LINE, and redact() matches anywhere in the line: the
    // URL is rarely the first thing on it (a "[tcp @ ...]" line comes first,
    // and the cause line may embed the URL mid-sentence).
    QStringList errorLines;
    for (const QString &raw : QString::fromUtf8(process.readAllStandardError())
                                  .split(QLatin1Char('\n'))) {
        const QString line = raw.trimmed();
        if (!line.isEmpty())
            errorLines.append(StreamArgs::redact(line));
    }
    QString errorText = StreamArgs::pickFailureLine(errorLines);
    const QString shown = StreamArgs::redact(url);
    if (errorText.startsWith(shown)) {
        errorText.remove(0, shown.size());
        if (errorText.startsWith(QStringLiteral(": ")))
            errorText.remove(0, 2);
    }
    if (errorText.size() > 300)
        errorText = errorText.left(300);

    const QJsonDocument document = QJsonDocument::fromJson(output);
    if (document.isObject()) {
        const QJsonObject root = document.object();
        const QJsonArray streams = root.value(QStringLiteral("streams")).toArray();
        if (!streams.isEmpty()) {
            const QJsonObject stream = streams.first().toObject();
            result.ok = stream.value(QStringLiteral("width")).toInt() > 0;
            result.codec = stream.value(QStringLiteral("codec_name")).toString();
            result.width = stream.value(QStringLiteral("width")).toInt();
            result.height = stream.value(QStringLiteral("height")).toInt();
            result.fps = parseRate(stream.value(QStringLiteral("avg_frame_rate")).toString());
        }
    }

    if (!result.ok && result.error.isEmpty())
        result.error = errorText.isEmpty() ? QObject::tr("no video stream found")
                                           : StreamArgs::explainFailure(errorText);
    return result;
}

// One probe on a pool thread. The pool gives the blocking QProcess waits a
// proper Qt thread (event dispatcher and all); the task itself owns nothing
// but its own result slot.
//
// The results live in a std::vector, not a QVector/QList: four of these run at
// once and each writes its own element, and Qt's containers are not thread-safe
// for concurrent writes (every non-const element access runs the implicit-share
// detach path). std::vector has no such machinery, so element-wise writes from
// distinct threads are the plain memory operations they look like.
class ProbeTask : public QRunnable {
public:
    ProbeTask(std::vector<ProbeResult> *results, int row, Camera camera, int timeoutSeconds)
        : m_results(results), m_row(row), m_camera(std::move(camera)),
          m_timeoutSeconds(timeoutSeconds)
    {
    }

    void run() override
    {
        ProbeResult &slot = (*m_results)[static_cast<size_t>(m_row)];
        if (!m_camera.configured())
            slot.error = QObject::tr("no url configured");
        else
            slot = probeUrl(m_camera.url, m_camera.transport, m_timeoutSeconds);
    }

private:
    std::vector<ProbeResult> *m_results;
    int m_row;
    Camera m_camera;
    int m_timeoutSeconds;
};

QString describe(const ProbeResult &result)
{
    return QStringLiteral("%1x%2 %3 %4 fps")
        .arg(result.width)
        .arg(result.height)
        .arg(result.codec.isEmpty() ? QStringLiteral("?") : result.codec)
        .arg(result.fps, 0, 'f', 1);
}

}  // namespace

int Cli::list(CameraStore &store, bool json)
{
    // read(), not load(): a query must not seed a config file as a side effect.
    const QVector<Camera> cameras = store.read();
    if (!store.lastError().isEmpty()) {
        QTextStream(stderr) << "error: " << store.lastError() << Qt::endl;
        return 2;
    }

    if (json) {
        QJsonArray array;
        for (const Camera &camera : cameras) {
            QJsonObject entry;
            entry.insert(QStringLiteral("name"), camera.name);
            entry.insert(QStringLiteral("url"), StreamArgs::redact(camera.url));
            entry.insert(QStringLiteral("transport"), camera.transport);
            entry.insert(QStringLiteral("configured"), camera.configured());
            array.append(entry);
        }
        QJsonObject root;
        root.insert(QStringLiteral("config"), store.path());
        root.insert(QStringLiteral("cameras"), array);
        QTextStream(stdout) << QJsonDocument(root).toJson(QJsonDocument::Compact) << Qt::endl;
        return 0;
    }

    QTextStream out(stdout);
    out << store.path() << Qt::endl;
    if (cameras.isEmpty()) {
        out << "(no cameras configured)" << Qt::endl;
        return 0;
    }
    for (int i = 0; i < cameras.size(); ++i) {
        const Camera &camera = cameras.at(i);
        out << i << "  " << camera.name.leftJustified(16) << "  " << camera.transport
            << "  ";
        if (camera.configured())
            out << StreamArgs::redact(camera.url);
        else
            out << "(no url)";
        out << Qt::endl;
    }
    return 0;
}

int Cli::probe(CameraStore &store, const QString &target, const QString &transport,
               int timeoutSeconds, bool json)
{
    QString url = target.trimmed();
    QString transportToUse = transport.trimmed().isEmpty() ? QStringLiteral("tcp") : transport;
    QString label;

    // A bare index addresses a row of the config, which is what `huru-cam list`
    // prints -- copying an RTSP URL with a password onto a command line is not
    // something the app should require.
    bool isIndex = false;
    const int row = url.toInt(&isIndex);
    if (isIndex) {
        const QVector<Camera> cameras = store.read();
        if (!store.lastError().isEmpty()) {
            QTextStream(stderr) << "error: " << store.lastError() << Qt::endl;
            return 2;
        }
        if (row < 0 || row >= cameras.size()) {
            QTextStream(stderr) << "error: no camera " << row << " (the config has "
                                << cameras.size() << ")" << Qt::endl;
            return 2;
        }
        const Camera &camera = cameras.at(row);
        if (!camera.configured()) {
            QTextStream(stderr) << "error: camera " << row << " has no url — add one in the "
                                   "window (C) or in " << store.path() << Qt::endl;
            return 2;
        }
        url = camera.url;
        label = camera.name;
        if (transport.isNull() || transport.isEmpty())
            transportToUse = camera.transport;
    }

    if (!StreamArgs::usable(url)) {
        QTextStream(stderr) << "error: no stream url given" << Qt::endl;
        return 2;
    }

    const ProbeResult result = probeUrl(url, transportToUse, timeoutSeconds);

    if (json) {
        QJsonObject entry;
        entry.insert(QStringLiteral("url"), StreamArgs::redact(url));
        if (!label.isEmpty())
            entry.insert(QStringLiteral("name"), label);
        entry.insert(QStringLiteral("transport"), transportToUse);
        entry.insert(QStringLiteral("ok"), result.ok);
        if (result.ok) {
            entry.insert(QStringLiteral("codec"), result.codec);
            entry.insert(QStringLiteral("width"), result.width);
            entry.insert(QStringLiteral("height"), result.height);
            entry.insert(QStringLiteral("fps"), result.fps);
        } else {
            entry.insert(QStringLiteral("error"), result.error);
        }
        QTextStream(stdout) << QJsonDocument(entry).toJson(QJsonDocument::Compact) << Qt::endl;
    } else if (result.ok) {
        QTextStream(stdout) << (label.isEmpty() ? StreamArgs::redact(url) : label) << ": "
                            << describe(result) << Qt::endl;
    } else {
        QTextStream(stderr) << "error: " << (label.isEmpty() ? StreamArgs::redact(url) : label)
                            << ": " << result.error << Qt::endl;
    }

    return result.ok ? 0 : 1;
}

int Cli::check(CameraStore &store, int timeoutSeconds, bool json)
{
    const QVector<Camera> cameras = store.read();
    if (!store.lastError().isEmpty()) {
        QTextStream(stderr) << "error: " << store.lastError() << Qt::endl;
        return 2;
    }
    if (cameras.isEmpty()) {
        // No config at all (the CLI never seeds one). Nothing is unreachable, so
        // the exit code stays 0 and the output says why it is empty.
        if (json)
            QTextStream(stdout) << "[]" << Qt::endl;
        else
            QTextStream(stdout) << "(no cameras configured)" << Qt::endl;
        return 0;
    }
    int failures = 0;

    // Probe in parallel, a few at a time: sequentially, nine dead cameras at
    // the default 8 s timeout took ~99 s for a `check` whose whole job is to
    // answer quickly. Each worker owns its own QProcess and only writes its
    // own result slot; output order stays the config order.
    std::vector<ProbeResult> results(static_cast<size_t>(cameras.size()));
    constexpr int kProbesPerBatch = 4;
    for (int first = 0; first < cameras.size(); first += kProbesPerBatch) {
        const int last = qMin(cameras.size(), first + kProbesPerBatch);
        for (int row = first; row < last; ++row)
            QThreadPool::globalInstance()->start(
                new ProbeTask(&results, row, cameras.at(row), timeoutSeconds));
        QThreadPool::globalInstance()->waitForDone();
    }

    QJsonArray rows;
    QTextStream out(stdout);
    for (int row = 0; row < cameras.size(); ++row) {
        const Camera &camera = cameras.at(row);
        const ProbeResult &result = results[static_cast<size_t>(row)];
        // A slot with no address is not an unreachable camera. The default
        // config seeds two empty slots, so counting them as failures made
        // `check` exit 1 forever -- and its exit code is the whole contract a
        // script waits on.
        const bool configured = camera.configured();
        if (configured && !result.ok)
            ++failures;

        if (json) {
            QJsonObject entry;
            entry.insert(QStringLiteral("name"), camera.name);
            entry.insert(QStringLiteral("url"), StreamArgs::redact(camera.url));
            entry.insert(QStringLiteral("configured"), configured);
            entry.insert(QStringLiteral("ok"), configured && result.ok);
            entry.insert(QStringLiteral("status"),
                         !configured ? QStringLiteral("unused")
                                     : (result.ok ? QStringLiteral("ok")
                                                  : QStringLiteral("unreachable")));
            if (configured && result.ok) {
                entry.insert(QStringLiteral("codec"), result.codec);
                entry.insert(QStringLiteral("width"), result.width);
                entry.insert(QStringLiteral("height"), result.height);
                entry.insert(QStringLiteral("fps"), result.fps);
            } else if (configured) {
                entry.insert(QStringLiteral("error"), result.error);
            }
            rows.append(entry);
        } else {
            out << camera.name.leftJustified(16) << "  ";
            if (!configured)
                out << "unused  (no url)";
            else if (result.ok)
                out << "ok    " << describe(result);
            else
                out << "fail  " << result.error;
            out << Qt::endl;
        }
    }

    if (json)
        QTextStream(stdout) << QJsonDocument(rows).toJson(QJsonDocument::Compact) << Qt::endl;

    return failures == 0 ? 0 : 1;
}
