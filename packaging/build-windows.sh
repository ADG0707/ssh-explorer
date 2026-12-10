#!/usr/bin/env bash
# Builds a portable Windows version: run it in the "MSYS2 UCRT64" shell.
# Result: dist/SSH-Explorer-windows.zip (ssh-explorer.exe + all DLLs, no install needed).
set -euo pipefail
cd "$(dirname "$0")/.."

if [ "${MSYSTEM:-}" != "UCRT64" ]; then
    echo "Run this from the 'MSYS2 UCRT64' shell (Start menu)." >&2
    exit 1
fi

P=mingw-w64-ucrt-x86_64
pacman -S --needed --noconfirm "$P-toolchain" "$P-cmake" "$P-ninja" "$P-qt6-base" "$P-qt6-svg" \
    "$P-qt6-tools" "$P-libssh" zip

cmake -S . -B build-win -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-win

DIST=dist/SSH-Explorer
rm -rf dist
mkdir -p "$DIST"
cp build-win/ssh-explorer.exe "$DIST/"

# Qt DLLs and plugins (platform, styles, SVG icons, image formats)
WDQ="$(command -v windeployqt6 || command -v windeployqt-qt6 || command -v windeployqt ||
       ls /ucrt64/share/qt6/bin/windeployqt*.exe 2>/dev/null | head -n 1 || true)"
if [ -z "$WDQ" ]; then
    echo "windeployqt not found (it comes with $P-qt6-tools)" >&2
    exit 1
fi
"$WDQ" --release --no-translations --no-system-d3d-compiler --no-opengl-sw "$DIST/ssh-explorer.exe"

# Everything else from MSYS2: libssh, OpenSSL, zlib, the MinGW C++ runtime, ...
copy_deps() {
    find "$DIST" -name '*.exe' -o -name '*.dll' | while read -r f; do ldd "$f"; done |
        awk '{print $3}' | grep -i '^/ucrt64/' | sort -u |
        while read -r dll; do cp -n "$dll" "$DIST/"; done
}
copy_deps
copy_deps # second pass picks up what the first batch needs

# Check nothing still points into MSYS2
missing="$(PATH="$PWD/$DIST:/c/Windows/System32:/c/Windows" ldd "$DIST/ssh-explorer.exe" | grep -Ei 'ucrt64|not found' || true)"
if [ -n "$missing" ]; then
    echo "Warning: these DLLs were not bundled:" >&2
    echo "$missing" >&2
fi

(cd dist && zip -qr SSH-Explorer-windows.zip SSH-Explorer)
echo "Done: dist/SSH-Explorer-windows.zip"
