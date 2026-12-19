#!/bin/sh
# Make build/rigface-<version>-windows-x64-setup.exe: an installer of the
# folder packaging/build-winzip.sh made (run that first: make winzip), put
# together by NSIS from packaging/windows/rigface.nsi.
#
#   packaging/build-wininstaller.sh        (or: make wininstaller)
#
# BUILD  where the winzip folder is, and where the installer goes (default build)
#
# Needs makensis: `sudo apt install nsis` on Debian and Ubuntu,
# `pacman -S mingw-w64-ucrt-x86_64-nsis` in MSYS2. The installer is not
# signed, so Windows SmartScreen asks before running it.
set -eu
cd "$(dirname "$0")/.."

BUILD=${BUILD:-build}
SRC=$BUILD/winzip/rigface
[ -f "$SRC/rigface.exe" ] || { echo "no $SRC: make winzip first" >&2; exit 1; }
command -v makensis >/dev/null || { echo "no makensis: install NSIS (see the top of $0)" >&2; exit 1; }

VERSION=$(packaging/version.sh)
# the four numbers Windows wants of a version: 1.2.3+4.gabcdef -> 1.2.3.4
NUMVERSION=$(echo "$VERSION" | sed -e 's/[^0-9.+].*$//' -e 's/+/./' -e 's/[^0-9.]//g' \
    | awk -F. '{ printf "%d.%d.%d.%d", $1, $2, $3, $4 }')
OUT=$BUILD/rigface-$VERSION-windows-x64-setup.exe

# NSIS takes the paths of the system it runs on: on Windows, Windows' own.
native() {
    if command -v cygpath >/dev/null; then cygpath -w "$1"; else echo "$1"; fi
}
ICON=
[ -s "$BUILD/rigface.ico" ] && ICON=-DICON=$(native "$PWD/$BUILD/rigface.ico")

rm -f "$OUT"
# -D, not /D: MSYS2 would take an argument that starts with a slash for a path
makensis -V2 -DVERSION="$VERSION" -DNUMVERSION="$NUMVERSION" \
    -DSRC="$(native "$PWD/$SRC")" -DOUT="$(native "$PWD/$OUT")" $ICON \
    packaging/windows/rigface.nsi >&2
echo "$OUT"
