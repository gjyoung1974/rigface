# iPad app: to do

What the iPad app (`ios/`) still lacks next to the desktop front panel, and
what has been written but not yet proven. Tick things off as they are done;
the desktop's own gaps are in the README under "Not there yet".

## A QMX over USB: the first run

Nothing here has run on an iPad. What it takes to try it:

- An iPad with an M-series chip on iPadOS 17 or later: DriverKit does not
  exist on other iPads, and the project targets 17.0.
- A paid Apple Developer Program team. A free personal team probably cannot
  sign the DriverKit capabilities (not confirmed).

1. In Xcode, open `ios/Rigface.xcodeproj` and set the team on both targets,
   Rigface and RigfaceSerial. Automatic signing should then fetch the
   development versions of the DriverKit entitlements.
2. Turn on Developer Mode on the iPad (Settings → Privacy & Security) and run
   the app on it from Xcode.
3. On the iPad, switch the driver on: Settings → Apps → Rigface → Drivers.
4. Plug in the QMX, then RADIO → Connect to the QMX. The driver logs as
   `RigfaceSerial:` in Console if it loads.

The first two items below are the likeliest to stop step 4, and both can be
settled without an iPad: plug the QMX into a Mac and read its IDs and
interface numbers (System Information, or `ioreg -p IOUSB -l`).

## To verify on hardware

Written and compiling for a real iPad, never run on one.

- [ ] **QMX USB IDs.** The driver matches vendor 0x0483, product 0xA34C
      (`ios/Driver/Info.plist`, and the vendor in
      `ios/Driver/RigfaceSerial.entitlements`). Check against a real QMX in
      System Information; if they differ the driver never loads. The numbers
      were written from memory. The Android app uses the same ones and has
      connected to a QMX, but it also accepts any device named "QMX", so that
      does not confirm them.
- [ ] **The driver's matching keys.** The personality in
      `ios/Driver/Info.plist` matches on vendor + product + interface class,
      subclass and protocol. USB interface matching is believed to accept
      only fixed sets of keys (such as vendor + product + configuration value
      + interface number), in which case this mixed set never matches. Check
      it against Apple's USB matching documentation; the fix needs the
      number of the QMX's CDC data interface.
- [ ] **The driver loads and CAT works.** Switch it on under Settings → Apps →
      Rigface → Drivers, plug in the QMX, RADIO → Connect to the QMX. The
      driver logs as `RigfaceSerial:` in Console.
- [ ] **A QMX showing more than one serial port.** The app takes the lowest
      interface number as CAT (`driver()` in `ios/Platform/qmx_usb_ios.cpp`).
- [ ] **Unplugging and replugging** the radio while connected: the app should
      notice and reconnect, not hang.
- [ ] **Receive audio routing.** Input from the QMX's sound card (I/Q) with
      the receiver playing through the speaker, and through headphones or
      Bluetooth when they are connected (`route()` in
      `ios/Platform/audio_ios.mm`).
- [ ] **Voice transmit routing.** The iPad's microphone in, the QMX's sound
      card out, and back again when the over ends, without a long gap.
- [ ] **CW**: TUNE, the F1..F8 memories and the speed key on a real QMX.
- [ ] **HPSDR on a real iPad**: search (the local network prompt), receive,
      transmit with the microphone. Only the demo has been run, in the
      simulator.
- [ ] **Background and foreground**: transmit drops when the app leaves the
      screen, and audio comes back when it returns.

## Missing features

On the desktop, not on the iPad.

- [ ] **Rig control for other programs (rigctld).** The server is a stub
      (`ios/Platform/rigctl_server_ios.cpp`). The programs that use it run on
      other machines, so it needs a listener on the network, not 127.0.0.1,
      and a setting for it.
- [ ] **The QMX's configuration menu** (read and write over CAT). The core has
      it (`read_qmx_menu`, `write_qmx_menu`); there is no screen for it.
- [ ] **Editing the CW memories** and the callsign they use. The keys send
      them; the labels and text can only be changed in the settings file.
- [ ] **Transverters**: adding and editing them (`set_transverters`). Ones
      already in the settings file get their band keys.
- [ ] **S-meter calibration for the QMX** (`calibrate_smeter`), and its
      calibration value in the QMX settings.
- [ ] **CW sidetone.** The core makes it (`set_sidetone`, `display.sidetone`)
      and it is off here (`SIDETONE_DEFAULT` in `src/core.cpp`): it needs a
      key, and its delay through this app's audio output wants hearing first.
- [ ] **A CW key or paddle.** The desktop reads one from a serial adapter,
      which iPadOS does not have: it needs another way in (a second driver, a
      Bluetooth or MIDI key, or the QMX's own key jack only).
- [ ] **Squelch, second receiver, RIT/XIT, compressor, transmit bandwidth,
      voice message.** All in the shared core (`cycle_squelch`, `toggle_sub`,
      `toggle_rit`, `toggle_xit`, `set_rit`, `cycle_comp`, `cycle_tx_band`,
      `voice_record`, `voice_play`, `cycle_voice_repeat`) with their state in
      `display`; there are no keys or badges for them here, and the settings
      stay at their defaults (off). The second receiver's left and right
      ears are not separated here (`ear_sink` in `src/audio.h` does nothing
      off the desktop): that needs a stereo output in this app's audio code.
- [ ] **Sample rate** for HPSDR radios (the desktop's `--rate`); SPAN cycles
      what the radio offers, but there is no setting in the RADIO sheet.
- [ ] **A QMX demo.** The demo is the HPSDR one; the desktop's simulated QMX
      uses a pty and a UDP "sound card", neither of which fits here.

## Build and distribution

- [ ] **Signing.** No development team is set in the project; both targets
      (Rigface and RigfaceSerial) need one to run on an iPad, probably from
      a paid developer account (see the first run, above).
- [ ] **Apple's DriverKit entitlements for distribution** (DriverKit, USB
      transport for the QMX's vendor ID, communicates-with-drivers). Until
      they are granted the app can only be side-loaded from Xcode.
- [x] **CI**: the `ipad` job builds the app for the simulator and compiles the
      device build with the driver, so the shared code cannot break the iPad
      build unnoticed. It runs nothing: a simulator launch of `--demo` could
      be added.
- [x] **An .ipa on the release**: `rigface-<version>-ipad-unsigned.ipa`
      (`packaging/build-ipa.sh`, `make ipa`). Unsigned, so of use only to
      someone who can sign it again.
- [ ] **A download that installs** (TestFlight or the App Store), once the
      above allow it.
- [ ] **iPhone.** The project is iPad only (`TARGETED_DEVICE_FAMILY = 2`);
      the panel has no layout for a phone.

## Smaller things

- [ ] The waterfall starts empty and fills from the top, leaving a black area
      for the first minute.
- [ ] VoiceOver labels on the keys, the meter and the scope.
- [ ] Pointer and trackpad: scroll to tune over the frequency and the scope.
- [ ] `RFScopeView.mm:350` warns about mixing two enumeration types in the
      bitmap flags.
