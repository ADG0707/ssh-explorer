#!/usr/bin/env bash
# Builds SSH_Explorer-x86_64.AppImage. Run it on Ubuntu 24.04 (or via appimage-docker.sh):
# the AppImage then works on any distro with glibc 2.39 or newer.
set -euo pipefail
cd "$(dirname "$0")/.."
SRC="$PWD"

if [ "$(id -u)" = 0 ] && command -v apt-get >/dev/null; then
    export DEBIAN_FRONTEND=noninteractive
    apt-get update
    apt-get install -y --no-install-recommends build-essential cmake ninja-build file curl ca-certificates \
        qt6-base-dev qt6-base-dev-tools qt6-svg-dev qt6-wayland qt6-qpa-plugins libssh-dev libgl-dev
fi

WORK="$(mktemp -d)"
APPDIR="$WORK/AppDir"
TOOLS="$WORK/tools"
mkdir -p "$TOOLS"

cmake -S "$SRC" -B "$WORK/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
cmake --build "$WORK/build"
DESTDIR="$APPDIR" cmake --install "$WORK/build"

curl -fsSL -o "$TOOLS/linuxdeploy" \
    https://github.com/linuxdeploy/linuxdeploy/releases/download/continuous/linuxdeploy-x86_64.AppImage
curl -fsSL -o "$TOOLS/linuxdeploy-plugin-qt" \
    https://github.com/linuxdeploy/linuxdeploy-plugin-qt/releases/download/continuous/linuxdeploy-plugin-qt-x86_64.AppImage
chmod +x "$TOOLS"/*

export PATH="$TOOLS:$PATH"
export APPIMAGE_EXTRACT_AND_RUN=1 # no FUSE needed inside containers/CI
export QMAKE="$(command -v qmake6 || echo /usr/lib/qt6/bin/qmake)"
export EXTRA_PLATFORM_PLUGINS="libqwayland-generic.so;libqwayland-egl.so" # native Wayland (Hyprland, GNOME, KDE)
export EXTRA_QT_MODULES="waylandcompositor"
export LDAI_OUTPUT="$SRC/SSH_Explorer-x86_64.AppImage"

cd "$WORK"
linuxdeploy --appdir "$APPDIR" --plugin qt --output appimage \
    -d "$APPDIR/usr/share/applications/ssh-explorer.desktop" \
    -i "$APPDIR/usr/share/icons/hicolor/scalable/apps/ssh-explorer.svg"

rm -rf "$WORK"
echo "Done: $SRC/SSH_Explorer-x86_64.AppImage"
