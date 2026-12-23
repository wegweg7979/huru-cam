// huru-cam — a small window onto the house's RTSP cameras. Two tiles by default,
// one camera filling the window when asked, and nothing to click through.
//
// The picture is decoded by ffmpeg children (one per camera) and drawn by
// CameraView; this file is the wiring: one binary whose class (GUI or console) is
// decided by the arguments, so every headless command works with no display.

#include <QCoreApplication>
#include <QDir>
#include <QGuiApplication>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QPointer>
#include <QQmlContext>
#include <QSettings>
#include <QTextStream>
#include <QTimer>
#include <QWindow>

#include <csignal>
#include <memory>
#include <unistd.h>

#include "camerahub.h"
#include "camerastore.h"
#include "cameraview.h"
#include "cli.h"
#include "streamargs.h"
#include "theme.h"

namespace {

// The version comes from CMake's project(VERSION ...) -- one place to bump,
// instead of a literal here drifting from the RPM's Version: line. The
// fallback only serves an ad-hoc compile of this file outside CMake.
#ifndef HURUCAM_VERSION
#define HURUCAM_VERSION "0.1.0"
#endif

// The class is chosen from argv BEFORE anything is constructed: a
// QGuiApplication with no display aborts inside its own constructor, and a
// headless `huru-cam check` in a cron job must not do that. Only a bare launch
// (the desktop entry) opens the window; every word -- including a typo -- takes
// the console path and gets a real error.
bool needsGui(int argc)
{
    return argc < 2;
}

void printUsage(QTextStream &out)
{
    out << "Usage:\n"
        << "  huru-cam                              open the camera wall\n"
        << "  huru-cam list [--json]                show the configured cameras\n"
        << "  huru-cam probe [options] <url|index>  check one stream with ffprobe\n"
        << "  huru-cam check [options]              check every camera with an address\n"
        << "  huru-cam --version | --help\n"
        << "\n"
        << "Options:\n"
        << "  --transport tcp|udp   RTSP transport (default: tcp, or the camera's own)\n"
        << "  --timeout <seconds>   how long to wait for an answer (default: 8)\n"
        << "  --json                machine-readable output; a camera's url is shown\n"
        << "                        with its password redacted\n"
        << "\n"
        << "A camera's url may be any ffmpeg input, so a missing camera can be stood in\n"
        << "for with lavfi:testsrc2=size=1280x720:rate=15.\n"
        << "Config: " << CameraStore::defaultPath() << "\n";
}

// GUI path: hand the quit to the event loop instead of calling quit() from
// inside a signal handler (which is not async-signal-safe territory).
void requestQuit(int)
{
    if (QCoreApplication *app = QCoreApplication::instance())
        QMetaObject::invokeMethod(app, "quit", Qt::QueuedConnection);
}

// CLI path: there is no event loop to quit (runCli blocks in waitForFinished
// inside ffprobe), so a TERM/INT here must end the process now -- the old
// handler called quit() into the void and `check` ran to completion no
// matter how firmly it was signalled. _exit is async-signal-safe; the
// convention is 128+signum.
void requestExit(int signalNumber)
{
    _exit(signalNumber == SIGINT ? 130 : 143);
}

struct Options {
    QStringList positional;
    bool json = false;
    int timeoutSeconds = 8;
    QString transport;  // empty = unspecified
    QString error;
};

Options parseOptions(const QStringList &arguments)
{
    Options options;
    for (int i = 0; i < arguments.size(); ++i) {
        const QString &argument = arguments.at(i);
        if (argument == QLatin1String("--json")) {
            options.json = true;
        } else if (argument == QLatin1String("--timeout")
                   || argument.startsWith(QLatin1String("--timeout="))) {
            QString value;
            if (argument.contains(QLatin1Char('='))) {
                value = argument.section(QLatin1Char('='), 1);
            } else if (i + 1 < arguments.size()) {
                value = arguments.at(++i);
            }
            bool ok = false;
            const int seconds = value.toInt(&ok);
            if (!ok || seconds < 1 || seconds > 120) {
                options.error = QStringLiteral("--timeout wants 1-120 seconds, not \"%1\"")
                                    .arg(value);
                return options;
            }
            options.timeoutSeconds = seconds;
        } else if (argument == QLatin1String("--transport")
                   || argument.startsWith(QLatin1String("--transport="))) {
            QString value;
            if (argument.contains(QLatin1Char('='))) {
                value = argument.section(QLatin1Char('='), 1);
            } else if (i + 1 < arguments.size()) {
                value = arguments.at(++i);
            }
            value = value.toLower();
            if (value != QLatin1String("tcp") && value != QLatin1String("udp")) {
                options.error = QStringLiteral("--transport wants tcp or udp, not \"%1\"")
                                    .arg(value);
                return options;
            }
            options.transport = value;
        } else if (argument.startsWith(QLatin1Char('-'))) {
            options.error = QStringLiteral("unknown option \"%1\"").arg(argument);
            return options;
        } else {
            options.positional.append(argument);
        }
    }
    return options;
}

int runCli(const QStringList &arguments)
{
    // Named streams: `Qt::endl` takes QTextStream&, so it cannot be chained onto a
    // temporary. They also make sure stderr is flushed before the usage goes to
    // stdout, which is the order a caller reads.
    QTextStream out(stdout);
    QTextStream err(stderr);

    const QString command = arguments.isEmpty() ? QString() : arguments.first();
    const QStringList rest = arguments.mid(1);

    if (command == QLatin1String("--version") || command == QLatin1String("-v")) {
        out << "huru-cam " << HURUCAM_VERSION << Qt::endl;
        return 0;
    }
    if (command == QLatin1String("--help") || command == QLatin1String("-h")
        || command == QLatin1String("help")) {
        printUsage(out);
        return 0;
    }

    const Options options = parseOptions(rest);
    if (!options.error.isEmpty()) {
        err << "error: " << options.error << Qt::endl;
        out << Qt::endl;
        printUsage(out);
        return 2;
    }

    CameraStore store;
    if (command == QLatin1String("list")) {
        if (!options.positional.isEmpty()) {
            err << "error: list takes no arguments" << Qt::endl;
            return 2;
        }
        return Cli::list(store, options.json);
    }
    if (command == QLatin1String("probe")) {
        if (options.positional.size() != 1) {
            err << "error: probe wants exactly one url or camera index" << Qt::endl;
            printUsage(out);
            return 2;
        }
        return Cli::probe(store, options.positional.first(), options.transport,
                          options.timeoutSeconds, options.json);
    }
    if (command == QLatin1String("check")) {
        if (!options.positional.isEmpty()) {
            err << "error: check takes no arguments" << Qt::endl;
            return 2;
        }
        return Cli::check(store, options.timeoutSeconds, options.json);
    }

    err << "error: unknown command \"" << command << "\"" << Qt::endl;
    printUsage(out);
    return 2;
}

int runGui(int argc, char *argv[])
{
    QGuiApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("huru-cam"));
    app.setApplicationDisplayName(QStringLiteral("huru-cam"));
    app.setOrganizationName(QStringLiteral("hurunagus"));
    app.setDesktopFileName(QStringLiteral("huru-cam"));
    app.setWindowIcon(QIcon::fromTheme(QStringLiteral("huru-cam")));
    // Registered only now that an application instance exists for the queued
    // quit to target; before this, the default disposition (die) is fine.
    std::signal(SIGTERM, requestQuit);
    std::signal(SIGINT, requestQuit);

    Theme theme;
    CameraHub cameras{CameraStore()};

    // The picture item is a C++ type; the rest of the UI is QML.
    qmlRegisterType<CameraView>("HuruCam", 1, 0, "CameraView");

    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("theme"), &theme);
    engine.rootContext()->setContextProperty(QStringLiteral("cameras"), &cameras);
    engine.rootContext()->setContextProperty(QStringLiteral("configPath"),
                                             cameras.configPath());
    engine.rootContext()->setContextProperty(QStringLiteral("appVersion"),
                                             QStringLiteral(HURUCAM_VERSION));

    engine.loadFromModule("HuruCam", "Main");
    if (engine.rootObjects().isEmpty())
        return 1;

    // Window geometry survives between launches. QWindow has no
    // saveGeometry()/restoreGeometry() (those are QWidget's), so the size and
    // position are stored as plain values. On Wayland the compositor decides
    // placement and may ignore the position; the size is honoured.
    // QSettings is shared, because it is a QObject and cannot be captured by
    // value, and aboutToQuit can in principle be delivered while this stack
    // frame is already unwinding past `engine`/`settings`.
    auto settings = std::make_shared<QSettings>();
    if (auto *window = qobject_cast<QWindow *>(engine.rootObjects().first())) {
        const int width = settings->value(QStringLiteral("windowWidth"), 0).toInt();
        const int height = settings->value(QStringLiteral("windowHeight"), 0).toInt();
        if (width > 0 && height > 0)
            window->resize(width, height);
        if (settings->contains(QStringLiteral("windowX"))) {
            const int x = settings->value(QStringLiteral("windowX")).toInt();
            const int y = settings->value(QStringLiteral("windowY")).toInt();
            window->setPosition(x, y);
        }
        QObject::connect(&app, &QGuiApplication::aboutToQuit, &app,
                         [guard = QPointer<QWindow>(window), settings] {
                             if (!guard || guard->visibility() == QWindow::Minimized)
                                 return;
                             settings->setValue(QStringLiteral("windowWidth"), guard->width());
                             settings->setValue(QStringLiteral("windowHeight"), guard->height());
                             settings->setValue(QStringLiteral("windowX"), guard->x());
                             settings->setValue(QStringLiteral("windowY"), guard->y());
                         });
    }
    return app.exec();
}

}  // namespace

int main(int argc, char *argv[])
{
    if (!needsGui(argc)) {
        QCoreApplication app(argc, argv);
        QCoreApplication::setApplicationName(QStringLiteral("huru-cam"));
        QCoreApplication::setOrganizationName(QStringLiteral("hurunagus"));
        std::signal(SIGTERM, requestExit);
        std::signal(SIGINT, requestExit);
        QStringList arguments;
        for (int i = 1; i < argc; ++i)
            arguments.append(QString::fromLocal8Bit(argv[i]));
        return runCli(arguments);
    }

    // Signal handlers are registered inside runGui/runCli, once the
    // application object each of them needs exists.
    return runGui(argc, argv);
}
