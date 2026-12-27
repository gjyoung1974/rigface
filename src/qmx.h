// QRP Labs QMX / QMX+ over USB.
//
// The QMX is not a network SDR: it shows up as a serial port speaking Kenwood
// style CAT plus a 48 kHz stereo sound card. In "IQ mode" (CAT `Q91;`, lasts
// until the radio is switched off) that sound card carries the raw I and Q
// channels of its ADC, which is what the receiver and scope here need. The
// radio is a 12 kHz-IF superhet, so the tuned frequency is not at the centre of
// the I/Q; the real LO frequency is read back with `PL;` and published as
// `if_offset`.
//
// Transmit is the other way round from an HPSDR radio: the QMX makes the signal
// itself. Voice is microphone audio played into its sound card with `TX;`
// asserted; a carrier is a CW key-down (`KD1;`). DIGI is the radio's own data
// mode (`MD6;`), fed the same way. The panel's two VFOs are the radio's VFO A
// and B (`FT0;` / `FT1;`: VFO mode A / B, receive and transmit on it). Split
// puts the transmit frequency in VFO B (`FB`) and transmits on it (`FT2;`:
// VFO mode split, receive on A); a radio that refuses FT has VFO A moved
// to the transmit frequency for each over instead. Transmit keyed at the radio
// itself (its PTT, key or paddle) is noticed by polling `IF;` (`TQ;` on
// firmware without it) and shown as `hw_tx`; IF also carries the radio's RIT,
// which the receiver follows through the LO that `PL;` reports. In CW `TQ;`
// follows the radio's keying element by element, and is answered within a
// millisecond: asked often enough (watch_key) it times a sidetone for a key
// plugged into the radio. A key read by this program (keyer.h) sends `KD1;` /
// `KD0;` itself.
//
// Beyond the Radio interface: CW text for the radio's own keyer (`KY`, fed to
// its 80-character buffer as it empties, at the speed set with `KS`), the SWR
// protection lock (`SR`, firmware 1_04_004 on) and jobs that need the port to
// themselves for a moment, such as reading and writing the configuration menu
// (`MM` / `ML`, see qmx_cat.h).
//
// Command reference: "QMX CAT programming manual", firmware 1_04_004.
#pragma once

#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "audio.h"
#include "dsp.h"
#include "qmx_cat.h"
#include "radio.h"

namespace rigface {

namespace qmx {

constexpr int RATE = 48000;
/// Hz either side of the centre of the I/Q that the high-pass on I and Q
/// (500 Hz, see QmxRadio::on_audio) leaves empty: the scope fills it in.
constexpr int IQ_HOLE = 650;
constexpr int BLOCK = 1024;                // samples handed to the DSP at a time (21 ms)
constexpr int IF_DEFAULT = 12000;          // used until / unless the radio answers PL;

struct Port {
    std::string tty;
    std::string audio_in;                  // GStreamer elements opening the sound card on the
    std::string audio_out;                 // same USB device; empty if none was found
    std::string name;
};

/// QMX radios plugged into this machine (qmx_usb_linux.cpp, qmx_usb_mac.cpp,
/// qmx_usb_win.cpp).
std::vector<Port> find();

/// A serial port named by the user, with the sound card of its USB device.
Port port_at(const std::string &tty);

/// Open a port's CAT line: a descriptor to read, write and select() on, not
/// blocking. Throws IoError. A serial port's device node on the desktop
/// (qmx_serial.cpp); the iPad app has its own, behind its USB driver. On
/// Windows, where a COM port is no descriptor, it is a number that only the
/// three calls below understand (qmx_serial_win.cpp).
int open_serial(const std::string &tty);

/// What arrives on an open_serial() port within `timeout` seconds: the number
/// of bytes, 0 if nothing did. Throws IoError once the port is gone.
size_t serial_read(int fd, char *buf, size_t len, double timeout);
/// Throws IoError. Safe from another thread than the one that is reading.
void serial_write(int fd, const char *data, size_t len);
void serial_close(int fd);

Caps caps();

}  // namespace qmx

/// CAT and I/Q audio for one QMX.
class QmxRadio : public Radio {
public:
    enum Tx { TX_NONE, TX_KEY, TX_VOICE };

    QmxRadio();
    ~QmxRadio() override;

    /// Open the CAT port now (throws IoError); everything else is threaded.
    ///
    /// tty is found automatically when empty. audio_in / audio_out are
    /// GStreamer element descriptions replacing the QMX's own sound card.
    void open(const std::string &tty = "", const std::string &audio_in = "",
              const std::string &audio_out = "");
    void close() override;
    void set_rate(int) override {}
    void tx_clear() override {}
    std::string label() const override { return label_; }

    Mode mode() const override { return mode_; }
    void set_mode(Mode m) override { mode_ = m; }
    double mic_gain() const override { return mic_gain_; }
    void set_mic_gain(double gain) override { mic_gain_ = gain; }

    void send_mic(const float *samples, size_t n) override;
    /// `KD1;` / `KD0;` written at once, not in the radio's thread, so the
    /// timing of a paddle is kept; `RX;` follows once the key has been up a while.
    bool cw_key(bool down) override;

    bool usb_tx_audio = true;              // tell the radio to transmit the audio we send it
    /// Correct the I/Q balance (dsp::IqBalance): the weaker copy of every
    /// signal on the other side of the scope's centre.
    std::atomic<bool> iq_balance{true};
    /// What the correction has found: the copy's level against its signal, dB.
    std::atomic<double> image_db{NAN};
    /// Start where the radio is: when a session begins (connecting, and again
    /// after the radio was unplugged or switched off), VFO A and the mode are
    /// read from it (and told through on_panel) instead of being set from
    /// rx_freq.
    bool start_at_radio = false;
    /// See Radio::radio_leads for what holds until the panel has done so.

    // ---- RIT and SWR protection, as the radio reports them
    std::atomic<int> rit{0};               // Hz, set at the radio
    std::atomic<bool> rit_on{false};
    /// High SWR has locked the transmitter (SR1;) until reset_swr().
    std::atomic<bool> swr_locked{false};
    void reset_swr() { reset_swr_ = true; }

    // ---- CW text sent by the radio's own keyer (KY)
    /// Queue text (see qmx::cw_text); false if nothing in it can be sent.
    bool send_cw(const std::string &text);
    /// Drop what is queued and stop the radio sending.
    void stop_cw();
    /// Text queued here or still in the radio's buffer.
    std::atomic<bool> cw_sending{false};
    /// The radio's keyer speed (KS), sent whenever it changes; 0 leaves it alone.
    std::atomic<int> cw_wpm{0};
    /// Text just handed to the radio's keyer, which sends it at `wpm` after
    /// what it already has (for a sidetone made here). From the radio's
    /// thread; set before the radio is opened.
    std::function<void(const std::string &text, int wpm)> on_cw;

    // ---- a key or paddle plugged into the radio itself
    /// The radio's own keying, element by element (for a sidetone made here):
    /// key down or up, taking effect at time `at` (monotonic(), a little
    /// ahead: see QmxRadio::pause). Only while `watch_key`, in CW, and not
    /// for what was keyed from here (cw_key, send_cw, TRANSMIT). From the
    /// radio's thread; set before the radio is opened.
    std::function<void(bool down, double at)> on_key;
    /// Ask the radio whether it is keyed (`TQ;`) every couple of
    /// milliseconds while in CW, for on_key.
    std::atomic<bool> watch_key{false};
    /// Tell key down as soon as the radio shows it, not 10 ms later: the
    /// sidetone starts that much sooner, and every element is 10 ms longer
    /// in it than it was sent (see QmxRadio::pause).
    std::atomic<bool> key_prompt{false};

    // ---- jobs with the CAT port to themselves
    struct Cat {
        qmx::Query query;                  // "XX...;" -> reply without "XX", nothing on ?; / silence
        std::function<void(const std::string &)> set;   // commands answering nothing
    };
    /// Run `job` in the radio's thread while it receives and has no CW to
    /// send, again for as long as it returns true, a few calls at a time. Jobs
    /// still waiting when the radio goes are dropped: run `gone` then, if set.
    void post(std::function<bool(Cat &)> job, std::function<void()> gone = nullptr);

    /// A second-order filter section (the high-pass on I and on Q).
    struct Biquad {
        struct Coef { double b0, b1, b2, a1, a2; };
        double z1 = 0.0, z2 = 0.0;
        double run(const Coef &c, double x)
        {
            const double y = c.b0 * x + z1;
            z1 = c.b1 * x - c.a1 * y + z2;
            z2 = c.b2 * x - c.a2 * y;
            return y;
        }
    };

    // For the tests: what the radio's thread is doing.
    std::atomic<int64_t> sent_freq{-1};    // last frequency sent to the radio, -1 = none yet
    std::atomic<int> tx_state{TX_NONE};
    bool has_tx_audio();

private:
    void run();
    void session();
    void open_port();
    void write(const std::string &text);
    bool token(double deadline, std::string &tok);
    void set(const std::string &text);
    void trace(const std::string &cmd, const std::string *reply = nullptr);
    std::map<std::string, std::string> traced_;   // RIGFACE_CAT_LOG: the last answer to each query
    std::optional<std::string> query(const std::string &cmd);
    void on_audio(std::vector<cfloat> &&iq);
    std::string start_iq();
    void stop_iq();
    void begin_tx(bool carrier);
    void end_tx();
    void read_lo();
    void follow_panel(double now);
    void take_radio_vfo();
    void follow(double now, std::optional<long long> f, std::optional<long long> md);
    void follow_split(double now, bool on);
    void follow_vfo(double now, bool b, int64_t freq);
    void switch_vfo(bool b);
    std::string vfo_cmd(int64_t freq) const;
    std::string other_cmd(int64_t freq) const;
    std::string simplex_cmd() const;
    void read_status(double now);
    void keyed(double now, bool tx);
    void feed_cw(double now);
    void run_jobs();
    void drop_jobs();
    void read_power();
    void key_hang(double now);
    void pause(double secs);
    void radio_key(bool down, double at);
    bool radio_key_ = false;               // the radio's own key, as last told to on_key

    std::mutex write_lock_;                // the port: radio thread and cw_key()
    std::atomic<bool> key_down_{false};    // keyed by cw_key()
    std::atomic<bool> key_rx_{false};      // ... and RX; not yet sent since
    std::atomic<double> key_up_at_{0.0};

    std::atomic<Mode> mode_{Mode::USB};
    std::atomic<double> mic_gain_{4.0};
    std::string label_;
    std::string audio_in_, audio_out_;

    std::atomic<bool> alive_{false};
    std::thread thread_;
    int fd_ = -1;
    std::string buf_;
    bool dirty_ = false;                   // set commands sent since the last reply we matched
    bool restore_mode_ = false;
    std::optional<Mode> sent_mode_;
    double t_set_ = 0.0;
    bool need_lo_ = true;
    bool has_pl_ = true;
    int64_t sent_other_ = -1;              // last frequency sent to the VFO not received on: the
                                           // transmit frequency (VFO B) in split, -1 = not known
    bool split_ = false;                   // split: transmitting elsewhere
    bool split_b_ = false;                 // ... on VFO B (FB, FT2): same band only
    bool has_ft_ = true;                   // the radio takes FT1 and FT2; false: VFO A only,
                                           // moved to the transmit frequency for each over
    bool check_ft_ = false;                // read FT back once to find out
    std::optional<bool> radio_split_;      // split as IF; last said, receiving
    double t_ft_ = 0.0;                    // when FT was last sent
    int ft_tries_ = 0;                     // FT sent again since the radio did not follow
    bool on_b_ = false;                    // the radio is on VFO B (FT1, or switched there itself):
                                           // rx_freq is FB
    int vfo_tries_ = 0;                    // FT sent again since the radio is on the other VFO
    std::optional<bool> radio_b_;          // receiving on VFO B, as IF; last said
    bool tx_moved_ = false;                // VFO A is on the transmit frequency for this over
    double t_hw_ = 0.0;                    // last time IF / TQ said keyed at the radio
    bool has_if_ = true;                   // the radio answers IF; else TQ; and FA; MD;
    bool has_sr_ = true;                   // ... SR;
    bool refused_ = false;                 // the last query was answered '?;'
    double t_sr_ = 0.0;
    std::atomic<bool> reset_swr_{false};
    int sent_wpm_ = 0;

    std::mutex cw_lock_;
    std::string cw_q_;                     // not yet handed to the radio
    bool cw_in_radio_ = false;             // handed over, and the radio not yet idle
    std::atomic<bool> cw_stop_{false};
    double t_ky_ = 0.0;
    double ky_done_ = 0.0;                 // when the radio should have sent what it was given
    double t_cw_active_ = 0.0;             // last chunk handed over, or transmitting

    std::mutex job_lock_;
    std::deque<std::pair<std::function<bool(Cat &)>, std::function<void()>>> jobs_;
    double last_ok_ = 0.0;
    std::atomic<double> last_iq_{0.0};
    std::unique_ptr<IQIn> iq_;
    std::vector<cfloat> pend_;             // I/Q not yet handed on (GStreamer thread)
    Biquad hp_i_[2], hp_q_[2];             // the high-pass on I and Q
    dsp::IqBalance balance_{qmx::RATE};
    std::atomic<double> t_moved_{0.0};     // when the frequency or mode last changed (as t_set_)
    float iq_peak_ = 0.0f;                 // largest sample since the last block went on

    std::mutex out_lock_;                  // the two below: radio thread and microphone thread
    std::shared_ptr<AudioOut> out_;
    double env_ = 0.1;
};

}  // namespace rigface
