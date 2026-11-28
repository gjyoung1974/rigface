# iPad app: to do

What the iPad app (`ios/`) still lacks next to the desktop front panel, and
what has been written but not yet proven. Tick things off as they are done;
the desktop's own gaps are in the README under "Not there yet".

## To verify on hardware

Written and compiling for a real iPad, never run on one.

- [ ] **QMX USB IDs.** The driver matches vendor 0x0483, product 0xA34C
      (`ios/Driver/Info.plist`, and the vendor in
      `ios/Driver/RigfaceSerial.entitlements`). Check against a real QMX in
      System Information; if they differ the driver never loads.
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
- [ ] **A CW key or paddle.** The desktop reads one from a serial adapter,
      which iPadOS does not have: it needs another way in (a second driver, a
      Bluetooth or MIDI key, or the QMX's own key jack only).
- [ ] **Sample rate** for HPSDR radios (the desktop's `--rate`); SPAN cycles
      what the radio offers, but there is no setting in the RADIO sheet.
- [ ] **A QMX demo.** The demo is the HPSDR one; the desktop's simulated QMX
      uses a pty and a UDP "sound card", neither of which fits here.

## Build and distribution

- [ ] **Signing.** No development team is set in the project; both targets
      (Rigface and RigfaceSerial) need one to run on an iPad.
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
