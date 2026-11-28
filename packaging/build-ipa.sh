#!/bin/sh
# Build build/rigface-<version>-ipad-unsigned.ipa, the iPad app (ios/) with
# its USB driver, compiled for a real iPad (macOS, Xcode):   make ipa
#
# The version comes from packaging/version.sh (VERSION, else `git describe`).
#
# It is NOT signed: there is no signing team in the project, and Apple has
# not granted the driver's entitlements for distribution (ios/TODO.md). An
# iPad will not install it as it is. It has to be signed again first, with a
# developer account that has the entitlements in ios/Rigface/Rigface.entitlements
# and ios/Driver/RigfaceSerial.entitlements, which an unsigned build does not
# carry inside it.
#
# The full xcodebuild log is left in build/ipa-build.log.
set -eu

cd "$(dirname "$0")/.."
VERSION="${VERSION:-$(packaging/version.sh)}"
DERIVED=build/ios
LOG=build/ipa-build.log
mkdir -p build

# The app's own version: the three numbers of ours (0.0.9+3.gabcdef -> 0.0.9),
# when it has them; else what the project says.
MARKETING=$(echo "$VERSION" | sed -n 's/^\([0-9][0-9]*\.[0-9][0-9]*\.[0-9][0-9]*\).*/\1/p')

set -- -project ios/Rigface.xcodeproj -scheme Rigface -configuration Release \
       -destination 'generic/platform=iOS' -derivedDataPath "$DERIVED" \
       CODE_SIGNING_ALLOWED=NO
[ -z "$MARKETING" ] || set -- "$@" "MARKETING_VERSION=$MARKETING"

xcodebuild "$@" build > "$LOG" 2>&1 || true
grep -E "error: |warning: |BUILD " "$LOG" || true
grep -q "BUILD SUCCEEDED" "$LOG" || { echo "the build failed: see $LOG" >&2; exit 1; }

APP=$DERIVED/Build/Products/Release-iphoneos/Rigface.app
plutil -lint "$APP/Info.plist" "$APP/SystemExtensions/RigfaceSerial.dext/Info.plist"
file "$APP/SystemExtensions/RigfaceSerial.dext/RigfaceSerial"

# An .ipa is a zip of Payload/<the app>
STAGE=build/ipa
OUT="$PWD/build/rigface-${VERSION}-ipad-unsigned.ipa"
rm -rf "$STAGE" "$OUT"
mkdir -p "$STAGE/Payload"
cp -R "$APP" "$STAGE/Payload/"
(cd "$STAGE" && zip -qry "$OUT" Payload)
rm -rf "$STAGE"
echo "build/$(basename "$OUT")"
