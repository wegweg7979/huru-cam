#pragma once

#include <QString>
#include <QVector>

// One camera as it is written in ~/.config/huru-cam/cameras.toml.
struct Camera {
    QString name;
    QString url;
    QString transport = QStringLiteral("tcp");

    bool configured() const { return !url.trimmed().isEmpty(); }
};

// The camera list and its file.
//
// The file is a small, deliberately boring TOML subset -- repeated `[[camera]]`
// tables with name/url/transport -- because it has to be hand-editable when a
// camera's address changes and the app is not running. Any other ffmpeg input
// works as a URL too (a file path, `lavfi:testsrc2=...`), which is what lets the
// app be exercised without a camera on the network.
class CameraStore {
public:
    explicit CameraStore(const QString &path = QString());

    QString path() const { return m_path; }
    static QString defaultPath();

    // Reads the file. When it does not exist yet, two empty camera slots are
    // written so the next launch opens on something the user can fill in rather
    // than an empty window. A file that exists but holds no cameras is honoured
    // as it is -- an empty window is a legitimate choice.
    QVector<Camera> load();

    // Writes the whole file atomically (0600: URLs often carry a password).
    bool save(const QVector<Camera> &cameras) const;

    // Unused slot names, so a first run has something to show and the user does
    // not have to invent a name before typing an address.
    static QVector<Camera> defaults();

    // Pure text in / out, so both can be tested without touching a disk.
    static QVector<Camera> parse(const QString &text);
    static QString serialize(const QVector<Camera> &cameras);

private:
    QString m_path;
};
