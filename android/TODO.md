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

## Tried on hardware

A Pixel 10a (Android 17) with a QMX for 20 to 10 m (firmware 1.04.009) on its
USB port. `python3 tests/hw_android.py` repeats the receive checks over adb;
it never transmits, so the transmit ones were done by hand.

- [x] **QMX USB IDs**: vendor 0x0483, product 0xA34C, "QMX Transceiver", as
      `QmxUsb.kt` and `res/xml/usb_devices.xml` have them. Android asks once
      whether Rigface may use it.
- [x] **The QMX's CAT port over the USB host API**: it connects on launch
      and reads the firmware version and frequency with no line coding set.
      This QMX shows one serial port (interfaces 0 and 1), then its sound
      card. A QMX showing more than one serial port is still untried.
- [x] **Control**: tuning, the band and mode keys, SPLIT, a typed frequency.
      A band the radio does not cover is refused: the VFO goes back to where
      it was, the status line says so and the key goes off (`on_panel` in
      `src/core.cpp`). This QMX answers a frequency it does not cover by
      going to 14.200.000.
- [x] **CAT and audio at once**: Android gives the app the CDC interface and
      the same device's sound card together. The I/Q arrives unprocessed, in
      stereo, at 48 kHz, with no dropouts in a 30 s run.
- [x] **Speed**: a release build takes a little over half of one core, with
      1 frame in 300 late. The scope's trace is drawn as triangles (as a
      path it was filled on the CPU, and three frames in four were late).
      A debug build is much slower: measure the release.
- [x] **A hardware keyboard**, by key events over adb: the arrows tune,
      digits and Enter type a frequency, and Enter or Space never press a
      key on the screen (the keys take no focus). F1..F8 are untried.
- [x] **Voice transmit**: the device's microphone in, the radio out.
- [x] **TUNE** on a real QMX.

## To verify on hardware

Written and compiling, never run against a real radio.

- [ ] **Sound**: the receiver was playing to the speaker, but nobody has
      said how it sounds. Headphones and Bluetooth are untried, and battery
      use is unmeasured.
- [ ] **A tablet**, and a phone slower than this one.
- [ ] **Unplugging and replugging** the radio while connected.
- [ ] **CW**: the F1..F8 memories and the speed key on a real QMX.
- [ ] **HPSDR on a real network**: search (broadcast on Wi-Fi), receive,
      transmit with the microphone. The emulator's network has no radio on it.
- [ ] **The local network permission** on Android 17 against a real radio,
      and that nothing is asked on Android 16 and earlier.
- [ ] **Spots**: POTA and a DX cluster. The code is there and the settings
      save; no spot has been seen arriving.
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
- [ ] **CW sidetone.** The core makes it (`set_sidetone`, `display.sidetone`)
      and it is off here (`SIDETONE_DEFAULT` in `src/core.cpp`): it needs a
      key, and its delay through this app's audio output wants hearing first.
- [ ] **A CW key or paddle**: a USB serial adapter through the host API, a
      Bluetooth or MIDI key, or the QMX's own key jack only.
- [ ] **Squelch, second receiver, RIT/XIT, compressor, transmit bandwidth,
      voice message.** All in the shared core (`cycle_squelch`, `toggle_sub`,
      `toggle_rit`, `toggle_xit`, `set_rit`, `cycle_comp`, `cycle_tx_band`,
      `voice_record`, `voice_play`, `cycle_voice_repeat`) with their state in
      `display`; there are no keys or badges for them here, and the settings
      stay at their defaults (off). The second receiver's left and right
      ears are not separated here (`ear_sink` in `src/audio.h` does nothing
      off the desktop): that needs a stereo output in this app's audio code.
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

- [ ] `am start -S` (and so any kill) loses what changed since the app was
      last in the background: the settings are saved only then.
- [ ] A hardware keyboard does nothing in the frequency keypad.
- [ ] The scope's trace falls back to a path on Android 9, which draws no
      triangles on a view's canvas: slow there.

- [ ] The DX cluster client in `spot_feed_android.cpp` is a copy of the one
      in `ios/Platform/spot_feed_apple.mm`; it could be one file for both.
- [ ] The top label of the scope's dB scale is cut off by the edge.
- [ ] The waterfall starts empty and fills from the top.
- [ ] TalkBack labels on the keys, the meter and the scope.
- [ ] Mouse and trackpad: scroll to tune over the frequency and the scope.
