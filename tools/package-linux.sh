#!/usr/bin/env bash
# What Linux players download: an AppImage (one file, runs on most
# distributions) and a .deb (installs on Ubuntu, Debian, Mint...), both from
# one Release build with every test run on it first. Built on Ubuntu 22.04:
# what it links against is that old or older, so newer systems run it.
#   bash tools/package-linux.sh             build, test, stage, check, pack
#   bash tools/package-linux.sh --skip-tests only when the same commit was just tested
# Out: dist/GigChainKeys-<version>-x86_64.AppImage and
#      dist/gigchain-keys_<version>_amd64.deb
#
# Steps: Release build -> ctest -> cmake --install into an AppDir ->
# linuxdeploy with its Qt plugin (Qt's libraries, plugins and the QML the app
# uses, next to the app; the libraries find each other by RPATH) -> checks
# (every library found inside the package or on any Linux system; the
# scanner starts on its own) -> the AppImage, and the .deb from the same
# files under /opt.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
SKIP_TESTS=0
[ "${1:-}" = "--skip-tests" ] && SKIP_TESTS=1
export PATH="$HOME/.local/bin:$PATH"
export VCPKG_ROOT="${VCPKG_ROOT:-$HOME/vcpkg}"
export QT_ROOT_DIR="${QT_ROOT_DIR:-$HOME/Qt/6.10.2/gcc_64}"
PRESET=linux-release
BUILD="${GIGCHAIN_BUILD_DIR:-$HOME/.cache/gigchain/build/$PRESET}"
TOOLS="$HOME/.cache/gigchain/tools"
DIST="$ROOT/dist"

branding() { sed -n "s/^set($1 \"\\([^\"]*\\)\").*/\\1/p" "$ROOT/branding.cmake"; }
EXE="$(branding PRODUCT_EXECUTABLE)"
VERSION="$(branding PRODUCT_VERSION)"
EXT="$(branding PRODUCT_FILE_EXTENSION)"
WEBSITE="$(branding PRODUCT_WEBSITE)"
NAME="GigChain Keys"           # (branding.cmake's PRODUCT_NAME)
PACKAGE=gigchain-keys          # the .deb's name, the desktop file's and the icon's
[ -n "$EXE" ] && [ -n "$VERSION" ] || { echo "Could not read the name and version from branding.cmake" >&2; exit 1; }

step() { echo "== $*"; }

# ------------------------------------------------------------ build and test
step configure
cmake --preset "$PRESET" -DGIGCHAIN_DEV_CONTROL=OFF >/dev/null # (the live test control is never released)
step build
cmake --build --preset "$PRESET"
if [ "$SKIP_TESTS" = 0 ]; then
    step tests
    QT_QPA_PLATFORM=offscreen ctest --preset "$PRESET"
    bash "$ROOT/tools/linux-launcher-test.sh"
fi
# How the packages start the app (tools/linux-launcher.sh: through pw-jack
# when PipeWire runs, so JACK works from the menu, #70), with the app's path.
# Where Qt keeps the app's settings (organization/name.conf: the buffer size, #83).
launcher() {
    sed -e "s|^APP=@APP@\$|APP=$1|" -e "s|@ORGANIZATION@|$(branding PRODUCT_BRAND)|" -e "s|@NAME@|$NAME|" \
        "$ROOT/tools/linux-launcher.sh"
}

# ------------------------------------------------------------ the tools
# linuxdeploy and its Qt plugin (AppImages themselves: run extracted, so no
# FUSE is needed, as in WSL or a container).
mkdir -p "$TOOLS"
fetch() {
    [ -x "$TOOLS/$1" ] && return
    curl -fsSL "$2" -o "$TOOLS/$1.part"
    chmod +x "$TOOLS/$1.part"
    mv "$TOOLS/$1.part" "$TOOLS/$1"
}
fetch linuxdeploy-x86_64.AppImage \
    https://github.com/linuxdeploy/linuxdeploy/releases/download/continuous/linuxdeploy-x86_64.AppImage
fetch linuxdeploy-plugin-qt-x86_64.AppImage \
    https://github.com/linuxdeploy/linuxdeploy-plugin-qt/releases/download/continuous/linuxdeploy-plugin-qt-x86_64.AppImage
fetch appimagetool-x86_64.AppImage \
    https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-x86_64.AppImage
export APPIMAGE_EXTRACT_AND_RUN=1 PATH="$TOOLS:$PATH"

# ------------------------------------------------------------ stage
WORK="$BUILD/linux-package"
APPDIR="$WORK/AppDir"
rm -rf "$WORK"
mkdir -p "$APPDIR/usr/bin" "$DIST"
step install
cmake --install "$BUILD" --prefix "$APPDIR/usr/bin" >/dev/null
[ -x "$APPDIR/usr/bin/$EXE" ] && [ -x "$APPDIR/usr/bin/${EXE}Scan" ] && [ -x "$APPDIR/usr/bin/${EXE}Mcp" ] \
    || { echo "The app, its scanner or its MCP bridge was not installed" >&2; exit 1; }
# No program it ships has the live test control (docs/testing/live-test-control.md).
if grep -qF GCK-DEV-CONTROL-v1 "$APPDIR/usr/bin/$EXE" "$APPDIR/usr/bin/${EXE}Scan" "$APPDIR/usr/bin/${EXE}Mcp"; then
    echo "The app contains the live test control: never release a dev build" >&2; exit 1
fi

# The menu entry, the icon, and setlists opening in the app.
cat > "$WORK/$PACKAGE.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=$NAME
GenericName=Live keyboard rig
Comment=Play your VST3 instruments live: setlists, sounds, chord charts
Exec=$EXE %f
Icon=$PACKAGE
Terminal=false
Categories=AudioVideo;Audio;Music;Midi;
Keywords=keyboard;synth;piano;vst;live;setlist;mainstage;
MimeType=application/x-$PACKAGE-setlist;
StartupWMClass=$EXE
EOF
cp "$ROOT/branding/app-icon.png" "$WORK/$PACKAGE.png" # (256 x 256)
cat > "$WORK/$PACKAGE.xml" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<mime-info xmlns="http://www.freedesktop.org/standards/shared-mime-info">
  <mime-type type="application/x-$PACKAGE-setlist">
    <comment>$NAME setlist</comment>
    <sub-class-of type="application/json"/>
    <glob pattern="*.$EXT.json" weight="80"/>
    <glob pattern="*.$EXT"/>
  </mime-type>
</mime-info>
EOF

# Qt and the app's own libraries, next to it. The sound and graphics systems
# (ALSA, PulseAudio, PipeWire, JACK, the GPU's OpenGL) stay the player's own:
# a copy from the build machine would not talk to their sound server or GPU.
step linuxdeploy
export QMAKE="$QT_ROOT_DIR/bin/qmake" QML_SOURCES_PATHS="$ROOT/src/ui" LD_LIBRARY_PATH="$QT_ROOT_DIR/lib:${LD_LIBRARY_PATH:-}"
export EXTRA_QT_MODULES="multimedia" # (backing tracks: Qt's FFmpeg plugin and libraries)
linuxdeploy-x86_64.AppImage --appdir "$APPDIR" \
    --executable "$APPDIR/usr/bin/$EXE" --executable "$APPDIR/usr/bin/${EXE}Scan" --executable "$APPDIR/usr/bin/${EXE}Mcp" \
    --desktop-file "$WORK/$PACKAGE.desktop" --icon-file "$WORK/$PACKAGE.png" \
    --exclude-library 'libasound.so*' --exclude-library 'libpulse*.so*' --exclude-library 'libpipewire*.so*' \
    --exclude-library 'libjack.so*' --exclude-library 'libGL*.so*' --exclude-library 'libEGL*.so*' \
    --exclude-library 'libglib-2.0.so*' --exclude-library 'libgobject-2.0.so*' --exclude-library 'libgio-2.0.so*' \
    --exclude-library 'libgmodule-2.0.so*' --exclude-library 'libgthread-2.0.so*' \
    --plugin qt
mkdir -p "$APPDIR/usr/share/mime/packages"
cp "$WORK/$PACKAGE.xml" "$APPDIR/usr/share/mime/packages/"
# Qt's database drivers for ODBC, PostgreSQL and Mimer need libraries no
# player has: they could never load (the app uses no database).
rm -f "$APPDIR"/usr/plugins/sqldrivers/libqsql{odbc,psql,mimer}.so
# The desktop's own file dialogs (#93): Qt's portal theme, which the launcher
# chooses. It needs only Qt's D-Bus library (found two folders up, as Qt
# builds its plugins). Not GTK's theme: it would bring GTK in.
mkdir -p "$APPDIR/usr/plugins/platformthemes"
cp "$QT_ROOT_DIR/plugins/platformthemes/libqxdgdesktopportal.so" "$APPDIR/usr/plugins/platformthemes/"
[ -e "$APPDIR/usr/lib/libQt6DBus.so.6" ] || cp -L "$QT_ROOT_DIR/lib/libQt6DBus.so.6" "$APPDIR/usr/lib/"
# The Qt plugin deploys Qt Multimedia without the --exclude-library list
# above, so it brought PulseAudio in anyway (#37): the build machine's
# libpulse next to the player's own libpulse-simple, two Pulse versions in
# one process, and writes that never wait (memory grew until the system
# killed the app). PulseAudio stays the player's own, with what came only
# for it (its sound file codecs, asyncns, AppArmor) and the system services
# it talks through (D-Bus, systemd: the player's PulseAudio needs their
# versions, not older copies).
for lib in 'libpulse*.so*' 'libasound.so*' 'libpipewire*.so*' 'libjack.so*' 'libGL*.so*' 'libEGL*.so*' \
    'libsndfile.so*' 'libFLAC.so*' 'libogg.so*' 'libopus.so*' 'libvorbis.so*' 'libvorbisenc.so*' \
    'libasyncns.so*' 'libapparmor.so*' 'libdbus-1.so*' 'libsystemd.so*'; do
    find "$APPDIR/usr/lib" -maxdepth 1 -name "$lib" -print -delete
done
# GLib is the player's own too (#122): Qt loads it at start, and a plugin
# built on the player's newer GLib (sfizz: through GTK's pango and cairo)
# then brings the player's libgobject, which needs what the build machine's
# older libglib lacks ("undefined symbol: g_dir_unref"), and does not load.
# One GLib in the process, the player's: GLib 2.x only ever adds. (The Qt
# plugin brings it in spite of --exclude-library, as Pulse above.)
for lib in 'libglib-2.0.so*' 'libgobject-2.0.so*' 'libgio-2.0.so*' 'libgmodule-2.0.so*' 'libgthread-2.0.so*'; do
    find "$APPDIR/usr/lib" -maxdepth 1 -name "$lib" -print -delete
done
# What only GLib brought in goes with it, the build machine's copies: each
# kept while any other program or library in the package still loads it.
needed_in_package() { # (a library's file name) -> whether another program or library here loads it
    local file deps
    while IFS= read -r -d '' file; do
        [ "$(basename "$file")" = "$1" ] && continue
        [[ "$(file -b "$file")" == ELF* ]] || continue
        # (Read whole, then searched: a pipe into grep -q could end objdump early,
        # and pipefail would take its broken pipe for "not loaded".)
        deps=$(objdump -p "$file" | awk '$1 == "NEEDED" { print $2 }')
        grep -qxF "$1" <<<"$deps" && return 0
    done < <(find "$APPDIR/usr" -type f \( -perm -u+x -o -name '*.so*' \) -print0)
    return 1
}
removed=1
while [ "$removed" = 1 ]; do # (again while one goes: libmount went, then libblkid may)
    removed=0
    for lib in libpcre.so.3 libpcre2-8.so.0 libmount.so.1 libblkid.so.1 libselinux.so.1 libffi.so.8; do
        [ -e "$APPDIR/usr/lib/$lib" ] || continue
        needed_in_package "$lib" && continue
        rm -v "$APPDIR/usr/lib/$lib"
        removed=1
    done
done

# ------------------------------------------------------------ checks
step checks
unset LD_LIBRARY_PATH # (linuxdeploy's: the package must find its libraries by itself)
problems=()
# Every program and library finds what it loads: inside the package, or a
# system library every desktop Linux has (not one only the build machine has).
while IFS= read -r -d '' file; do
    file -b "$file" | grep -q '^ELF' || continue
    links=$(env -i PATH=/usr/bin:/bin ldd "$file" 2>/dev/null || true)
    missing=$(grep 'not found' <<<"$links" || true)
    [ -n "$missing" ] && problems+=("${file#"$APPDIR/"}: $missing")
    leaked=$(grep -E "$QT_ROOT_DIR|$VCPKG_ROOT|$BUILD/" <<<"$links" | grep -v "$APPDIR" || true)
    [ -n "$leaked" ] && problems+=("${file#"$APPDIR/"} loads from the build machine: $leaked")
done < <(find "$APPDIR/usr" -type f \( -perm -u+x -o -name '*.so*' \) -print0)
for needed in "usr/bin/$EXE" "usr/bin/${EXE}Scan" "usr/bin/${EXE}Mcp" usr/lib/libQt6Core.so.6 usr/lib/libQt6Quick.so.6 usr/plugins/platforms/libqxcb.so \
    usr/plugins/platformthemes/libqxdgdesktopportal.so \
    usr/qml/QtQuick/Controls usr/bin/LICENSE.txt usr/bin/THIRD-PARTY-NOTICES.txt "usr/bin/samples/piano/Concert Grand.sfz" \
    usr/bin/samples/piano/Upright.sfz usr/bin/samples/piano/Rhodes.sfz usr/bin/samples/piano/CREDITS.txt \
    usr/bin/samples/pads/strings.txt usr/bin/samples/pads/piano.txt usr/bin/samples/pads/CREDITS.txt; do
    [ -e "$APPDIR/$needed" ] || problems+=("missing: $needed")
done
ls "$APPDIR"/usr/plugins/multimedia/*ffmpeg* >/dev/null 2>&1 || problems+=("missing: Qt's FFmpeg plugin (backing tracks)")
# The sound and graphics systems are the player's own: a copy from the build
# machine in the package is a mistake (#37), wherever it came from.
while IFS= read -r -d '' file; do
    problems+=("the build machine's copy of a system library: ${file#"$APPDIR/"}")
done < <(find "$APPDIR/usr" \( -name 'libpulse*.so*' -o -name 'libasound.so*' -o -name 'libpipewire*.so*' -o -name 'libjack.so*' \
    -o -name 'libGL*.so*' -o -name 'libEGL*.so*' -o -name 'libdbus-1.so*' -o -name 'libsystemd.so*' \
    -o -name 'libglib-2.0.so*' -o -name 'libgobject-2.0.so*' -o -name 'libgio-2.0.so*' -o -name 'libgmodule-2.0.so*' \
    -o -name 'libgthread-2.0.so*' \) -print0)
# The scanner starts with only the package's libraries: it answers a missing
# plugin with its usage error (exit 2), not a missing library.
set +e
env -i PATH=/usr/bin:/bin "$APPDIR/usr/bin/${EXE}Scan" >/dev/null 2>"$WORK/scanner-check.txt"
code=$?
set -e
[ "$code" = 2 ] || problems+=("the packaged scanner did not start (exit $code): $(head -c 300 "$WORK/scanner-check.txt")")
# The MCP bridge too: with nothing on its input it ends at once (exit 0).
set +e
env -i PATH=/usr/bin:/bin "$APPDIR/usr/bin/${EXE}Mcp" </dev/null >/dev/null 2>"$WORK/mcp-check.txt"
code=$?
set -e
[ "$code" = 0 ] || problems+=("the packaged MCP bridge did not start (exit $code): $(head -c 300 "$WORK/mcp-check.txt")")
if [ ${#problems[@]} -gt 0 ]; then
    printf 'The package is not ready:\n' >&2
    printf '  %s\n' "${problems[@]}" >&2
    exit 1
fi
echo "every library found; the scanner and the MCP bridge start on their own"

# ------------------------------------------------------------ the AppImage
step appimage
# Started through the launcher, with the app next to it. (linuxdeploy's
# AppRun is the app itself, or, when a plugin added hooks, a script that runs
# them, then AppRun.wrapped: the launcher takes the app's place.)
APPRUN="$APPDIR/AppRun"
[ -e "$APPDIR/AppRun.wrapped" ] && APPRUN="$APPDIR/AppRun.wrapped"
rm -f "$APPRUN"
# shellcheck disable=SC2016 # (expanded when the AppImage starts)
launcher '"${APPDIR:-$(dirname "$(readlink -f "$0")")}/usr/bin/'"$EXE"'"' > "$APPRUN"
chmod 755 "$APPRUN"
grep -qF "/usr/bin/$EXE\"" "$APPRUN" || { echo "The AppImage's launcher does not start the app" >&2; exit 1; }
grep -q '^[^#]*@[A-Z][A-Z]*@' "$APPRUN" && { echo "The AppImage's launcher still has a placeholder" >&2; exit 1; }
APPIMAGE="$DIST/$EXE-$VERSION-x86_64.AppImage"
rm -f "$APPIMAGE"
ARCH=x86_64 appimagetool-x86_64.AppImage --no-appstream "$APPDIR" "$APPIMAGE" >/dev/null
chmod +x "$APPIMAGE"

# ------------------------------------------------------------ the .deb
# The same files under /opt/gigchain-keys; a command on the PATH, the menu
# entry, the icon and the file type where the desktop finds them (dpkg's
# triggers refresh the menus and file types).
step deb
DEB="$WORK/deb"
OPT="/opt/$PACKAGE"
mkdir -p "$DEB$OPT" "$DEB/usr/bin" "$DEB/usr/share/applications" "$DEB/usr/share/icons/hicolor/256x256/apps" \
    "$DEB/usr/share/mime/packages" "$DEB/usr/share/doc/$PACKAGE" "$DEB/DEBIAN"
cp -a "$APPDIR/usr/." "$DEB$OPT/"
# The command and the menu entry start it through the launcher.
launcher "\"$OPT/bin/$EXE\"" > "$DEB/usr/bin/$PACKAGE"
chmod 755 "$DEB/usr/bin/$PACKAGE"
grep -qxF "APP=\"$OPT/bin/$EXE\"" "$DEB/usr/bin/$PACKAGE" && [ -x "$DEB$OPT/bin/$EXE" ] \
    || { echo "The .deb's launcher does not start the app" >&2; exit 1; }
grep -q '^[^#]*@[A-Z][A-Z]*@' "$DEB/usr/bin/$PACKAGE" && { echo "The .deb's launcher still has a placeholder" >&2; exit 1; }
sed "s|^Exec=.*|Exec=/usr/bin/$PACKAGE %f|" "$WORK/$PACKAGE.desktop" > "$DEB/usr/share/applications/$PACKAGE.desktop"
cp "$WORK/$PACKAGE.png" "$DEB/usr/share/icons/hicolor/256x256/apps/"
cp "$WORK/$PACKAGE.xml" "$DEB/usr/share/mime/packages/"
cp "$APPDIR/usr/bin/LICENSE.txt" "$DEB/usr/share/doc/$PACKAGE/copyright"
SIZE=$(du -sk "$DEB" | cut -f1)
cat > "$DEB/DEBIAN/control" <<EOF
Package: $PACKAGE
Version: $VERSION
Architecture: amd64
Maintainer: $NAME contributors <noreply@github.com>
Installed-Size: $SIZE
Section: sound
Priority: optional
Homepage: $WEBSITE
Depends: libc6 (>= 2.35), libasound2, libpulse0, libjack-jackd2-0 | libjack-0.125, libgl1, libegl1, libfontconfig1, libfreetype6, libx11-6, libx11-xcb1, libxcb1, libxcb-cursor0, libxcb-icccm4, libxcb-image0, libxcb-keysyms1, libxcb-randr0, libxcb-render-util0, libxcb-shape0, libxcb-xinerama0, libxcb-xkb1, libxkbcommon0, libxkbcommon-x11-0, libdbus-1-3, libglib2.0-0t64 | libglib2.0-0
Recommends: pipewire-pulse | pulseaudio, pipewire-jack | pipewire-audio-client-libraries
Suggests: jackd2
Description: Live VST3 host for keyboard players
 $NAME plays your VST3 instruments live: setlists of songs and sounds,
 splits and layers, chord charts that follow the song, a loop station and
 a practice mode. Free and open source (GPL-3.0-or-later).
EOF
DEBFILE="$DIST/${PACKAGE}_${VERSION}_amd64.deb"
rm -f "$DEBFILE"
dpkg-deb --build --root-owner-group "$DEB" "$DEBFILE" >/dev/null

for f in "$APPIMAGE" "$DEBFILE"; do
    printf '%s  %s MB  SHA256 %s\n' "$(basename "$f")" "$(du -m "$f" | cut -f1)" "$(sha256sum "$f" | cut -d' ' -f1)"
done
