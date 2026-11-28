#!/bin/sh
# Package build/rigface and build/rigface-sim as a .deb in build/:   make deb
#
# The version is VERSION if set, else from `git describe` (tag v1.2.3 -> 1.2.3),
# else 0.0~git<date>.<commit>. Shared library dependencies come from
# dpkg-shlibdeps, so build on the oldest release the package should install on
# (CI uses Debian bookworm, which also covers Raspberry Pi OS and Ubuntu 24.04).
set -eu

cd "$(dirname "$0")/.."
BUILD=${BUILD:-build}
ARCH=$(dpkg --print-architecture)

if [ -z "${VERSION:-}" ]; then
    if desc=$(git describe --tags --match 'v[0-9]*' 2>/dev/null); then
        # v1.2.3-4-gabcdef -> 1.2.3+4.gabcdef
        VERSION=$(echo "$desc" | sed -e 's/^v//' -e 's/-\([0-9]*\)-g/+\1.g/')
    else
        VERSION="0.0~git$(date -u +%Y%m%d).$(git rev-parse --short HEAD 2>/dev/null || echo local)"
    fi
fi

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
Recommends: gstreamer1.0-pulseaudio | gstreamer1.0-pipewire
Homepage: https://github.com/gjyoung1974/rigface
Description: GTK 4 front panel for SDR transceivers
 Big frequency readout, S-meter, spectrum scope with waterfall and
 band/mode/filter keys for HPSDR Protocol 1 radios (Radioberry, Hermes-Lite)
 and the QRP Labs QMX / QMX+ over USB. Answers the Hamlib rigctld protocol
 for WSJT-X, JS8Call, fldigi and loggers. rigface --demo runs a simulated band.
EOF

dpkg-deb --build --root-owner-group "$STAGE" "$BUILD/rigface_${VERSION}_${ARCH}.deb"
