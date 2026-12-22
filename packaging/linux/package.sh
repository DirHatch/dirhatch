#!/usr/bin/env bash
# SPDX-License-Identifier: MPL-2.0
#
# Builds the Linux packages: AppImage, .tar.gz, .deb, and .rpm (x86_64).
# Run packaging/linux/setup.sh once first. Packages go to build/linux/out/.
#
# Environment:
#   QT                Qt folder (default /opt/Qt/6.12.1/gcc_64)
#   TOOLS             folder with the linuxdeploy AppImages (default /opt/dirhatch-tools)
#   PACKAGE_VERSION   version in the file names (default: version.txt)
set -euo pipefail

cd "$(dirname "$0")/../.."
ROOT=$(pwd)
QT=${QT:-/opt/Qt/6.12.1/gcc_64}
TOOLS=${TOOLS:-/opt/dirhatch-tools}
export DIRHATCH_VERSION
DIRHATCH_VERSION=$(head -n 1 version.txt)
NAME_VERSION=${PACKAGE_VERSION:-$DIRHATCH_VERSION}

cmake --preset release -DCMAKE_PREFIX_PATH="$QT" -DBUILD_TESTING=OFF
cmake --build --preset release

WORK=build/linux
OUT=$WORK/out
rm -rf "$WORK"
mkdir -p "$WORK/AppDir/usr/bin" "$OUT"
desktop-file-validate packaging/linux/io.dirhatch.DirHatch.desktop
cp build/release/apps/desktop/dirhatch-core "$WORK/AppDir/usr/bin/"

# APPIMAGE_EXTRACT_AND_RUN: the tools also run without FUSE (containers).
export APPIMAGE_EXTRACT_AND_RUN=1 QMAKE="$QT/bin/qmake" LD_LIBRARY_PATH="$QT/lib" \
    EXTRA_PLATFORM_PLUGINS=libqwayland.so
"$TOOLS/linuxdeploy-x86_64.AppImage" --appdir "$WORK/AppDir" \
    -e build/release/apps/desktop/dirhatch \
    -d packaging/linux/io.dirhatch.DirHatch.desktop \
    -i apps/desktop/icons/hicolor/256x256/apps/dirhatch.png \
    --plugin qt

LDAI_OUTPUT="$OUT/DirHatch-$NAME_VERSION-x86_64.AppImage" \
    "$TOOLS/linuxdeploy-x86_64.AppImage" --appdir "$WORK/AppDir" --output appimage

cp -a "$WORK/AppDir/usr" "$WORK/dirhatch-$NAME_VERSION"
cp LICENSE THIRD_PARTY.md "$WORK/dirhatch-$NAME_VERSION/"
tar -czf "$OUT/dirhatch-$NAME_VERSION-linux-x86_64.tar.gz" -C "$WORK" "dirhatch-$NAME_VERSION"

nfpm package -f packaging/linux/nfpm.yaml -p deb -t "$OUT/dirhatch_${NAME_VERSION}_amd64.deb"
nfpm package -f packaging/linux/nfpm.yaml -p rpm -t "$OUT/dirhatch-$NAME_VERSION.x86_64.rpm"

ls -lh "$ROOT/$OUT"
