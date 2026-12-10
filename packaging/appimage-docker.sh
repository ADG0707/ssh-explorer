#!/usr/bin/env bash
# Builds the AppImage inside an Ubuntu 24.04 container (podman or docker), so it runs on other distros.
set -euo pipefail
cd "$(dirname "$0")/.."
ENGINE="$(command -v podman || command -v docker || true)"
if [ -z "$ENGINE" ]; then
    echo "Install podman first: sudo pacman -S podman" >&2
    exit 1
fi
"$ENGINE" run --rm -v "$PWD":/src:Z -w /src docker.io/library/ubuntu:24.04 bash packaging/build-appimage.sh
