#!/bin/sh
# Make build/rigface-<version>-windows-x64.zip: a folder "rigface" holding
# rigface.exe, the simulator, and everything of GTK and GStreamer they need,
# to be unpacked anywhere on a Windows 10 or 11 PC and run from there.
#
#   packaging/build-winzip.sh        (or: make winzip)
#
# BUILD        where rigface.exe is, and where the zip goes (default build)
# WIN_SYSROOT  what packaging/fetch-win-sysroot.py made, when cross-compiling;
#              unset in an MSYS2 UCRT64 shell, where the libraries are the
#              installed ones ($MINGW_PREFIX)
# OBJDUMP      the objdump that reads Windows programs (default objdump)
#
# GTK, GStreamer and GIO each look for their files relative to their own DLL,
# so the folder needs no installing and no environment: see use_bundle() in
# src/app.cpp for the little that is set.
set -eu
cd "$(dirname "$0")/.."

BUILD=${BUILD:-build}
OBJDUMP=${OBJDUMP:-objdump}
if [ -n "${WIN_SYSROOT:-}" ]; then
    PREFIX=$WIN_SYSROOT/ucrt64
else
    PREFIX=${MINGW_PREFIX:?run this in an MSYS2 UCRT64 shell, or set WIN_SYSROOT}
fi
[ -f "$PREFIX/bin/libgtk-4-1.dll" ] || { echo "no GTK 4 in $PREFIX" >&2; exit 1; }
[ -f "$BUILD/rigface.exe" ] || { echo "no $BUILD/rigface.exe: make windows first" >&2; exit 1; }

VERSION=$(packaging/version.sh)
NAME=rigface-$VERSION-windows-x64
STAGE=$BUILD/winzip
OUT=$STAGE/rigface
rm -rf "$STAGE"
mkdir -p "$OUT/lib/gstreamer-1.0" "$OUT/lib/gio/modules" "$OUT/lib/gdk-pixbuf-2.0/2.10.0" \
         "$OUT/share/glib-2.0/schemas" "$OUT/share/icons/hicolor" "$OUT/share/doc/rigface"

cp "$BUILD/rigface.exe" "$BUILD/rigface-sim.exe" "$OUT/"

# What rigface's pipelines and device lists use (as packaging/macbundle.py):
# wasapi2 is the sound devices, udp the simulated QMX's I/Q, audiofx the
# panning that puts SUB RX in one ear.
for p in coreelements app audioconvert audioresample audiofx autodetect wasapi2 udp; do
    cp "$PREFIX/lib/gstreamer-1.0/libgst$p.dll" "$OUT/lib/gstreamer-1.0/" \
        || { echo "GStreamer plugin $p is not installed" >&2; exit 1; }
done
# TLS for the POTA spots; it trusts what Windows trusts
cp "$PREFIX/lib/gio/modules/libgiognutls.dll" "$OUT/lib/gio/modules/"

# Every DLL those need, and theirs: whatever of it the libraries' prefix has.
# The rest is Windows' own, except that a missing lib*.dll is ours to notice.
needs() {
    "$OBJDUMP" -p "$1" | sed -n 's/^[[:space:]]*DLL Name: //p'
}
todo=$(find "$OUT" -name '*.exe' -o -name '*.dll')
count=0
while [ -n "$todo" ]; do
    next=
    for f in $todo; do
        for dll in $(needs "$f"); do
            [ -e "$OUT/$dll" ] && continue
            if [ -f "$PREFIX/bin/$dll" ]; then
                cp "$PREFIX/bin/$dll" "$OUT/"
                next="$next $OUT/$dll"
                count=$((count + 1))
            else
                case $dll in
                lib*) echo "$(basename "$f") needs $dll, which is not in $PREFIX/bin" >&2; exit 1 ;;
                esac
            fi
        done
    done
    todo=$next
done

# Settings schemas GTK reads at startup
for s in "$PREFIX"/share/glib-2.0/schemas/org.gtk.gtk4.Settings.*.xml \
         "$PREFIX"/share/glib-2.0/schemas/org.gnome.desktop.interface.gschema.xml \
         "$PREFIX"/share/glib-2.0/schemas/org.gnome.desktop.enums.xml; do
    [ -f "$s" ] && cp "$s" "$OUT/share/glib-2.0/schemas/"
done
glib-compile-schemas "$OUT/share/glib-2.0/schemas"
# no image loaders besides gdk-pixbuf's built-in ones: GTK draws its own SVG
: > "$OUT/lib/gdk-pixbuf-2.0/2.10.0/loaders.cache"
# the symbolic icons (arrows of the drop-downs, the check marks)
if [ -d "$PREFIX/share/icons/Adwaita/symbolic" ]; then
    mkdir -p "$OUT/share/icons/Adwaita"
    cp "$PREFIX/share/icons/Adwaita/index.theme" "$OUT/share/icons/Adwaita/"
    cp -R "$PREFIX/share/icons/Adwaita/symbolic" "$OUT/share/icons/Adwaita/"
fi
[ -f "$PREFIX/share/icons/hicolor/index.theme" ] \
    && cp "$PREFIX/share/icons/hicolor/index.theme" "$OUT/share/icons/hicolor/"

cp README.md LICENSE "$OUT/share/doc/rigface/"
# the libraries' own licences (LGPL for most): MSYS2 keeps them by package
[ -d "$PREFIX/share/licenses" ] && cp -R "$PREFIX/share/licenses" "$OUT/share/"

rm -f "$BUILD/$NAME.zip"
(cd "$STAGE" && zip -qr "../$NAME.zip" rigface)
echo "$BUILD/$NAME.zip: $count libraries, $(du -sh "$OUT" | cut -f1) unpacked" >&2
echo "$BUILD/$NAME.zip"
