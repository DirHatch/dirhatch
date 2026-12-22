#!/usr/bin/env bash
# SPDX-License-Identifier: MPL-2.0
#
# Installs the tools that package.sh needs, on Ubuntu 22.04 x86_64 (also
# newer Ubuntu and Debian). Build release packages on Ubuntu 22.04: packages
# built on a newer system need a newer glibc and do not run on older ones.
#
# Run as root or as a user with sudo: packaging/linux/setup.sh
# Tools go to /usr/local/bin, /opt/Qt, and /opt/dirhatch-tools.
set -euo pipefail

QT_VERSION=${QT_VERSION:-6.12.1}
QT_DIR=${QT_DIR:-/opt/Qt}
TOOLS=${TOOLS:-/opt/dirhatch-tools}
CMAKE_VERSION=4.5.1
AQT_VERSION=3.3.0
NFPM_VERSION=2.49.2
NFPM_SHA256=494554fc9105c0bcea5c5e8e6cb9b4ac155ff5b22f27501c9e9e8d8803ca1c15
LINUXDEPLOY_TAG=1-alpha-20251107-1
LINUXDEPLOY_SHA256=c20cd71e3a4e3b80c3483cef793cda3f4e990aca14014d23c544ca3ce1270b4d
LINUXDEPLOY_QT_TAG=1-alpha-20250213-1
LINUXDEPLOY_QT_SHA256=15106be885c1c48a021198e7e1e9a48ce9d02a86dd0a1848f00bdbf3c1c92724

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
GO_VERSION=$(awk '$1 == "go" {print $2}' "$ROOT/go.mod")

SUDO=""
[ "$(id -u)" -ne 0 ] && SUDO="sudo"

# download <url> <sha256> <file>
download() {
    curl -fsSL -o "$3" "$1"
    echo "$2  $3" | sha256sum -c --quiet
}

echo "== System packages"
$SUDO apt-get update
$SUDO env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
    build-essential ninja-build protobuf-compiler git curl ca-certificates file \
    python3-venv patchelf desktop-file-utils \
    libgl1-mesa-dev libegl1 libxkbcommon-dev libxkbcommon-x11-0 \
    libfontconfig1 libdbus-1-3 libwayland-client0 libwayland-cursor0 \
    libxcb-cursor0 libxcb-icccm4 libxcb-image0 libxcb-keysyms1 libxcb-randr0 \
    libxcb-render-util0 libxcb-shape0 libxcb-xinerama0 libxcb-xkb1 libxcb-xinput0

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "== Go $GO_VERSION"
if [ "$(go env GOVERSION 2>/dev/null || true)" != "go$GO_VERSION" ]; then
    go_tgz="go$GO_VERSION.linux-amd64.tar.gz"
    download "https://dl.google.com/go/$go_tgz" \
        "$(curl -fsSL "https://dl.google.com/go/$go_tgz.sha256")" "$tmp/$go_tgz"
    $SUDO rm -rf /usr/local/go
    $SUDO tar -xzf "$tmp/$go_tgz" -C /usr/local
    $SUDO ln -sf /usr/local/go/bin/go /usr/local/go/bin/gofmt /usr/local/bin/
fi

echo "== CMake $CMAKE_VERSION and aqtinstall $AQT_VERSION"
# A separate Python environment: newer Ubuntu blocks system-wide pip.
$SUDO mkdir -p "$TOOLS"
$SUDO python3 -m venv "$TOOLS/venv"
$SUDO "$TOOLS/venv/bin/pip" install -q "cmake==$CMAKE_VERSION" "aqtinstall==$AQT_VERSION"
$SUDO ln -sf "$TOOLS/venv/bin/cmake" "$TOOLS/venv/bin/ctest" "$TOOLS/venv/bin/cpack" /usr/local/bin/

echo "== Qt $QT_VERSION"
if [ ! -x "$QT_DIR/$QT_VERSION/gcc_64/bin/qmake" ]; then
    $SUDO "$TOOLS/venv/bin/aqt" install-qt linux desktop "$QT_VERSION" linux_gcc_64 \
        -m qtgrpc qt5compat -O "$QT_DIR"
fi

echo "== nfpm $NFPM_VERSION"
download "https://github.com/goreleaser/nfpm/releases/download/v$NFPM_VERSION/nfpm_${NFPM_VERSION}_Linux_x86_64.tar.gz" \
    "$NFPM_SHA256" "$tmp/nfpm.tar.gz"
$SUDO tar -xzf "$tmp/nfpm.tar.gz" -C /usr/local/bin nfpm

echo "== linuxdeploy and its Qt plugin"
download "https://github.com/linuxdeploy/linuxdeploy/releases/download/$LINUXDEPLOY_TAG/linuxdeploy-x86_64.AppImage" \
    "$LINUXDEPLOY_SHA256" "$tmp/linuxdeploy-x86_64.AppImage"
download "https://github.com/linuxdeploy/linuxdeploy-plugin-qt/releases/download/$LINUXDEPLOY_QT_TAG/linuxdeploy-plugin-qt-x86_64.AppImage" \
    "$LINUXDEPLOY_QT_SHA256" "$tmp/linuxdeploy-plugin-qt-x86_64.AppImage"
$SUDO install -m 755 "$tmp"/*.AppImage "$TOOLS/"

echo "== Done"
go version
cmake --version | head -n 1
grep -i -m 1 version <<< "$(nfpm --version)"
ls "$QT_DIR/$QT_VERSION/gcc_64/bin/qmake"
