// Receive and transmit DSP, 48 kHz audio.
#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "radio.h"

namespace rigface::dsp {

constexpr int FS = 48000;
constexpr int NFFT = 4096;
constexpr double CW_PITCH = 600.0;          // default; Receiver::cw_pitch sets it
constexpr int CW_PITCH_MIN = 300, CW_PITCH_MAX = 1000;

enum class Agc { FAST, MID, SLOW, OFF };
inline constexpr Agc AGCS[] = {Agc::FAST, Agc::MID, Agc::SLOW, Agc::OFF};
const char *agc_name(Agc a);
std::optional<Agc> agc_from(const std::string &name);

/// In-place complex FFT of a fixed power-of-two length.
class Fft {
public:
    explicit Fft(size_t n);
    size_t size() const { return n_; }
    void forward(cfloat *x) const { run(x, false); }
    void inverse(cfloat *x) const { run(x, true); }   // scaled by 1/n

private:
    void run(cfloat *x, bool inverse) const;
    size_t n_;
    std::vector<uint32_t> rev_;
    std::vector<cfloat> tw_;
};

/// A complex FIR passing lo..hi Hz (relative to the carrier), ready to apply.
struct Taps;
std::shared_ptr<const Taps> bandpass(double lo, double hi);

/// Protocol-1 receive payload (I24 Q24 mic16, big-endian) -> complex samples.
std::vector<cfloat> unpack_iq(const uint8_t *raw, size_t nbytes);

/// Impulse noise blanker on the wideband I/Q, ahead of the channel filter.
///
/// A sample whose magnitude jumps above `threshold` x the running mean is an
/// impulse (ignition, electric fence, lightning crash); it and 125 us either
/// side of it are set to zero. The signal is delayed by those 125 us so the
/// blanking can start before the impulse. The mean adapts within a few ms to
/// a real step in level, so a strong signal is blanked only for that long.
class NoiseBlanker {
public:
    /// level 1..3: blank more and more readily.
    void process(std::vector<cfloat> &iq, int rate, int level);
    void reset();
    long blanked = 0;                       // samples blanked so far

private:
    int rate_ = 0;
    std::vector<cfloat> delay_;             // the last `delay_.size()` samples
    size_t pos_ = 0;
    double mean_ = 0.0;                     // running mean magnitude
    size_t hang_ = 0;                       // output samples still to blank
    size_t run_ = 0;                        // samples blanked without a break
};

/// Spectral subtraction noise reduction on demodulated audio at 48 kHz.
///
/// 512-point frames (94 Hz bins) at 50% overlap with a square-root Hann
/// window, so the frames add back up exactly. Each bin's noise is estimated by
/// minimum statistics: the lowest its smoothed power has been in the last
/// second, scaled up by the bias of such a minimum. Speech, keyed CW and data
/// tones come and go within that second, so they stand clear of it; a carrier
/// held longer is taken as noise. Each bin is scaled by a Wiener gain on a
/// decision-directed a priori SNR, with a floor that keeps a little noise:
/// a noise peak lasting one frame does not open a bin, so no "musical" ticks.
class NoiseReduction {
public:
    static constexpr int FRAME = 512;
    static constexpr int HOP = FRAME / 2;
    static constexpr int BINS = FRAME / 2 + 1;
    static constexpr int SUBWIN = 24;       // frames: 8 x 24 x 5.3 ms = 1 s of minima
    static constexpr int NSUB = 8;
    static constexpr double BIAS = 2.2;     // noise mean / its smoothed minimum, measured on white noise

    NoiseReduction();
    /// level 1..3: stronger. Returns as many samples as given, FRAME later.
    std::vector<float> process(const std::vector<float> &a, int level);
    void reset();
    /// The noise estimate per bin (for the tests).
    double noise(int bin) const;

private:
    void frame(int level);

    std::vector<float> win_;
    std::vector<float> frame_;              // the analysis window's samples
    std::vector<float> pend_;               // input not yet in a frame
    std::vector<float> acc_;                // overlap-add accumulator
    std::vector<float> out_;                // finished output
    std::vector<double> power_;             // last frame's cleaned power per bin
    std::vector<double> smooth_, gain_;
    std::vector<double> cur_min_;           // this sub-window's minimum per bin
    std::vector<double> mins_;              // NSUB x BINS earlier sub-window minima
    int frames_ = 0;
    bool primed_ = false;
};

/// Automatic notch on demodulated audio at 48 kHz: a 32-tap normalised LMS
/// predictor (an adaptive line enhancer) fed the audio from 1 ms earlier.
/// A steady tone is still the same tone 1 ms later, so the predictor learns
/// it and subtracting the prediction removes it; speech and noise have
/// changed by then and pass. The taps are 3 samples apart, so the 32 of them
/// span 2 ms at an effective 16 kHz (the audio is well under 8 kHz wide).
/// A carrier is gone within about 50 ms of appearing.
class AutoNotch {
public:
    static constexpr int TAPS = 32;
    static constexpr int SPACING = 3;
    static constexpr int DELAY = 48;        // samples: 1 ms
    static constexpr double MU = 0.005;     // normalised step size
    static constexpr double LEAK = 1e-5;    // pulls unused taps back to zero

    AutoNotch();
    void process(std::vector<float> &a);
    void reset();

private:
    static constexpr size_t RING = 256;     // > DELAY + SPACING * (TAPS - 1)
    std::vector<float> ring_;
    size_t pos_ = 0;
    std::vector<double> w_;
};

/// Audio peak filter for CW: a peaking biquad (RBJ cookbook) that lifts a
/// narrow band at the CW pitch by GAIN_DB and leaves the rest of the passband
/// as it was. A weak signal on the pitch stands out of the noise without the
/// long ringing of a brick-wall filter that narrow.
class PeakFilter {
public:
    static constexpr double GAIN_DB = 12.0;
    void set(double hz, double q, double gain_db = GAIN_DB);
    void process(std::vector<float> &a);
    void reset();
    /// Gain at `hz`, linear (for the tests).
    double response(double hz) const;

private:
    double b0_ = 1, b1_ = 0, b2_ = 0, a1_ = 0, a2_ = 0;
    double z1_ = 0, z2_ = 0;
};

/// APF level 1..3 -> its Q: wide, medium, narrow.
double apf_q(int level);

/// I/Q balance for a radio whose I and Q do not quite match in gain and phase
/// (a QMX's sound card): every signal then has a weaker copy at the same
/// distance on the other side of the centre, z = x + a conj(x). The copy is as
/// correlated with the signal as can be, which noise and unrelated signals on
/// the two sides are not: `a` is that correlation, followed over a few seconds,
/// and the output is z - a conj(z).
///
/// Two things are left out of the estimate, as either would pull `a` far off:
/// - pairs of bins about as strong as each other: a tone picked up after the
///   mixer (in I or Q alone), not a signal and its copy;
/// - steady carriers: a QMX's own spurs come with copies 20 to 26 dB down that
///   have nothing to do with the balance of what the antenna brings (36 to 43
///   dB, measured on the air), and one of them is often the strongest thing
///   there. A spur is as steady as a line can be; speech, CW and FT8 are not.
class IqBalance {
public:
    explicit IqBalance(int rate = 48000);
    void reset();
    /// In place. learn = false: correct with the estimate there is, and leave
    /// it alone (the radio is being tuned: nothing is steady then).
    void process(cfloat *x, size_t n, bool learn = true);
    cfloat coef() const { return a_; }

    static constexpr int N = 1024;

private:
    void estimate();
    int rate_;
    std::vector<cfloat> buf_;               // the frame being collected
    std::vector<float> win_;
    std::vector<double> mean_, mean2_;      // each bin's power and its square, over 0.7 s
    bool learn_ = true;
    int frames_ = 0;                        // since reset(): nothing is known to be steady at first
    double num_re_ = 0.0, num_im_ = 0.0, den_ = 0.0;
    double seen_ = 0.0;                     // signal power the estimate rests on, over the noise
    cfloat a_{0.0f, 0.0f};
};

/// The strongest signal in [lo, hi] Hz from the centre of a DC-centred power
/// spectrum spanning `rate` Hz (as Receiver::spectrum() lays it out), refined
/// to a fraction of a bin by fitting a parabola to the log power around it.
/// Only local maxima count, so the skirt of a stronger signal outside the
/// window is not taken for one inside it. Empty if nothing stands `min_snr_db`
/// above the median of the bins around it.
std::optional<double> find_peak(const std::vector<float> &power, int rate, double lo, double hi,
                                double min_snr_db = 10.0);

class Receiver {
public:
    Receiver();

    // Settings; safe to change from another thread while process() runs.
    std::atomic<Agc> agc{Agc::MID};
    /// Transmitting, or just back from it: the AGC keeps the gain it had. What
    /// the receiver hears meanwhile (the transmitter, the click of the radio
    /// switching back) would turn it down for seconds afterwards.
    std::atomic<bool> hold{false};
    std::atomic<float> volume{0.3f};
    /// Also keep each block at a fixed level, whatever the volume, in `line`:
    /// what a program decoding the audio is given.
    std::atomic<bool> line_out{false};
    std::vector<float> line;                // the block process() last returned (DSP thread)
    std::atomic<bool> iq_swap{false};
    std::atomic<double> offset{0.0};        // Hz from the centre of the I/Q to the tuned frequency
    /// Hz either side of the centre of the I/Q with nothing in it (a QMX's I
    /// and Q are high-passed, see QmxRadio::on_audio): spectrum() shows the
    /// noise next to it there instead of a hole. 0: the spectrum as it is.
    std::atomic<int> centre_fill{0};
    std::atomic<int> nb{0};                 // noise blanker level, 0 = off, 1..3
    std::atomic<int> nr{0};                 // noise reduction level, 0 = off, 1..3
    std::atomic<bool> anf{false};           // automatic notch (not in CW or FM)
    std::atomic<int> apf{0};                // audio peak filter level, 0 = off, 1..3 (CW only)
    std::atomic<int> cw_pitch{int(CW_PITCH)};   // Hz: the tone a signal on the dial makes in CW
    /// Squelch: the audio is cut while the power in the passband is under
    /// this, dBFS (as level_dbfs), and for SQUELCH_HANG after it last was not.
    /// SQUELCH_OFF: never. The level is taken over long enough for the noise
    /// in the passband to be steady (longer for a narrow filter), and a
    /// signal well above it opens the squelch within a block, before its
    /// first sound: the audio comes out a block later than it was measured.
    std::atomic<double> squelch{SQUELCH_OFF};
    static constexpr double SQUELCH_OFF = -1000.0;
    static constexpr double SQUELCH_HANG = 0.6;     // seconds
    void set_mode(Mode mode, double lo, double hi);
    Mode mode() const;

    // Status.
    std::atomic<int> rate{0};
    std::atomic<double> level_dbfs{-140.0};  // passband power, for the S-meter
    std::atomic<bool> squelched{false};      // the squelch is closed

    /// What the noise in a passband `width` Hz wide comes to, dBFS as
    /// level_dbfs has it, going by a spectrum() of the whole I/Q, `rate` Hz
    /// wide: its lower quartile, which signals here and there do not move.
    static double noise_dbfs(const std::vector<float> &spectrum, int rate, double width);

    /// Power spectrum, linear, NFFT bins, DC centred; 1.0 = full scale.
    /// Called from the GUI thread.
    std::vector<float> spectrum() const;

    /// One block of I/Q at `rate` -> audio at 48 kHz (DSP thread).
    std::vector<float> process(int rate, std::vector<cfloat> iq);

private:
    void set_rate(int rate);
    std::vector<float> run_agc(std::vector<float> a);

    mutable std::mutex ring_lock_;
    std::vector<cfloat> ring_;
    std::vector<float> win_;
    double wsum2_;

    mutable std::mutex cfg_lock_;
    Mode mode_ = Mode::USB;
    std::shared_ptr<const Taps> taps_;

    std::vector<cfloat> ch_tail_;
    std::vector<float> dec_;
    std::vector<cfloat> dec_tail_;
    long n_ = 0;                            // BFO sample counter
    double mix_ = 0.0;                      // phase of the offset mixer
    cfloat fm_last_{1.0f, 0.0f};
    double fm_lp_ = 0.0;
    double am_dc_ = 0.0;
    double env_ = 1e-6;
    double gain_ = 1.0;
    std::optional<std::vector<float>> prev_;
    NoiseBlanker nb_;
    NoiseReduction nr_;
    AutoNotch anf_;
    PeakFilter apf_;
    int nb_on_ = 0, nr_on_ = 0;              // the levels the last block ran with
    bool anf_on_ = false;
    int apf_on_ = 0, apf_pitch_ = 0;
    double sq_width_ = 2900.0;              // the passband's width, Hz (under cfg_lock_)
    double sq_power_ = 0.0;                 // the passband's power, smoothed for the squelch
    double sq_open_ = 0.0;                  // seconds the squelch still hangs open
    float sq_gain_ = 1.0f;                  // 0 closed .. 1 open, as the last block ended
    float sq_from_ = 1.0f, sq_to_ = 1.0f;   // this block's ramp
    void gate(std::vector<float> &a, bool with_line);
};

/// Microphone audio (48 kHz float) -> packed Protocol-1 TX samples.
///
/// It also keeps what an operator driving an external amplifier wants to see:
/// how hard the DAC is driven (the I/Q envelope's peak) and how far the ALC
/// pulled the microphone gain back, and the last NFFT samples it produced for
/// a spectrum of the transmitted signal.
class Transmitter {
public:
    static constexpr double CEILING = 0.9;  // the ALC's limit, of DAC full scale

    Transmitter();
    void set_mode(Mode mode);
    Mode mode() const;
    std::atomic<double> mic_gain{4.0};
    /// Speech compressor for SSB, 0 (off) or level 1..3: the voice is turned
    /// up by COMP_DB[level] past the ALC's limit, the envelope of the
    /// sideband signal is clipped there (an "RF clipper": what it adds falls
    /// mostly outside the voice band, unlike clipped audio's harmonics) and
    /// the channel filter is run once more to take that off. The average
    /// power goes up by most of those dB, the peaks stay where they were.
    /// Not in DIGI, AM or FM. It delays the signal by a filter's length, 10 ms.
    std::atomic<int> comp{0};
    static constexpr double COMP_DB[] = {0.0, 6.0, 10.0, 15.0};
    /// The transmitted audio band in SSB, 0..2 (TX_BANDS): narrow for punch
    /// through noise, wide for how it sounds.
    void set_band(int band);
    int band() const;
    struct Band {
        const char *name;
        double lo, hi;                      // Hz of audio
    };
    static constexpr Band TX_BANDS[] = {{"NAR", 400, 2400}, {"MID", 300, 2700}, {"WIDE", 100, 3000}};
    static constexpr int TX_BAND_DEFAULT = 1;

    /// 8 bytes per sample: L, R, I, Q as big-endian int16.
    std::vector<uint8_t> process(const float *mic, size_t n);

    // Telemetry of the last block, from any thread.
    std::atomic<double> peak{0.0};          // envelope peak, of DAC full scale (0..CEILING)
    std::atomic<double> alc_db{0.0};        // gain reduction by the ALC, dB (0 = none)

    /// Record samples sent other than through process() (the TUNE carrier).
    void monitor(const cfloat *iq, size_t n);
    /// Power spectrum of the last NFFT samples sent, linear, DC centred, 1.0 =
    /// a full-scale carrier; 48 kHz wide. Any thread.
    std::vector<float> spectrum() const;

private:
    void record(const cfloat *iq, size_t n);   // under lock_

    mutable std::mutex lock_;
    Mode mode_ = Mode::USB;
    int band_ = TX_BAND_DEFAULT;
    std::shared_ptr<const Taps> taps_;
    std::vector<cfloat> tail_;
    std::vector<cfloat> comp_tail_;             // the compressor's filter
    bool comp_on_ = false;
    double env_ = 0.1;
    double out_env_ = 0.1;                      // the compressor's own limiter
    double phase_ = 0.0;
    std::vector<cfloat> ring_;              // the last NFFT samples sent
    size_t ring_pos_ = 0;
};

/// CW sidetone: a tone keyed on and off, for the speaker. Its edges are
/// raised cosines EDGE long, as a transmitter shapes its keying, so it does
/// not click.
///
/// The key's changes each carry a time, and take effect at the sample of that
/// time: what the tone sounds like does not depend on when render() happens to
/// be called, and text can be laid out ahead (keys()). key() and keys() from
/// any thread; render() from one.
class Sidetone {
public:
    static constexpr double EDGE = 0.005;   // seconds from silence to the full tone

    explicit Sidetone(int rate = 48000);
    std::atomic<int> pitch{int(CW_PITCH)};  // Hz
    std::atomic<float> level{0.2f};         // the tone's amplitude, of full scale

    /// Key down or up at time `at` (seconds on any one clock).
    void key(bool down, double at);
    /// Down at start + edges[0], up at start + edges[1], down at ... and so on.
    void keys(double start, const std::vector<double> &edges);
    /// Key up, now, and forget what was to come.
    void clear();
    /// The next n samples, the first of them at time t.
    void render(double t, float *out, size_t n);
    /// Silent, and nothing to come: render() would give zeros.
    bool idle() const { return idle_; }

private:
    const int rate_;
    mutable std::mutex lock_;
    std::deque<std::pair<double, bool>> events_;   // by time
    std::atomic<bool> idle_{true};
    bool down_ = false;
    double env_ = 0.0;                      // 0..1, along the edge
    double phase_ = 0.0;
    float gain_ = 0.0f;                     // follows `level`
};

}  // namespace rigface::dsp
