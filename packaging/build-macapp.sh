#!/bin/sh
# Build build/Rigface.app from build/rigface and build/rigface-sim (macOS),
# and with --dmg also build/rigface-<version>-macos-<arch>.dmg.
#
# The app is self-contained: it carries its own GTK 4, GStreamer and
# everything they need (packaging/macbundle.py), so it runs on a Mac with no
# Homebrew. It is for the processor it was built on, and for the macOS
# version of the build machine or newer (Homebrew's libraries are built for
# that version; the figure goes into Info.plist).
#
# Needs: the build dependencies, python3, and for the icon librsvg.
#   brew install gtk4 gstreamer glib-networking librsvg
#
# The app is signed ad hoc unless CODESIGN_IDENTITY names a certificate
# ("Developer ID Application: ..."); then it is signed with the hardened
# runtime, ready for `xcrun notarytool submit`.
#
#   packaging/build-macapp.sh [--dmg]        (or: make app, make dmg)
set -eu

cd "$(dirname "$0")/.."
VERSION="${VERSION:-$(packaging/version.sh)}"
IDENTITY="${CODESIGN_IDENTITY:--}"
APP=build/Rigface.app

[ -x build/rigface ] && [ -x build/rigface-sim ] || { echo "run 'make' first" >&2; exit 1; }

rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
# --demo finds rigface-sim next to rigface
cp build/rigface build/rigface-sim "$APP/Contents/MacOS/"
cp README.md "$APP/Contents/Resources/"

# The icon, when there is something to draw the SVG with (brew install librsvg).
ICON=
if command -v rsvg-convert >/dev/null && command -v iconutil >/dev/null; then
  SET=build/rigface.iconset
  rm -rf "$SET"
  mkdir -p "$SET"
  for s in 16 32 128 256 512; do
    rsvg-convert -w "$s" -h "$s" packaging/rigface.svg -o "$SET/icon_${s}x${s}.png"
    rsvg-convert -w "$((s * 2))" -h "$((s * 2))" packaging/rigface.svg -o "$SET/icon_${s}x${s}@2x.png"
  done
  iconutil -c icns -o "$APP/Contents/Resources/rigface.icns" "$SET"
  rm -rf "$SET"
  ICON="  <key>CFBundleIconFile</key><string>rigface</string>"
else
  echo "no rsvg-convert: the app gets the default icon" >&2
fi

# Libraries, plugins and data; prints the oldest macOS they run on.
MINOS="$(python3 packaging/macbundle.py "$APP" "$IDENTITY")"

cat > "$APP/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleName</key><string>Rigface</string>
  <key>CFBundleDisplayName</key><string>Rigface</string>
  <key>CFBundleIdentifier</key><string>io.github.rigface</string>
  <key>CFBundleExecutable</key><string>rigface</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
  <key>CFBundleShortVersionString</key><string>$VERSION</string>
  <key>CFBundleVersion</key><string>$VERSION</string>
$ICON
  <key>LSMinimumSystemVersion</key><string>$MINOS</string>
  <key>NSHighResolutionCapable</key><true/>
  <key>LSApplicationCategoryType</key><string>public.app-category.utilities</string>
  <key>NSMicrophoneUsageDescription</key>
  <string>Rigface sends the microphone to the radio while transmitting, and reads a QMX's receive signal from its USB sound card.</string>
  <key>NSLocalNetworkUsageDescription</key>
  <string>Rigface finds and talks to HPSDR radios (Radioberry, Hermes-Lite) on the local network.</string>
</dict>
</plist>
PLIST

# The bundle and its main program; everything inside is signed already.
if [ "$IDENTITY" = "-" ]; then
  codesign --force -s - "$APP"
else
  # the hardened runtime keeps the microphone from a program that does not ask for it
  ENT=build/rigface.entitlements
  cat > "$ENT" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>com.apple.security.device.audio-input</key><true/>
</dict>
</plist>
PLIST
  codesign --force --timestamp --options runtime --entitlements "$ENT" -s "$IDENTITY" "$APP"
fi
codesign --verify --deep --strict "$APP"
echo "$APP (macOS $MINOS or newer, $(uname -m))"

if [ "${1:-}" = "--dmg" ]; then
  ARCH="$(uname -m)"
  [ "$ARCH" = x86_64 ] || [ "$ARCH" = arm64 ] || ARCH=unknown
  DMG="build/rigface-$VERSION-macos-$ARCH.dmg"
  STAGE=build/dmg
  rm -rf "$STAGE" "$DMG"
  mkdir -p "$STAGE"
  cp -R "$APP" "$STAGE/"
  ln -s /Applications "$STAGE/Applications"
  hdiutil create -quiet -volname Rigface -srcfolder "$STAGE" -format UDZO -ov "$DMG"
  rm -rf "$STAGE"
  [ "$IDENTITY" = "-" ] || codesign --force --timestamp -s "$IDENTITY" "$DMG"
  echo "$DMG"
fi
