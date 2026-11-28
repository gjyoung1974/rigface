// Rigface: GTK4 front panel for HPSDR radios and the QRP Labs QMX.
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

#include <gtk/gtk.h>
#include <sys/types.h>

#include "audio.h"
#include "dsp.h"
#include "json.h"
#include "keyer.h"
#include "qmx.h"
#include "radio.h"
#include "rigctl.h"
#include "spot_feed.h"
#include "widgets.h"

namespace rigface {

struct Args {
    std::string radio;                     // --radio ADDR
    std::string demo;                      // --demo [hpsdr|qmx]; empty: no demo
    int rate = 0;                          // --rate
    std::string audio_sink;                // --audio-sink GST
    std::optional<int> rigctld_port;       // --rigctld-port N; 0: off
};

constexpr double S9_DBM = -73.0;           // S9 on HF: 50 uV into 50 ohms

/// What the QMX settings window edits; stored in the settings file as qmx_*
/// keys, and the CW key as keyer_* (it keys only a QMX for now).
struct QmxSettings {
    std::string port;                      // serial port; empty: find the radio on USB
    bool usb_tx_audio = true;              // transmit this computer's microphone
    bool iq_swap = false;
    double smeter_cal = -20.0;             // dBm at ADC full scale
    double mic_gain = 4.0;
    std::string audio_in, audio_out;       // GStreamer elements; empty: the QMX sound card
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

/// A front panel key; `value` is the lower line of the two-line FUNC keys.
struct Key {
    GtkWidget *button = nullptr;
    GtkWidget *value = nullptr;
};

std::string config_path();
Json load_config();
std::string fmt_freq(int64_t hz);
std::string fmt_step(int hz);
std::string fmt_width(double lo, double hi);

/// The window and the operating logic. Everything here belongs to the GTK
/// main thread except where noted.
class Panel {
public:
    Panel(GtkApplication *app, const Args &args);
    ~Panel();
    Panel(const Panel &) = delete;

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
    /// Scope floor: AUTO follows the noise, HOLD keeps it where it is.
    void toggle_floor();
    /// CW: move the dial onto the strongest signal near `hz` (absolute; else
    /// in and around the passband), so it sounds at the CW pitch. Within `tol`
    /// Hz of `hz`. Returns the retune in Hz, or empty if no signal was found.
    std::optional<double> zero_beat(std::optional<double> hz = std::nullopt, double tol = 0);
    void set_tx(bool on, bool tune = false);
    void on_digit_tune(std::optional<int64_t> delta, int steps);
    void on_scope_tune(double f, bool snap);
    bool on_key(guint keyval, GdkModifierType state);

    // ---- connection
    void disconnect();
    /// addr: network address of an HPSDR radio, or 'qmx' / 'qmx:/dev/ttyACM0'.
    void connect(const std::string &addr, int port = 1024,
                 const std::optional<RadioInfo> &info = std::nullopt, bool keep_sim = false,
                 const std::string &audio_in = "", const std::string &audio_out = "");
    void search();
    void start_demo(const std::string &kind = "hpsdr");

    // ---- QMX settings
    QmxSettings qmx_settings();
    /// Store the settings and bring a connected QMX in line with them, which
    /// means reconnecting if the port or audio routing changed. With
    /// connect_now, connect to the QMX whatever radio is in use.
    void apply_qmx_settings(const QmxSettings &s, bool connect_now = false);
    void show_qmx_settings();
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
    GtkWidget *settings_win = nullptr;     // a settings window while it is open

    // ---- the QMX's own features over CAT
    /// The radio, if it is a QMX.
    std::shared_ptr<QmxRadio> qmx_radio() const;
    /// CW memory n (0..7, F1..F8): its key label and its text with {CALL}
    /// replaced by the callsign (cw_call); stored as cw_mem [[label, text], ...].
    std::string cw_memory_label(int n);
    std::string cw_memory_text(int n);
    /// Send memory n with the QMX's own keyer (KY); false if it cannot be sent now.
    bool send_cw_memory(int n);
    void stop_cw();
    /// One CW speed: the QMX's keyer (KS), its memories and the paddle's keyer.
    void set_cw_wpm(int wpm);
    void cycle_wpm();
    void show_cw_memories();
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
    void show_qmx_menu();
    std::vector<qmx::MenuItem> qmx_menu;

    // ---- speaker and microphone (audio_sink / audio_source)
    /// Store them and reopen the speaker and microphone with them.
    void apply_audio_settings(const std::string &sink, const std::string &source);
    void show_audio_settings();

    // ---- spots: POTA and a DX cluster, flags on the scope
    /// (Re)start the feeds as the settings say (spots_pota, spots_cluster).
    void start_spots();
    /// New spots from a feed; replace: the whole POTA list.
    void on_spots(std::vector<spots::Spot> fresh, bool replace);
    /// Tune to spot n of spot_list (its mode too, when the spot says).
    void tune_spot(size_t n);
    void show_spots_settings();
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
    void show_transverters();
    /// The band key for f: an HF band or a transverter's name, else "".
    std::string band_name(int64_t f);
    std::vector<std::pair<std::string, Key>> xvtr_keys;
    std::string notice;                    // a passing message for the status line ...
    double notice_until = 0.0;             // ... until then

    // ---- rigctld emulation, for WSJT-X and the like
    /// (Re)start the server as the settings say; text for the status line if it failed.
    std::string start_rigctld();
    std::unique_ptr<rigctl::Server> rigctld;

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

    GtkApplication *app;
    Args args;
    Json cfg;
    std::shared_ptr<Radio> radio;
    std::optional<RadioInfo> info;
    pid_t sim = 0;                         // the simulator's process, while it runs
    std::string status = "Searching…";
    std::atomic<bool> tx_on{false};        // also read by the microphone thread
    bool ext_tx = false;                   // transmitting, keyed at the radio itself
    double tx_since = 0.0;
    std::optional<std::string> entry;      // frequency being typed
    std::atomic<bool> muted{false};

    dsp::Receiver rx;
    std::unique_ptr<AudioOut> audio;       // replaced only under audio_lock_
    std::unique_ptr<MicIn> mic;

    GtkWidget *win = nullptr;
    GtkWidget *status_label = nullptr, *addr_entry = nullptr;
    GtkWidget *b_trx = nullptr, *b_mode = nullptr, *b_fil = nullptr, *b_agc = nullptr,
              *b_gain = nullptr, *b_ovf = nullptr, *b_split = nullptr, *b_nb = nullptr,
              *b_nr = nullptr, *b_anf = nullptr, *b_apf = nullptr, *b_rit = nullptr,
              *b_xvtr = nullptr;
    GtkWidget *swr_bar = nullptr;          // the QMX's SWR protection has locked transmit
    GtkWidget *cw_row = nullptr;           // the QMX's CW memories
    std::vector<Key> cw_keys;              // F1..F8
    GtkWidget *clock = nullptr, *vfo_label = nullptr, *sub_label = nullptr;
    std::unique_ptr<FreqDisplay> freq;
    std::unique_ptr<Meter> meter;
    std::unique_ptr<Scope> scope;
    std::unique_ptr<TxScope> txscope;      // the transmitted spectrum (HPSDR)
    std::vector<std::pair<std::string, Key>> band_keys;        // in BANDS order
    std::vector<std::pair<Mode, Key>> mode_keys;
    std::map<std::string, GtkWidget *> sliders;
    std::map<std::string, std::vector<GtkWidget *>> knob_rows;   // caption, slider, value
    Key k_fil, k_agc, k_nb, k_nr, k_anf, k_apf, k_step, k_span, k_ab, k_aeqb, k_split, k_tune,
        k_tx, k_peak, k_avg, k_floor, k_pitch, k_spot, k_wpm, k_cwstop;

    Key &band_key(const std::string &name);
    Key &mode_key(Mode m);

private:
    friend struct PanelRig;
    Key key(const std::string &label, std::function<void()> cb, const char *cap = nullptr,
            std::initializer_list<const char *> classes = {});
    void build();
    GtkWidget *build_conn_menu();
    void apply_caps();
    int filter_index(Mode mode);
    std::pair<double, double> passband();
    void apply_radio();
    void apply_all();
    void show_tx();                        // TX/RX indicators, from tx_on and ext_tx
    void on_panel(const std::shared_ptr<Radio> &r, std::optional<int64_t> freq,
                  std::optional<Mode> mode);
    void on_iq(int rate, std::vector<cfloat> &&iq);            // radio's thread
    void dsp_loop();                                           // DSP thread
    void on_mic(const float *samples, size_t n);               // GStreamer thread
    bool tick();
    void on_close();
    void save_config();
    void stop_sim();
    void open_audio();
    void show_cw_keys();                   // labels and lights of the CW memory keys
    void show_tx_meter(const std::shared_ptr<Radio> &r);      // DRV / ALC and TX monitor
    void apply_transverters();             // their band keys and band plan
    void follow_band_gain();               // RF gain to the band's own
    void show_spots();                     // spot_list -> the scope's flags

    long ticks_ = 0;
    double drv_peak_ = 0.0, alc_hold_ = 0.0;   // the TX meter's held readings
    std::string gain_band_;                // the band whose RF gain is in use
    bool syncing_gain_ = false;            // the RF knob is being set to the band's gain
    GtkWidget *band_row_ = nullptr;
    std::deque<double> levels_;            // the last second of passband levels, dBFS
    // for zero-beat: the receiver's spectrum, each bin's peak falling back
    // ~15 dB/s, so a keyed CW signal is still there between its elements
    std::vector<float> spot_;
    int64_t spot_center_ = 0;              // the I/Q centre it was taken at, Hz
    int spot_rate_ = 0;
    int spot_frames_ = 0;
    double conn_t_ = 0.0;
    guint tick_id_ = 0;
    bool closed_ = false;
    std::optional<std::tuple<Mode, double, double>> dsp_key_;
    int offset_ = 0;
    int sim_fd_ = -1;                      // the simulator's standard output, if piped
    int cw_mem_on_ = -1;                   // the CW memory being sent

    std::mutex q_lock_;
    std::condition_variable q_cond_;
    std::deque<std::pair<int, std::vector<cfloat>>> q_;
    bool q_stop_ = false;
    std::thread dsp_thread_;

    std::mutex radio_lock_;                // `radio`, for the microphone thread
    std::mutex audio_lock_;                // `audio`, for the DSP thread
    std::unique_ptr<rigctl::Rig> rig_link_;   // what rigctld clients operate
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);   // for idle callbacks
};

/// Parse the command line and run the application; the process exit status.
int run_app(int argc, char **argv);

}  // namespace rigface
