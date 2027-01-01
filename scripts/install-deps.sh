#!/usr/bin/env bash
set -euo pipefail

PACKAGES=(
  build-essential
  cmake
  ninja-build
  pkg-config
  libavformat-dev
  libavcodec-dev
  libavutil-dev
  libswscale-dev
  libva-dev
  libegl-dev
  libglib2.0-dev
  libmutter-18-dev
  libgirepository-2.0-dev
  gobject-introspection
  libsystemd-dev
)

if ! command -v apt-get >/dev/null 2>&1; then
  echo "Error: apt-get not found. This script targets Ubuntu 26.04 LTS." >&2
  exit 1
fi

SUDO=""
if [[ "${EUID:-$(id -u)}" -ne 0 ]]; then
  SUDO="sudo"
fi

echo "Installing vellum build and runtime development dependencies..."
$SUDO apt-get update
$SUDO apt-get install -y "${PACKAGES[@]}"

echo "Done. Build and test with:"
echo "  cmake --preset default && cmake --build --preset default && ctest --preset default"
