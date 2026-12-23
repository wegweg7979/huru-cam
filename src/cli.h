#pragma once

#include "camerastore.h"

#include <QString>

// The headless faces of the app: what is configured, and whether a camera is
// reachable. Both are what an agent (or a shell script) can use while the cameras
// are still offline -- the window is not needed to answer either question.
namespace Cli {

int list(CameraStore &store, bool json);

// `target` is a camera index from the config, or a URL/ffmpeg input.
int probe(CameraStore &store, const QString &target, const QString &transport,
          int timeoutSeconds, bool json);

// Probes every camera that has an address. Exit 1 when at least one of those is
// unreachable, 0 when all are -- so a cron job can wait for the cameras to come
// back. A slot with no URL is not a failure: the default config ships two of
// them, and counting them would make the exit code permanently non-zero.
int check(CameraStore &store, int timeoutSeconds, bool json);

}  // namespace Cli
