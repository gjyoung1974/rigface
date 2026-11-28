# Rigface

A Linux Desktop GTK4 GUI for SDR transceivers: big frequency readout,  
S-meter, spectrum scope with waterfall, band/mode/filter keys.

![Rigface receiving an SSB signal on 40 m](docs/screenshot.png)

*`rigface --demo`: the simulated HF band, tuned to an SSB station on 40 m.*

Thus far two radios are supported:

- **Radioberry, Hermes-Lite and other HPSDR Protocol 1 radios**, over UDP
  (port 1024). For a Radioberry that is the standard `radioberry` daemon, so
  this runs either on the Pi itself or on another machine on the same network.
  
- **QRP Labs QMX / QMX+**, over its USB cable (CAT serial port plus its sound
  card in IQ mode). See [QMX](#qrp-labs-qmx) below.


## Operating

| Action | How |
| --- | --- |
| Tune | scroll wheel or arrow keys (Up/Down = 10 steps); drag the scope |
| Tune one digit | scroll over that digit, or click its top/bottom half |
| Jump to a signal | click it on the scope or waterfall |
| Enter a frequency | type it and press Enter (`7.1` or `14074` = MHz / kHz) |
| Band | band keys; each band remembers its last frequency and mode |
| Filter / AGC / step / span | FUNC keys cycle through the choices |
| Transmit | TRANSMIT toggles; Esc always returns to receive |
| Carrier | TUNE, or TRANSMIT in CW mode |

Transmit drops automatically after three minutes or if the radio stops
responding. Settings are saved to `~/.config/rigface/config.json` on
exit; that file also holds a few things with no on-screen control:
`iq_swap` (set true if the sidebands come out reversed), `mic_gain`, and
the rig control port (below).

**RADIO → Audio devices…** chooses the speaker and microphone from the
devices PipeWire, PulseAudio or ALSA report (stored as GStreamer element
descriptions in `audio_sink` / `audio_source`; one written there by hand
shows up as "Custom" and is kept).

## WSJT-X, JS8Call, fldigi and loggers

The panel answers the Hamlib `rigctld` protocol on TCP port 4532 of this
computer, so other programs can read and set frequency and mode and key the
transmitter with no rig driver of their own. In WSJT-X / JS8Call choose the
radio **Hamlib NET rigctl**, network server `127.0.0.1:4532`, PTT method
**CAT**; in fldigi, Hamlib with the same radio; GridTracker and CQRLog talk
to rigctld directly. Then send that program's audio to the device chosen as
the microphone above, and take its receive audio from the speaker device
(a loopback such as a PipeWire null sink works for both).

Commands served: `f F m M t T v V s S`, `l STRENGTH`, `q` and the long forms
(`\set_freq` …), extended (`+f`) replies, plus what Hamlib's NET rigctl asks
on connecting (`\dump_state`, `\chk_vfo`, `\get_powerstat`,
`\get_lock_mode`). Data modes (`PKTUSB`, `PKTLSB`) map to USB / LSB; split
is not available. `T 1` in a voice mode transmits the microphone, in CW a
carrier, just as the TRANSMIT key does.

Config keys: `rigctld_port` (0 turns it off) and `rigctld_address`
(`127.0.0.1`; `*` for every interface — there is no password, so only on a
network you trust). `--rigctld-port PORT` overrides the port for one run.

## QRP Labs QMX

Plug the QMX in with its USB cable; nothing needs setting on the radio. The
panel switches it to IQ mode for the session (CAT `Q91;`, undone on exit and
never saved by the radio), reads the raw I/Q from the QMX sound card and
demodulates it here. What is different from an HPSDR radio:

- The scope is 48 kHz wide and the tuned frequency sits right of centre: the
  QMX has a 12 kHz IF, so its I/Q is centred 12 kHz (CW: 12.7 kHz) below the
  dial. The exact figure is read from the radio (`PL;`, firmware 1_03_000 on).
- Tuning or changing mode with the radio's own knobs is followed here. The
  panel drives VFO A in simplex; its A/B keys are its own two VFOs.
- Transmit is done by the radio. TRANSMIT in LSB/USB/AM sends `TX;` and plays
  this computer's microphone into the QMX sound card (the SSB source is set to
  USB with `SS0;`; set `qmx_usb_tx_audio` false to use the radio's own mic
  setting). TUNE, and TRANSMIT in CW, key a carrier (`KD1;`); TUNE from a
  voice mode borrows CW mode while it is held.
- The meter shows the measured power and SWR while transmitting. The PWR and
  RF sliders, SPAN and FM do not apply and are greyed out.
- Needs firmware with the CAT commands above (written against the 1_04_003
  CAT manual). The user must be allowed to open the serial port
  (`sudo usermod -aG dialout $USER`, then log in again).

These are set in **RADIO → QMX settings…**: the serial port (automatic by
default), whether to transmit this computer's microphone, microphone gain,
I/Q swap, S-meter calibration and the audio routing, which is a choice of
the sound devices the system reports. Changes are saved at once; changing
the port or audio routing reconnects the radio.

The same things as config keys: `qmx_port` (empty = find the radio on USB),
`qmx_iq_swap` (true if the scope is mirrored), `qmx_smeter_cal`
(dBm at ADC full scale; the default is a guess), `qmx_audio_in` /
`qmx_audio_out` (GStreamer elements replacing direct ALSA access to the QMX
card, e.g. a `pipewiresrc target-object=...` if the desktop sound server
holds it).

If the desktop picks the QMX as its default sound device, receive audio would
be played into the radio; choose your speakers and microphone in
**RADIO → Audio devices…** (or the system sound settings).

This backend has only been run against the simulator in `rigface/sim.py`, which
was written from the QMX manuals — not yet against a real QMX.

# Requirements

    sudo apt install g++ make pkg-config libgtk-4-dev libgstreamer1.0-dev
    make                 # build/rigface and build/rigface-sim
    ./build/rigface --demo
    make test            # rigctld protocol test (no display needed)
    make check           # that, and a smoke test against the simulator (needs a display)

`protocol.Radio` and `qmx.Radio` share one interface (described at the top of
`protocol.Radio`), including what the radio can do — sample rates, modes,
frequency range, whether gain and power are adjustable — and the panel adapts
to it. A third radio is another such class plus a line in `Panel.connect`.

## Not there yet

This is beta software, expect things to be broken!

CW keying (paddle/straight key), split (also over rigctld), noise reduction/blanker, and a real
power/SWR readout on HPSDR radios — there the meter shows the drive setting
while transmitting. The S-meter calibration is a nominal constant per radio
type (`smeter_cal`). On the QMX: its DIGI mode, RIT, and showing transmit
keyed at the radio itself (paddle or its own PTT).
