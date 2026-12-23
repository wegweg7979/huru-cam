#include "theme.h"

#include <QColor>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTextStream>

namespace {

// Omarchy's colors.toml is a flat list of `key = "#rrggbb"`, so a line parser is
// enough and avoids a TOML dependency. The custom delimiter keeps the embedded
// double quotes legal inside the raw literal.
const QRegularExpression &colorLine()
{
    static const QRegularExpression re(
        QStringLiteral(R"re(^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=\s*"([^"]*)"\s*$)re"));
    return re;
}

QString valueFor(const QHash<QString, QString> &colors, const QString &key, const QString &fallback)
{
    const QString value = colors.value(key);
    // A theme is user-edited text; an unparseable colour would otherwise sail
    // into QML and silently break every binding that uses it.
    return value.isEmpty() || !QColor(value).isValid() ? fallback : value;
}

}  // namespace

Theme::Theme(const QString &currentDirectory, const QString &stateDirectory, QObject *parent, const QString &hyprctl)
    : QObject(parent),
      m_currentDirectory(currentDirectory),
      m_stateDirectory(stateDirectory),
      m_hyprctl(hyprctl)
{
    if (m_currentDirectory.isEmpty()) {
        m_stateDirectory = m_stateDirectory.isEmpty()
            ? QDir::homePath() + QStringLiteral("/.local/state/omarchy")
            : m_stateDirectory;
        m_currentDirectory = m_stateDirectory + QStringLiteral("/current/theme");
    } else if (m_stateDirectory.isEmpty()) {
        m_stateDirectory = QFileInfo(m_currentDirectory).absolutePath() + QStringLiteral("/..");
    }
    // An explicitly injected hyprctl (the tests) always polls; the default
    // one only makes sense inside a Hyprland session, which is exactly where
    // HYPRLAND_INSTANCE_SIGNATURE is set. Polling hyprctl on every other
    // compositor is a pointless fork every five seconds.
    const bool hyprctlInjected = !m_hyprctl.isEmpty();
    if (m_hyprctl.isEmpty())
        m_hyprctl = QStringLiteral("hyprctl");
    const bool pollRounding = hyprctlInjected
        || !qEnvironmentVariableIsEmpty("HYPRLAND_INSTANCE_SIGNATURE");

    m_debounce.setSingleShot(true);
    m_debounce.setInterval(120);
    connect(&m_debounce, &QTimer::timeout, this, &Theme::reload);
    // The watcher half of the pair: a theme switch rewrites colors.toml and
    // re-points the `current` symlink, which surfaces here as file and
    // directory changes. Debounce because a switch rewrites several files at
    // once. (reload() re-arms the paths, since a replaced path is dropped by
    // the watcher after it fires.)
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this,
            [this](const QString &) { m_debounce.start(); });
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this,
            [this](const QString &) { m_debounce.start(); });

    // Hyprland's rounding can change at runtime (a theme may set it), and it is
    // read through `hyprctl`, so poll it rather than watch a file. The poll is
    // fully asynchronous: refreshRounding() only starts the process, the
    // finished handler below parses its output, and m_roundingTimeout kills
    // it if it overruns. (This used to waitForFinished() on the GUI thread,
    // up to 1.2 s of frozen window every five seconds.)
    m_roundingPoll.setInterval(5000);
    connect(&m_roundingPoll, &QTimer::timeout, this, &Theme::refreshRounding);
    if (pollRounding)
        m_roundingPoll.start();

    m_roundingTimeout.setSingleShot(true);
    m_roundingTimeout.setInterval(1200);
    connect(&m_roundingTimeout, &QTimer::timeout, this, [this] {
        if (m_roundingProcess.state() != QProcess::NotRunning)
            m_roundingProcess.kill();
    });
    connect(&m_roundingProcess,
            qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this](int exitCode, QProcess::ExitStatus status) {
                m_roundingTimeout.stop();
                if (status != QProcess::NormalExit || exitCode != 0)
                    return;
                const QJsonObject root =
                    QJsonDocument::fromJson(m_roundingProcess.readAllStandardOutput()).object();
                if (!root.contains(QStringLiteral("int")))
                    return;
                const int radius = root.value(QStringLiteral("int")).toInt();
                if (radius != m_radius) {
                    m_radius = radius;
                    emit changed();
                }
            });
    connect(&m_roundingProcess, &QProcess::errorOccurred, this,
            [this](QProcess::ProcessError error) {
                if (error == QProcess::FailedToStart)
                    m_roundingTimeout.stop();
            });

    // Resolved once: Qt caches its font database per process, so this cannot
    // change under a running window (theme.h says why there is no NOTIFY).
    m_pixelFontFamily = pixelFamily(m_fontFamily);

    reload();
    if (pollRounding)
        refreshRounding();
}

Theme::~Theme()
{
    // Disconnect first: the finished lambda touches m_roundingTimeout and
    // friends, which are destroyed before the QProcess member that might
    // emit the signal. A hung hyprctl gets a kill and a bounded wait here --
    // the one place a synchronous wait is acceptable, at exit.
    m_roundingTimeout.stop();
    m_roundingPoll.stop();
    disconnect(&m_roundingProcess, nullptr, this, nullptr);
    if (m_roundingProcess.state() != QProcess::NotRunning) {
        m_roundingProcess.kill();
        m_roundingProcess.waitForFinished(500);
    }
}

QString Theme::pixelFamily(const QString &fallback)
{
    // The face ships with the hurunagus image (/usr/share/fonts/hurunagus) and can
    // also be installed per user, but this app is published from a COPR too -- on
    // a machine without it, asking for the family by name would silently draw in
    // whatever Qt falls back to. So ask the font database, and when the answer is
    // no, hand back the shell's own font. A headless run (the tests) has
    // no GUI application, and QFontDatabase would only warn there.
    if (!qobject_cast<QGuiApplication *>(QCoreApplication::instance()))
        return fallback;
    const QStringList families = QFontDatabase::families();
    for (const QString &family : families) {
        // Case-insensitively: the name comes back from fontconfig, not from us.
        if (family.compare(QStringLiteral("HuruPixel"), Qt::CaseInsensitive) == 0)
            return family;
    }
    return fallback;
}

QHash<QString, QString> Theme::readColors(const QString &path)
{
    QHash<QString, QString> colors;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return colors;

    QTextStream stream(&file);
    while (!stream.atEnd()) {
        const auto match = colorLine().match(stream.readLine());
        if (match.hasMatch())
            colors.insert(match.captured(1), match.captured(2));
    }
    return colors;
}

void Theme::reload()
{
    const QString colorsPath = m_currentDirectory + QStringLiteral("/colors.toml");
    const QHash<QString, QString> colors = readColors(colorsPath);

    m_accent = valueFor(colors, QStringLiteral("accent"), m_accent);
    m_background = valueFor(colors, QStringLiteral("background"), m_background);
    m_darkBackground = valueFor(colors, QStringLiteral("dark_background"), m_darkBackground);
    m_darkerBackground = valueFor(colors, QStringLiteral("darker_background"), m_darkerBackground);
    m_lighterBackground = valueFor(colors, QStringLiteral("lighter_background"), m_lighterBackground);
    m_foreground = valueFor(colors, QStringLiteral("foreground"), m_foreground);
    m_brightForeground = valueFor(colors, QStringLiteral("bright_foreground"), m_brightForeground);
    m_muted = valueFor(colors, QStringLiteral("muted"), m_muted);
    m_selection = valueFor(colors, QStringLiteral("selection"), m_selection);
    m_red = valueFor(colors, QStringLiteral("red"), m_red);
    m_yellow = valueFor(colors, QStringLiteral("yellow"), m_yellow);
    m_green = valueFor(colors, QStringLiteral("green"), m_green);
    m_cyan = valueFor(colors, QStringLiteral("cyan"), m_cyan);
    m_blue = valueFor(colors, QStringLiteral("blue"), m_blue);
    m_magenta = valueFor(colors, QStringLiteral("magenta"), m_magenta);

    // The theme name is the directory Omarchy's `current` symlink points at.
    const QFileInfo current(m_stateDirectory + QStringLiteral("/current"));
    const QString target = current.isSymLink() ? current.symLinkTarget() : QString();
    if (!target.isEmpty())
        m_name = QFileInfo(target).fileName();

    rearmWatcher();
    emit changed();
}

void Theme::rearmWatcher()
{
    // A theme switch replaces the watched files, and QFileSystemWatcher drops
    // paths that are removed or replaced, so re-add the directory every reload.
    const QStringList watched = m_watcher.files() + m_watcher.directories();
    if (!watched.isEmpty())
        m_watcher.removePaths(watched);
    if (QFileInfo::exists(m_currentDirectory))
        m_watcher.addPath(m_currentDirectory);
    const QString colorsPath = m_currentDirectory + QStringLiteral("/colors.toml");
    if (QFileInfo::exists(colorsPath))
        m_watcher.addPath(colorsPath);
    const QString currentLink = m_stateDirectory + QStringLiteral("/current");
    if (QFileInfo::exists(currentLink))
        m_watcher.addPath(currentLink);
}

void Theme::refreshRounding()
{
    if (m_roundingProcess.state() != QProcess::NotRunning) {
        qWarning().noquote() << "huru-cam: hyprctl is still running; skipping this rounding poll";
        return;
    }
    // Fire and forget: the finished handler in the constructor parses the
    // reply, and m_roundingTimeout kills the process if it overruns. Nothing
    // here may block -- this runs on a 5 s GUI-thread timer.
    m_roundingProcess.start(m_hyprctl, {QStringLiteral("-j"), QStringLiteral("getoption"), QStringLiteral("decoration:rounding")});
    m_roundingTimeout.start();
}
