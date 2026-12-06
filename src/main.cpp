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
#include <QQmlContext>
#include <QTextStream>
#include <QTimer>

#include <csignal>
#include <memory>

#include "camerahub.h"
#include "camerastore.h"
#include "cameraview.h"
#include "cli.h"
#include "streamargs.h"
#include "theme.h"

namespace {

const char kVersion[] = "0.1.0";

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
        << "  huru-cam check [options]              check every configured camera\n"
        << "  huru-cam --version | --help\n"
        << "\n"
        << "Probe options:\n"
        << "  --transport tcp|udp   RTSP transport (default: tcp, or the camera's own)\n"
        << "  --timeout <seconds>   how long to wait for an answer (default: 8)\n"
        << "  --json                machine-readable output\n"
        << "\n"
        << "A camera's url may be any ffmpeg input, so a missing camera can be stood in\n"
        << "for with lavfi:testsrc2=size=1280x720:rate=15.\n"
        << "Config: " << CameraStore::defaultPath() << "\n";
}

void requestQuit(int)
{
    QCoreApplication::quit();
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
        out << "huru-cam " << kVersion << Qt::endl;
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
                                             QString::fromLatin1(kVersion));

    engine.loadFromModule("HuruCam", "Main");
    if (engine.rootObjects().isEmpty())
        return 1;
    return app.exec();
}

}  // namespace

int main(int argc, char *argv[])
{
    if (!needsGui(argc)) {
        QCoreApplication app(argc, argv);
        QCoreApplication::setApplicationName(QStringLiteral("huru-cam"));
        QCoreApplication::setOrganizationName(QStringLiteral("hurunagus"));
        std::signal(SIGTERM, requestQuit);
        std::signal(SIGINT, requestQuit);
        QStringList arguments;
        for (int i = 1; i < argc; ++i)
            arguments.append(QString::fromLocal8Bit(argv[i]));
        return runCli(arguments);
    }

    std::signal(SIGTERM, requestQuit);
    std::signal(SIGINT, requestQuit);
    return runGui(argc, argv);
}
