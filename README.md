# Rigface

A Linux, macOS and (new, see [Windows](#windows)) Windows desktop GTK4 GUI for SDR transceivers: big frequency readout,  
S-meter, spectrum scope with waterfall, band/mode/filter keys; a second
receiver in the other ear, squelch, RIT and XIT, a speech compressor and a
voice message keyer.

![Rigface receiving an SSB signal on 40m](docs/screenshot.png)
Rigface receiving an SSB signal on 40m	


*`rigface --demo`: the simulated HF band, tuned to an SSB station on 40 m.*

![Rigface receiving an CW signal on 20 m](docs/screenshot2.png)
Rigface receiving an CW signal on 20 m	



Thus far two radios are supported:

- **Radioberry, Hermes-Lite and other HPSDR Protocol 1 radios**, over UDP
  (port 1024). For a Radioberry that is the standard `radioberry` daemon, so
  this runs either on the Pi itself or on another machine on the same network.
  
- **QRP Labs QMX / QMX+**, over its USB cable (CAT serial port plus its sound
  card in IQ mode). See [QMX](#qrp-labs-qmx) below.

And, new and so far tried only against Hamlib's dummy rig: **any rig that
[Hamlib](https://hamlib.github.io/) drives**, as a remote front panel for it
(control, meters and the rig's audio; no I/Q). See
[A rig behind Hamlib](#a-rig-behind-hamlib-rigctld).


## Operating

| Action | How |
| --- | --- |
| Tune | scroll wheel or arrow keys (Up/Down = 10 steps); drag the scope |
| Tune one digit | scroll over that digit, or click its top/bottom half |
| Jump to a signal | click it on the scope or waterfall |
| Set the other VFO / split TX frequency | right-click on the scope or waterfall |
| Enter a frequency | type it and press Enter (`7.1` or `14074` = MHz / kHz) |
| Band | band keys; each band remembers its last frequency, mode and RF gain |
| Tune to a spotted station | click its flag along the top of the scope |
| Filter / AGC / NB / NR / ANF / APF / squelch / step / span | FUNC keys cycle through the choices |
| Listen to the other VFO as well | SUB RX: this VFO in the left ear, the other in the right |
| RIT / XIT | RIT and XIT keys switch them; scroll over either for the offset (10 Hz a click), the OFFSET key (CLEAR) puts it back to 0 |
| Speech compressor, transmit bandwidth (HPSDR) | COMP: off, 1–3; TX BW: NAR, MID, WIDE |
| Voice message | MSG REC records it from the microphone, MSG SEND transmits it, REPEAT sends it again after a pause |
| Filter width | drag an edge of the shaded passband on the scope |
| IF shift | drag the bright strip along the top of the passband; double-click it to restore the preset |
| Peak hold / trace averaging / noise floor | PEAK, AVG and FLOOR keys |
| Zoom the scope and waterfall | ZOOM: x1, x2, x4, x8 about the dial; scroll over it to go in and out |
| Waterfall sensitivity | WF SENS: LOW, MID, HIGH, MAX; scroll over it |
| Record the received audio | REC starts a WAV file and shows how long it has run; REC again finishes it |
| Zero-beat a CW signal | SPOT, or click the signal on the scope or waterfall (CW mode) |
| CW pitch and sidetone frequency | PITCH knob, under TONE while the mode is CW: 300–1000 Hz in 10 Hz steps |
| Split | SPLIT: receive on this VFO, transmit on the other (A/B swaps them) |
| Transmit | TRANSMIT toggles; Esc always returns to receive (and stops a voice message and its repeats) |
| CW memory (QMX, CW mode) | F1–F8 or the CW MEM keys (shown in CW mode only); Esc or STOP ends it; WPM sets the speed (scroll for 1 WPM) |
| Carrier | TUNE, or TRANSMIT in CW mode |

The other VFO is drawn on the scope as a dashed passband; with SPLIT on it
turns red and is labelled TX, and while transmitting the big readout shows
the transmit frequency. In split the transmitter uses the receive VFO's mode.

Each of a mode's three filters (FIL1–3) keeps its own dragged width and
shift, marked `*` on the FILTER key. **PEAK** draws a thin amber trace that
holds each signal's peak and falls back at 10 dB/s, so a signal fading with
QSB stays visible; **AVG** sets how much the live trace is smoothed.
**FLOOR** AUTO keeps the scale on the band's noise: the floor follows the
median of the trace and the waterfall's darkest colour sits 3 dB under it,
so it looks the same on a noisy 80 m night as on a quiet 10 m afternoon.
HOLD freezes it where it is; going back to AUTO snaps it onto the noise at
once.

**ZOOM** shows a half, a quarter or an eighth of the span, centred on the
dial (on a QMX, whose dial is 12 kHz from the middle of its I/Q, as near
that as the I/Q reaches), at the finer resolution the narrower view allows:
x8 of a QMX's 48 kHz is 6 kHz across, 12 Hz a step. Clicking, dragging and
the spot flags work the same zoomed in. **WF SENS** sets how many dB the
waterfall's colours span above the floor (80, 60, 40 or 25): at HIGH and
MAX a signal a few dB out of the noise is already bright, and strong ones
all run to white. It takes effect from the next row down.

**REC** writes what the speaker plays to a 48 kHz mono WAV file, at a fixed
level whatever the AF knob says, with silence while transmitting. Files go
to `Rigface` in your Music folder (`rec_dir` in the config file names
another), named for the UTC time, frequency and mode when it started:
`rigface-20261205-221914Z-14074.000kHz-USB.wav`. The status line says where
each one went.

Under the scope's frequency scale, coloured bars mark the band plan: amber
CW, green digital, violet phone (a simplified ARRL / IARU Region 2 plan, so
check your own licence). Band edges are red lines, outside the bands the
scope is tinted red, and the cursor readout names the segment or says
OUT OF BAND.

**CW:** the dial reads the carrier, and a signal on it is heard at the
**PITCH** (600 Hz by default, 300 to 1000 Hz on the PITCH knob under TONE;
the panel's sidetone is the same tone, so matching the two by ear lands on
the same frequency). The dashed amber line on the
scope is that zero-beat point, labelled with the pitch. **SPOT** looks in and
around the passband for the strongest signal and moves the dial onto it,
to a few Hz (the spectrum's bins are interpolated, and held for a moment so
a keyed signal is still found between its elements); the key shows how far
it moved. Clicking a signal on the scope or waterfall in CW does the same
for whatever is within a few pixels of the click. **APF** is an audio peak
filter on the pitch: a +12 dB peak 40, 30 or 24 Hz wide (Q 15, 20, 25) that
lifts a weak signal out of the noise without the ringing of a brick-wall
filter that narrow.

**SIDETONE** plays what you send in CW from the same speaker or headphones
as the receiver, at the PITCH, so the radio needs no earphone or speaker of
its own. It sounds for what the panel keys: the TRANSMIT key in CW (not
TUNE), a paddle or straight key on a serial adapter (see "CW key" below) and
the CW memories. The **TONE** knob, under AF while the mode is CW, sets its
level, from OFF to 100, and the **PITCH** knob below it its frequency (and
with it the pitch of what is received); the level is its own, whatever the AF knob says,
and it is not recorded by REC. It reaches the sound system's output some 20 ms after
the key (10 ms more for a key plugged into the QMX), the same for every element, and the sound device adds its own
delay (little for a built-in or USB one, a lot for Bluetooth); if that is
too late for the speed you send at, switch it off and
listen to the radio's. A memory's Morse is made here from the text and speed
the QMX's keyer was given, alongside the radio, not from the radio's own
keying. A key or paddle plugged into the QMX itself sounds here
too: in CW the panel asks the radio every 2 ms whether it is keyed, and the
sidetone follows its keying element by element, each as long as the radio
sent it and a few milliseconds behind its RF, plus the delay above. That
costs 10 ms: the radio only says an element is over 10 ms after it is, so its
start is told as late. **Radio's key: early sidetone** in the QMX settings
(`qmx_key_prompt`) starts the tone at once instead, and every dit and dah
then sounds 10 ms longer than it was sent, every space 10 ms shorter. Config key: `sidetone` (0 to
100, 0 = off).

**DIGI** is upper sideband for FT8, JS8Call and the like: the widest data
filter (50–3000 Hz) and the transmit audio sent at the level the program
gives it, without the microphone gain (keep it below the ALC; on a QMX this
is also the radio's own DIGI mode, `MD6;`).

**NB** is an impulse noise blanker on the raw I/Q ahead of the channel
filter (ignition, electric fences, lightning crashes): levels 1–3 blank more
and more readily. **NR** is spectral-subtraction noise reduction on the
receive audio (not FM), levels 1–3 stronger; it adds about 10 ms of delay,
and a carrier held for more than a second or so fades into the noise floor.
**ANF** is an automatic notch (a 32-tap adaptive LMS predictor on the audio)
that takes heterodynes and tune-up whistles out within about 50 ms, several
at once; it is for SSB, AM and DIGI (not CW, where the wanted signal is
itself a steady tone, nor FM). Config keys: `anf`, `apf` (0–3), `cw_pitch`,
`floor_auto`.

**SQL** cuts the audio until there is something to hear: levels 1–3 open
for a signal 5, 10 or 16 dB over the band's noise in the passband. The noise
is measured across the whole scope (as FLOOR AUTO does), so the squelch needs
no setting up for the band, the filter or the RF gain. It opens before the
first sound of a signal and stays open 0.6 s after the last, across the gaps
between words and Morse elements; the **SQL** badge is dim while it is shut.
A recording and the audio for other programs are cut with it. It is not
applied in DIGI (a decoder wants the noise too), nor to a rig behind Hamlib.
Config key: `squelch` (0–3).

**SUB RX** is a second receiver on the other VFO, made from the same I/Q as
the first: this VFO in the left ear, the other one in the right, each in its
own mode and filter (in split, both in this VFO's mode, and the right ear is
your own transmit frequency: the pile-up you are calling into). It is heard
while the other VFO is inside the scope's span, whatever the zoom: within
some 90 kHz at 192 kHz; on a QMX, whose dial is 12 kHz from the middle of
its 48 kHz, about 8 kHz one way and 30 the other. Outside that the **SUB** badge
goes dim and this receiver plays in both ears. NB, NR, AGC and squelch are
as set for the first receiver; the S-meter, REC and the audio for other
programs stay with the first. Each ear is a stream of its own to the sound
system, so a single speaker plays both. Config key: `sub_rx`.

**RIT** moves the receiver off the dial and leaves the transmitter on it;
**XIT** moves the transmitter and leaves the receiver. They share one
offset, up to ±9.99 kHz: scroll over either key to set it; the **OFFSET** key shows it
and puts it back to 0. With RIT on, the passband on the scope is drawn where the
receiver is, and SPOT and a click in CW put the signal there. RIT is done in
the receiver here, so the radio is not retuned and the scope does not move;
it works on a QMX too (as well as the RIT set on the radio itself, which is
followed as before). XIT needs a radio whose transmit frequency is set
apart from its receive one: HPSDR radios. Not for a rig behind Hamlib.
Config keys: `rit` (Hz), `rit_on`, `xit_on`.

**COMP** (HPSDR, LSB and USB) is a speech compressor of the kind called an
RF clipper: the voice is turned up 6, 10 or 15 dB past the ALC's limit, the
envelope of the sideband signal is clipped there, and the transmit filter is
run once more over the result, which takes off what the clipping put outside
the band (under −50 dB of the signal, see `tests/test_dsp.cpp`). The peaks
stay where the ALC had them, so DRV reads the same; the average power, which
is what gets through noise, goes up by most of those dB. Level 1 is hard to
hear as processing; 3 is for a pile-up. **TX BW** sets the transmitted audio
band in SSB: NAR 400–2400 Hz, MID 300–2700 (as before), WIDE 100–3000. Both
show on the TX monitor. Config keys: `comp` (0–3), `tx_bw` (0–2).

**Voice message.** **MSG REC** records from the microphone, without
transmitting, until it is pressed again (60 s at most); the key shows how
long the message is. **MSG SEND** transmits it in LSB, USB, AM or FM in
place of the microphone, through the same gain, ALC and compressor, and goes
back to receive; pressed while sending, it stops. With **REPEAT** set (3 to
30 s) the message goes out again after that long listening, the key reading
WAITING between: a CQ machine. TRANSMIT, Esc or MSG SEND ends it. The
message goes wherever the microphone would (on a QMX, into its sound card as
computer audio), so it is not sent in CW or DIGI. It is kept as `voice.wav`
beside the settings file, and a 16-bit WAV
file put there by hand (mono or stereo, any usual rate) is taken at the next
start. Config key: `voice_repeat` (seconds, 0 = once).

The window's title and `rigface --version` give the version: the release's
tag, or for a build between releases the tag, the commits since it and the
commit's hash (`0.2.6+3.gabc1234`).

The simulated radios are not in the **RADIO** menu until **Demo features**, at
the bottom of that menu, is ticked (config key `demo_features`).
`rigface --demo` runs the simulated band either way.

Transmit drops automatically after three minutes or if the radio stops
responding. Settings are saved to `~/.config/rigface/config.json` on
exit; that file also holds a few things with no on-screen control:
`hpsdr_iq_swap` (set true if the sidebands come out reversed, which no
Protocol 1 radio should need; before 0.2.5 this was `iq_swap`, and every such
radio needed it), `mic_gain`, and
the rig control port (below).

### Transmit meter and monitor (HPSDR)

While transmitting on a Radioberry or other HPSDR radio the meter shows two
bars. **DRV** is the RF drive out of the radio: the peak of the I/Q envelope
sent to the DAC times the PWR setting, as a share of full drive into a
full-scale DAC, with a white tick holding the recent peak. It turns amber
from 80 % and red from 95 %, which is where an external linear (or a QRP amp
on a Radioberry) is most likely to flat-top: if the amp's output stops rising
while DRV still does, back PWR off. **ALC** is how far the transmit ALC cut
the microphone gain to keep the peaks under 0.9 of full scale, 0–20 dB; a
few dB on voice peaks is normal, red from 6 dB means the voice is being
compressed hard (MIC HOT): lower `mic_gain`. Radios that report their
forward and reflected power sensors (a Hermes or Hermes-Lite) show them
under the bars as a share of the sensor's range; a Radioberry has none.

Under the meter, **TX MONITOR** is the spectrum of what is being sent,
±6 kHz around the carrier with a held peak trace: splatter from overdriven
audio shows as skirts outside the voice band. That band is the one **TX BW**
sets, and with **COMP** on the trace fills out inside it while the skirts
stay down (see [Operating](#operating)); ALC then reads what the first
stage cut, before the clipper.

### Spots: POTA and DX clusters

**RADIO → Spots…** turns on the POTA feed (activators, polled every minute
from api.pota.app) and/or a telnet DX cluster (`host:port`, logged in with
your callsign). Spots in the scope's span are drawn as flags along its top
edge, green for parks and amber for cluster spots; hover over one for the
park or comment and its age, click it to tune there in the spot's mode
(SSB is LSB below 10 MHz, except 60 m). Cluster spots are forgotten after
15 minutes (`spots_age`); POTA spots stay as long as the feed lists them.
Both are off until turned on, and a failing feed says why on the status
line. Config keys: `spots_pota`, `spots_cluster`, `spots_call`, `spots_age`.

### Per-band RF gain and transverters

The RF knob (the HPSDR's preamp / attenuator gain, −12 to +48 dB; shown as
`ATT` below 0 dB) is remembered per band: set 40 m to −6 dB for the evening
and 10 m to +35 dB, and each comes back with its band, however you got
there (band key, typed frequency, a spot, rigctld). Stored as `band_rf`.

**RADIO → Transverters…** sets up to four transverters: a key name, the
band they cover and their LO (low-side, so RF = IF + LO). A 2 m transverter
with a 116 MHz LO covering 144–148 MHz gets a **2m** band key; on it the
radio tunes 28–32 MHz while the readout, scope, band plan, spots and rigctld
all show the real frequency (144.200.000), and an **XVTR** badge shows the IF.
Tuning stops at the transverter's band edges. Turn TX off for a receive-only
converter and the panel will not transmit there. Stored as `xvtr`.

**RADIO → Audio devices…** chooses the speaker and microphone from the
devices PipeWire, PulseAudio or ALSA (macOS: Core Audio) report (stored as GStreamer element
descriptions in `audio_sink` / `audio_source`; one written there by hand
shows up as "Custom" and is kept).

## WSJT-X, JS8Call, fldigi and loggers

The panel answers the Hamlib `rigctld` protocol on TCP port 4532 of this
computer, so other programs can read and set frequency and mode and key the
transmitter with no rig driver of their own. Rigface stays in charge of the
radio; the other program talks to Rigface, and whatever either one changes
shows on both. To any program that asks for a radio, the answer is the same:

| Setting | Value |
|---|---|
| Radio / rig model | **Hamlib NET rigctl** (model 2) |
| Network server | `127.0.0.1:4532` |
| PTT method | **CAT** |
| Serial port, baud rate | none: leave them alone |

Start Rigface first, and do not run Hamlib's own `rigctld` beside it: both
want port 4532 (the status line says so if the port was taken). Several
programs can be connected at once, a digital mode program and a logger, say.

A program that would rather talk to **flrig** can do that instead: Rigface
answers flrig's XML-RPC protocol too, on flrig's port, 12345. That is
fldigi's own way of controlling a radio, and "FLRig" is in the radio list of
WSJT-X, JS8Call and whatever else is built on Hamlib. See
[In place of flrig](#in-place-of-flrig).
Both ways reach the same controls, and both can be in use at once.

### What it is for

**FT8 and other digital modes (WSJT-X, JS8Call).** In *Settings → Radio*
choose the values above, Mode **Data/Pkt**, Split Operation **Rig** or
**None**, then *Test CAT* (green) and *Test PTT* (the panel goes to TX).
Choosing a band in WSJT-X now tunes Rigface and puts it in DIGI; clicking a
spot or turning the dial in Rigface shows up in WSJT-X. The audio is a
separate matter from rig control: see below.

**fldigi.** *Configure → Rig Control → flrig*: tick *Enable flrig xcvr control
with fldigi as client*, address `127.0.0.1`, port `12345`, and leave flrig
itself closed. fldigi then shows the frequency, mode and filter, with the
mode's three filters in its bandwidth list, and the S-meter. (Or, as before,
*Hamlib*: rig **Hamlib NET rigctl**, device `127.0.0.1:4532`, *Use Hamlib*
ticked, PTT via Hamlib command.)

**Logging.** A logger that speaks rigctld fills in frequency and mode for
each contact: CQRLog (*Preferences → TRX control*, host `127.0.0.1`, port
4532, and no rigctld of its own started), GridTracker, and any other with a
"Hamlib NET rigctl" or "rigctld" radio type. A logger that can tune the
radio (click a cluster spot in it) tunes Rigface.

**Scripts and the command line.** Hamlib's `rigctl` is a ready-made client
(`sudo apt install libhamlib-utils`), and since the protocol is lines of
text, so is `nc`:

    rigctl -m 2 -r 127.0.0.1:4532 f                       # 14074000
    rigctl -m 2 -r 127.0.0.1:4532 F 7074000 M PKTUSB 0    # 40 m FT8, DIGI
    rigctl -m 2 -r 127.0.0.1:4532 M CW 250                # CW, the filter nearest 250 Hz
    rigctl -m 2 -r 127.0.0.1:4532 l STRENGTH              # -37: dB relative to S9
    rigctl -m 2 -r 127.0.0.1:4532 L AF 0.4 U NR 1         # volume 40, noise reduction on
    rigctl -m 2 -r 127.0.0.1:4532 G BAND_UP f             # the next band up, and where that is
    rigctl -m 2 -r 127.0.0.1:4532 J 150 L SQL 0.33        # RIT +150 Hz, squelch level 1
    rigctl -m 2 -r 127.0.0.1:4532 b "CQ TEST DE W1AW"     # QMX, CW mode: sent by its keyer
    echo f | nc -q1 127.0.0.1 4532

    # the band's noise, once a minute, for a propagation log
    while sleep 60; do
        echo "$(date -u +%H:%M) $(rigctl -m 2 -r 127.0.0.1:4532 f l STRENGTH | tr '\n' ' ')"
    done

`T 1` transmits and nothing but `T 0` (or Esc in the panel) stops it, so a
script that keys the transmitter should make sure it always sends `T 0`.

**From another computer.** Rig control (both ports) only listens on this
computer unless `rigctld_address` is set to `*`. There is no password, so anyone who can
reach the port can key the transmitter: do that only on a network you
trust. Over anything else, leave it at `127.0.0.1` and carry the port over
SSH from the other computer, which then uses `127.0.0.1:4532` as if Rigface
were local:

    ssh -N -L 4532:127.0.0.1:4532 you@shack-computer

This carries rig control only, not the audio. (`-L 12345:127.0.0.1:12345`
does the same for a program using the flrig port.)

A web page cannot use either port by way of your browser: a connection that
turns out to be a browser's (an HTTP request on the rigctld port; a request
with an `Origin` header on the flrig port) is closed without being acted on.

### The audio

On Linux with PipeWire, turn on **Devices for other programs**
in **RADIO → Audio devices…** (`digi_audio` in the config file). While the
panel runs there are then two more sound devices: choose **Rigface receive**
(`rigface_receive`) as that program's input and **Rigface transmit**
(`rigface_transmit`) as its output. The received audio goes there at a fixed
level whatever the AF volume, and to the speaker as before; in DIGI the
transmitter sends what the program plays in place of the microphone (so set
WSJT-X's mode to **Data/Pkt**), while the voice modes still use the
microphone. The devices are made with `pw-loopback`, which comes with
PipeWire, and are gone when the panel closes; start the panel before the
other program. Elsewhere (macOS), send that program's audio to the device
chosen as the microphone above, and take its receive audio from the speaker
device, by way of a loopback driver.

### Commands

| | Read | Set |
|---|---|---|
| Frequency, Hz | `f` | `F 14074000` |
| Mode and filter width | `m` | `M USB 2400` (width 0: the mode's usual filter; -1: as it is) |
| Transmit | `t` | `T 1`, `T 0` |
| VFO | `v` | `V VFOB` |
| Split | `s` | `S 1 VFOB`, `S 0 VFOA` |
| Transmit (other VFO's) frequency | `i` | `I 14076000` |
| Transmit mode | `x` | `X USB 2400` |
| Transmit frequency and mode together | `k` | `K 14076000 USB 2400` |
| Signal strength, dB relative to S9 | `l STRENGTH` | |
| A level (below) | `l AF` | `L AF 0.4` |
| A function (below) | `u NR` | `U NR 1`, `U NR 0` |
| The other VFO, a step, a band | | `G CPY`, `G XCHG`, `G UP`, `G BAND_UP` … |
| Tuning step, Hz | `n` | `N 1000` |
| RIT, Hz (0: off) | `j` | `J 120`, `J 0` |
| XIT, Hz (HPSDR) | `z` | `Z -500`, `Z 0` |
| CW text (QMX, in CW mode) | | `b CQ DE W1AW`, `\stop_morse` |
| Close the connection | | `q` |

| Level | Is | Values |
|---|---|---|
| `AF` | the AF knob | 0 to 1 |
| `RF` | the RF knob (HPSDR): −12 to +48 dB | 0 to 1 |
| `RFPOWER` | the PWR knob (HPSDR) | 0 to 1 |
| `NR`, `NB` | noise reduction and noise blanker, off and levels 1–3 | 0, 0.33, 0.67, 1 |
| `SQL` | squelch, off and levels 1–3 | 0, 0.33, 0.67, 1 |
| `COMP` | speech compressor (HPSDR), off and levels 1–3 | 0, 0.33, 0.67, 1 |
| `AGC` | AGC | 0 off, 2 fast, 5 medium, 3 slow |
| `CWPITCH` | CW pitch, Hz | 300 to 1000 |
| `KEYSPD` | keyer speed, WPM | 5 to 60 |
| `STRENGTH` | S-meter, dB relative to S9 | read only |
| `SWR`, `RFPOWER_METER`, `RFPOWER_METER_WATTS` | while transmitting, on a radio that measures them (QMX) | read only |

The functions are `NB`, `NR`, `ANF`, `APF` and `COMP` (on is level 1 unless it
was on already), and `RIT` and `XIT`, which switch each on and off at the
offset there is; `J` and `Z` set that offset (one for both, as on the panel)
and switch on, or off with 0. `j` reads the panel's RIT, or the one a QMX
has on at the radio. `G` takes `CPY` (the other VFO becomes this one), `XCHG` or `TOGGLE`
(the A/B key), `UP` and `DOWN` (one tuning step) and `BAND_UP` and `BAND_DOWN`
(the next band key the radio has, at the frequency and mode last used there).
`l ?`, `u ?` and `G ?` list what the radio in use has.

Also the long forms (`\set_freq 14074000`, `\get_mode` …), several commands
on one line (`f m t`), extended replies (`+f` answers `Frequency: 14074000`
and `RPRT 0`), and what Hamlib's NET rigctl asks on connecting
(`\dump_state`, `\chk_vfo`, `\get_powerstat`, `\get_lock_mode`). A set
command answers `RPRT 0`; `RPRT -1` is a value that was not understood,
`RPRT -11` something this radio does not have (the RF knob or XIT on a QMX), `RPRT -9` something it would not do just now (CW text
outside CW mode), and `RPRT -4` a command that is not served: memories,
antennas, repeater shifts and tones, raw CAT commands (`w`) and the rest of
Hamlib's list.

- Modes are `USB`, `LSB`, `CW`, `AM`, `FM` and `PKTUSB`, which is DIGI;
  `PKTLSB` maps to LSB. A width picks whichever of the mode's three filters
  is nearest.
- Split works (WSJT-X "Split Operation: Rig"): `S 1 VFOB` turns SPLIT on,
  `I` sets the other VFO; the transmit VFO is always the one not receiving.
- The transmitter uses the receive VFO's mode, in split too: `X` sets the
  same mode `M` does, and `x` reads it.
- `T 1` in a voice or data mode transmits the microphone (in DIGI, the
  **Rigface transmit** device), in CW a carrier, just as the TRANSMIT key
  does; `t` also reads 1 while the radio is keyed at its own PTT.
- With a transverter, frequencies are the ones on the readout (144 MHz),
  not the radio's IF.

### In place of flrig

To a program that asks for flrig, Rigface is flrig: in fldigi, as above; in
WSJT-X and JS8Call, *Settings → Radio*, Rig **FLRig FLRig**, PTT method
**CAT**, Mode **Data/Pkt**; in any other program, its flrig radio type, at
`127.0.0.1` port `12345`. Do not run flrig itself beside it: both want port
12345, and whichever starts second goes without (**RADIO → Audio devices…**
says whether Rigface has the port). To keep flrig for another radio, give
Rigface another port or none: `flrig_port` in the config file, `0` for off.

What it answers, by flrig's names (`system.listMethods` gives the whole
list):

- frequency and VFOs: `rig.get_vfo`, `rig.get_vfoA`, `rig.get_vfoB`,
  `rig.set_vfo` and its `set_verify_` and `A` / `B` forms, `rig.mod_vfoA`,
  `rig.get_AB`, `rig.set_AB`, `rig.swap`, `rig.vfoA2B`, `rig.get_split`,
  `rig.set_split`;
- mode and filter: `rig.get_modes` (`LSB USB CW DIGI AM FM`, as the radio has
  them), `rig.get_mode`, `rig.set_mode`, `rig.get_sideband`, `rig.get_bws`
  (the mode's three filters, by width), `rig.get_bw`, `rig.set_bw` (one of
  those three), `rig.set_bandwidth` (the nearest to so many Hz);
- transmit: `rig.get_ptt`, `rig.set_ptt`;
- meters: `rig.get_smeter` (0–100, 50 at S9), `rig.get_DBM`,
  `rig.get_Sunits`, `rig.get_pwrmeter` (watts), `rig.get_swrmeter`;
- knobs, 0–100: `rig.get_volume`, `rig.set_volume`, `rig.mod_vol`, and the
  same for `rfgain` and `power` on a radio that has them;
- CW (QMX, CW mode): `rig.cwio_text` sends text with the radio's keyer,
  `rig.cwio_set_wpm` sets its speed, `rig.cwio_send` with 0 stops it;
- `rig.get_info`, `rig.get_update`, `rig.get_xcvr`, `main.get_version`.

Not answered ("unknown method name", as from an older flrig): `rig.tune`
(the panel's TUNE is a carrier until it is released, not a tuner's cycle),
`rig.shutdown`, `rig.cat_string`, the microphone gain, passband tuning and
FSK. `rig.swap` exchanges the two VFOs and leaves the one in use in use, as
flrig does; `rig.set_AB` is the panel's A/B key.

In CW, `rig.set_ptt` keys a carrier, as TRANSMIT does: a program sending CW
text through `rig.cwio_text` (fldigi's *flrig CW keying*) must leave PTT
alone, and the radio keys itself.

### Settings

Config keys: `rigctld_port` and `flrig_port` (0 turns either off) and
`rigctld_address`, for both (`127.0.0.1`; `*` for every interface).
`--rigctld-port PORT` and `--flrig-port PORT` override the ports for one run,
which is also how to run beside a real `rigctld` or flrig.

## QRP Labs QMX

Plug the QMX in with its USB cable; nothing needs setting on the radio. The
panel switches it to IQ mode for the session (CAT `Q91;`, undone on exit and
never saved by the radio), reads the raw I/Q from the QMX sound card and
demodulates it here. What is different from an HPSDR radio:

- The scope is 48 kHz wide and the tuned frequency sits right of centre: the
  QMX has a 12 kHz IF, so its I/Q is centred 12 kHz (CW: 12.7 kHz) below the
  dial. The exact figure is read from the radio (`PL;`, firmware 1_03_000 on).
- The radio's own noise in the middle of the I/Q (within 500 Hz of its LO) is
  filtered out, and the scope shows the noise beside it there instead.
- The I/Q balance is corrected from the signals themselves: uncorrected, each
  signal has a copy 36 to 43 dB down at the same distance on the other side of
  the centre (corrected, 50 dB or more). The radio's own spurs are steady
  carriers with copies only 20 to 26 dB down; those are not signals, are left
  out of the correction and keep their copies. `"qmx_iq_balance": false` in
  the settings file turns the correction off.
- Tuning or changing mode with the radio's own knobs is followed here. The
  panel's two VFOs are the radio's: A/B switches the radio between its VFO A
  and VFO B (`FT1;` / `FT0;`), each keeping its own frequency, and the VFO
  not in use is kept on the panel's other VFO while both are on one band (a
  frequency on another band takes both of the radio's VFOs there, so then
  the radio's other VFO is left alone). Switching the radio itself to VFO B
  (its VFO mode button) puts the panel on VFO B, with both VFOs on the
  radio's frequencies; the mode stays as it is. With **Start on the
  radio's frequency**, the panel begins on the VFO the radio is on, with both its
  frequencies.
  See [where a QMX differs](#two-vfos-and-split-where-a-qmx-or-qmx-differs).
- Transmit is done by the radio. TRANSMIT in LSB/USB/AM/DIGI sends `TX;` and plays
  this computer's microphone into the QMX sound card (the SSB source is set to
  USB with `SS0;`). TUNE, and TRANSMIT in CW, key a carrier (`KD1;`); TUNE
  from a voice mode borrows CW mode while it is held.
- To talk into the radio's own microphone instead — for one whose PTT also
  keys an amplifier or an antenna switch, say — turn off **Transmit computer
  audio** in the QMX settings (`qmx_usb_tx_audio` false in the config file).
  The panel then stops sending `SS0;` but does not switch the radio back: if
  it has been run with the setting on, set the SSB input back to Mic in the
  radio's own menu. Then key with the radio's PTT; the panel follows it.
- DIGI puts the radio in its DIGI mode (`MD6;`).
- Split puts the transmit frequency in VFO B (`FB`) and sets the radio's
  split VFO mode (`FT2;`: receive A, transmit B), so keying at the radio
  itself honours it too. The radio's split is always that way round: with
  the panel on VFO B (or after A/B in split) the radio's VFO A holds the
  receive frequency and its VFO B the transmit one, and split off puts each
  back in its own VFO. A radio that does
  not take `FT` gets VFO A moved to the transmit frequency for each over
  instead (then only transmit from the panel is split).
  Split off is `FT0;` with RIT switched over and back (`RT1;RT0;`): the
  radio (firmware 1_04_010) otherwise leaves VFO B's frequency on its display
  as if still in split. If the radio does not follow, it is told again.
- `RIGFACE_CAT_LOG=file` in the environment writes what is sent to the radio
  and what it answers to that file (queries only when the answer changes):
  useful with a report of the radio and the panel disagreeing.
- The radio's state is read ten times a second with one `IF;` (transmitting,
  RIT, VFO A and mode; older firmware: `TQ;`, `FA;` and `MD;`). Transmit keyed
  at the radio itself — its PTT, a key or paddle — shows TX (RADIO), mutes the
  receive audio and shows the power and SWR until the radio is released.
- RIT set on the radio shows as a RIT badge, and the receiver and scope
  follow it (the LO is read again with `PL;`). The panel's own RIT key is
  separate: it shifts the receiver here and sends the radio nothing, so the
  two add up if both are on.
- SQL, SUB RX and the voice message work as on an HPSDR radio (the second
  receiver within the 48 kHz of I/Q). XIT, COMP and TX BW are not shown: the
  QMX makes its own transmit signal.
- If the radio's SWR protection trips, a red banner says so until its RESET
  is pressed (`SR;` / `SR0;`, firmware 1_04_004 on).
- The meter shows the measured power and SWR while transmitting. The QMX
  sets its own RF gain and output power, and has no FM, so the RF and PWR
  sliders and the FM key are hidden; SPAN is greyed out.
- Needs firmware with the CAT commands above (written against the 1_04_004
  CAT manual). On Linux the user must be allowed to open the serial port
  (`sudo usermod -aG dialout $USER`, then log in again).

These are set in **RADIO → QMX settings…**: the serial port (automatic by
default), whether to transmit this computer's microphone, microphone gain,
I/Q swap, S-meter calibration, the audio routing (a choice of the sound
devices the system reports) and a CW key. Changes are saved at once;
changing the port or audio routing reconnects the radio.

**CW memories:** in CW mode, F1–F8 (or the CW MEM keys, which appear in
CW mode) send a stored
message with the QMX's own keyer: the text goes to its 80-character buffer
with `KY`, a word at a time just before it runs out (`KY;` is polled), so
the timing is the radio's and long messages never overflow it. Esc or STOP
ends the message after the word being sent (nothing stops the radio sending
what it already has), and the radio shows as TX (RADIO) while it sends. Edit the eight
messages and your callsign (`{CALL}` in a message) in **RADIO → CW memories…**;
they are saved as `cw_mem` and `cw_call`. **Use the radio's messages** in
that window puts the messages stored in the QMX itself (its Messages menu)
on the keys instead: they are read from the radio when it connects, the ones
with text in them in the radio's order, the first eight, each key labelled
with the start of its message. They are sent the same way, as text through
`KY`, so at the WPM key's speed. Edit them on the radio or in **RADIO → QMX
menu…** (`cw_mem_radio`). The WPM key sets one speed for the
QMX's keyer (`KS`, sent at connect and on every change), the memories and
the CW key below (`keyer_wpm`). The radio's "TS480 compatibility" setting
for `KY` must be off (the default).

**QMX menu:** **RADIO → QMX menu…** reads the radio's whole configuration
menu over CAT (`MM` discovery and `ML` lists) and shows each setting with a
control that fits it: a drop-down for lists, a number box for bytes, a text
field for numbers and text. **Write to radio** sends only what was changed
(`MM…=value;`), reads each one back to report what the radio refused, then
puts them into effect with `MU;`. These settings are stored in the radio's
EEPROM, hence the explicit button rather than live sliders. Tables such as
Band config. and actions such as a factory reset are left to the radio.

**S-meter calibration:** feed the QMX a −73 dBm (S9) signal — a signal
generator, or the QRP Labs XG3 on its S9 setting — tune it into the
passband, give it a second to settle and press **Calibrate S9 (−73 dBm)**.
The median passband level over the last second is taken as S9 and stored
in `qmx_smeter_cal` at once. It refuses while transmitting, overloaded
(OVF) or within a second of retuning.

**CW key:** a paddle or straight key on a separate USB serial adapter (an
FTDI or CH340 cable with its modem lines brought out): dit, or a straight
key or bug, to CTS; dah to DSR; the common to RTS (RTS and DTR are held
asserted as the supply). Choose the adapter as the **CW key port**, then
the keyer (straight, iambic A or B), its speed and whether to swap the
paddles. The timing is made here and goes to the radio as `KD1;` / `KD0;`,
written as soon as the contacts change rather than queued behind CAT
polling, and `RX;` follows half a second after the last element. It keys
only in CW mode and not while the panel itself is transmitting; a key held
down for 15 s is treated as stuck and released until it opens. The
panel's SIDETONE follows the key (the QMX makes its own as well, in its
earphone). The QMX's CAT port is never offered or accepted
as the key port, since asserting DTR on it can key the radio. Config keys:
`keyer_port` (empty = none), `keyer_mode` (`straight`, `iambic_a`,
`iambic_b`), `keyer_wpm`, `keyer_swap`.

**Start on the radio's frequency**, in the same settings, decides where a
session begins. Off (the default), the radio is moved to the band, frequency
and mode this panel was last used on. On, the panel takes the radio's
instead and sends it nothing until you tune — the one to choose if an
antenna tuner or amplifier is set up for the band the radio is on. The same
goes when the radio comes back after being unplugged or switched off with
the panel left running. Config key: `qmx_start_at_radio`.

The same things as config keys: `qmx_port` (empty = find the radio on USB),
`qmx_iq_swap` (true if the scope is mirrored), `qmx_smeter_cal`
(dBm at ADC full scale; the default is a guess), `qmx_audio_in` /
`qmx_audio_out` (GStreamer elements replacing direct access to the QMX
card, e.g. a `pipewiresrc target-object=...` if the desktop sound server
holds it).

If the desktop picks the QMX as its default sound device, receive audio would
be played into the radio; choose your speakers and microphone in
**RADIO → Audio devices…** (or the system sound settings).

This backend has been tried on a real QMX (20–10 m, firmware 1_04_009): CAT,
I/Q, split, CW memories, voice and the menu. The simulator
(`rigface-sim --qmx`) follows what that radio did where it differs from
the CAT manual: `FT1;` is VFO B, not split; `KY;` is refused outside CW;
`RX;` does not stop `KY` text; the menu has a type 8 (decimal) the manual
leaves out; an empty menu text is refused.

### Two VFOs and split: where a QMX or QMX+ differs

From the panel, A/B, A=B and SPLIT work as on a Yaesu, Icom or Kenwood: two
VFOs, each with its own frequency and mode; A/B switches the panel and the
radio; split receives on the VFO you are on and transmits on the other, and
A/B in split swaps the two. Three things come out differently, because of
how the QMX and QMX+ firmware (the same for both) keeps its VFOs:

| | A commercial two-VFO radio | QMX / QMX+ with this panel |
|---|---|---|
| Split while on VFO B | receives on B, transmits on A | The radio's split is always receive on A, transmit on B. Its VFO A is given the receive frequency and its VFO B the transmit one, so the radio's display has the two letters the other way round from the panel until split is off. The frequencies are the right ones. |
| VFO A and VFO B on different bands | each VFO keeps its own band | The radio takes both its VFOs to one band. A/B on the panel still goes between the two bands (the panel keeps the other frequency and sends it), but the radio's own VFO button then goes to the frequency the radio last used on that band, not to the panel's other VFO. On one band the radio's two VFOs are the panel's two. |
| Split across two bands | transmits on the other VFO | The radio cannot hold it: the panel retunes the radio for each over. Only transmit from the panel is split then; keyed at the radio itself (PTT, key, paddle) it goes out where it listens. |

Two more are this panel's doing, on every radio:

- In split the transmitter uses the receive VFO's mode, not the transmit
  VFO's own: there is no split across modes.
- Turning SPLIT on with the other VFO on another band brings it to this
  VFO's frequency first.

The QMX and the QMX+ differ in the bands they cover (and each QMX in the
set of bands it was built for), not in any of the above. A frequency the
radio does not cover is not taken: the radio stays where it is and the panel
comes back to it, and a band key says "The radio does not cover" that band.
A/B and split were tried on a QMX for 20 to 10 m (firmware 1_04_010), on 20
and 15 m; not yet on a QMX+, nor below 20 m.

## A rig behind Hamlib (rigctld)

**New. Tried against Hamlib 4.6.2's dummy rig (`rigctld -m 1`) and nothing
else yet: not on a real radio, and not on the air.**

For a transceiver that is neither of the above, Rigface can be the front panel
of whatever Hamlib controls. It does not link Hamlib: it talks to `rigctld`,
the daemon that comes with it, which you start for your rig:

    rigctl -l                                        # find your rig's model number
    rigctld -m 3073 -r /dev/ttyUSB0 -t 4534          # e.g. an IC-7300, on port 4534
    rigface --radio hamlib:localhost:4534

or type `hamlib:localhost:4534` under **RADIO → Radio address**. The port is
4534 here, not rigctld's usual 4532, because Rigface serves 4532 itself for
WSJT-X and the like (see [above](#wsjt-x-js8call-fldigi-and-loggers)); it
refuses to be its own radio. `hamlib` alone means `localhost:4532`, for when
`rigctld_port` is set to something else or 0. rigctld may run on another
machine (`hamlib:shack-pi.local:4534`); do not start it with `--vfo`.

What you get:

- **Frequency, mode, split and PTT** go to the rig. The panel starts where the
  rig is tuned, and follows its own knob and mode buttons afterwards (asked
  four times a second). DIGI is the rig's PKTUSB where it has one, else USB.
  A mode the panel has no key for (RTTY, say) is left alone until you pick
  another. The mode keys and tuning range shown are the rig's, from what
  rigctld says of it.
- **The S-meter is the rig's own**, and so are the power and SWR readings
  while transmitting, where Hamlib reads them from that rig.
- **Receive audio**, if you name the sound device that carries it (**RADIO →
  Audio devices… → Rig receive audio**: the rig's USB codec, or the sound card
  it is wired to). The panel has no I/Q from such a rig, so it turns the audio
  back into I/Q and runs its own receiver on it (filters, noise reduction,
  notch, AGC), and
  the scope shows the rig's passband (a few kHz wide, not a band). Without a
  device the panel controls the rig silently.
- **Transmit audio** is played into **Rig transmit audio**, with PTT through
  rigctld: the microphone in the voice modes, the other program in DIGI.
  **TUNE** sends a 1 kHz tone there (so it makes a carrier in the sideband
  modes only). Never choose the speaker for it.
- Rig control for other programs still works: WSJT-X talks to Rigface, and
  Rigface to the rig.

Left to the rig for now: transmit power and RF gain (the PWR and RF knobs are
hidden), CW keying (the paddle and CW memories do not key such a rig) and its
own filters (the panel's filter works on what the rig's lets through). SQL,
SUB RX and RIT are greyed out and XIT, COMP and TX BW are not shown: there is
no band of I/Q to measure the noise in or to find the other VFO in. A rig
whose rigctld cannot switch split is retuned to the transmit frequency for
each over instead. If rigctld stops, the panel waits and reconnects.

Config keys: `radio` (`hamlib:host:port`), `hamlib_audio_in` and
`hamlib_audio_out` (GStreamer elements, as `audio_sink`).

# Requirements

    sudo apt install g++ make pkg-config libgtk-4-dev libgstreamer1.0-dev
    make                 # build/rigface and build/rigface-sim
    ./build/rigface --demo
    make test            # rigctld, flrig, Hamlib client, DSP, keyer and QMX CAT tests (no display needed)
    make check           # that, and a smoke test against the simulator (needs a display)
    make sanitize        # make test again under the address and undefined-behaviour sanitizers
    make fuzz            # fuzz the parsers of untrusted input; see tests/fuzz/README.md
    sudo make install    # /usr/local/bin; PREFIX= and DESTDIR= as usual
    make deb             # build/rigface_<version>_<arch>.deb (needs dpkg-dev)
    make appimage        # rigface-<version>-<arch>.AppImage (see packaging/build-appimage.sh)

### Ubuntu releases and install problems

The `.deb` packages are built and tested on Ubuntu 24.04 LTS, 26.04 LTS
(26.04.1 is that release with its updates) and 26.10. On another Ubuntu
release use the AppImage (see [Downloads](#downloads)) or build from source
as above; the packages listed there (`g++`, `make`, `pkg-config`,
`libgtk-4-dev`, `libgstreamer1.0-dev`) are in the Ubuntu 24.04, 26.04 and
26.10 archives.

If `apt install` stops with "sub-process /usr/bin/dpkg returned an error code (1)",
a package on your machine failed to configure (usually a half-finished earlier
upgrade). Run these in order, then repeat the install:

    sudo apt update
    sudo dpkg --configure -a
    sudo apt --fix-broken install

If it still fails, the lines just above the dpkg error name the package that
failed; include them when you open an issue.

## macOS

`Rigface.app` needs macOS 15 or newer, on Apple silicon (arm64); 
The build It is self-contained: it carries its own GTK and GStreamer, 
so nothing else needs installing (noHomebrew, no Xcode). Open the `.dmg`
(see [Downloads](#downloads)) and drag Rigface to Applications.
A QMX needs only its USB cable: macOS has the drivers for its serial port and sound card.

Rigface is a zero-budget open source program, so the app is not signed or
notarized with a paid Apple developer certificate. Because of that, macOS
Gatekeeper refuses to open it the first time, and you have to tell it to run
the app anyway, following Apple's procedure in
[Open a Mac app from an unknown developer](https://support.apple.com/en-us/102445):
try to open Rigface once, then go to System Settings → Privacy & Security,
scroll down to Security and press **Open Anyway** (the button is there for
about an hour after the refused attempt). This is needed only once. From a
terminal, `xattr -dr com.apple.quarantine /Applications/Rigface.app` does the
same.

What differs from Linux:

- Sound goes through Core Audio (`osxaudiosink` / `osxaudiosrc`).
  **RADIO → Audio devices…** lists the Mac's devices and stores the chosen
  one by its unique ID, so it survives replugging.
- macOS asks once for the **microphone** (for transmit audio, and for a QMX's
  receive I/Q, which arrives as a USB sound card) and for the **local
  network** (finding an HPSDR radio). Started from a terminal, it is the
  terminal that is asked. If the scope stays empty or no radio is found, look
  under System Settings → Privacy & Security.
- A QMX is found on USB as `/dev/cu.usbmodem…`, and its sound card through
  Core Audio; no group membership is needed for the serial port. To name the
  port yourself: `--radio qmx:/dev/cu.usbmodem14201`. A CW key adapter shows
  up as `/dev/cu.usbserial…` (FTDI) or `/dev/cu.wchusbserial…` (CH340).
- F1–F8 for the CW memories need `fn` held unless "Use F1, F2, etc. keys as
  standard function keys" is on in System Settings → Keyboard.
- If macOS makes the QMX the default output, receive audio is played into
  the radio: choose the speakers in RADIO → Audio devices… or in Sound
  settings.
- Command-line options go after the program inside the app:
  `/Applications/Rigface.app/Contents/MacOS/rigface --demo`.

The simulator, the unit tests and the smoke test pass on macOS (Apple
silicon, GTK 4.24, GStreamer 1.28), and so do the hardware tests on a real
QMX (firmware 1_04_009, 20–10 m): receive, transmit, CW, split and the
configuration menu. There is no build for Intel Macs at the moment (it is
switched off in CI; `gmake dmg` on one makes it). If a QMX or its sound card is not found, set the serial
port and the I/Q source and transmit sink by hand in
**RADIO → QMX settings…**.

### Building on macOS

With the Xcode command line tools and [Homebrew](https://brew.sh):

    brew install make pkg-config gtk4 gstreamer glib-networking librsvg
    gmake                # build/rigface and build/rigface-sim, using Homebrew's libraries
    ./build/rigface --demo
    gmake test           # and gmake check, as above
    gmake app            # build/Rigface.app, self-contained
    gmake dmg            # that, in build/rigface-<version>-macos-<arch>.dmg

(`gmake` is Homebrew's GNU Make 4; the `make` that comes with Xcode is 3.81,
which also builds it.) `gmake app` copies the libraries and GStreamer
plugins the program uses out of Homebrew into the bundle and points it at
them (`packaging/macbundle.py`, which needs `python3`; it comes with the
Xcode command line tools); their licences go along in
`Contents/Resources/licenses`. The app is for the processor it was built on
and for the build machine's major macOS version or newer, which is how
Homebrew builds its libraries. It is signed ad hoc; with
`CODESIGN_IDENTITY="Developer ID Application: …"` set it is signed with that
certificate and the hardened runtime, for notarising with
`xcrun notarytool` (not tried: it needs a paid Apple developer account).

With a QMX on a **dummy load** (these transmit), `gmake hwtest` builds
`build/hw_qmx`, which tests the driver against the radio, and
`python3 tests/hw_gui.py` drives the real front panel through its rigctld
port; the stages are listed at the top of `tests/hw_qmx.cpp`.
`python3 tests/hw_hpsdr.py [address]` does the same for a Radioberry or other
HPSDR radio (Linux or macOS; the address defaults to 127.0.0.1), and
transmits too.

## Windows ** The Windows build is highly experimental **

**New and not yet well tested on a real Windows PC and on the air** The Windows
build is cross-compiled on Linux and has so far only been run there, under
Wine: the unit tests pass, and `rigface --demo` and `rigface --demo qmx` show
the simulated bands. What Wine cannot show is how it behaves with real COM
ports, real sound devices and their latency. Reports are welcome.

Run `rigface-<version>-windows-x64-setup.exe` (see [Downloads](#downloads)),
which installs it for all users of the PC and puts Rigface in the Start
menu; remove it again under Settings → Apps. Or unpack
`rigface-<version>-windows-x64.zip` anywhere and run `rigface.exe` in the
`rigface` folder. It needs Windows 10 (version 1903 or later) or 11, 64-bit,
and nothing else installed: GTK and GStreamer come with it. Neither is
signed, so SmartScreen asks before the first start (More info → Run anyway). The first
time it listens for a radio, Windows Firewall asks whether to allow it; an
HPSDR radio on the network is only found if you do.

What differs from Linux:

- Sound goes through WASAPI (`wasapi2sink` / `wasapi2src`). **RADIO → Audio
  devices…** lists the devices and stores the chosen one by its Windows ID.
- A QMX is found on USB by its COM port (Windows 10 and 11 have the driver),
  and its sound card by name. To name the port yourself: `--radio qmx:COM5`.
  With two QMXs plugged in, choose each one's audio devices in
  **RADIO → QMX settings…**: the names do not say which radio a card is on.
- For the QMX's I/Q, its recording device has to be **2 channels, 48000 Hz**
  with enhancements off (Sound settings → the QMX input → Advanced), and
  Privacy & security → Microphone has to let desktop apps use it. If Windows
  makes the QMX the default output, receive audio is played into the radio:
  choose the speakers in RADIO → Audio devices… or in Sound settings.
- A CW key adapter is a COM port too, chosen where the QMX's port is.
- No **Devices for other programs** (those are made with PipeWire): for
  WSJT-X, install a virtual audio cable and choose it as Rigface's output,
  or use the QMX's own DIGI mode.
- The settings are in `%APPDATA%\rigface\config.json`.
- Started from a console, `rigface --help` and errors are printed there.

### Building for Windows

On Linux (Debian 13 or Ubuntu), with the UCRT cross compiler; the Windows
builds of GTK and GStreamer are MSYS2's, which `make windows` downloads once
(about 800 MB unpacked, into `~/.cache/rigface/win-sysroot`, or `WIN_SYSROOT`):

    sudo apt install g++-mingw-w64-ucrt64 zstd zip
    make windows         # build/windows/rigface.exe and rigface-sim.exe
    make windows-test    # the unit tests, as Windows programs under Wine
    make winzip          # build/windows/rigface-<version>-windows-x64.zip
    make wininstaller    # ...-windows-x64-setup.exe (sudo apt install nsis)

On Windows itself, in an [MSYS2](https://www.msys2.org) UCRT64 shell, the
usual targets work (`make`, `make test`, `make winzip`, `make wininstaller`); the packages to
install are listed at the top of the `Makefile`.

`make winzip` copies the DLLs and GStreamer plugins the program uses next to
it (`packaging/build-winzip.sh`), with their licences in `share/licenses`.
With ImageMagick installed the program gets its icon. The installer is
made by NSIS from `packaging/windows/rigface.nsi`.

## iPad

An iPadOS version of the front panel is in `ios/`: the same operating logic
(`src/core.cpp`, shared with the desktop) under a touch panel written in
SwiftUI. It is built from source with Xcode. Releases carry an unsigned
`.ipa` (see [Downloads](#downloads)), which an iPad will not install until it
has been signed again; there is no TestFlight or App Store download yet.

- **HPSDR radios** work over the network as on the desktop: **RADIO**, then an
  address or **Search the network**. iPadOS asks once for the local network.
- **Demo** runs the simulated band inside the app.
- **A QMX on USB** needs a driver, because iPadOS has no serial ports: the app
  carries one (`ios/Driver`, DriverKit) for the QMX's CAT port, which is
  switched on once under Settings → Apps → Rigface → Drivers. This needs an
  iPad with an M-series chip. The radio's sound card needs no driver. The
  receiver plays through the speaker or headphones. **The QMX path has been
  compiled but not yet tried on a radio.**
- Not on the iPad yet: rig control for other programs (rigctld, flrig), the QMX's
  configuration menu, editing CW memories and transverters, a CW key adapter,
  and keys for squelch, the second receiver, RIT and XIT, the compressor and
  transmit bandwidth, and the voice message.

To build: open `ios/Rigface.xcodeproj`, set your development team on both
targets (Rigface and RigfaceSerial) under Signing & Capabilities, and run it
on an iPad or a simulator. The driver's entitlements (DriverKit, USB
transport for vendor 0x0483, and "communicates with drivers" for the app) are
available to any paid developer account for development; distributing the
app needs Apple's approval of them. From a terminal, without a team, for the
simulator:

    xcodebuild -project ios/Rigface.xcodeproj -scheme Rigface \
        -destination 'platform=iOS Simulator,name=iPad Pro 11-inch (M5)' \
        CODE_SIGNING_ALLOWED=NO build

Starting the app with `--demo` goes straight to the simulated band.
`make ipa` builds the unsigned `.ipa` of the releases.

## Android

An Android version of the front panel is in `android/`: the same operating
logic (`src/core.cpp`, built with the NDK) under a touch panel written in
Kotlin and Jetpack Compose, for phones and tablets on Android 9 or later.
Releases carry an `.apk` (see [Downloads](#downloads)). **So far it has been
run in an emulator with the demo band, and on one phone (a Pixel 10a) with a
QMX on USB: receive, voice transmit and TUNE. HPSDR radios on a real network
are untried.**

<img src="docs/android.png" width="320" alt="Rigface on an Android phone with a QMX on USB, receiving an SSB signal on 20 m">

*The Android app on a phone, upright, with a QMX on its USB port: an SSB signal on 20 m.*

- **HPSDR radios** work over the network as on the desktop: **RADIO**, then an
  address or **Search the network**. Android 17 asks once whether Rigface may
  reach devices on the local network.
- **Demo** runs the simulated band inside the app.
- **A QMX on USB** needs no driver: plug it into the USB-C port (the device
  must be a USB host, as nearly all are) and Android asks whether Rigface may
  use it. The app talks to the CAT port itself and uses the radio's sound
  card for the I/Q in and your voice out; the receiver plays through the
  speaker or headphones. **Receive, control (tuning, band, mode, SPLIT),
  voice transmit and TUNE have been tried on a QMX; the CW memories have
  not.**
- Not on Android yet: rig control for other programs (rigctld, flrig), the QMX's
  configuration menu, editing CW memories and transverters, a CW key adapter,
  listening with the app in the background, and keys for squelch, the second
  receiver, RIT and XIT, the compressor and transmit bandwidth, and the voice
  message.

To build, with the Android SDK installed (Android Studio's will do; Gradle
fetches the NDK and CMake it needs) and JDK 17 or later:

    cd android && ./gradlew assembleDebug
    adb install -r app/build/outputs/apk/debug/app-debug.apk
    adb shell am start -n io.github.rigface/.MainActivity --ez demo true

or open `android/` in Android Studio. The `demo` extra goes straight to the
simulated band. `make apk` builds the `.apk` of the releases (how it is
signed is at the top of `packaging/build-apk.sh`). What is unproven and what is missing is in `android/TODO.md`.

## Downloads

Every push and pull request is built and tested by GitHub Actions (on Linux
with the smoke test under Xvfb; on macOS the app is started with Homebrew
out of reach), and the packages are attached to the run; pushing a `v*`
tag also publishes them, with a `SHA256SUMS`, as a GitHub release:

- `rigface_<version>_<distro>_<arch>.deb` for Debian 12 (also Raspberry Pi
  OS 64-bit) and 13, and Ubuntu 24.04, 26.04 and 26.10, on amd64 and arm64;
  and Debian 13 on riscv64. Install the one for your release with
  `sudo apt install ./rigface_*.deb`.
- `rigface-<version>-macos-arm64.dmg` for Macs with Apple silicon, macOS 15
  or newer: see [macOS](#macos). Intel Macs: build from source for now.
- `rigface-<version>-windows-x64-setup.exe`, an installer for 64-bit
  Windows 10 and 11, and `rigface-<version>-windows-x64.zip`, the same
  without installing: see [Windows](#windows).
- `rigface-<version>-<arch>.AppImage` for x86_64, aarch64 and riscv64, which
  carries its own GTK and GStreamer and runs on Debian bookworm, Ubuntu 24.04
  or anything newer: `chmod +x rigface-*.AppImage && ./rigface-*.AppImage`.
  Symlink it as `rigface-sim` to run the simulator.
- `rigface-<version>-android.apk` for phones and tablets on Android 9 or
  later (arm64, and x86_64 for emulators): see [Android](#android). Open it
  on the device and allow installing from that source, or
  `adb install rigface-*-android.apk`. Until the project has a signing key of
  its own (`ANDROID_*` secrets, see the `android` job in
  `.github/workflows/ci.yml`) each release is signed with a different
  throwaway key, so uninstall the old one before installing the new.
- `rigface-<version>-ipad-unsigned.ipa`, the iPad app with its USB driver:
  see [iPad](#ipad). **It is not signed, so an iPad will not install it as it
  is**: it has to be signed again with an Apple developer account that has
  the DriverKit entitlements, and building from source in Xcode is the easier
  way to the same thing.

`HpsdrRadio`, `QmxRadio` and `HamlibRadio` share one interface (`Radio` in
`src/radio.h`), including what the radio can do (`Caps`: sample rates, modes,
frequency range, whether gain and power are adjustable, whether the transmit
signal is made here) — and the panel adapts to it. Another radio is another
such class plus a branch in `PanelCore::connect` (`src/core.cpp`).

## Not there yet

This is beta software, expect things to be broken!

A rig behind Hamlib has not been tried on a real radio; its power, RF gain and
CW keying are not set from the panel, and it cannot yet be paired with an SDR
for a real panadapter.

A calibrated power/SWR readout in watts on HPSDR radios — their sensors are
shown raw, as a share of full scale, and the DRV bar is computed from what is
sent. Transverters with high-side LOs (an inverted IF), and per-band PWR for
them. DX cluster spots are not filtered by band or spotter continent. The CW key on a serial adapter keys only a QMX,
and there is no free keyboard-to-CW typing or USB HID paddle input yet (the
QMX's CW memories use `KY`). No sidetone here for a key plugged into an
HPSDR radio, and no monitor of what DIGI transmits. Split always transmits in the receive VFO's
mode. The S-meter calibration is a nominal constant on HPSDR radios
(`smeter_cal`); only the QMX has the calibrate button. The second receiver
is a second look at the same I/Q, not a second receiver in the radio: it
cannot listen on another band. One voice message, no transmit equaliser, and
no listening to the message without sending it. XIT and the compressor on
HPSDR radios only; no RIT, squelch or second receiver for a rig behind
Hamlib. The iPad and Android apps have no keys for any of these yet. On the
QMX: `TA` tone
steering, which is for programs that make their own FSK tones (WSJT-X's
audio goes to the QMX's DIGI mode instead). The QMX's power reading (`PC`)
is shown as the manual describes it (tenths of a watt); on firmware 1_04_009
a CW carrier reads 12.5 W on 20, 17 and 15 m, which is not yet explained.
DIGI makes power only once the audio is above about 80 % of full scale (the
radio's rise threshold), and reads 0 below it.

## License

Copyright (C) 2026 Gordon Young, WA8Q.

Rigface is free software: you can redistribute it and/or modify it under the
terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later
version. It is distributed in the hope that it will be useful, but WITHOUT ANY
WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR
A PARTICULAR PURPOSE. See [LICENSE](LICENSE) for the full text.

SPDX-License-Identifier: GPL-3.0-or-later
