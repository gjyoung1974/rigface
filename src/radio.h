// What the radio backends (HpsdrRadio, QmxRadio, HamlibRadio) have in common.
#pragma once

#include <atomic>
#include <cmath>
#include <complex>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace rigface {

using cfloat = std::complex<float>;

/// DIGI is upper sideband for data modes (FT8, JS8Call...): flat transmit
/// audio, no microphone gain, and on the QMX its own DIGI mode (`MD6;`).
enum class Mode { LSB, USB, CW, AM, FM, DIGI };
inline constexpr Mode MODES[] = {Mode::LSB, Mode::USB, Mode::CW, Mode::DIGI, Mode::AM, Mode::FM};

/// Single sideband as the receiver and transmitter see it: DIGI is USB.
inline bool is_usb(Mode m) { return m == Mode::USB || m == Mode::DIGI; }

const char *mode_name(Mode m);
std::optional<Mode> mode_from(const std::string &name);

/// Seconds on a clock that never goes backwards.
double monotonic();

/// Python-style modulo: the result has the sign of `b`.
inline double pymod(double a, double b)
{
    double r = std::fmod(a, b);
    return (r != 0 && (r < 0) != (b < 0)) ? r + b : r;
}

/// A radio could not be opened or stopped answering; what() is for the status line.
struct IoError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct RadioInfo {
    std::string name;
    int version = 0;               // HPSDR firmware version byte, 0 if unknown
    std::string fw;                // firmware as text, when the radio says so itself
};

/// What a radio can do; the panel adapts to it.
struct Caps {
    const char *kind;
    std::vector<int> rates;
    std::vector<Mode> modes;
    int64_t freq_lo, freq_hi;
    bool has_rf_gain;              // false: not adjustable from here
    int rf_gain_lo, rf_gain_hi;
    bool has_drive;                // TX power is set from here
    double max_power;              // watts at full scale if power is measured, else 0
    double smeter_cal;             // dBm at ADC full scale with 0 dB RF gain
    /// The transmit signal is made by this program, and sent on a frequency
    /// of its own (HPSDR): the speech compressor, the transmit band and XIT.
    bool tx_dsp = false;

    bool has_mode(Mode m) const;
};

/// What the transmitter is sending, as the program generates it (HPSDR): for
/// a TX meter and a spectrum of the transmitted signal.
struct TxMonitor {
    double peak = 0.0;             // I/Q envelope peak, of DAC full scale
    double alc_db = 0.0;           // gain reduction by the ALC, dB
    double drive = 0.0;            // the drive level setting, 0..1
    /// The radio's own forward / reverse power sensors, 0..1 of their full
    /// scale; NaN if it does not report them (a Radioberry has none).
    double fwd_sensor = NAN, rev_sensor = NAN;
    std::vector<float> spectrum;   // linear power, DC centred, `rate` Hz wide
    int rate = 48000;
};

/// 'qmx', 'qmx:/dev/ttyACM0' or a serial device path -> {qmx = true, tty or ""};
/// 'hamlib', 'hamlib:host' or 'hamlib:host:port' -> {hamlib = true, what
/// follows the colon}: a rig behind Hamlib's rigctld (hamlib.h);
/// anything else is the network address of an HPSDR radio.
struct RadioAddr {
    bool qmx;
    std::string target;
    bool hamlib = false;
    bool operator==(const RadioAddr &o) const
    {
        return qmx == o.qmx && hamlib == o.hamlib && target == o.target;
    }
};
RadioAddr parse_radio(const std::string &addr);

/// One radio connection running in its own thread.
///
/// The settings (rx_freq .. tx_carrier, mode, mic gain) may be changed from
/// any thread at any time; the status fields are written by the radio's
/// thread. The callbacks must be set before the radio is opened.
class Radio {
public:
    virtual ~Radio() = default;

    Caps caps;

    // ---- settings
    std::atomic<int> rate{48000};
    std::atomic<int64_t> rx_freq{7100000};
    std::atomic<int64_t> tx_freq{7100000};
    /// Split, for a radio with a split of its own to switch (QMX): also when
    /// tx_freq is rx_freq. A tx_freq that differs is split whatever this says.
    std::atomic<bool> split{false};
    /// For a radio with two VFOs of its own to switch between (QMX): the panel
    /// is on VFO B, and the frequency its other VFO is on, which the radio's
    /// other VFO is kept on too while not in split (0: left as it is).
    std::atomic<bool> vfo_b{false};
    std::atomic<int64_t> other_freq{0};
    std::atomic<int> rf_gain{20};          // dB
    std::atomic<int> drive{0};             // 0..255
    std::atomic<bool> mox{false};
    std::atomic<bool> tx_carrier{false};   // send a steady carrier instead of tx audio

    virtual Mode mode() const = 0;
    virtual void set_mode(Mode m) = 0;
    virtual double mic_gain() const = 0;
    virtual void set_mic_gain(double gain) = 0;
    virtual void set_rate(int rate) = 0;
    /// The speech compressor's level (0: off, 1..3) and the transmitted audio
    /// band (dsp::Transmitter::TX_BANDS), for a radio with caps.tx_dsp.
    virtual void set_tx_audio(int /*comp*/, int /*band*/) {}

    // ---- status
    std::atomic<bool> streaming{false};
    std::atomic<bool> adc_overflow{false};
    std::atomic<int> if_offset{0};         // Hz from the centre of the I/Q to rx_freq
    std::atomic<double> fwd_power{NAN};    // measured watts / SWR while transmitting,
    std::atomic<double> swr{NAN};          // NaN when not known
    /// Transmitting because of the radio's own PTT, key or paddle, not `mox`.
    std::atomic<bool> hw_tx{false};
    /// The signal strength as the radio itself measures it, dBm; NaN for a
    /// radio whose S-meter is worked out here, from its I/Q.
    std::atomic<double> smeter_dbm{NAN};
    /// A radio that starts where it is tuned (its frequency and mode are read
    /// and told through on_panel, not set from rx_freq): set by it while what
    /// was read has yet to be taken up by whoever sets rx_freq, tx_freq, split
    /// and the mode. Until that is cleared (after storing the radio's values
    /// in them) none of those is sent to the radio: they may still hold where
    /// the panel was last, and the report through on_panel may be a while in
    /// reaching it.
    std::atomic<bool> radio_leads{false};

    /// Text for the status line when not streaming; empty if there is none.
    std::string error() const
    {
        std::lock_guard<std::mutex> g(text_lock_);
        return error_;
    }
    std::optional<RadioInfo> info() const
    {
        std::lock_guard<std::mutex> g(text_lock_);
        return info_;
    }
    virtual std::string label() const = 0;

    // ---- callbacks, from the radio's threads
    std::function<void(int rate, std::vector<cfloat> &&iq)> on_iq;
    /// Tuned at the radio itself: the new frequency and/or mode.
    std::function<void(std::optional<int64_t> freq, std::optional<Mode> mode)> on_panel;
    /// Split switched on or off at the radio itself; going on, the transmit
    /// frequency it has. `split` and tx_freq are already changed to match.
    std::function<void(bool on, std::optional<int64_t> tx)> on_split;
    /// The radio itself was switched to its other VFO (QMX: VFO mode A / B):
    /// which one it now receives and transmits on, that VFO's frequency, and
    /// the frequency the VFO it left is on (-1: not known). Also how a session
    /// that starts where the radio is tells both its VFOs, with the mode.
    /// Nothing is sent to the radio (radio_leads) until the panel has taken it.
    std::function<void(bool b, int64_t freq, int64_t left, std::optional<Mode> mode)> on_vfo;

    /// Microphone audio (48 kHz float) to be transmitted.
    virtual void send_mic(const float *samples, size_t n) = 0;
    /// Key down / up from a CW key read by this program (keyer::Paddle), from
    /// any thread; false if this radio cannot be keyed that way, or not now.
    virtual bool cw_key(bool) { return false; }
    /// What is being transmitted, if this radio's transmit signal is made
    /// here (HPSDR); with_spectrum: compute the spectrum too. GUI thread.
    virtual std::optional<TxMonitor> tx_monitor(bool /*with_spectrum*/) const { return std::nullopt; }
    virtual void tx_clear() = 0;
    virtual void close() = 0;

protected:
    void set_error(const std::string &text)
    {
        std::lock_guard<std::mutex> g(text_lock_);
        error_ = text;
    }
    void set_info(const std::optional<RadioInfo> &info)
    {
        std::lock_guard<std::mutex> g(text_lock_);
        info_ = info;
    }

private:
    mutable std::mutex text_lock_;
    std::string error_;
    std::optional<RadioInfo> info_;
};

}  // namespace rigface
