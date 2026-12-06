#include "camerastore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTextStream>

namespace {

// `key = "value"` with an optional trailing comment. Values are simple strings;
// escaping covers the quote and the backslash, nothing else.
const QRegularExpression &assignment()
{
    static const QRegularExpression re(
        QStringLiteral(R"re(^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=\s*"(.*)"\s*(?:#.*)?$)re"));
    return re;
}

QString unescape(const QString &value)
{
    QString result;
    result.reserve(value.size());
    bool escaped = false;
    for (const QChar c : value) {
        if (escaped) {
            result.append(c);
            escaped = false;
        } else if (c == QLatin1Char('\\')) {
            escaped = true;
        } else {
            result.append(c);
        }
    }
    if (escaped)
        result.append(QLatin1Char('\\'));
    return result;
}

QString escape(const QString &value)
{
    QString result = value;
    result.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    result.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return result;
}

// ffmpeg's transport names, lowercased; anything else means the camera's own
// default (TCP here, because that is the one that survives Wi-Fi).
QString normaliseTransport(const QString &value)
{
    return value.compare(QLatin1String("udp"), Qt::CaseInsensitive) == 0
        ? QStringLiteral("udp")
        : QStringLiteral("tcp");
}

}  // namespace

CameraStore::CameraStore(const QString &path)
    : m_path(path.isEmpty() ? defaultPath() : path)
{
}

QString CameraStore::defaultPath()
{
    const QString base = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    return (base.isEmpty() ? QDir::homePath() + QStringLiteral("/.config") : base)
        + QStringLiteral("/huru-cam/cameras.toml");
}

QVector<Camera> CameraStore::defaults()
{
    QVector<Camera> cameras;
    for (int i = 1; i <= 2; ++i) {
        Camera camera;
        camera.name = QStringLiteral("Camera %1").arg(i);
        cameras.append(camera);
    }
    return cameras;
}

QVector<Camera> CameraStore::load()
{
    QFile file(m_path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        // First run. Seeding the file is what makes the empty slots survive a
        // restart, and it puts the format in front of the user once, where it can
        // be edited by hand.
        const QVector<Camera> seeded = defaults();
        save(seeded);
        return seeded;
    }
    return parse(QString::fromUtf8(file.readAll()));
}

bool CameraStore::save(const QVector<Camera> &cameras) const
{
    const QFileInfo info(m_path);
    if (!QDir().mkpath(info.absolutePath()))
        return false;

    QSaveFile file(m_path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
        return false;
    // A camera URL commonly carries the camera's password. The file is the
    // user's own, but nobody else on the machine has any business reading it.
    file.setPermissions(QFile::ReadOwner | QFile::WriteOwner);

    const QByteArray contents = serialize(cameras).toUtf8();
    if (file.write(contents) != contents.size())
        return false;
    return file.commit();
}

QVector<Camera> CameraStore::parse(const QString &text)
{
    QVector<Camera> cameras;
    Camera current;
    bool inCamera = false;

    const QStringList lines = text.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#')))
            continue;

        if (trimmed == QLatin1String("[[camera]]")) {
            if (inCamera)
                cameras.append(current);
            current = Camera();
            inCamera = true;
            continue;
        }

        if (!inCamera)
            continue;

        const QRegularExpressionMatch match = assignment().match(line);
        if (!match.hasMatch())
            continue;

        const QString key = match.captured(1);
        const QString value = unescape(match.captured(2));
        if (key == QLatin1String("name"))
            current.name = value;
        else if (key == QLatin1String("url"))
            current.url = value;
        else if (key == QLatin1String("transport"))
            current.transport = normaliseTransport(value);
        // Unknown keys are ignored on purpose: this file may grow a key in a
        // later version, and an older app must still open the cameras it knows.
    }

    if (inCamera)
        cameras.append(current);

    return cameras;
}

QString CameraStore::serialize(const QVector<Camera> &cameras)
{
    QTextStream out;
    QString text;
    out.setString(&text);
    out << "# huru-cam cameras\n"
        << "#\n"
        << "# The window rewrites this file when you edit cameras in it (C), so a\n"
        << "# hand edit is safe but comments are not kept. Any ffmpeg input works as\n"
        << "# a url: an rtsp:// address, a local file, or lavfi:testsrc2=size=1280x720\n"
        << "# for a test pattern. transport is tcp (default) or udp, for rtsp only.\n";

    for (const Camera &camera : cameras) {
        out << "\n[[camera]]\n"
            << "name = \"" << escape(camera.name) << "\"\n"
            << "url = \"" << escape(camera.url) << "\"\n"
            << "transport = \"" << normaliseTransport(camera.transport) << "\"\n";
    }
    out.flush();
    return text;
}
