#include "camerastore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTextStream>

namespace {

// `key = "value"` or `key = 'value'` (a TOML literal string, no escapes),
// with an optional trailing comment. Group 2 is the double-quoted body (with
// escapes still in it), group 3 the literal body; exactly one participates.
const QRegularExpression &assignment()
{
    // The double-quoted body is escape-aware ((?:\\.|[^"\\])*) rather than
    // "(.*)": a greedy body eats the closing quote whenever a trailing
    // comment contains one ("the "east" gate").
    static const QRegularExpression re(
        QStringLiteral(R"re(^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(?:"((?:\\.|[^"\\])*)"|'([^']*)')\s*(?:#.*)?$)re"));
    return re;
}

// `[[camera]]` with optional inner whitespace and a trailing comment -- both
// things hand editors routinely add to a header line.
const QRegularExpression &cameraHeader()
{
    static const QRegularExpression re(
        QStringLiteral(R"re(^\[\[\s*camera\s*\]\]\s*(?:#.*)?$)re"));
    return re;
}

// Decodes TOML basic-string escapes. Unknown escapes keep the escaped
// character (the old behaviour dropped the backslash and kept the letter,
// which is at least predictable); \uXXXX / \UXXXXXXXX decode properly.
QString unescape(const QString &value)
{
    QString result;
    result.reserve(value.size());
    for (int i = 0; i < value.size(); ++i) {
        const QChar c = value.at(i);
        if (c != QLatin1Char('\\') || i + 1 >= value.size()) {
            result.append(c);
            continue;
        }
        const QChar escaped = value.at(++i);
        switch (escaped.unicode()) {
        case 'n':
            result.append(QLatin1Char('\n'));
            break;
        case 't':
            result.append(QLatin1Char('\t'));
            break;
        case 'r':
            result.append(QLatin1Char('\r'));
            break;
        case 'u':
        case 'U': {
            const int digits = escaped == QLatin1Char('u') ? 4 : 8;
            bool ok = false;
            const uint code = value.mid(i + 1, digits).toUInt(&ok, 16);
            if (ok && code <= 0x10FFFF) {
                // Not QChar::fromRune: that is Qt 6.10+ and the build image
                // carries an older Qt. Encode a surrogate pair by hand.
                if (code <= 0xFFFF) {
                    result.append(QChar(static_cast<ushort>(code)));
                } else {
                    const uint v = code - 0x10000;
                    result.append(QChar(static_cast<ushort>(0xD800 + (v >> 10))));
                    result.append(QChar(static_cast<ushort>(0xDC00 + (v & 0x3FF))));
                }
                i += digits;
            } else {
                result.append(escaped);
            }
            break;
        }
        default:
            result.append(escaped);
            break;
        }
    }
    return result;
}

QString escape(const QString &value)
{
    QString result;
    result.reserve(value.size() + 4);
    for (const QChar c : value) {
        const ushort u = c.unicode();
        if (c == QLatin1Char('\\'))
            result += QStringLiteral("\\\\");
        else if (c == QLatin1Char('"'))
            result += QStringLiteral("\\\"");
        else if (c == QLatin1Char('\n'))
            result += QStringLiteral("\\n");
        else if (c == QLatin1Char('\t'))
            result += QStringLiteral("\\t");
        else if (c == QLatin1Char('\r'))
            result += QStringLiteral("\\r");
        else if (u < 0x20)
            result += QStringLiteral("\\u%1").arg(u, 4, 16, QLatin1Char('0'));
        else
            result.append(c);
    }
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
    if (!QFileInfo::exists(m_path)) {
        // First run. Seeding the file is what makes the empty slots survive a
        // restart, and it puts the format in front of the user once, where it can
        // be edited by hand. Only the window does this -- read() is the CLI's.
        m_lastError.clear();
        const QVector<Camera> seeded = defaults();
        save(seeded);
        return seeded;
    }
    return read();
}

QVector<Camera> CameraStore::read()
{
    m_lastError.clear();

    if (!QFileInfo::exists(m_path))
        return {};

    if (QFileInfo(m_path).isDir()) {
        // Checked explicitly: QFile can open a directory read-only on Linux
        // and would then parse as an empty (but error-free) config.
        m_lastError = QStringLiteral("could not read %1: it is a directory").arg(m_path);
        return {};
    }

    QFile file(m_path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        // The file is there but unreadable. Seeding over it (the old first-run
        // path) would destroy the user's camera list -- passwords included --
        // and save() happily replaces a write-only file. Report instead, and
        // leave the bytes exactly as they are.
        m_lastError = QStringLiteral("could not read %1: %2").arg(m_path, file.errorString());
        return {};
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

    // An editor that writes a UTF-8 BOM puts U+FEFF before the first line;
    // trimmed() does not remove it, and a BOM'd first header would silently
    // drop the first camera.
    QString body = text;
    if (body.startsWith(QChar(0xFEFF)))
        body.remove(0, 1);

    const QStringList lines = body.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#')))
            continue;

        if (cameraHeader().match(trimmed).hasMatch()) {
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
        // Group 2 = basic (double-quoted, escapes decoded); group 3 = literal
        // (single-quoted, taken verbatim -- a backslash there is a backslash).
        const QString value = match.capturedStart(2) >= 0 ? unescape(match.captured(2))
                                                           : match.captured(3);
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
