#!/usr/bin/env bash
# The Mac's .dmg: Qt inside the app (macdeployqt), the whole bundle ad-hoc
# signed and verified, then a compressed disk image with an Applications
# link and the licences.
#   bash tools/package-mac.sh <build dir> <version> [arm64 | x86_64]
# The architecture (Apple Silicon by default, or Intel: #79) names the .dmg
# and the libraries' folder, and the app must be built for it.
set -euo pipefail
BUILD="$1"
VERSION="$2"
ARCH="${3:-arm64}"
case "$ARCH" in
    arm64) TRIPLET=arm64-osx-13 ;;  # (the mac-release preset's)
    x86_64) TRIPLET=x64-osx-13 ;;   # (the mac-intel-release preset's)
    *) echo "Unknown Mac architecture: $ARCH (arm64 or x86_64)" >&2; exit 1 ;;
esac
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
APP="$BUILD/GigChain Keys.app"
DMG="$BUILD/GigChain Keys-$VERSION-$ARCH.dmg"
[ -d "$APP" ] || { echo "No app bundle at $APP" >&2; exit 1; }
[ -x "$APP/Contents/MacOS/GigChainKeysScan" ] || { echo "The plugin scanner is missing from $APP" >&2; exit 1; }
[ -x "$APP/Contents/MacOS/GigChainKeysMcp" ] || { echo "The MCP bridge is missing from $APP" >&2; exit 1; }
# Built for that Mac: an Apple Silicon app named Intel would never open there.
for exe in "$APP/Contents/MacOS/GigChain Keys" "$APP/Contents/MacOS/GigChainKeysScan" "$APP/Contents/MacOS/GigChainKeysMcp"; do
    built="$("${LIPO:-lipo}" -archs "$exe" | xargs)" # (xargs: without the spaces around it)
    [ "$built" = "$ARCH" ] || { echo "$exe is built for '$built', not $ARCH" >&2; exit 1; }
done
# No program it ships has the live test control (docs/testing/live-test-control.md).
if grep -rqF GCK-DEV-CONTROL-v1 "$APP/Contents/MacOS"; then
    echo "The app contains the live test control: never release a dev build" >&2; exit 1
fi
[ -n "${QT_ROOT_DIR:-}" ] || { echo "QT_ROOT_DIR is not set (Qt's folder, e.g. from install-qt-action)" >&2; exit 1; }

# Qt, its plugins and the QML the app uses, into the bundle; the scanner
# (also in Contents/MacOS) gets its Qt paths fixed too.
"$QT_ROOT_DIR/bin/macdeployqt" "$APP" -qmldir="$ROOT/src/ui" \
    -executable="$APP/Contents/MacOS/GigChainKeysScan" -executable="$APP/Contents/MacOS/GigChainKeysMcp" -verbose=1
# Qt's database drivers for ODBC, PostgreSQL and Mimer come along, but the
# libraries they need do not (macdeployqt: "no file at …"): they could never
# load, and the app uses no database. SQLite's (self-contained) stays.
rm -f "$APP/Contents/PlugIns/sqldrivers/libqsqlodbc.dylib" \
      "$APP/Contents/PlugIns/sqldrivers/libqsqlpsql.dylib" \
      "$APP/Contents/PlugIns/sqldrivers/libqsqlmimer.dylib"

# Every binary loads only what is inside the app or part of macOS: a path
# into the build machine (Homebrew, Qt's install) would fail on a player's Mac.
bash "$ROOT/tools/check-mac-links.sh" "$APP"

# The licences travel with the app (a dragged-out app has no .dmg around it)
# and sit in the .dmg: the notices, and the texts they point to.
NOTICES="$BUILD/installer/THIRD-PARTY-NOTICES.txt"
LICENCES=("$ROOT/LICENSE" "$NOTICES" "$BUILD/_deps/vst3sdk-src/LICENSE.txt")
for port in rtaudio rtmidi tl-expected fluidsynth gcem; do LICENCES+=("$BUILD/vcpkg_installed/$TRIPLET/share/$port/copyright"); done
for file in "${LICENCES[@]}"; do
    [ -f "$file" ] || { echo "A licence the app must carry is missing: $file" >&2; exit 1; }
done
RES="$APP/Contents/Resources"
mkdir -p "$RES/licenses"
cp "$ROOT/LICENSE" "$RES/LICENSE.txt"
cp "$NOTICES" "$RES/THIRD-PARTY-NOTICES.txt"
cp "$BUILD/_deps/vst3sdk-src/LICENSE.txt" "$RES/licenses/vst3sdk.txt"
for port in rtaudio rtmidi tl-expected fluidsynth gcem; do
    cp "$BUILD/vcpkg_installed/$TRIPLET/share/$port/copyright" "$RES/licenses/$port.txt"
done
# The app's sound pack (Piano Pro's pianos, Pads Pro's recordings; their
# credits in each folder's CREDITS.txt), where the app looks on a Mac
# (Contents/Resources/samples). Signed with the rest.
SAMPLES="$BUILD/samples"
for file in "piano/Concert Grand.sfz" "piano/Upright.sfz" "piano/Rhodes.sfz" "piano/CREDITS.txt" "pads/strings.txt" "pads/piano.txt" "pads/CREDITS.txt"; do
    [ -f "$SAMPLES/$file" ] || { echo "The sound pack is missing: $SAMPLES/$file (cmake/PianoSamples.cmake)" >&2; exit 1; }
done
rm -rf "$RES/samples"
mkdir -p "$RES/samples"
cp -R "$SAMPLES/piano" "$SAMPLES/pads" "$RES/samples/"
# Ad-hoc signed as a whole (no hardened runtime: plugins signed by anyone
# load), then checked: a bundle that fails the check is never shipped.
codesign --force --deep --sign - "$APP"
codesign --verify --deep --strict --verbose=2 "$APP"

STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT
cp -R "$APP" "$STAGE/"
ln -s /Applications "$STAGE/Applications"
cp "$RES/LICENSE.txt" "$RES/THIRD-PARTY-NOTICES.txt" "$STAGE/"
cp -R "$RES/licenses" "$STAGE/licenses"
rm -f "$DMG"
hdiutil create -volname "GigChain Keys" -srcfolder "$STAGE" -format UDZO -ov "$DMG"
echo "Made $DMG"
