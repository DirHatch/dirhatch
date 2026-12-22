#!/usr/bin/env bash
# SPDX-License-Identifier: MPL-2.0
#
# Builds the macOS .dmg. The app is ad-hoc signed (no Apple Developer ID
# yet) and not notarized: after a download, users must open it once with
# System Settings > Privacy & Security > Open Anyway.
# Packages go to build/macos/out/.
#
# Environment:
#   PRESET            CMake preset (default release; CI uses macos-universal,
#                     which needs a universal Qt)
#   QT                Qt folder (default: the Qt whose macdeployqt is in PATH)
#   PACKAGE_VERSION   version in the file name (default: version.txt)
set -euo pipefail

cd "$(dirname "$0")/../.."
PRESET=${PRESET:-release}
NAME_VERSION=${PACKAGE_VERSION:-$(head -n 1 version.txt)}

if [ -n "${QT:-}" ]; then
    QT_BIN="$QT/bin"
else
    QT_BIN=$(dirname "$(command -v macdeployqt)")
fi
QT_LIBS=$("$QT_BIN/qmake" -query QT_INSTALL_LIBS)
# The app runs on the same macOS versions as Qt. Without this, it would need
# the macOS version of the build machine.
MIN_MACOS=$(vtool -show-build "$QT_LIBS/QtCore.framework/QtCore" | awk '$1 == "minos" { print $2; exit }')

if [ -n "${QT:-}" ]; then
    cmake --preset "$PRESET" -DCMAKE_PREFIX_PATH="$QT" \
        -DCMAKE_OSX_DEPLOYMENT_TARGET="$MIN_MACOS" -DBUILD_TESTING=OFF
else
    cmake --preset "$PRESET" -DCMAKE_OSX_DEPLOYMENT_TARGET="$MIN_MACOS" -DBUILD_TESTING=OFF
fi
cmake --build --preset "$PRESET"

WORK=build/macos
OUT=$WORK/out
APP=$WORK/stage/DirHatch.app
rm -rf "$WORK"
mkdir -p "$WORK/stage" "$OUT"
cp -R "build/$PRESET/apps/desktop/DirHatch.app" "$WORK/stage/"

# -libpath: libdirhatch_ipc.dylib stays in the build folder. -executable: the
# Go core. -codesign=-: ad-hoc signature, the minimum for Apple Silicon.
"$QT_BIN/macdeployqt" "$APP" \
    -libpath="build/$PRESET/apps/desktop" \
    -executable="$APP/Contents/MacOS/dirhatch-core" \
    -codesign=-
codesign --verify --deep --strict --verbose=2 "$APP"

# No library may load from the build machine (a library's own install ID
# does not count).
bad=0
while IFS= read -r f; do
    grep -q Mach-O <<< "$(file "$f")" || continue
    id=$(otool -D "$f" | tail -n +2)
    deps=$(otool -L "$f" | tail -n +2 | awk '{ print $1 }' | grep -vxF "$id" || true)
    if grep -qE '^(/opt/homebrew|/usr/local|/Users/|/Applications/|/private/)' <<< "$deps"; then
        echo "Library from the build machine in $f:" >&2
        otool -L "$f" >&2
        bad=1
    fi
done < <(find "$APP" -type f)
[ "$bad" -eq 0 ]

case "$(lipo -archs "$APP/Contents/MacOS/DirHatch")" in
    *arm64*x86_64* | *x86_64*arm64*) ARCH=universal ;;
    *) ARCH=$(lipo -archs "$APP/Contents/MacOS/DirHatch") ;;
esac
echo "Architectures: $ARCH, minimum macOS: $MIN_MACOS"

ln -s /Applications "$WORK/stage/Applications"
DMG="$OUT/DirHatch-$NAME_VERSION-macos-$ARCH.dmg"
# hdiutil sometimes fails with "Resource busy" on CI machines.
for attempt in 1 2 3; do
    hdiutil create -volname DirHatch -srcfolder "$WORK/stage" -fs APFS -format ULFO -ov "$DMG" && break
    [ "$attempt" -eq 3 ] && exit 1
    sleep 5
done
hdiutil verify "$DMG"
ls -lh "$OUT"
