#!/usr/bin/env bash
# Cross-compiles a portable Windows build on Arch/CachyOS.
# Needs (AUR, e.g. with paru):
#   paru -S mingw-w64-gcc mingw-w64-cmake mingw-w64-qt6-base mingw-w64-qt6-svg mingw-w64-libssh
# Result: dist/SSH-Explorer-windows.zip (ssh-explorer.exe + all DLLs).
set -euo pipefail
cd "$(dirname "$0")/.."

PREFIX=/usr/x86_64-w64-mingw32
if ! command -v x86_64-w64-mingw32-cmake >/dev/null; then
    echo "Missing cross toolchain. Install with:" >&2
    echo "  paru -S mingw-w64-gcc mingw-w64-cmake mingw-w64-qt6-base mingw-w64-qt6-svg mingw-w64-libssh" >&2
    exit 1
fi

x86_64-w64-mingw32-cmake -S . -B build-win -DCMAKE_BUILD_TYPE=Release
cmake --build build-win -j"$(nproc)"

DIST=dist/SSH-Explorer
rm -rf dist
mkdir -p "$DIST"
cp build-win/ssh-explorer.exe "$DIST/"

# Qt plugins: platform (required), styles, SVG icons, image formats
PLUGINS="$(dirname "$(dirname "$(find "$PREFIX" -path '*plugins/platforms/qwindows.dll' -print -quit)")")"
if [ ! -d "$PLUGINS" ]; then
    echo "Could not find Qt's Windows plugins (qwindows.dll) under $PREFIX" >&2
    exit 1
fi
for sub in platforms styles iconengines imageformats; do
    [ -d "$PLUGINS/$sub" ] || continue
    mkdir -p "$DIST/$sub"
    for f in "$PLUGINS/$sub"/*.dll; do
        case "$(basename "$f")" in
            *d.dll) [ -f "${f%d.dll}.dll" ] && continue ;; # skip debug builds
        esac
        cp "$f" "$DIST/$sub/"
    done
done

# Copy every DLL the exe and plugins need from the MinGW prefix (Windows' own DLLs are skipped)
declare -A seen
queue=()
while IFS= read -r f; do queue+=("$f"); done < <(find "$DIST" -name '*.exe' -o -name '*.dll')
while ((${#queue[@]})); do
    f="${queue[0]}"
    queue=("${queue[@]:1}")
    while IFS= read -r dll; do
        key="${dll,,}"
        [ -n "${seen[$key]:-}" ] && continue
        seen[$key]=1
        src="$(find "$PREFIX/bin" "$PREFIX/lib" -maxdepth 1 -iname "$dll" -print -quit 2>/dev/null || true)"
        [ -n "$src" ] || continue
        cp -n "$src" "$DIST/"
        queue+=("$DIST/$(basename "$src")")
    done < <(x86_64-w64-mingw32-objdump -p "$f" | awk '/DLL Name:/ {print $3}')
done

(cd dist && rm -f SSH-Explorer-windows.zip && zip -qr SSH-Explorer-windows.zip SSH-Explorer)
echo "Done: dist/SSH-Explorer-windows.zip ($(ls "$DIST" | wc -l) files)"
if command -v wine >/dev/null; then
    echo "Try it here with: wine $DIST/ssh-explorer.exe"
fi
