// The parts of the Hamlib backend (hamlib.h) that need no socket and no sound
// card, so the tests and the fuzzer can run them: the client side of the
// rigctld protocol, what `\dump_state` says about the rig, and the turning of
// a receiver's audio back into I/Q.
//
// The protocol is rigctld's text one, in its extended form: a command sent as
// `+f` is answered by a line naming it, lines of `Name: value` (or bare
// values) and a last line `RPRT n`, n being 0 or a negative Hamlib error. That
// last line is what makes the answers safe to read: without it there is no
// telling where the reply to `\dump_state` ends.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "radio.h"

namespace rigface::hamlib {

constexpr int PORT = 4532;                 // rigctld's own default
constexpr int RATE = 48000;
constexpr int BLOCK = 1024;                // samples handed to the DSP at a time
constexpr size_t MAX_LINE = 4096;          // a longer line from rigctld is not one
constexpr size_t MAX_LINES = 400;          // ... nor a longer reply

/// The connection, a line at a time. Both throw IoError once it is gone.
struct Link {
    virtual ~Link() = default;
    virtual void send(const std::string &text) = 0;
    /// The next line, without its end; false if none came within `timeout` seconds.
    virtual bool line(std::string &out, double timeout) = 0;
    /// Forget what has arrived and was not asked for.
    virtual void drain() {}
};

struct Reply {
    int code = -1;                         // 0, or Hamlib's error (negative)
    std::vector<std::string> values;       // what followed "Name: ", or the bare line
    bool ok() const { return code == 0; }
    /// The first value as a number, if the command went well and it is one.
    std::optional<double> num() const;
    std::string text() const { return ok() && !values.empty() ? values[0] : std::string(); }
};

/// `hamlib`, `hamlib:host`, `hamlib:host:port`, `hamlib:[::1]:4532` without
/// the `hamlib:`: host (localhost if empty) and port (PORT if none or bad).
struct Target {
    std::string host = "localhost";
    int port = PORT;
    std::string text() const;
    /// This machine itself, as far as the name tells.
    bool local() const;
};
Target parse_target(const std::string &text);

/// What `\dump_state` tells of the rig that the panel can use.
struct State {
    uint64_t modes = 0;                    // Hamlib's mode bits, of all receive ranges
    int64_t freq_lo = 0, freq_hi = 0;      // Hz, over all receive ranges
    double max_power = 0.0;                // watts, the highest of the transmit ranges
    uint64_t get_func = 0, set_func = 0, get_level = 0, set_level = 0;
};
/// From the lines of the reply; nothing if they are not a `\dump_state`.
std::optional<State> parse_state(const std::vector<std::string> &lines);
/// What the panel is to show for such a rig.
Caps caps(const State &state);
/// For a rig that says nothing of itself.
Caps caps();

// Hamlib's bits, as in rig.h
constexpr uint64_t MODE_AM = 1, MODE_CW = 2, MODE_USB = 4, MODE_LSB = 8, MODE_FM = 32,
                   MODE_CWR = 128, MODE_PKTUSB = 1 << 11;
constexpr uint64_t LEVEL_CWPITCH = 1ull << 11, LEVEL_SWR = 1ull << 28, LEVEL_STRENGTH = 1ull << 30,
                   LEVEL_RFPOWER_METER = 1ull << 32, LEVEL_RFPOWER_METER_WATTS = 1ull << 39;

/// Hamlib's name of a mode -> ours; nothing for one the panel has not (RTTY, PKTLSB ...).
std::optional<Mode> mode_of(const std::string &name);
/// Ours -> Hamlib's. DIGI is PKTUSB where the rig has it (`modes`), else USB.
const char *mode_name(Mode m, uint64_t modes);

/// The commands the backend uses, over a Link.
class Client {
public:
    explicit Client(Link &link, double timeout = 3.0) : link_(link), timeout_(timeout) {}

    /// Send `cmd` (a command's long name and its arguments: "set_freq 7074000")
    /// and read its reply. Throws IoError if the
    /// connection is gone, rigctld does not answer in time, or what it
    /// answers is no reply.
    Reply ask(const std::string &cmd);

    /// `\chk_vfo`: true if rigctld was started with --vfo, where every command
    /// wants a VFO named and none of these would be understood.
    bool vfo_mode();
    /// \dump_state: what the rig can do, if rigctld says it in a form we know.
    std::optional<State> state();
    std::string info();                    // get_info

    std::optional<int64_t> freq();         // get_freq
    bool set_freq(int64_t hz);             // set_freq
    /// get_mode: the mode's name as Hamlib has it.
    std::optional<std::string> mode();
    /// set_mode: keeping the rig's filter (passband -1), or with its usual one (0)
    /// for a rigctld that does not know -1.
    bool set_mode(const std::string &name);
    std::optional<bool> ptt();             // get_ptt; nothing if the rig cannot tell
    bool set_ptt(bool on);                 // set_ptt
    std::optional<bool> split();           // get_split_vfo
    bool set_split(bool on);               // set_split_vfo, transmitting on VFO B
    bool set_split_freq(int64_t hz);       // set_split_freq
    std::optional<double> level(const char *name);   // get_level

private:
    Link &link_;
    double timeout_;
    bool keep_filter_ = true;
};

/// Audio as a receiver in `mode` gives it -> the I/Q that the panel's own
/// receiver, in the same mode and tuned to the centre, turns back into that
/// audio. So a rig that hands over audio only is shown and heard through
/// everything the panel has (filters, noise reduction, notch, the scope over
/// the rig's passband) with nothing in the DSP knowing of it.
///
/// Single sideband: the analytic signal (the audio at +f only), mirrored for
/// LSB. CW the same, moved down by the rig's pitch: the note of a station on
/// the dial lands in the centre, where the panel's CW receiver expects it. AM
/// and FM: a carrier modulated anew with the audio.
class Remod {
public:
    Remod();
    /// `pitch`: the rig's CW pitch, Hz (CW only).
    void process(const float *audio, size_t n, Mode mode, int pitch, std::vector<cfloat> &out);

private:
    static constexpr size_t TAPS = 511;    // the low-pass that leaves one side of the spectrum
    std::vector<float> h_;
    std::vector<cfloat> ring_;             // the audio, moved down by a quarter of the rate
    size_t at_ = 0;
    uint64_t n_ = 0;
    double cw_phase_ = 0.0, fm_phase_ = 0.0;
};

}  // namespace rigface::hamlib
