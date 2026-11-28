# Android app: to do

What the Android app (`android/`) still lacks next to the desktop front
panel, and what has been written but not yet proven. Tick things off as they
are done; the desktop's own gaps are in the README under "Not there yet".

## Tried, in an emulator only

The demo band on an Android 17 phone emulator (arm64), also sized as a tablet:
the three layouts (phone upright, phone on its side, tablet), the scope and
waterfall, receive audio opening, tuning by tapping and dragging the scope and
the digits, the frequency keypad, mode and band keys, the RADIO sheet, and the
local network prompt.

## To verify on hardware

Written and compiling, never run on a real device or against a real radio.

- [ ] **Any real phone or tablet at all**: speed (the scope is drawn on the
      main thread, 30 times a second), sound without gaps, battery.
- [ ] **QMX USB IDs.** The app looks for vendor 0x0483, product 0xA34C
      (`QmxUsb.kt`, and `res/xml/usb_devices.xml` for "open Rigface when it
      is plugged in"), or any device whose product name contains "QMX". Check
      against a real QMX.
- [ ] **The QMX's CAT port over the USB host API.** `QmxUsb.kt` claims the
      lowest CDC data interface, clears DTR and RTS (the QMX can key from
      them), sets no line coding, and carries the bytes to the core over a
      socket pair. Untried: whether the QMX wants line coding set first, and
      a QMX showing more than one serial port.
- [ ] **Unplugging and replugging** the radio while connected.
- [ ] **Audio routing with a QMX.** I/Q in from the radio's sound card and
      the receiver out through the speaker, headphones or Bluetooth
      (`Platform.audioDevice` picks the devices, `audio_android.cpp` opens
      them with AAudio). Whether Android gives the app both USB audio and the
      CDC interface of the same device at once is the first thing to find
      out; whether the I/Q arrives unprocessed and in stereo at 48 kHz is the
      second.
- [ ] **Voice transmit**: the device's microphone in, the radio out.
- [ ] **CW**: TUNE, the F1..F8 memories and the speed key on a real QMX.
- [ ] **HPSDR on a real network**: search (broadcast on Wi-Fi), receive,
      transmit with the microphone. The emulator's network has no radio on it.
- [ ] **The local network permission** on Android 17 against a real radio,
      and that nothing is asked on Android 16 and earlier.
- [ ] **Spots**: POTA and a DX cluster. The code is there and the settings
      save; no spot has been seen arriving.
- [ ] **A hardware keyboard**: digits, Enter, arrows, F1..F8 (`MainActivity`).
- [ ] **Background and foreground**: transmit drops when the app leaves the
      screen, and audio comes back when it returns.

## Missing features

On the desktop, not on Android.

- [ ] **Rig control for other programs (rigctld).** The server is a stub
      (`app/src/main/cpp/rigctl_server_android.cpp`), as on the iPad: it
      needs a listener on the network and a setting for it.
- [ ] **Listening in the background.** Leaving the screen ends transmit and
      nothing more, so the receiver plays on only until Android stops the
      app. Keeping it properly needs a foreground service
      (media playback, and microphone for transmit) with its notification.
- [ ] **The QMX's configuration menu** (`read_qmx_menu`, `write_qmx_menu` in
      the core); there is no screen for it.
- [ ] **Editing the CW memories** and the callsign they use.
- [ ] **Transverters**: adding and editing them.
- [ ] **S-meter calibration for the QMX**, and its value in the QMX settings.
- [ ] **A CW key or paddle**: a USB serial adapter through the host API, a
      Bluetooth or MIDI key, or the QMX's own key jack only.
- [ ] **Sample rate** for HPSDR radios (the desktop's `--rate`).
- [ ] **A QMX demo.** The demo is the HPSDR one.

## Build and distribution

- [x] **A release build** (`packaging/build-apk.sh`, `make apk`), with the
      release's version, on the GitHub release as
      `rigface-<version>-android.apk`. Built, not yet installed on anything.
- [ ] **A signing key of the project's own**, in the `ANDROID_*` repository
      secrets (see the `android` job in `.github/workflows/ci.yml`). Until
      then each release is signed with a throwaway debug key and will not
      install over the last one.
- [ ] **R8**, with keep rules for what the native code calls (`Platform`,
      `Panel.changed`, `Panel.scopeChanged`). The release is not shrunk.
- [x] **CI**: the `android` job builds the release app, so the shared code
      cannot break it unnoticed. It runs nothing: an emulator launch of the
      demo could be added.
- [ ] **F-Droid or Play.**
- [ ] **Versions.** The project uses what was installed where it was written
      (AGP 9.5, compileSdk 37, NDK 28.2, a Compose BOM held back to suit
      them): see `gradle/libs.versions.toml`.

## Smaller things

- [ ] The DX cluster client in `spot_feed_android.cpp` is a copy of the one
      in `ios/Platform/spot_feed_apple.mm`; it could be one file for both.
- [ ] The top label of the scope's dB scale is cut off by the edge.
- [ ] The waterfall starts empty and fills from the top.
- [ ] TalkBack labels on the keys, the meter and the scope.
- [ ] Mouse and trackpad: scroll to tune over the frequency and the scope.
