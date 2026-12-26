#!/usr/bin/env bash
# Build rigface-<version>-<arch>.AppImage from build/:   make appimage
#
# Run on a host with the build dependencies, the GStreamer plugins below and
# patchelf, squashfs-tools, librsvg2-bin and curl installed. Build on the
# oldest distribution the AppImage should run on (CI uses Debian bookworm):
# the C library and the libraries on the AppImage exclude list (graphics
# drivers, X11/Wayland, fonts, ALSA, PipeWire) come from the host.
#
# The script collects the shared libraries itself rather than using
# linuxdeploy, whose GTK plugin targets GTK 3 and which has no riscv64 build:
# it copies what the programs, GStreamer plugins and gdk-pixbuf loaders need
# into usr/lib, points their run paths there, writes AppRun, and appends the
# AppDir as a SquashFS image to the uruntime static AppImage runtime.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
BUILD_DIR="${BUILD_DIR:-$ROOT/build}"
APPDIR="${APPDIR:-$BUILD_DIR/AppDir}"
ARCH="${ARCH:-$(uname -m)}"
TOOLS="$ROOT/packaging/tools"
VERSION="$(packaging/version.sh)"
OUTPUT="${OUTPUT:-$ROOT/rigface-${VERSION}-${ARCH}.AppImage}"
ID=io.github.rigface

URUNTIME_VERSION="v0.8.5"
case "$ARCH" in   # sha256 of uruntime-appimage-squashfs-lite-$ARCH in that release
  x86_64)  URUNTIME_SHA256="95fcae18298788ee08e8fc29c4e33ac85dcd2b01fb631dda33d60b8ab8e5b4a5" ;;
  aarch64) URUNTIME_SHA256="48dbb5d7ff4bdfdbfbfaf675e6ab21fa6646df693915c066a7443576967045e1" ;;
  riscv64) URUNTIME_SHA256="b00242eb7bc4d25ed602baefa87594507c92e5e7f5d9d3897d8985fa0a09a5da" ;;
  *) echo "no AppImage runtime known for $ARCH" >&2; exit 1 ;;
esac
for tool in patchelf mksquashfs ldd sha256sum rsvg-convert curl pkg-config; do
  command -v "$tool" >/dev/null || { echo "$tool is needed to build the AppImage" >&2; exit 1; }
done
for f in rigface rigface-sim; do
  [ -x "$BUILD_DIR/$f" ] || { echo "$BUILD_DIR/$f is missing: run make first" >&2; exit 1; }
done

rm -rf "$APPDIR"
make --no-print-directory install DESTDIR="$APPDIR" PREFIX=/usr
strip --strip-unneeded "$APPDIR/usr/bin/rigface" "$APPDIR/usr/bin/rigface-sim"

# --- GStreamer: only the plugins rigface's pipelines and device lists use.
# The host's plugins are never loaded (AppRun points GStreamer at these), so
# a missing one here is a missing element at run time.
GST_PLUGINS="$(pkg-config --variable=pluginsdir gstreamer-1.0)"
GST_SCANNER="$(pkg-config --variable=pluginscannerdir gstreamer-1.0 2>/dev/null || true)/gst-plugin-scanner"
[ -x "$GST_SCANNER" ] || GST_SCANNER="$(ls /usr/lib/*/gstreamer1.0/gstreamer-1.0/gst-plugin-scanner 2>/dev/null | head -1)"
mkdir -p "$APPDIR/usr/lib/gstreamer-1.0" "$APPDIR/usr/libexec"
for p in coreelements app audioconvert audioresample audiofx alsa autodetect pulseaudio udp; do
  cp -L "$GST_PLUGINS/libgst$p.so" "$APPDIR/usr/lib/gstreamer-1.0/" \
    || { echo "GStreamer plugin $p is not installed" >&2; exit 1; }
done
# PipeWire's plugin when the build host has it (gstreamer1.0-pipewire).
[ -e "$GST_PLUGINS/libgstpipewire.so" ] && cp -L "$GST_PLUGINS/libgstpipewire.so" "$APPDIR/usr/lib/gstreamer-1.0/"
cp -L "$GST_SCANNER" "$APPDIR/usr/libexec/gst-plugin-scanner"

# --- GSettings schemas GTK 4 reads.
mkdir -p "$APPDIR/usr/share/glib-2.0/schemas"
for s in org.gtk.gtk4.Settings.'*'.xml org.gnome.desktop.interface.gschema.xml org.gnome.desktop.enums.xml; do
  # shellcheck disable=SC2086
  cp /usr/share/glib-2.0/schemas/$s "$APPDIR/usr/share/glib-2.0/schemas/" 2>/dev/null || true
done
glib-compile-schemas "$APPDIR/usr/share/glib-2.0/schemas"

# --- gdk-pixbuf loaders (SVG icons), and the tool that writes their cache.
PIXBUF_MODDIR="$(pkg-config --variable=gdk_pixbuf_moduledir gdk-pixbuf-2.0)"
LOADERS="$APPDIR/usr/lib/gdk-pixbuf-2.0/2.10.0/loaders"
mkdir -p "$LOADERS"
cp "$PIXBUF_MODDIR"/*.so "$LOADERS/" 2>/dev/null || true
QUERY="$(pkg-config --variable=gdk_pixbuf_query_loaders gdk-pixbuf-2.0 2>/dev/null || true)"
[ -x "${QUERY:-/nonexistent}" ] || QUERY="$(command -v gdk-pixbuf-query-loaders || ls /usr/lib/*/gdk-pixbuf-2.0/gdk-pixbuf-query-loaders 2>/dev/null | head -1)"
cp "$QUERY" "$APPDIR/usr/bin/gdk-pixbuf-query-loaders"
# GIO modules: only the TLS backend (glib-networking), for the POTA spots feed
# over HTTPS; the directory also keeps GIO from loading the host's modules.
GIO_MODDIR="$APPDIR/usr/lib/gio/modules"
mkdir -p "$GIO_MODDIR"
TLS_MODULE="$(pkg-config --variable=giomoduledir gio-2.0)/libgiognutls.so"
if [ -f "$TLS_MODULE" ]; then
  cp -L "$TLS_MODULE" "$GIO_MODDIR/"
else
  echo "warning: $TLS_MODULE not found (install glib-networking): no POTA spots in this AppImage" >&2
fi

# --- Icons: the symbolic Adwaita set GTK's widgets use, and rigface's own.
mkdir -p "$APPDIR/usr/share/icons/hicolor/256x256/apps"
if [ -d /usr/share/icons/Adwaita ]; then
  cp -a /usr/share/icons/Adwaita "$APPDIR/usr/share/icons/"
  find "$APPDIR/usr/share/icons/Adwaita" -maxdepth 1 -type d -regex '.*/[0-9]+x[0-9]+.*' -exec rm -rf {} +
fi
[ -f /usr/share/icons/hicolor/index.theme ] && cp /usr/share/icons/hicolor/index.theme "$APPDIR/usr/share/icons/hicolor/"
rsvg-convert -w 256 -h 256 packaging/rigface.svg -o "$APPDIR/usr/share/icons/hicolor/256x256/apps/$ID.png"

# --- Shared libraries.
# Libraries every desktop provides and that must match the host (C library,
# GL and display drivers, sound servers, fonts): the AppImage exclude list,
# https://github.com/AppImageCommunity/pkg2appimage/blob/master/excludelist
EXCLUDED=" libanl.so.1 libBrokenLocale.so.1 libcidn.so.1 libc.so.6 libdl.so.2 libm.so.6
  libmvec.so.1 libnss_compat.so.2 libnss_dns.so.2 libnss_files.so.2 libnss_hesiod.so.2
  libnss_nisplus.so.2 libnss_nis.so.2 libpthread.so.0 libresolv.so.2 librt.so.1
  libthread_db.so.1 libutil.so.1 libstdc++.so.6 libgcc_s.so.1 libGL.so.1 libEGL.so.1
  libGLdispatch.so.0 libGLX.so.0 libOpenGL.so.0 libdrm.so.2 libglapi.so.0 libgbm.so.1
  libxcb.so.1 libxcb-dri2.so.0 libxcb-dri3.so.0 libX11.so.6 libX11-xcb.so.1
  libwayland-client.so.0 libasound.so.2 libjack.so.0 libpipewire-0.3.so.0
  libfontconfig.so.1 libfreetype.so.6 libharfbuzz.so.0 libfribidi.so.0 libcom_err.so.2
  libexpat.so.1 libgpg-error.so.0 libICE.so.6 libSM.so.6 libusb-1.0.so.0 libuuid.so.1
  libz.so.1 libgmp.so.10 "

is_elf() { [ -f "$1" ] && [ ! -L "$1" ] && [ "$(head -c 4 "$1" | tr -d '\0')" = $'\177ELF' ]; }

deploy_deps() {  # copy the shared libraries the ELF file $1 needs into usr/lib
  local listing name arrow path _rest
  listing="$(ldd "$1")" || { echo "ldd failed on $1" >&2; exit 1; }
  if grep -q "not found" <<<"$listing"; then
    echo "unresolved libraries in $1:" >&2; grep "not found" <<<"$listing" >&2; exit 1
  fi
  while read -r name arrow path _rest; do
    [ "$arrow" = "=>" ] || continue
    case "$path" in /*) ;; *) continue ;; esac
    case "$path" in "$APPDIR"/*) continue ;; esac
    case "$name" in ld-linux*) continue ;; esac
    case "$EXCLUDED" in *" $name "*|*" $name"$'\n'*) continue ;; esac
    [ -e "$APPDIR/usr/lib/$name" ] || cp -L "$path" "$APPDIR/usr/lib/$name"
  done <<<"$listing"
}

for f in "$APPDIR"/usr/bin/* "$APPDIR"/usr/libexec/* "$APPDIR"/usr/lib/gstreamer-1.0/*.so "$LOADERS"/*.so "$GIO_MODDIR"/*.so; do
  is_elf "$f" && deploy_deps "$f"
done

set_rpath() {  # rpath file...
  local rpath="$1" f; shift
  for f in "$@"; do
    is_elf "$f" || continue
    chmod u+w "$f"
    strip --strip-unneeded "$f" 2>/dev/null || true
    patchelf --set-rpath "$rpath" "$f"
  done
}
set_rpath '$ORIGIN/../lib' "$APPDIR"/usr/bin/* "$APPDIR"/usr/libexec/*
set_rpath '$ORIGIN' "$APPDIR"/usr/lib/*.so*
set_rpath '$ORIGIN/..' "$APPDIR"/usr/lib/gstreamer-1.0/*.so
set_rpath '$ORIGIN/../../..' "$LOADERS"/*.so
set_rpath '$ORIGIN/../..' "$GIO_MODDIR"/*.so

# --- AppDir entry points.
ln -sf "usr/share/applications/$ID.desktop" "$APPDIR/$ID.desktop"
cp "$APPDIR/usr/share/icons/hicolor/256x256/apps/$ID.png" "$APPDIR/$ID.png"
cp "$APPDIR/usr/share/icons/hicolor/256x256/apps/$ID.png" "$APPDIR/.DirIcon"
cat > "$APPDIR/AppRun" <<'APPRUN'
#!/bin/sh
# rigface AppImage: use the bundled GTK resources and GStreamer plugins, then
# start rigface (or rigface-sim, when the AppImage is run by that name).
APPDIR="${APPDIR:-$(dirname "$(readlink -f "$0")")}"
export APPDIR
export XDG_DATA_DIRS="$APPDIR/usr/share:${XDG_DATA_DIRS:-/usr/local/share:/usr/share}"
export GSETTINGS_SCHEMA_DIR="$APPDIR/usr/share/glib-2.0/schemas"
export GIO_MODULE_DIR="$APPDIR/usr/lib/gio/modules"
export GDK_PIXBUF_MODULEDIR="$APPDIR/usr/lib/gdk-pixbuf-2.0/2.10.0/loaders"
cache="${XDG_CACHE_HOME:-$HOME/.cache}/rigface/appimage-$(uname -m)"
mkdir -p "$cache" 2>/dev/null || cache="$(mktemp -d)"
export GDK_PIXBUF_MODULE_FILE="$cache/loaders.cache"
"$APPDIR/usr/bin/gdk-pixbuf-query-loaders" > "$GDK_PIXBUF_MODULE_FILE" 2>/dev/null || true
# A registry of its own, so the host's GStreamer registry is left alone.
export GST_PLUGIN_SYSTEM_PATH_1_0="$APPDIR/usr/lib/gstreamer-1.0"
export GST_PLUGIN_PATH_1_0=""
export GST_PLUGIN_SCANNER_1_0="$APPDIR/usr/libexec/gst-plugin-scanner"
export GST_REGISTRY_1_0="$cache/gst-registry.bin"
unset cache
case "${ARGV0:-$0}" in
  *rigface-sim*) exec "$APPDIR/usr/bin/rigface-sim" "$@" ;;
esac
exec "$APPDIR/usr/bin/rigface" "$@"
APPRUN
chmod 755 "$APPDIR/AppRun"

# --- Runtime + SquashFS image = AppImage.
mkdir -p "$TOOLS"
RUNTIME="$TOOLS/uruntime-${URUNTIME_VERSION}-${ARCH}"
if [ ! -e "$RUNTIME" ]; then
  curl -fsSL -o "$RUNTIME" \
    "https://github.com/VHSgunzo/uruntime/releases/download/${URUNTIME_VERSION}/uruntime-appimage-squashfs-lite-${ARCH}"
fi
echo "$URUNTIME_SHA256  $RUNTIME" | sha256sum -c - || { rm -f "$RUNTIME"; exit 1; }
IMAGE="$BUILD_DIR/rigface-${ARCH}.squashfs"
mksquashfs "$APPDIR" "$IMAGE" -noappend -all-root -no-progress -comp zstd -Xcompression-level 19 -b 1M
cat "$RUNTIME" "$IMAGE" > "$OUTPUT"
chmod 755 "$OUTPUT"
rm -f "$IMAGE"
echo "built $OUTPUT"
