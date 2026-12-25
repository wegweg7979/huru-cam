# huru-cam.spec — a small wall for the house's RTSP security cameras.
#
# huru-cam (https://github.com/wegweg7979/huru-cam, MIT) is a C++17 CMake/Qt6
# Quick app. Video is decoded by one ffmpeg child process per camera and drawn by
# a QQuickPaintedItem, so Qt Multimedia is neither linked nor required -- which is
# what keeps the build dependencies to base + declarative.
#
# COPR-safe: every dependency is a BuildRequires, and the build needs no network.
# %check runs the suite offscreen; the tests use empty or temporary camera lists,
# and the one that decodes a real ffmpeg input (a lavfi test pattern) skips
# itself when ffmpeg is not installed, so the build never depends on it.

Name:           huru-cam
Version:        0.1.1
Release:        1%{?dist}
Summary:        A small wall for RTSP security cameras

License:        MIT
URL:            https://github.com/wegweg7979/huru-cam

# GitHub's tag archive unpacks to huru-cam-<version>/. The filename keeps the tag's
# "v" because GitHub 404s the no-v form of this repo's archive URL (airgraph-style
# URLs work only for some tags). bin/spec-sources fetches the same URL
# and rewrites huru-cam.spec.sources with its sha256 -- after the tag exists, which
# is why the hash is a separate commit from the version bump.
Source0:        %{url}/archive/refs/tags/v%{version}/%{name}-v%{version}.tar.gz

# Compiled for x86_64 (the only arch the hurunagus images target right now).
ExclusiveArch:  x86_64

BuildRequires:  cmake
BuildRequires:  gcc-c++
BuildRequires:  make
BuildRequires:  desktop-file-utils
# Qt Quick Controls (and the Material style the window asks for) ship inside
# qt6-qtdeclarative on Fedora 45; there is no qt6-qtquickcontrols2 any more.
BuildRequires:  qt6-qtbase-devel
BuildRequires:  qt6-qtdeclarative-devel

# Run, not linked: ffmpeg is the decoder (CameraStream starts one child per
# camera), and ffprobe from the same package is what `huru-cam probe/check` uses.
# `ffmpeg` is the honest requirement as well as the right one: stock Fedora's
# ffmpeg-free satisfies it, and that build does decode H.264 (measured: 20 MJPEG
# frames out of a real H.264 file, exit 0), but it has no HEVC decoder at all --
# so an H.265 camera needs the full ffmpeg from RPM Fusion, and the tile now says
# exactly that instead of echoing ffmpeg's "no decoder found for: hevc". The image
# carries ffmpeg 9 from negativo17. The Wayland platform plugin is not optional
# on a Hyprland-only image.
Requires:       ffmpeg
Requires:       qt6-qtbase
Requires:       qt6-qtdeclarative
Requires:       qt6-qtwayland

%description
huru-cam shows the house's RTSP cameras: two tiles stacked, one filling the wall
on a keypress, and a tile that says what is happening while a camera reboots.
Names and addresses live in ~/.config/huru-cam/cameras.toml (mode 0600, because a
camera URL usually carries a password) or in a pane inside the window.

A camera that disappears is normal, not exceptional: the tile shows the last
ffmpeg line with the password redacted and reconnects on its own, 2 s then 4, 8,
16 and every 30 s. Any ffmpeg input works as a camera, so a test pattern
(lavfi:testsrc2=...) stands in while the hardware is offline -- which is how this
release was built and verified.

The same binary answers without a window: `huru-cam list`, `huru-cam probe
<url|index>` and `huru-cam check`, each with --json. check exits 1 when any camera
is unreachable, so a script can wait for them to come back.

%prep
%autosetup -n %{name}-%{version}

%build
%cmake -DCMAKE_BUILD_TYPE=Release
%cmake_build

%install
install -D -m 0755 %{_vpath_builddir}/huru-cam %{buildroot}%{_bindir}/huru-cam
install -D -m 0644 pkgbuild/huru-cam.svg \
  %{buildroot}%{_datadir}/icons/hicolor/scalable/apps/huru-cam.svg
install -D -m 0644 pkgbuild/huru-cam.desktop \
  %{buildroot}%{_datadir}/applications/huru-cam.desktop

%check
desktop-file-validate %{buildroot}%{_datadir}/applications/huru-cam.desktop
# Offscreen, no display, no camera and no ffmpeg process -- CMakeLists pins
# QT_QPA_PLATFORM=offscreen on the test -- so a release that fails its own tests
# does not publish.
%ctest

%files
%license LICENSE
%doc README.md
%{_bindir}/huru-cam
%{_datadir}/icons/hicolor/scalable/apps/huru-cam.svg
%{_datadir}/applications/huru-cam.desktop

%changelog
* Fri Dec 25 2026 wegweg7979 <diode-crumble-0h@icloud.com> - 0.1.1-1
- `check` ignores unused camera slots: a fresh install with two empty slots no
  longer exits 1 forever; an empty slot reports "unused"/`configured: false`
  and is never a failure. The CLI never seeds or rewrites cameras.toml.
- A missing ffmpeg decoder (HEVC on ffmpeg-free) is named in the tile and in
  `probe` instead of echoing ffmpeg's wrapper error.
- Parallel probes no longer write a QVector from several threads; teardown and
  stream replacement order fixed; dead state and signals removed.
- Tests: 29, covering the CLI faces and a real ffmpeg decode (skipped when
  ffmpeg is absent so a COPR chroot stays green).

* Sun Dec 06 2026 wegweg7979 <diode-crumble-0h@icloud.com> - 0.1.0-1
- First release: the camera wall (two tiles, solo/fullscreen, snapshots to
  ~/Pictures/HuruCam), the camera editor and its 0600 TOML, the reconnect ladder,
  and the headless list/probe/check faces. Verified with two lavfi test-pattern
  cameras while the real hardware was offline, and against a real H.264/yuv420p
  file end to end -- which caught the two decoder bugs that would have made every
  real camera show "no signal": the MJPEG encoder refuses limited-range yuv420p
  (fixed with -pix_fmt yuvj420p) and -fflags nobuffer makes a non-network input
  read nothing (now network-only).
