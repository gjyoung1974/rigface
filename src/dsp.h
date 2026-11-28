// Receive and transmit DSP, 48 kHz audio.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "radio.h"

namespace rigface::dsp {

constexpr int FS = 48000;
constexpr int NFFT = 4096;
constexpr double CW_PITCH = 600.0;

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
/// held longer is taken as noise. Each bin is scaled by a Wiener-like gain
/// with a floor that keeps a little noise rather than leave "musical" tones.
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
    std::vector<double> power_, smooth_, gain_;
    std::vector<double> cur_min_;           // this sub-window's minimum per bin
    std::vector<double> mins_;              // NSUB x BINS earlier sub-window minima
    int frames_ = 0;
    bool primed_ = false;
};

class Receiver {
public:
    Receiver();

    // Settings; safe to change from another thread while process() runs.
    std::atomic<Agc> agc{Agc::MID};
    std::atomic<float> volume{0.3f};
    std::atomic<bool> iq_swap{false};
    std::atomic<double> offset{0.0};        // Hz from the centre of the I/Q to the tuned frequency
    std::atomic<int> nb{0};                 // noise blanker level, 0 = off, 1..3
    std::atomic<int> nr{0};                 // noise reduction level, 0 = off, 1..3
    void set_mode(Mode mode, double lo, double hi);
    Mode mode() const;

    // Status.
    std::atomic<int> rate{0};
    std::atomic<double> level_dbfs{-140.0};  // passband power, for the S-meter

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
    int nb_on_ = 0, nr_on_ = 0;              // the levels the last block ran with
};

/// Microphone audio (48 kHz float) -> packed Protocol-1 TX samples.
class Transmitter {
public:
    Transmitter();
    void set_mode(Mode mode);
    Mode mode() const;
    std::atomic<double> mic_gain{4.0};

    /// 8 bytes per sample: L, R, I, Q as big-endian int16.
    std::vector<uint8_t> process(const float *mic, size_t n);

private:
    mutable std::mutex lock_;
    Mode mode_ = Mode::USB;
    std::shared_ptr<const Taps> taps_;
    std::vector<cfloat> tail_;
    double env_ = 0.1;
    double phase_ = 0.0;
};

}  // namespace rigface::dsp
