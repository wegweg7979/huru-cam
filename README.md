# huru-cam

A small desktop wall for RTSP security cameras. Two cameras stacked, one filling
the window on a keypress, and a tile that keeps saying what it is doing while a
camera reboots.

C++/Qt6 Quick + QML. Video is decoded by one `ffmpeg` child process per camera and
drawn by a `QQuickPaintedItem`.

![huru-cam showing two camera feeds](docs/wall.png)

*Illustrative feeds, captured from the app at 1220×820. The name, resolution and
fps chips are the app's own; the test patterns used while the real cameras were
offline are described under [Testing without a camera](#testing-without-a-camera).*

## Requirements

- Qt 6 (Core, Gui, Qml, Quick, QuickControls2)
- `ffmpeg` in `PATH` (and `ffprobe`, for the CLI). Fedora's `ffmpeg` — which is
  `ffmpeg-free` — decodes H.264, but it has no HEVC decoder: an H.265 camera needs
  the full `ffmpeg` from RPM Fusion, and the app says exactly that instead of
  echoing ffmpeg's `no decoder found for: hevc`.

## Build and run

```bash
bin/build
./build/huru-cam
```

Install for the current user:

```bash
cmake --install build --prefix ~/.local
```

On the hurunagus images it arrives as a package instead:

```bash
sudo dnf copr enable wegweg7979/huru-cam
sudo dnf install huru-cam
```

## Cameras

The first launch writes two empty slots to
`~/.config/huru-cam/cameras.toml` (mode 0600, because RTSP addresses usually carry
a password):

```toml
[[camera]]
name = "Front door"
url = "rtsp://admin:password@192.168.1.50:554/stream1"
transport = "tcp"
```

Press **C** in the window to edit the same list — names, addresses, and the RTSP
transport. The file can also be edited by hand while the app is closed; the window
rewrites it when you save from the pane, so comments are not preserved. A config
file that exists but cannot be read is reported in the footer (and by the CLI)
rather than overwritten with empty slots.

`transport` only affects `rtsp://` cameras. **tcp** is the default and the one that
survives Wi-Fi; choose **udp** only if a camera refuses TCP. Cameras are
downscaled to at most 1280×720 at 15 fps for the wall — a 4K camera is not decoded
at full size just to be shown in a tile, and a smaller camera is left at its
native size rather than upscaled to fill the box.

## Keys

| Key | |
| --- | --- |
| `1`–`9` | one camera, filling the wall |
| `0` / `Esc` | back to the wall |
| `Enter` | solo the highlighted camera |
| double click | solo the camera under the cursor |
| `S` | save a PNG of every live camera (to `~/Pictures/HuruCam`) |
| `R` | reconnect every camera now |
| `C` | the camera list |
| `F` | fullscreen, no chrome |
| `?` | the key list |
| `Q` | quit |

## When a camera is not there

A camera that is rebooting, unplugged, or on a Wi-Fi network that dropped is the
normal case, not an exception. The tile shows the last ffmpeg error line (with any
password redacted) and reconnects on its own: roughly 2 s, 4 s, 8 s, 16 s, then
every 30 s (±20% jitter, so cameras that dropped together don't retry in
lockstep; the ladder only resets once a stream has stayed up for a few seconds).
A stream that goes silent for 15 s without closing is treated the same way.

![both cameras with no address configured](docs/no-signal.png)

Each tile keeps its place while a camera has no address yet, says what to press,
and starts showing a picture as soon as one is saved — nothing is rearranged.

## Command line

```bash
huru-cam list [--json]
huru-cam probe [--transport tcp|udp] [--timeout 8] [--json] <url|index>
huru-cam check [--timeout 8] [--json]
huru-cam --version | --help
```

`probe` takes a camera index from the config or a URL. `check` probes every camera
that has an address and exits 1 if any of those is unreachable, so a script can
wait for them to come back. A slot you have not filled in yet is reported as
`unused` (JSON: `configured: false`, `status: "unused"`) and is never a failure —
`check` on a fresh install exits 0.

Every `--json` output shows a camera's URL with its password redacted, and the
commands only read the config: `list`, `probe` and `check` never create
`cameras.toml` (opening the window is what seeds it).

## Testing without a camera

Any ffmpeg input works as a camera URL, so a test pattern stands in for hardware:

```bash
huru-cam probe "lavfi:testsrc2=size=1280x720:rate=15"
```

or put it in `cameras.toml` as a camera's `url` and the wall will show moving bars
and a clock. That is exactly how the UI was exercised while the real cameras were
offline.

## Tests

```bash
bin/test
```

The tests cover the MJPEG frame splitter, RTSP argument construction (and the fact
that a non-RTSP input must not get `-rtsp_transport`), URL password redaction
anywhere it appears in a line of ffmpeg output, the camera file round-trip, its
permissions and its unreadable-file guard, hand-edited TOML variants (BOM,
literal strings, header comments), the reconnect schedule and its jitter bounds,
live theme watching, stream reuse for unchanged cameras, asynchronous stop
against a test double that ignores SIGTERM, the CLI faces (`list` as text and
JSON, `check`'s exit codes and its unused-slot rule), and a real decode:
`CameraStream` against a lavfi test pattern, which skips itself when `ffmpeg` is
not installed.
