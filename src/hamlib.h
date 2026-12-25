// Any rig that Hamlib drives, through a running rigctld.
//
// RigFace does not link Hamlib: it is a client of `rigctld`, the daemon that
// comes with it, over TCP (hamlib_ctl.h has the protocol). The user starts
// rigctld for their rig (`rigctld -m 3073 -r /dev/ttyUSB0 -t 4534`, say) and
// gives the panel `hamlib:localhost:4534` as the radio's address.
//
// Such a rig is a whole radio of its own, and the panel is its remote front:
//
//  - frequency, mode, PTT and split go to the rig; tuning and mode changes
//    made at the rig come back (polled), and a session starts where the rig is;
//  - there is no I/Q. If a sound device carrying the rig's receive audio is
//    named (its USB codec, or a sound card wired to it), that audio is turned
//    back into I/Q (hamlib::Remod) so the panel's receiver, filters and scope
//    work on it: the scope then shows the rig's passband, a few kHz wide.
//    Without one the panel controls the rig and shows its meters, silently;
//  - the S-meter is the rig's own (level STRENGTH), and so are the power and
//    SWR meters while transmitting, where the rig reads them;
//  - voice and data transmit audio is played into a second sound device, if
//    one is named, with PTT keyed through rigctld; TUNE sends a tone there.
//    CW keying and transmit power are left to the rig.
#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "audio.h"
#include "hamlib_ctl.h"
#include "radio.h"

namespace rigface {

class HamlibRadio : public Radio {
public:
    HamlibRadio();
    ~HamlibRadio() override;

    /// Connect to rigctld at `target` (see hamlib::parse_target) and ask what
    /// the rig can do: `caps` are set from it. Throws IoError if there is no
    /// rigctld there. audio_in / audio_out: GStreamer element descriptions of
    /// the devices carrying the rig's receive and transmit audio; empty for none.
    void open(const std::string &target, const std::string &audio_in = "",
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

    /// The CW pitch to take the rig to have if it does not tell (level
    /// CWPITCH): the panel's own.
    std::atomic<int> cw_pitch{600};

    // For the tests: what the radio's thread is doing.
    std::atomic<int64_t> sent_freq{-1};    // the rig's frequency as last set or read, -1 = none yet
    std::atomic<bool> keyed{false};        // PTT is on through rigctld

private:
    class Tcp;
    void run();
    void session();
    std::unique_ptr<Tcp> dial();
    void take_rig();
    void push(double now);
    void watch_ptt(double now);
    void follow(double now);
    void meters(double now);
    std::optional<double> read(uint64_t bit, const char *name);
    void begin_tx();
    void end_tx();
    void start_audio();
    void stop_audio();
    void on_audio(const float *samples, size_t n);
    void fill(double now);
    void tone(double now);

    hamlib::Target target_;
    std::string label_;
    std::string audio_in_, audio_out_;
    std::atomic<Mode> mode_{Mode::USB};
    std::atomic<double> mic_gain_{4.0};

    std::atomic<bool> alive_{false};
    std::thread thread_;
    std::unique_ptr<Tcp> link_;            // the radio's thread only, once it runs
    std::unique_ptr<hamlib::Client> ctl_;
    hamlib::State state_;
    uint64_t levels_ = 0;                  // the levels still worth asking for

    std::optional<Mode> sent_mode_;        // the panel's mode that the rig was last put in, or said
    std::string rig_mode_;                 // ... and its name there
    int rig_pitch_ = 0;                    // the rig's CW pitch if it tells, Hz
    std::atomic<int> pitch_{600};          // ... or the panel's: what the audio is moved by
    bool has_ptt_ = true;                  // the rig says whether it transmits
    bool split_ok_ = true;                 // rigctld takes split; false: retune for each over
    bool rig_split_ = false;               // split as last set there
    int64_t sent_tx_ = -1;                 // the transmit frequency as last set there
    bool tx_moved_ = false;                // the rig is on the transmit frequency for this over
    double t_set_ = 0.0;                   // when something was last sent to the rig
    double t_rx_ = 0.0;                    // when the last over ended
    double t_poll_ = 0.0, t_ptt_ = 0.0, t_meter_ = 0.0;
    int meter_turn_ = 0;

    std::unique_ptr<MicIn> in_;            // the rig's receive audio
    std::mutex in_lock_;                   // the three below: GStreamer thread and the radio's
    hamlib::Remod remod_;
    std::vector<cfloat> pend_;
    std::atomic<double> last_audio_{0.0};  // when receive audio last came
    double t_fill_ = 0.0;                  // up to when silence has been handed on

    std::mutex out_lock_;                  // the two below: radio thread and microphone thread
    std::shared_ptr<AudioOut> out_;
    double env_ = 0.1;
    double tone_until_ = 0.0, tone_phase_ = 0.0;
};

}  // namespace rigface
