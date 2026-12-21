#!/usr/bin/env bash
set -Eeuo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build"
TOOLCHAIN="${ROOT_DIR}/.devcontainer/mingw64.cmake"

echo "Initializing EAP2 development environment..."

for cmd in cmake ninja python3 au2; do
    if ! command -v "$cmd" >/dev/null 2>&1; then
        echo "Error: $cmd is not installed." >&2
        exit 1
    else
        echo "$cmd: $($cmd --version)"
    fi
done

if [[ ! -f "$TOOLCHAIN" ]]; then
    echo "Error: Toolchain file not found: $TOOLCHAIN" >&2
    exit 1
fi

if [ -d "$BUILD_DIR" ]; then
    rm -rf "$BUILD_DIR"
fi


cmake --preset mingw-release

echo ""
echo "Initialization completed."
echo "Build directory: $BUILD_DIR"
