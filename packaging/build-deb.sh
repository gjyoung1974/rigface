#!/bin/sh
# Package build/rigface and build/rigface-sim as a .deb in build/:   make deb
#
# The version comes from packaging/version.sh (VERSION, else `git describe`).
# Shared library dependencies come from dpkg-shlibdeps, so a package installs
# on the release it was built on and later ones (CI builds one per release).
set -eu

cd "$(dirname "$0")/.."
BUILD=${BUILD:-build}
ARCH=$(dpkg --print-architecture)

VERSION=$(packaging/version.sh)

STAGE=$BUILD/deb/rigface_${VERSION}_${ARCH}
rm -rf "$STAGE"
make --no-print-directory install DESTDIR="$PWD/$STAGE" PREFIX=/usr
strip --strip-unneeded "$STAGE/usr/bin/rigface" "$STAGE/usr/bin/rigface-sim"

# dpkg-shlibdeps wants to run from a source tree with a debian/control
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
mkdir "$TMP/debian"
printf 'Source: rigface\n\nPackage: rigface\nArchitecture: any\n' > "$TMP/debian/control"
SHLIBS=$(cd "$TMP" && dpkg-shlibdeps -O -e"$OLDPWD/$STAGE/usr/bin/rigface" \
         -e"$OLDPWD/$STAGE/usr/bin/rigface-sim" | sed -n 's/^shlibs:Depends=//p')

mkdir -p "$STAGE/DEBIAN"
cat > "$STAGE/DEBIAN/control" <<EOF
Package: rigface
Version: $VERSION
Section: hamradio
Priority: optional
Architecture: $ARCH
Maintainer: ${DEB_MAINTAINER:-gjyoung1974 <gjyoung1974@users.noreply.github.com>}
Installed-Size: $(du -sk "$STAGE/usr" | cut -f1)
Depends: $SHLIBS, gstreamer1.0-plugins-base, gstreamer1.0-plugins-good, gstreamer1.0-alsa
Recommends: gstreamer1.0-pulseaudio | gstreamer1.0-pipewire, glib-networking
Homepage: https://github.com/gjyoung1974/rigface
Description: GTK 4 front panel for SDR transceivers
 Big frequency readout, S-meter, spectrum scope with waterfall and
 band/mode/filter keys for HPSDR Protocol 1 radios (Radioberry, Hermes-Lite)
 and the QRP Labs QMX / QMX+ over USB. Answers the Hamlib rigctld protocol
 for WSJT-X, JS8Call, fldigi and loggers. rigface --demo runs a simulated band.
EOF

dpkg-deb --build --root-owner-group "$STAGE" "$BUILD/rigface_${VERSION}_${ARCH}.deb"
