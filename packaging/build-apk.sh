#!/bin/sh
# Build build/rigface-<version>-android.apk, the Android app (android/) for
# arm64 and x86_64 devices:   make apk
#
# The version comes from packaging/version.sh (VERSION, else `git describe`).
#
# An APK must be signed to install, and Android only installs an update over
# an app signed with the same key. With these set, the APK is signed with
# that key:
#   ANDROID_KEYSTORE            path of the keystore
#   ANDROID_KEYSTORE_PASSWORD   its password
#   ANDROID_KEY_ALIAS           the key in it
#   ANDROID_KEY_PASSWORD        the key's password
# Without them it is signed with the debug key of the machine it is built on
# (~/.android/debug.keystore, made when missing): it installs, but not over
# a build made elsewhere.
#
# Needs: a JDK (17 or later) and the Android SDK; Gradle fetches the rest.
set -eu

cd "$(dirname "$0")/.."
VERSION="${VERSION:-$(packaging/version.sh)}"
export VERSION

(cd android && ./gradlew --no-daemon assembleRelease)

mkdir -p build
OUT="build/rigface-${VERSION}-android.apk"
cp android/app/build/outputs/apk/release/app-release.apk "$OUT"
echo "$OUT"
