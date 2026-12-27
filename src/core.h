// Rigface's operating logic, with no toolkit in it: the settings, the VFOs,
// bands and filters, the connection to the radio, the DSP thread, transmit,
// spots, transverters and the QMX's own features.
//
// A front end (the GTK panel in app.cpp, the iPad app) derives from PanelCore,
// calls tick() about 30 times a second on its main thread, and draws what
// `display` and `now` say when the show...() hooks are called.
#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <sys/types.h>

#include "audio.h"
#include "dsp.h"
#include "json.h"
#include "keyer.h"
#include "plan.h"
#include "qmx.h"
#include "radio.h"
#include "rigctl.h"
#include "spot_feed.h"
#include "wav.h"

namespace rigface {

struct Args {
    std::string radio;                     // --radio ADDR
    std::string demo;                      // --demo [hpsdr|qmx]; empty: no demo
    int rate = 0;                          // --rate
    std::string audio_sink;                // --audio-sink GST
    std::optional<int> rigctld_port;       // --rigctld-port N; 0: off
    std::optional<int> flrig_port;         // --flrig-port N; 0: off
};

constexpr double S9_DBM = -73.0;           // S9 on HF: 50 uV into 50 ohms
constexpr int CW_MEMORIES = 8;             // F1..F8
constexpr int RIT_MAX = 9990;              // Hz either way, for RIT and XIT
constexpr double VOICE_MAX = 60.0;         // seconds of voice message
/// The voice message: nothing doing; being recorded; being sent; sent, and
/// waiting to be sent again.
enum { VOICE_IDLE, VOICE_REC, VOICE_PLAY, VOICE_WAIT };

/// What the QMX settings window edits; stored in the settings file as qmx_*
/// keys, and the CW key as keyer_* (it keys only a QMX for now).
struct QmxSettings {
    std::string port;                      // serial port; empty: find the radio on USB
    bool usb_tx_audio = true;              // transmit this computer's microphone
    bool start_at_radio = false;           // connect on the radio's frequency and mode, not ours
    bool iq_swap = false;
    bool key_prompt = false;               // sidetone of the radio's own key: sooner, elements 10 ms long
    double smeter_cal = -20.0;             // dBm at ADC full scale
    double mic_gain = 4.0;
    std::string audio_in, audio_out;       // audio devices; empty: the QMX sound card
    std::string keyer_port;                // serial adapter with a CW key; empty: none
    keyer::Mode keyer_mode = keyer::Mode::IAMBIC_B;
    double keyer_wpm = 20.0;
    bool keyer_swap = false;               // dah on CTS, dit on DSR
};

/// A transverter: the radio tunes rf - lo for the frequencies rf_lo..rf_hi,
/// and the panel shows the real (RF) frequency. Stored as `xvtr` in the
/// settings file. The LO is below the band (low-side injection).
struct Xvtr {
    std::string name;                      // its band key, e.g. "2m"
    int64_t rf_lo = 0, rf_hi = 0;          // Hz
    int64_t lo = 0;                        // Hz
    bool tx = true;                        // false: receive converter only
    int64_t offset() const { return lo; }
    bool has(int64_t f) const { return rf_lo <= f && f <= rf_hi; }
};
constexpr int MAX_XVTRS = 4;

/// An HF band key and the band's edges, Hz.
struct BandKey {
    std::string name;
    double lo, hi;
};
const std::vector<BandKey> &hf_bands();

/// Where the settings file is. The directory is $XDG_CONFIG_HOME or ~/.config
/// unless set_config_dir() names another (an app's own container).
std::string config_path();
void set_config_dir(const std::string &dir);
Json load_config();

#ifdef __MINGW32__
// plain `printf` there means the old Microsoft runtime's, which has no %zu;
// the one this is built for (UCRT) takes what the others do
std::string fmt(const char *format, ...) __attribute__((format(gnu_printf, 1, 2)));
#else
std::string fmt(const char *format, ...) __attribute__((format(printf, 1, 2)));
#endif
std::string trim(const std::string &s);
std::string fmt_freq(int64_t hz);
std::string fmt_step(int hz);
std::string fmt_width(double lo, double hi);
/// Scope trace smoothing: the name of AVG setting 0..2.
const char *avg_name(int avg);
/// Waterfall sensitivity: the name of WF setting 0..3.
const char *wf_sens_name(int sens);
/// The directory this program is in, with its closing '/'; empty if unknown.
std::string exe_dir();
/// Seconds since 1970.
int64_t unix_now();

/// The state of the panel as apply_all() last worked it out: what the
/// readouts, badges, keys and scope show. Plain values, for any front end.
struct Display {
    Mode mode = Mode::USB;
    double lo = 100, hi = 3000;            // the passband, Hz from the carrier
    int filter = 0;                        // 0..2: FIL1..3
    bool filter_edited = false;            // its passband was dragged
    std::string agc = "MID";
    int nb = 0, nr = 0;                    // 0: off, else level 1..3
    bool anf = false, anf_live = false;    // as set; and in effect in this mode
    int apf = 0, apf_live = 0;             // likewise
    int pitch = 600;                       // CW pitch, Hz
    int sidetone = 0;                      // CW sidetone level, 0 (off) .. 100
    int offset = 0;                        // Hz from the centre of the I/Q to the dial
    int64_t freq = 0;                      // this VFO
    int64_t readout = 0;                   // the big readout: the TX VFO while sending in split
    int cur = 0;                           // 0: VFO A, 1: VFO B
    bool split = false;
    int64_t other_freq = 0;                // the other VFO, as drawn on the scope
    Mode other_mode = Mode::USB;
    double other_lo = 100, other_hi = 3000;
    int rf_gain = 0;                       // dB
    std::optional<Xvtr> xvtr;              // the transverter in use
    bool peak = true;                      // scope: peak hold
    int avg = 1;                           // scope: AVG 0..2 ...
    double avg_weight = 0.45;              // ... and the weight of each new frame
    bool floor_auto = true;
    int step = 100;                        // Hz
    int rate = 192000;                     // sample rate: the scope's span ...
    int zoom = 1;                          // ... of which it shows 1/zoom,
    int span = 192000;                     // which is this many Hz,
    int focus = 0;                         // with its middle here, Hz from the centre of the I/Q
    int wf_sens = 1;                       // waterfall sensitivity 0..3 ...
    double wf_range = 60.0;                // ... and the dB its colours span
    std::string band;                      // the band key that is lit, or ""
    bool cw_memories = false;              // the CW memory keys apply (QMX in CW)
    bool tx = false;                       // transmitting, whoever keyed it
    bool tx_here = false;                  // ... keyed from this panel
    int tx_key = 0;                        // the lit key: 0 none, 1 TRANSMIT, 2 TUNE
    std::string spot = "ZERO-BEAT";        // what the SPOT key says
    int squelch = 0;                       // 0: off, else level 1..3 ...
    bool squelch_live = false;             // ... and in effect (not in DIGI)
    bool sub = false;                      // the second receiver, on the other VFO: asked for ...
    bool sub_live = false;                 // ... and heard: that VFO is inside the I/Q
    bool can_rit = false;                  // this radio's receiver can be moved off the dial
    int rit = 0;                           // the offset RIT and XIT share, Hz
    bool rit_on = false, xit_on = false;
    int rx_shift = 0;                      // Hz the receiver is off the dial now (RIT): the passband's place
    bool tx_dsp = false;                   // the radio has COMP, TX BW and XIT (Caps::tx_dsp)
    int comp = 0;                          // speech compressor: 0 off, else level 1..3 ...
    bool comp_live = false;                // ... and in effect (SSB)
    int tx_band = 1;                       // dsp::Transmitter::TX_BANDS
    int voice = VOICE_IDLE;                // the voice message
    int voice_repeat = 0;                  // seconds of listening before it is sent again; 0: once
};

/// The TX meter for a transmit signal made here (HPSDR).
struct DriveReading {
    double drv = 0.0, drv_peak = 0.0;      // RF drive 0..1; drv_peak: held, falling slowly
    double alc_db = 0.0;                   // ALC gain reduction, held likewise
    std::optional<std::string> text;       // the radio's own power sensors
};

/// What tick() measured. The meter fields change only while `live`.
struct Readings {
    bool live = false;                     // the radio is streaming
    double dbm = -140.0;                   // S-meter
    double po = 0.0;                       // power out, 0..1
    std::optional<std::string> po_text;    // "4.5 W   SWR 1.21", when the radio measures it
    std::optional<DriveReading> drive;     // while transmitting on an HPSDR radio
    bool swr_locked = false;               // the QMX's SWR protection has tripped
    std::optional<int> rit;                // the QMX's RIT, Hz, while it is on
    bool ovf = false;                      // ADC overflow
    bool squelched = false;                // the squelch is on and closed
};

/// The operating logic. Everything here belongs to the front end's main
/// thread except where noted.
class PanelCore {
public:
    using Fn = std::function<void()>;
    /// Runs a function on the main thread, soon; callable from any thread.
    using Post = std::function<void(Fn)>;

    PanelCore(const Args &args, Post post);
    virtual ~PanelCore();
    PanelCore(const PanelCore &) = delete;

    /// Bring everything up: rig control, the CW key, spots, and the radio
    /// (the demo, the one asked for, the one used last, or a search). Called
    /// once, when the front end is ready to be shown things.
    void start();
    /// Every 33 ms or so: meters, the spectrum, transmit timeouts, the status
    /// line. True on the ticks (one in eight) when the slow things were
    /// refreshed too: `status`, `now.ovf`.
    bool tick();
    /// Transmit off, radio closed, settings saved. Once; the destructor
    /// does it otherwise.
    void shutdown();

    // ---- operating controls
    void set_freq(double hz);
    void tune(double delta);
    void select_band(const std::string &name);
    void set_mode(Mode mode);
    void cycle_filter();
    /// Set this filter's passband, Hz from the carrier; with `shift`, keep its
    /// width. Kept per mode and filter, until reset_passband().
    void set_passband(double lo, double hi, bool shift = false);
    void reset_passband();
    /// A filter's passband: as dragged, else the preset.
    std::pair<double, double> filter_passband(Mode mode, int index);
    bool passband_edited(Mode mode, int index);
    void toggle_peak();
    void cycle_avg();
    void cycle_agc();
    void cycle_step();
    void cycle_span();
    /// Scope zoom: 1, 2, 4 or 8 times, about the dial. set_zoom() takes the
    /// nearest of those.
    void cycle_zoom();
    void set_zoom(int zoom);
    /// Waterfall sensitivity 0..3 (LOW, MID, HIGH, MAX): how few dB its
    /// colours span, so how bright a weak signal is.
    void cycle_wf_sens();
    void set_wf_sens(int sens);
    void swap_vfo();
    void copy_vfo();
    /// Split: receive on the current VFO, transmit on the other one.
    void toggle_split();
    /// Tune the other VFO (the transmit frequency in split).
    void set_other_freq(double hz);
    void cycle_nb();
    void cycle_nr();
    void toggle_anf();
    void cycle_apf();
    /// CW pitch: the tone a signal on the dial makes, Hz; the APF sits on it.
    void set_cw_pitch(int hz);
    void cycle_pitch(int dir = 1);
    /// CW sidetone from the speaker, at the CW pitch: its level, 0 (off) to
    /// 100, apart from the AF knob. It sounds for what this program keys: the
    /// TRANSMIT key in CW, a key on a serial adapter (on_paddle) and the CW
    /// memories. Not for a key plugged into the radio, which only the radio hears.
    void set_sidetone(int level);
    int sidetone();
    /// Squelch: off, or the audio cut until something is 5, 10 or 16 dB over
    /// the band's noise in the passband (levels 1..3). The noise is measured
    /// across the whole scope, so it follows the band and the RF gain.
    void cycle_squelch();
    void set_squelch(int level);
    /// The second receiver: the other VFO as well as this one, from the same
    /// I/Q, this one in the left ear and that one in the right. In split
    /// that is your own transmit frequency. Heard while the other VFO is
    /// inside the scope's span; not while transmitting.
    void toggle_sub();
    /// RIT moves the receiver off the dial, XIT the transmitter (radios with
    /// Caps::tx_dsp), both by the one offset, up to RIT_MAX Hz either way.
    void toggle_rit();
    void toggle_xit();
    void set_rit(int hz);
    void set_rit_on(bool on);
    void set_xit_on(bool on);
    /// Speech compressor (0 off, 1..3) and transmitted audio band, for SSB
    /// on a radio with Caps::tx_dsp.
    void cycle_comp();
    void set_comp(int level);
    void cycle_tx_band();
    /// Scope floor: AUTO follows the noise, HOLD keeps it where it is.
    void toggle_floor();
    /// A knob: "af" (0..100), "rf_gain" (dB, remembered for the band) or
    /// "power" (0..100).
    void set_knob(const std::string &key, int value);
    /// CW: move the dial onto the strongest signal near `hz` (absolute; else
    /// in and around the passband), so it sounds at the CW pitch. Within `tol`
    /// Hz of `hz`. Returns the retune in Hz, or empty if no signal was found.
    std::optional<double> zero_beat(std::optional<double> hz = std::nullopt, double tol = 0);
    void set_tx(bool on, bool tune = false);
    void on_digit_tune(std::optional<int64_t> delta, int steps);
    /// A click (snap) or drag on the scope, where one pixel is hz_per_px wide.
    void on_scope_tune(double f, bool snap, double hz_per_px);
    /// A key, by name: a digit or "." (typing a frequency into `entry`),
    /// "BackSpace", "Return", "Escape" (receive, and stop sending CW),
    /// "Left" / "Right" / "Up" / "Down" (tune), "F1".."F8" (CW memories).
    /// False if the key means nothing here.
    bool press(const std::string &name);

    // ---- connection
    void disconnect();
    /// addr: network address of an HPSDR radio, or 'qmx' / 'qmx:/dev/ttyACM0'.
    void connect(const std::string &addr, int port = 1024,
                 const std::optional<RadioInfo> &info = std::nullopt, bool keep_sim = false,
                 const std::string &audio_in = "", const std::string &audio_out = "");
    void search();
    void start_demo(const std::string &kind = "hpsdr");
    /// Whether the panel offers the simulated radios (demo_features in the
    /// settings file; off unless turned on). --demo runs one either way.
    bool demo_features() const { return cfg.get("demo_features").boolean(); }
    void set_demo_features(bool on);

    // ---- QMX settings
    QmxSettings qmx_settings();
    /// Store the settings and bring a connected QMX in line with them, which
    /// means reconnecting if the port or audio routing changed. With
    /// connect_now, connect to the QMX whatever radio is in use.
    void apply_qmx_settings(const QmxSettings &s, bool connect_now = false);
    /// Make the S-meter read `ref_dbm` for the signal in the passband now and
    /// store that (qmx_smeter_cal); the new calibration, or nothing if no QMX
    /// is receiving.
    std::optional<double> calibrate_smeter(double ref_dbm = S9_DBM);

    // ---- CW key on a serial adapter (keyer_port)
    /// (Re)open it as the settings say; text for the status line if it failed.
    std::string start_paddle();
    std::unique_ptr<keyer::Paddle> paddle;
    std::string paddle_error;              // shown on the status line while set
    /// Key down / up, from the paddle's thread: keys the radio in CW mode.
    void on_paddle(bool down);

    // ---- the QMX's own features over CAT
    /// The radio, if it is a QMX.
    std::shared_ptr<QmxRadio> qmx_radio() const;
    /// CW memory n (0..7, F1..F8): its key label and its text with {CALL}
    /// replaced by the callsign (cw_call); stored as cw_mem [[label, text], ...].
    std::string cw_memory_label(int n);
    std::string cw_memory_text(int n);
    /// The memory keys send the messages stored in the QMX (its Messages menu)
    /// instead of the panel's own: the ones the radio has text in, in its
    /// order, the first CW_MEMORIES of them. They are read when the radio is
    /// connected; stored as cw_mem_radio.
    void set_cw_radio_memories(bool on);
    bool cw_radio_memories() const { return cfg.get("cw_mem_radio").boolean(); }
    /// Read them (again): after they were changed at the radio.
    void read_radio_memories();
    /// Send memory n with the QMX's own keyer (KY); false if it cannot be sent now.
    bool send_cw_memory(int n);
    /// The memory being sent, or -1.
    int cw_memory_on() const { return cw_mem_on_; }
    void stop_cw();
    /// One CW speed: the QMX's keyer (KS), its memories and the paddle's keyer.
    void set_cw_wpm(int wpm);
    void cycle_wpm();
    std::string cw_error;                  // shown on the status line while set
    /// Unlock the QMX's transmitter after its SWR protection tripped (SR0;).
    void reset_swr();
    /// Read the QMX's configuration menu (MM / ML) into qmx_menu, then done(ok).
    void read_qmx_menu(std::function<void(bool ok)> done);
    /// Write menu values (stored in the radio's EEPROM), then put them into
    /// effect (MU;). done gets the values read back, by path, and the paths the
    /// radio refused.
    void write_qmx_menu(const std::vector<std::pair<qmx::MenuItem, std::string>> &changes,
                        std::function<void(std::map<std::string, std::string> values,
                                           std::vector<std::string> refused)> done);
    std::vector<qmx::MenuItem> qmx_menu;

    // ---- speaker and microphone (audio_sink / audio_source)
    /// Store them and reopen the speaker and microphone with them.
    void apply_audio_settings(const std::string &sink, const std::string &source);
    void apply_hamlib_audio(const std::string &in, const std::string &out);
    /// Sound devices of the panel's own for WSJT-X and the like (digi_audio; Linux
    /// with PipeWire): "Rigface receive" to record from, which carries the
    /// received audio at a fixed level beside the speaker, and "Rigface transmit"
    /// to play into, which is what DIGI transmits in place of the microphone.
    /// They exist while the panel runs.
    void set_digi_audio(bool on);
    static bool digi_audio_possible();
    std::string digi_audio_error;          // why they are not there, if asked for

    // ---- recording the received audio
    /// Start a WAV file in `dir` (made if it is not there), named for the time,
    /// the frequency and the mode: what the speaker plays, at a fixed level
    /// whatever the volume, and silence while transmitting. False, with a
    /// notice on the status line, if the file could not be made.
    bool start_recording(const std::string &dir);
    /// Finish the file; a notice says where it is.
    void stop_recording();
    bool recording() const { return rec_ != nullptr; }
    double recording_seconds() const { return rec_ ? rec_->seconds() : 0.0; }
    /// The file being written, or the last one written.
    std::string recording_path;

    // ---- the voice message: recorded from the microphone, sent with a key
    /// Start recording the message from the microphone (not on the air), or
    /// finish it: kept as voice.wav beside the settings file, at most
    /// VOICE_MAX seconds. A WAV file put there by hand does as well.
    void voice_record();
    /// Send the message, in a voice mode: transmit, the message in place of
    /// the microphone, receive. With voice_repeat, again after that many
    /// seconds of listening, until this, TRANSMIT or Escape. While it is
    /// being sent or waiting: stop.
    void voice_play();
    void voice_stop();
    void cycle_voice_repeat();
    /// The message's length, or how long the recording has run.
    double voice_seconds() const;
    std::string voice_path() const;
    /// Read voice.wav (again): at the start, and after one was put there by hand.
    void voice_load();

    // ---- spots: POTA and a DX cluster, flags on the scope
    /// (Re)start the feeds as the settings say (spots_pota, spots_cluster).
    void start_spots();
    /// New spots from a feed; replace: the whole POTA list.
    void on_spots(std::vector<spots::Spot> fresh, bool replace);
    /// Tune to spot n of spot_list (its mode too, when the spot says).
    void tune_spot(size_t n);
    std::vector<spots::Spot> spot_list;    // newest first; the scope's flags, same order
    std::unique_ptr<SpotFeed> pota_feed, cluster_feed;
    std::string pota_error, cluster_error; // shown on the status line while set

    // ---- transverters and per-band RF gain
    std::vector<Xvtr> transverters();
    /// The transverter covering f, if any.
    std::optional<Xvtr> xvtr_at(int64_t f);
    /// What the radio is tuned to for the RF frequency f.
    int64_t radio_freq(int64_t f) { const auto x = xvtr_at(f); return x ? f - x->offset() : f; }
    /// f made a frequency the panel can tune: in a transverter's range, or
    /// the radio's own; from `from`'s transverter, it stops at that range's edge.
    int64_t clamp_freq(int64_t f, std::optional<int64_t> from = std::nullopt);
    /// Store transverters (validated: the message, or "" if they were taken).
    std::string set_transverters(const std::vector<Xvtr> &list);
    /// The band key for f: an HF band or a transverter's name, else "".
    std::string band_name(int64_t f);
    /// Whether the radio covers a band key's whole band (a transverter's IF).
    bool band_usable(const std::string &name);
    /// The scope's band plan: every band's edges and its sub-bands, and the
    /// transverters' bands.
    std::vector<PlanSegment> band_plan();
    std::string notice;                    // a passing message for the status line ...
    double notice_until = 0.0;             // ... until then
    /// The status line now: the notice while there is one, else `status`.
    std::string status_line() const;

    // ---- rigctld emulation, for WSJT-X and the like
    /// (Re)start the server as the settings say; text for the status line if it failed.
    std::string start_rigctld();
    std::unique_ptr<rigctl::Server> rigctld;
    /// The same for flrig's XML-RPC protocol (flrig_port; on rigctld_address),
    /// for fldigi and whatever else would talk to flrig.
    std::string start_flrig();
    std::unique_ptr<rigctl::Server> flrig_server;
    /// The port each is to listen on; 0: off.
    int rigctld_port() const;
    int flrig_port() const;

    // ---- state
    Json &vfo() { return cfg["vfo"][size_t(cfg["cur"].integer())]; }
    Json &other_vfo() { return cfg["vfo"][size_t(1 - cfg["cur"].integer())]; }
    bool split() const { return cfg.get("split").boolean(); }
    /// Where the transmitter goes: the other VFO in split, else this one.
    int64_t tx_freq();
    /// What the radio can do; an HPSDR radio's limits while there is none.
    Caps caps() const;
    int rate() const;
    Mode vfo_mode();
    int step() { return int(cfg["step"].integer(100)); }
    void save_config();

    Args args;
    Json cfg;
    std::shared_ptr<Radio> radio;
    std::optional<RadioInfo> info;
    pid_t sim = 0;                         // the simulator's process, while it runs (1: a thread)
    std::string status = "Searching…";
    std::string scope_message = "NOT CONNECTED";   // across the scope while not streaming
    std::atomic<bool> tx_on{false};        // also read by the microphone thread
    bool ext_tx = false;                   // transmitting, keyed at the radio itself
    double tx_since = 0.0;
    std::optional<std::string> entry;      // frequency being typed
    std::atomic<bool> muted{false};
    Display display;
    Readings now;

    dsp::Receiver rx;
    dsp::Receiver sub_rx;                  // the second receiver (toggle_sub)
    std::unique_ptr<AudioOut> sub_out_;    // its ear, while it is asked for; under audio_lock_
    std::unique_ptr<AudioOut> audio;       // replaced only under audio_lock_
    std::unique_ptr<MicIn> mic;
    std::unique_ptr<AudioOut> digi_out_;   // "Rigface receive"; replaced only under audio_lock_
    std::unique_ptr<MicIn> digi_mic_;      // "Rigface transmit"
    int loopbacks_[2] = {0, 0};            // the pw-loopback processes that make them
    std::unique_ptr<WavWriter> rec_;       // the recording; replaced only under audio_lock_
    dsp::Sidetone tone;                    // the CW sidetone ...
    std::unique_ptr<AudioOut> tone_out_;   // ... and where it plays; replaced only under tone_lock_

protected:
    // ---- what a front end draws. Each is called on the main thread.
    /// `display` changed (and perhaps scope_message): redraw readouts and keys.
    virtual void show() {}
    /// The radio changed: fit the keys and knobs to caps(). show() follows.
    virtual void show_caps() {}
    /// spot_list changed, or its ages moved on.
    virtual void show_spots() {}
    /// The CW memories' labels, the one being sent, or the speed changed.
    virtual void show_cw_keys() {}
    /// status_line() changed and should be seen at once.
    virtual void show_status() {}
    /// The list of transverters changed: their band keys, band_plan().
    virtual void transverters_changed() {}
    /// One receive spectrum (linear power, DC centred, display.rate wide).
    virtual void on_spectrum(const std::vector<float> & /*power*/) {}
    /// One spectrum of the transmitted signal, while now.drive is set.
    virtual void on_tx_spectrum(const std::vector<float> & /*power*/, int /*rate*/) {}
    /// Put the scope's floor straight onto the noise (FLOOR back to AUTO).
    virtual void snap_floor() {}

    void apply_caps();
    void apply_all();
    std::pair<double, double> passband();
    int filter_index(Mode mode);
    /// Expire old spots, then show_spots().
    void refresh_spots();
    /// Run fn on the main thread, unless the panel is gone by then. Copy it
    /// into whatever runs on another thread: it does not refer to the panel.
    Post idle_;
    bool closed_ = false;

private:
    friend struct PanelRig;
    void apply_radio();
    void update_tx();                      // `muted` and the display, from tx_on and ext_tx
    void rx_resume();
    double rx_at_ = 0.0;                   // when receive audio comes back after an over
    void on_panel(const std::shared_ptr<Radio> &r, std::optional<int64_t> freq,
                  std::optional<Mode> mode);
    void on_split(const std::shared_ptr<Radio> &r, bool on, std::optional<int64_t> tx);
    void on_vfo(const std::shared_ptr<Radio> &r, bool b, int64_t freq, int64_t left,
                std::optional<Mode> mode);
    // A band key just pressed. A radio that comes back on another band has
    // refused this one (a QMX built for other bands): the VFO goes back to
    // what it was, and the key is off until another radio is connected.
    std::string band_try_;
    Json band_try_vfo_;
    double band_try_until_ = 0.0;
    std::vector<std::string> refused_bands_;
    void on_iq(int rate, std::vector<cfloat> &&iq);            // radio's thread
    void dsp_loop();                                           // DSP thread
    void on_mic(const float *samples, size_t n);               // audio thread
    void stop_sim();
    void open_audio();
    void open_speaker(const std::string &sink);    // `audio` and sub_out_
    bool has_iq() const;                   // the receiver here works from the radio's I/Q
    void voice_end_record();
    bool voice_begin();
    void voice_halt();                     // the sending thread, stopped and joined
    void voice_done(int gen);
    void voice_loop(std::shared_ptr<Radio> r, std::shared_ptr<const std::vector<float>> msg,
                    int gen);                                  // its own thread
    void start_digi_audio();
    void stop_digi_audio();
    void open_tone();                      // tone_out_, as the settings say
    void tone_key(bool down, double at = 0.0);                 // any thread
    void tone_text(const std::string &text, int wpm);          // radio's thread
    void tone_loop();                                          // sidetone thread
    void read_tx_meter(const std::shared_ptr<Radio> &r);      // DRV / ALC and TX monitor
    void follow_band_gain();               // RF gain to the band's own

    long ticks_ = 0;
    double drv_peak_ = 0.0, alc_hold_ = 0.0;   // the TX meter's held readings
    std::string gain_band_;                // the band whose RF gain is in use
    std::deque<double> levels_;            // the last second of passband levels, dBFS
    // for zero-beat: the receiver's spectrum, each bin's peak falling back
    // ~15 dB/s, so a keyed CW signal is still there between its elements
    std::vector<float> spot_;
    int64_t spot_center_ = 0;              // the I/Q centre it was taken at, Hz
    int spot_rate_ = 0;
    int spot_frames_ = 0;
    double conn_t_ = 0.0;
    bool tune_key_ = false;                // transmitting from the TUNE key
    std::optional<std::tuple<Mode, double, double>> dsp_key_;
    std::optional<std::tuple<Mode, double, double>> sub_key_;
    std::atomic<bool> sub_on_{false};      // the second receiver is to be run (DSP thread)
    double noise_hz_ = NAN;                // the band's noise, dBFS in 1 Hz, for the squelch
    mutable std::mutex voice_lock_;
    std::shared_ptr<const std::vector<float>> voice_;      // the message; under voice_lock_
    std::vector<float> voice_rec_;         // being recorded; under voice_lock_
    std::atomic<size_t> voice_len_{0}, voice_rec_n_{0};    // their lengths, samples
    std::atomic<int> voice_state_{VOICE_IDLE};
    std::atomic<bool> voice_stop_{false};
    std::thread voice_thread_;
    int voice_gen_ = 0;                    // which sending a voice_done() is the end of
    double voice_next_ = 0.0;              // when it is sent again
    int sim_fd_ = -1;                      // the simulator's standard output, if piped
    std::thread sim_thread_;               // the simulator, where it is a thread instead
    std::atomic<bool> sim_stop_{false};
    int cw_mem_on_ = -1;                   // the CW memory being sent
    std::vector<std::string> radio_mem_;   // the QMX's own messages, as KY takes them
    enum { MEM_UNREAD, MEM_READING, MEM_READ } radio_mem_state_ = MEM_UNREAD;
    bool radio_mem_in_use() const;         // the keys are the radio's messages now

    std::mutex q_lock_;
    std::condition_variable q_cond_;
    std::deque<std::pair<int, std::vector<cfloat>>> q_;
    bool q_stop_ = false;
    std::thread dsp_thread_;

    std::string speaker_;                  // the speaker's element, as open_audio() settled it
    std::mutex tone_lock_;
    std::condition_variable tone_cond_;
    bool tone_stop_ = false;
    std::atomic<bool> tone_on_{false};     // the sidetone is wanted and has somewhere to play
    bool tone_armed_ = false;              // ... and the mode is CW: the stream is kept going
    double text_end_ = 0.0;                // when the keyer is done with the text it was given
    std::thread tone_thread_;

    std::mutex radio_lock_;                // `radio`, for the microphone thread
    std::mutex audio_lock_;                // `audio`, for the DSP thread
    std::unique_ptr<rigctl::Rig> rig_link_;   // what rigctld and flrig clients operate
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);   // for idle callbacks
};

}  // namespace rigface
