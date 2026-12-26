#include "dsp.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>

namespace rigface::dsp {

namespace {

constexpr int CH_TAPS = 1025;
constexpr size_t FIR_FFT = 4096;            // block length of the FFT convolution
constexpr double AGC_TARGET = 0.25;
constexpr double LINE_VOLUME = 0.3;        // Receiver::line: a normal listening level
constexpr double AGC_MAXGAIN = 1e5;
constexpr double TWO_PI = 2.0 * M_PI;

double agc_tau(Agc a)
{
    switch (a) {
    case Agc::FAST: return 0.15;
    case Agc::SLOW: return 2.5;
    default: return 0.6;
    }
}

/// Modified Bessel function of the first kind, order zero.
double bessel_i0(double x)
{
    double sum = 1.0, term = 1.0;
    for (int k = 1; k < 200; ++k) {
        term *= (x / 2.0) / k;
        sum += term * term;
        if (term * term < sum * 1e-17)
            break;
    }
    return sum;
}

/// Windowed-sinc low-pass with unity gain at DC. kaiser_beta < 0: Hamming window.
std::vector<double> firwin(int ntaps, double cutoff, double fs, double kaiser_beta = -1.0)
{
    std::vector<double> h(ntaps);
    const double c = cutoff / (fs / 2.0);
    const double alpha = (ntaps - 1) / 2.0;
    const double i0b = kaiser_beta >= 0 ? bessel_i0(kaiser_beta) : 1.0;
    double sum = 0.0;
    for (int n = 0; n < ntaps; ++n) {
        double m = n - alpha;
        double x = M_PI * c * m;
        double v = c * (x == 0.0 ? 1.0 : std::sin(x) / x);
        double w;
        if (kaiser_beta >= 0) {
            double r = alpha > 0 ? m / alpha : 0.0;
            w = bessel_i0(kaiser_beta * std::sqrt(std::max(0.0, 1.0 - r * r))) / i0b;
        } else {
            w = 0.54 - 0.46 * std::cos(TWO_PI * n / (ntaps - 1));
        }
        h[n] = v * w;
        sum += h[n];
    }
    for (double &v : h)
        v /= sum;
    return h;
}

const Fft &fir_plan()
{
    static const Fft plan(FIR_FFT);
    return plan;
}

}  // namespace

struct Taps {
    std::vector<cfloat> H;                  // spectrum of the taps, FIR_FFT long
};

namespace {

/// "valid" convolution of x (CH_TAPS - 1 + n samples) with the taps: n samples.
std::vector<cfloat> fir_valid(const Taps &taps, const std::vector<cfloat> &x)
{
    const size_t overlap = CH_TAPS - 1;
    const size_t hop = FIR_FFT - overlap;
    const size_t n = x.size() > overlap ? x.size() - overlap : 0;
    std::vector<cfloat> y(n);
    std::vector<cfloat> buf(FIR_FFT);
    const Fft &plan = fir_plan();
    for (size_t start = 0; start < n; start += hop) {
        size_t have = std::min(FIR_FFT, x.size() - start);
        std::copy(x.begin() + start, x.begin() + start + have, buf.begin());
        std::fill(buf.begin() + have, buf.end(), cfloat());
        plan.forward(buf.data());
        for (size_t i = 0; i < FIR_FFT; ++i) {
            float ar = buf[i].real(), ai = buf[i].imag();
            float br = taps.H[i].real(), bi = taps.H[i].imag();
            buf[i] = cfloat(ar * br - ai * bi, ar * bi + ai * br);
        }
        plan.inverse(buf.data());
        size_t count = std::min(hop, n - start);
        std::copy(buf.begin() + overlap, buf.begin() + overlap + count, y.begin() + start);
    }
    return y;
}

inline float clip1(double v)
{
    return static_cast<float>(std::max(-1.0, std::min(1.0, v)));
}

}  // namespace

const char *agc_name(Agc a)
{
    switch (a) {
    case Agc::FAST: return "FAST";
    case Agc::MID: return "MID";
    case Agc::SLOW: return "SLOW";
    case Agc::OFF: return "OFF";
    }
    return "MID";
}

std::optional<Agc> agc_from(const std::string &name)
{
    for (Agc a : AGCS)
        if (name == agc_name(a))
            return a;
    return std::nullopt;
}

// ---- FFT -----------------------------------------------------------------

Fft::Fft(size_t n) : n_(n), rev_(n), tw_(n / 2)
{
    int bits = 0;
    while ((size_t(1) << bits) < n)
        ++bits;
    for (size_t i = 0; i < n; ++i) {
        uint32_t r = 0;
        for (int b = 0; b < bits; ++b)
            if (i & (size_t(1) << b))
                r |= 1u << (bits - 1 - b);
        rev_[i] = r;
    }
    for (size_t k = 0; k < n / 2; ++k) {
        double a = -TWO_PI * k / n;
        tw_[k] = cfloat(static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a)));
    }
}

void Fft::run(cfloat *x, bool inverse) const
{
    for (size_t i = 0; i < n_; ++i)
        if (i < rev_[i])
            std::swap(x[i], x[rev_[i]]);
    for (size_t len = 2; len <= n_; len <<= 1) {
        const size_t half = len / 2, step = n_ / len;
        for (size_t i = 0; i < n_; i += len) {
            for (size_t k = 0; k < half; ++k) {
                const float wr = tw_[k * step].real();
                const float wi = inverse ? -tw_[k * step].imag() : tw_[k * step].imag();
                cfloat &a = x[i + k], &b = x[i + k + half];
                const float br = b.real() * wr - b.imag() * wi;
                const float bi = b.real() * wi + b.imag() * wr;
                b = cfloat(a.real() - br, a.imag() - bi);
                a = cfloat(a.real() + br, a.imag() + bi);
            }
        }
    }
    if (inverse) {
        const float s = 1.0f / n_;
        for (size_t i = 0; i < n_; ++i)
            x[i] *= s;
    }
}

// ---- filters and packing ---------------------------------------------------

std::shared_ptr<const Taps> bandpass(double lo, double hi)
{
    std::vector<double> h = firwin(CH_TAPS, (hi - lo) / 2.0, FS, 9.0);
    auto taps = std::make_shared<Taps>();
    taps->H.assign(FIR_FFT, cfloat());
    const double fc = (hi + lo) / 2.0;
    for (int n = 0; n < CH_TAPS; ++n) {
        double ph = TWO_PI * fc * (n - (CH_TAPS - 1) / 2.0) / FS;
        taps->H[n] = cfloat(static_cast<float>(h[n] * std::cos(ph)),
                            static_cast<float>(h[n] * std::sin(ph)));
    }
    fir_plan().forward(taps->H.data());
    return taps;
}

std::vector<cfloat> unpack_iq(const uint8_t *raw, size_t nbytes)
{
    const size_t n = nbytes / 8;
    std::vector<cfloat> iq(n);
    const float scale = 1.0f / 8388608.0f;
    for (size_t k = 0; k < n; ++k) {
        const uint8_t *a = raw + 8 * k;
        int32_t i = (int32_t(int8_t(a[0])) << 16) | (int32_t(a[1]) << 8) | a[2];
        int32_t q = (int32_t(int8_t(a[3])) << 16) | (int32_t(a[4]) << 8) | a[5];
        iq[k] = cfloat(i * scale, q * scale);
    }
    return iq;
}

// ---- noise blanker -----------------------------------------------------------

void NoiseBlanker::reset()
{
    rate_ = 0;
    delay_.clear();
    pos_ = 0;
    mean_ = 0.0;
    hang_ = run_ = 0;
}

void NoiseBlanker::process(std::vector<cfloat> &iq, int rate, int level)
{
    static const double THRESHOLD[] = {12.0, 8.0, 5.0};
    const double thr = THRESHOLD[std::clamp(level, 1, 3) - 1];
    if (rate != rate_) {
        reset();
        rate_ = rate;
        delay_.assign(std::max<size_t>(2, size_t(rate) / 8000), cfloat());   // 125 us
    }
    if (iq.empty())
        return;
    if (mean_ <= 0.0) {                     // start from this block's mean
        for (const cfloat &v : iq)
            mean_ += std::abs(v);
        mean_ = std::max(mean_ / double(iq.size()), 1e-12);
    }
    const size_t d = delay_.size();
    const double a = 1.0 / (0.02 * rate);   // 20 ms mean
    for (cfloat &v : iq) {
        const double mag = std::abs(v);
        if (mag > thr * mean_)
            hang_ = std::max(hang_, 2 * d);  // from d samples back to d ahead
        mean_ += a * (std::min(mag, thr * mean_) - mean_);   // an impulse barely moves it
        mean_ = std::max(mean_, 1e-12);
        const cfloat out = delay_[pos_];
        delay_[pos_] = v;
        pos_ = (pos_ + 1) % d;
        if (hang_ && run_ > size_t(rate) / 500) {
            // blanking for 2 ms is no impulse but a new level: take it as the mean
            double m = 0.0;
            for (const cfloat &x : delay_)
                m += std::abs(x);
            mean_ = std::max(m / double(d), 1e-12);
            hang_ = run_ = 0;
        }
        if (hang_) {
            --hang_;
            ++run_;
            ++blanked;
            v = cfloat();
        } else {
            run_ = 0;
            v = out;
        }
    }
}

// ---- noise reduction ---------------------------------------------------------

NoiseReduction::NoiseReduction() : win_(FRAME)
{
    for (int n = 0; n < FRAME; ++n)        // periodic Hann, square-rooted: analysis x synthesis = Hann
        win_[n] = static_cast<float>(std::sqrt(0.5 - 0.5 * std::cos(TWO_PI * n / FRAME)));
    reset();
}

void NoiseReduction::reset()
{
    frame_.assign(FRAME, 0.0f);
    pend_.clear();
    acc_.assign(FRAME, 0.0f);
    out_.assign(HOP, 0.0f);                 // so that a block's worth is always ready
    power_.assign(BINS, 0.0);
    smooth_.assign(BINS, 0.0);
    gain_.assign(BINS, 1.0);
    cur_min_.assign(BINS, HUGE_VAL);
    mins_.assign(size_t(NSUB) * BINS, HUGE_VAL);
    frames_ = 0;
    primed_ = false;
}

double NoiseReduction::noise(int bin) const
{
    double m = cur_min_[bin];
    for (int u = 0; u < NSUB; ++u)
        m = std::min(m, mins_[size_t(u) * BINS + bin]);
    return std::max(BIAS * m, 1e-20);
}

std::vector<float> NoiseReduction::process(const std::vector<float> &a, int level)
{
    pend_.insert(pend_.end(), a.begin(), a.end());
    size_t used = 0;
    while (pend_.size() - used >= size_t(HOP)) {
        std::copy(frame_.begin() + HOP, frame_.end(), frame_.begin());
        std::copy(pend_.begin() + used, pend_.begin() + used + HOP, frame_.begin() + HOP);
        used += HOP;
        frame(level);
    }
    pend_.erase(pend_.begin(), pend_.begin() + used);
    std::vector<float> y(a.size(), 0.0f);
    const size_t n = std::min(a.size(), out_.size());
    std::copy(out_.begin(), out_.begin() + n, y.begin() + (a.size() - n));
    out_.erase(out_.begin(), out_.begin() + n);
    return y;
}

void NoiseReduction::frame(int level)
{
    // Decision-directed Wiener gain (Ephraim & Malah): the a priori SNR is
    // mostly last frame's cleaned power over the noise, so a noise bin that
    // peaks for one frame barely opens (no "musical" ticks), while speech,
    // which lasts, opens within a frame or two. The level only sets how far
    // noise goes down: taking off more than the noise (as spectral
    // subtraction's over-subtraction did) chops weak speech and sounds clipped.
    static const double FLOOR[] = {0.30, 0.20, 0.13};  // -10, -14, -18 dB
    constexpr double ALPHA = 0.98;
    const int l = std::clamp(level, 1, 3) - 1;
    static const Fft plan(FRAME);
    std::vector<cfloat> x(FRAME);
    for (int i = 0; i < FRAME; ++i)
        x[i] = cfloat(frame_[i] * win_[i], 0.0f);
    plan.forward(x.data());
    for (int i = 0; i < BINS; ++i) {
        const double p = double(x[i].real()) * x[i].real() + double(x[i].imag()) * x[i].imag();
        smooth_[i] = primed_ ? 0.85 * smooth_[i] + 0.15 * p : p;     // 35 ms, for the minimum
        cur_min_[i] = std::min(cur_min_[i], smooth_[i]);
        const double nf = noise(i);
        const double post = std::max(p / nf - 1.0, 0.0);              // a posteriori SNR - 1
        const double prio = primed_ ? ALPHA * power_[i] / nf + (1.0 - ALPHA) * post : post;
        const double g = std::max(FLOOR[l], prio / (1.0 + prio));
        gain_[i] = g;
        power_[i] = g * g * p;              // the cleaned power, for the next frame
        x[i] *= float(g);
        if (i && i < FRAME / 2)
            x[FRAME - i] *= float(g);
    }
    primed_ = true;
    if (++frames_ % SUBWIN == 0) {          // the oldest sub-window's minima give way
        const size_t u = size_t(frames_ / SUBWIN % NSUB) * BINS;
        std::copy(cur_min_.begin(), cur_min_.end(), mins_.begin() + long(u));
        std::fill(cur_min_.begin(), cur_min_.end(), HUGE_VAL);
    }
    plan.inverse(x.data());
    for (int i = 0; i < FRAME; ++i)
        acc_[i] += x[i].real() * win_[i];
    out_.insert(out_.end(), acc_.begin(), acc_.begin() + HOP);
    std::copy(acc_.begin() + HOP, acc_.end(), acc_.begin());
    std::fill(acc_.begin() + HOP, acc_.end(), 0.0f);
}

// ---- automatic notch -------------------------------------------------------

AutoNotch::AutoNotch() : ring_(RING, 0.0f), w_(TAPS, 0.0) {}

void AutoNotch::reset()
{
    std::fill(ring_.begin(), ring_.end(), 0.0f);
    std::fill(w_.begin(), w_.end(), 0.0);
    pos_ = 0;
}

void AutoNotch::process(std::vector<float> &a)
{
    static_assert(DELAY + SPACING * (TAPS - 1) < int(RING) && (RING & (RING - 1)) == 0);
    constexpr size_t MASK = RING - 1;
    double xk[TAPS];
    for (float &v : a) {
        const double x = v;
        ring_[pos_] = v;
        double y = 0.0, energy = 1e-20;
        for (int k = 0; k < TAPS; ++k) {
            xk[k] = ring_[(pos_ - size_t(DELAY + SPACING * k)) & MASK];
            y += w_[k] * xk[k];
            energy += xk[k] * xk[k];
        }
        const double e = x - y;             // what the past cannot predict
        const double step = MU * e / energy;
        for (int k = 0; k < TAPS; ++k)
            w_[k] = w_[k] * (1.0 - LEAK) + step * xk[k];
        v = static_cast<float>(e);
        pos_ = (pos_ + 1) & MASK;
    }
}

// ---- audio peak filter -----------------------------------------------------

double apf_q(int level)
{
    static const double q[] = {15.0, 20.0, 25.0};
    return q[std::clamp(level, 1, 3) - 1];
}

void PeakFilter::set(double hz, double q, double gain_db)
{
    const double amp = std::pow(10.0, gain_db / 40.0);
    const double w0 = TWO_PI * hz / FS;
    const double alpha = std::sin(w0) / (2.0 * q);
    const double a0 = 1.0 + alpha / amp;
    b0_ = (1.0 + alpha * amp) / a0;
    b1_ = -2.0 * std::cos(w0) / a0;
    b2_ = (1.0 - alpha * amp) / a0;
    a1_ = b1_;
    a2_ = (1.0 - alpha / amp) / a0;
}

void PeakFilter::reset()
{
    z1_ = z2_ = 0.0;
}

void PeakFilter::process(std::vector<float> &a)
{
    for (float &v : a) {                    // transposed direct form II
        const double x = v;
        const double y = b0_ * x + z1_;
        z1_ = b1_ * x - a1_ * y + z2_;
        z2_ = b2_ * x - a2_ * y;
        v = static_cast<float>(y);
    }
}

double PeakFilter::response(double hz) const
{
    using cd = std::complex<double>;
    const cd z = std::polar(1.0, -TWO_PI * hz / FS);          // z^-1
    const cd num = b0_ + b1_ * z + b2_ * z * z;
    const cd den = 1.0 + a1_ * z + a2_ * z * z;
    return std::abs(num / den);
}

// ---- spot / zero-beat ------------------------------------------------------

std::optional<double> find_peak(const std::vector<float> &power, int rate, double lo, double hi,
                                double min_snr_db)
{
    const long n = long(power.size());
    if (n < 8 || rate <= 0 || hi < lo)
        return std::nullopt;
    const double bin_hz = double(rate) / double(n);
    auto bin_of = [&](double hz) { return hz / bin_hz + double(n / 2); };
    const long b0 = std::max(1L, long(std::ceil(bin_of(lo))));
    const long b1 = std::min(n - 2, long(std::floor(bin_of(hi))));
    long at = -1;
    for (long i = b0; i <= b1; ++i)
        if (power[i] >= power[i - 1] && power[i] > power[i + 1] && (at < 0 || power[i] > power[at]))
            at = i;
    if (at < 0)
        return std::nullopt;
    // the noise around it: the median of 64 bins either side
    std::vector<float> around(power.begin() + std::max(0L, at - 64),
                              power.begin() + std::min(n, at + 65));
    std::nth_element(around.begin(), around.begin() + long(around.size() / 2), around.end());
    const double noise = around[around.size() / 2];
    if (10.0 * std::log10((power[at] + 1e-30) / (noise + 1e-30)) < min_snr_db)
        return std::nullopt;
    const double l = std::log(power[at - 1] + 1e-30), c = std::log(power[at] + 1e-30),
                 r = std::log(power[at + 1] + 1e-30);
    const double den = l - 2.0 * c + r;
    const double frac = den < 0 ? std::clamp(0.5 * (l - r) / den, -0.5, 0.5) : 0.0;
    return (double(at - n / 2) + frac) * bin_hz;
}

// ---- receiver --------------------------------------------------------------

Receiver::Receiver()
    : ring_(NFFT), win_(NFFT), taps_(bandpass(100, 3000)), ch_tail_(CH_TAPS - 1)
{
    double sum = 0.0;
    for (int n = 0; n < NFFT; ++n) {
        win_[n] = static_cast<float>(0.5 - 0.5 * std::cos(TWO_PI * n / (NFFT - 1)));
        sum += win_[n];
    }
    wsum2_ = sum * sum;
}

void Receiver::set_mode(Mode mode, double lo, double hi)
{
    auto taps = bandpass(lo, hi);
    std::lock_guard<std::mutex> g(cfg_lock_);
    taps_ = std::move(taps);
    mode_ = mode;
    sq_width_ = std::max(hi - lo, 1.0);
}

Mode Receiver::mode() const
{
    std::lock_guard<std::mutex> g(cfg_lock_);
    return mode_;
}

void Receiver::set_rate(int new_rate)
{
    rate = new_rate;
    const int m = new_rate / FS;
    if (m > 1) {
        std::vector<double> h = firwin(16 * m + 1, 17000, new_rate);
        dec_.assign(h.begin(), h.end());
        dec_tail_.assign(16 * m, cfloat());
    } else {
        dec_.clear();
    }
    std::lock_guard<std::mutex> g(ring_lock_);
    std::fill(ring_.begin(), ring_.end(), cfloat());
}

// ---- I/Q balance ---------------------------------------------------------------

IqBalance::IqBalance(int rate) : rate_(rate), win_(N), mean_(N, 0.0), mean2_(N, 0.0)
{
    for (int i = 0; i < N; ++i)
        win_[i] = static_cast<float>(0.5 - 0.5 * std::cos(TWO_PI * i / N));
    buf_.reserve(N);
}

void IqBalance::reset()
{
    buf_.clear();
    std::fill(mean_.begin(), mean_.end(), 0.0);
    std::fill(mean2_.begin(), mean2_.end(), 0.0);
    num_re_ = num_im_ = den_ = seen_ = 0.0;
    frames_ = 0;
    a_ = cfloat(0.0f, 0.0f);
}

void IqBalance::process(cfloat *x, size_t n, bool learn)
{
    learn_ = learn;
    for (size_t i = 0; i < n; ++i) {
        buf_.push_back(x[i]);               // as it came: the estimate is of the radio
        if (buf_.size() == size_t(N))
            estimate();
        x[i] -= a_ * std::conj(x[i]);
    }
}

void IqBalance::estimate()
{
    static const Fft plan(N);
    constexpr double SECONDS = 10.0;        // what the estimate looks back over
    // How much there must be to go on: signal power seen, in units of the
    // noise in one bin. The estimate is off by about 1 / sqrt(that), so with
    // this much it is as likely to be wrong by 0.01 (a copy 40 dB down, what a
    // QMX has uncorrected) as not; with less it is mostly left at nothing.
    constexpr double EVIDENCE = 1e4;
    constexpr double ONE_SIDED = 40.0;      // 16 dB: more alike than that is not signal and copy
    constexpr double STRONG = 100.0;        // 20 dB over the median bin: a signal, not noise
    constexpr double MAX_COEF = 0.25;       // -12 dB: no radio is worse; a wild estimate stops here
    for (int i = 0; i < N; ++i)
        buf_[i] *= win_[i];
    plan.forward(buf_.data());
    // not the middle (a QMX's is high-passed away) nor the edges (the sound
    // card's own filter)
    const int lo = std::max(1, 1000 * N / rate_), hi = N / 2 - N / 32;
    const double keep = std::exp(-(double(N) / rate_) / SECONDS);
    num_re_ *= keep;
    num_im_ *= keep;
    den_ *= keep;
    seen_ *= keep;
    // Only what stands well out of the noise: much of a receiver's noise is
    // made after the mixer, has no copy, and would make the estimate too small.
    // With no such signal the estimate stays what it was.
    std::vector<float> pw;
    pw.reserve(size_t(2 * (hi - lo)));
    for (int k = lo; k < hi; ++k) {
        pw.push_back(std::norm(buf_[k]));
        pw.push_back(std::norm(buf_[N - k]));
    }
    std::nth_element(pw.begin(), pw.begin() + pw.size() / 2, pw.end());
    const double median = double(pw[pw.size() / 2]);
    const double strong = STRONG * median, noise = median / 0.693;   // the mean of noise bins
    for (int k = lo; k < hi; ++k)
        for (int at : {k, N - k}) {         // how steady each bin is
            const double p = std::norm(buf_[at]);
            mean_[at] += (p - mean_[at]) / 32.0;
            mean2_[at] += (p * p - mean2_[at]) / 32.0;
        }
    constexpr int WARM = 212;               // frames (4.5 s): a carrier just come has stopped looking keyed
    frames_ = std::min(frames_ + 1, WARM);
    const bool learn = learn_ && frames_ == WARM;
    // A steady carrier: its power varies no more than the noise under it makes
    // it (2 / SNR of the mean squared), with some room. The bins beside one
    // go with it: they hold the skirts of the same carrier.
    constexpr int SKIRT = 4;
    std::vector<char> steady(learn ? N : 0, 0);
    for (int at = 0; learn && at < N; ++at)
        if (mean_[at] > strong && mean2_[at] / (mean_[at] * mean_[at]) - 1.0 < 3.0 * noise / mean_[at] + 0.006)
            for (int d = -SKIRT; d <= SKIRT; ++d)
                steady[size_t((at + d + N) % N)] = 1;
    for (int k = lo; learn && k < hi; ++k) {
        const cfloat p = buf_[k], m = buf_[N - k];
        const double pp = std::norm(p), pm = std::norm(m);
        if (std::max(pp, pm) < ONE_SIDED * std::min(pp, pm) || std::max(pp, pm) < strong)
            continue;
        if (steady[size_t(k)] || steady[size_t(N - k)])
            continue;
        const std::complex<double> c = std::complex<double>(p) * std::complex<double>(m);
        num_re_ += c.real();
        num_im_ += c.imag();
        den_ += pp + pm;
        seen_ += (pp + pm) / noise;
    }
    buf_.clear();
    if (den_ > 0.0) {
        std::complex<double> a(num_re_ / den_, num_im_ / den_);
        a *= seen_ / (seen_ + EVIDENCE);
        if (std::abs(a) > MAX_COEF)
            a *= MAX_COEF / std::abs(a);
        a_ = cfloat(float(a.real()), float(a.imag()));
    }
}

std::vector<float> Receiver::spectrum() const
{
    static const Fft plan(NFFT);
    std::vector<cfloat> x(NFFT);
    {
        std::lock_guard<std::mutex> g(ring_lock_);
        for (int i = 0; i < NFFT; ++i)
            x[i] = ring_[i] * win_[i];
    }
    plan.forward(x.data());
    std::vector<float> p(NFFT);
    for (int i = 0; i < NFFT; ++i) {
        const cfloat &v = x[(i + NFFT / 2) % NFFT];          // DC to the centre
        p[i] = static_cast<float>((double(v.real()) * v.real() + double(v.imag()) * v.imag())
                                  / wsum2_);
    }
    // The hole in the middle: each bin takes the weaker of the two bins a
    // hole's width to either side, doubled. For noise that is noise again, at
    // the same level (the smaller of two such powers averages half of one); a
    // signal beside the hole is not copied into it, being on one side only.
    const int r = rate;
    const int h = r > 0 ? std::min((centre_fill * NFFT + r - 1) / r, NFFT / 8) : 0;
    for (int k = -h; h > 0 && k <= h; ++k) {
        const int at = NFFT / 2 + k, far = 2 * h + 1;
        p[at] = 2.0f * std::min(p[at - far], p[at + far]);
    }
    return p;
}

double Receiver::noise_dbfs(const std::vector<float> &spectrum, int rate, double width)
{
    // the middle four fifths: the radio's own filters take the edges down
    const size_t n = spectrum.size(), skip = n / 10;
    if (n < 40 || rate <= 0)
        return -200.0;
    std::vector<float> v(spectrum.begin() + long(skip), spectrum.end() - long(skip));
    const size_t q = v.size() / 4;
    std::nth_element(v.begin(), v.begin() + long(q), v.end());
    // One spectrum's bins of noise are spread exponentially about their mean:
    // a quarter of them are under 0.2877 of it. A bin holds the noise of
    // 1.5 bins' width (the Hann window), so all `rate` Hz hold n / 1.5 times
    // the mean bin.
    const double mean = double(v[q]) / 0.2877;
    const double total = mean * double(n) / 1.5;
    return 10.0 * std::log10(total * width / rate + 1e-30);
}

/// The squelch's gain over this block: a ramp from where the last one ended.
void Receiver::gate(std::vector<float> &a, bool with_line)
{
    if (sq_from_ == 1.0f && sq_to_ == 1.0f)
        return;
    const size_t n = a.size();
    for (size_t i = 0; i < n; ++i) {
        const float g = sq_from_ + (sq_to_ - sq_from_) * float(i + 1) / float(n);
        a[i] *= g;
        if (with_line && i < line.size())
            line[i] *= g;
    }
}

std::vector<float> Receiver::process(int in_rate, std::vector<cfloat> iq)
{
    if (in_rate != rate)
        set_rate(in_rate);
    if (iq_swap)
        for (cfloat &v : iq)
            v = std::conj(v);
    const size_t n = iq.size();
    {
        std::lock_guard<std::mutex> g(ring_lock_);
        if (n >= size_t(NFFT)) {
            std::copy(iq.end() - NFFT, iq.end(), ring_.begin());
        } else {
            std::copy(ring_.begin() + n, ring_.end(), ring_.begin());
            std::copy(iq.begin(), iq.end(), ring_.end() - n);
        }
    }

    const int nb_level = nb;
    if (nb_level > 0)                       // impulses are shortest at the full rate
        nb_.process(iq, in_rate, nb_level);
    else if (nb_on_)
        nb_.reset();
    nb_on_ = nb_level;

    const double off = offset;
    if (off != 0.0 && n) {                  // radio with an IF: shift the signal to 0 Hz
        const double w = TWO_PI * off / in_rate;
        double ph = mix_;
        for (size_t i = 0; i < n; ++i) {
            ph = mix_ - w * double(i + 1);
            const float c = static_cast<float>(std::cos(ph)), s = static_cast<float>(std::sin(ph));
            const float re = iq[i].real(), im = iq[i].imag();
            iq[i] = cfloat(re * c - im * s, re * s + im * c);
        }
        mix_ = pymod(ph, TWO_PI);
    }

    std::vector<cfloat> x;                  // channel filter input: its tail, then baseband
    x.reserve(ch_tail_.size() + n);
    x = ch_tail_;
    if (!dec_.empty()) {
        const size_t m = in_rate / FS;
        std::vector<cfloat> d;
        d.reserve(dec_tail_.size() + n);
        d = dec_tail_;
        d.insert(d.end(), iq.begin(), iq.end());
        dec_tail_.assign(d.end() - 16 * m, d.end());
        const size_t count = n / m, last = 16 * m;
        for (size_t j = 0; j < count; ++j) {
            const cfloat *p = d.data() + j * m;
            float re = 0.0f, im = 0.0f;
            for (size_t k = 0; k <= last; ++k) {
                re += dec_[k] * p[last - k].real();
                im += dec_[k] * p[last - k].imag();
            }
            x.emplace_back(re, im);
        }
    } else {
        x.insert(x.end(), iq.begin(), iq.end());
    }

    Mode mode;
    std::shared_ptr<const Taps> taps;
    double width;
    {
        std::lock_guard<std::mutex> g(cfg_lock_);
        mode = mode_;
        taps = taps_;
        width = sq_width_;
    }
    ch_tail_.assign(x.end() - (CH_TAPS - 1), x.end());
    std::vector<cfloat> y = fir_valid(*taps, x);
    const size_t k = y.size();
    if (!k)
        return {};

    double p = 0.0;
    for (const cfloat &v : y)
        p += double(v.real()) * v.real() + double(v.imag()) * v.imag();
    const double db = 10.0 * std::log10(p / k + 1e-20);
    const double level = level_dbfs;
    level_dbfs = db > level ? db : level + 0.15 * (db - level);

    // Squelch. Noise in a narrow passband is few independent samples a block,
    // so its power is smoothed until some fifty of them are in it; a signal
    // 6 dB over the threshold in one block alone opens it without waiting.
    const double threshold = squelch;
    const double secs = double(k) / FS;
    bool open = true;
    if (threshold > SQUELCH_OFF) {
        sq_power_ += std::clamp(width * secs / 50.0, 0.05, 1.0) * (p / k - sq_power_);
        if (10.0 * std::log10(sq_power_ + 1e-20) >= threshold || db >= threshold + 6.0)
            sq_open_ = SQUELCH_HANG;
        else
            sq_open_ = std::max(0.0, sq_open_ - secs);
        open = sq_open_ > 0.0;
    } else {
        sq_power_ = p / k;
        sq_open_ = 0.0;
    }
    sq_from_ = sq_gain_;
    sq_to_ = sq_gain_ = open ? 1.0f : 0.0f;
    squelched = !open;

    const double vol = volume;
    const bool keep_line = line_out;
    std::vector<float> a(k);
    if (mode == Mode::FM) {
        line.assign(keep_line ? k : 0, 0.0f);
        const double scale = FS / (TWO_PI * 5000.0);
        cfloat last = fm_last_;
        for (size_t i = 0; i < k; ++i) {
            // angle(y[i] * conj(y[i-1]))
            const double re = double(y[i].real()) * last.real() + double(y[i].imag()) * last.imag();
            const double im = double(y[i].imag()) * last.real() - double(y[i].real()) * last.imag();
            last = y[i];
            const double out = 0.25 * std::atan2(im, re) * scale + fm_lp_;   // one-pole de-emphasis
            fm_lp_ = 0.75 * out;
            a[i] = clip1(out * 0.5 * vol);
            if (keep_line)
                line[i] = clip1(out * 0.5 * LINE_VOLUME);
        }
        fm_last_ = last;
        gate(a, keep_line);
        return a;
    }
    if (mode == Mode::AM) {
        double mean = 0.0;
        for (size_t i = 0; i < k; ++i) {
            a[i] = std::hypot(y[i].real(), y[i].imag());
            mean += a[i];
        }
        am_dc_ += 0.05 * (mean / k - am_dc_);
        for (float &v : a)
            v = static_cast<float>(v - am_dc_);
    } else if (mode == Mode::CW) {
        const double w = TWO_PI * std::clamp(int(cw_pitch), CW_PITCH_MIN, CW_PITCH_MAX) / FS;
        for (size_t i = 0; i < k; ++i) {
            const double ph = w * double(n_ + long(i));
            a[i] = static_cast<float>(y[i].real() * std::cos(ph) - y[i].imag() * std::sin(ph));
        }
        n_ = (n_ + long(k)) % (FS * 10);
    } else {
        for (size_t i = 0; i < k; ++i)
            a[i] = y[i].real();
    }
    // a CW signal is a steady tone, so the notch would take it out
    const bool anf_level = anf && mode != Mode::CW;
    if (anf_level)
        anf_.process(a);
    else if (anf_on_)
        anf_.reset();
    anf_on_ = anf_level;
    const int apf_level = mode == Mode::CW ? std::clamp(int(apf), 0, 3) : 0;
    if (apf_level > 0) {
        const int pitch = std::clamp(int(cw_pitch), CW_PITCH_MIN, CW_PITCH_MAX);
        if (apf_level != apf_on_ || pitch != apf_pitch_)
            apf_.set(pitch, apf_q(apf_level));
        apf_pitch_ = pitch;
        apf_.process(a);
    } else if (apf_on_) {
        apf_.reset();
    }
    apf_on_ = apf_level;
    const int nr_level = nr;
    if (nr_level > 0)
        a = nr_.process(a, nr_level);
    else if (nr_on_)
        nr_.reset();
    nr_on_ = nr_level;
    return run_agc(std::move(a));
}

/// Peak AGC with one block (21 ms) of look-ahead.
std::vector<float> Receiver::run_agc(std::vector<float> a)
{
    double peak = 0.0;
    for (float v : a)
        peak = std::max(peak, double(std::fabs(v)));
    double g;
    const Agc mode = agc;
    if (mode == Agc::OFF) {
        g = 300.0;
    } else {
        const double decay = std::exp(-(double(a.size()) / FS) / agc_tau(mode));
        if (!hold)
            env_ = std::max({peak, env_ * decay, 1e-9});
        g = std::min(AGC_TARGET / env_, AGC_MAXGAIN);
    }
    std::optional<std::vector<float>> prev = std::move(prev_);
    const size_t len = a.size();
    prev_ = std::move(a);
    const bool keep_line = line_out;
    line.assign(keep_line ? len : 0, 0.0f);
    if (!prev || prev->size() != len) {
        gain_ = g;
        return std::vector<float>(len, 0.0f);
    }
    const double vol = volume;
    std::vector<float> out(len);
    for (size_t i = 0; i < len; ++i) {
        const double ramp = gain_ + (g - gain_) * double(i) / double(len);
        out[i] = clip1((*prev)[i] * ramp * vol);
        if (keep_line)
            line[i] = clip1((*prev)[i] * ramp * LINE_VOLUME);
    }
    gain_ = g;
    gate(out, keep_line);                   // the squelch: this is the block before the one it measured
    return out;
}

// ---- transmitter -----------------------------------------------------------

Transmitter::Transmitter() : taps_(bandpass(300, 2700)), tail_(CH_TAPS - 1), ring_(NFFT) {}

void Transmitter::record(const cfloat *iq, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        ring_[ring_pos_] = iq[i];
        ring_pos_ = (ring_pos_ + 1) % ring_.size();
    }
}

void Transmitter::monitor(const cfloat *iq, size_t n)
{
    double p = 0.0;
    for (size_t i = 0; i < n; ++i)
        p = std::max(p, double(std::abs(iq[i])));
    std::lock_guard<std::mutex> g(lock_);
    record(iq, n);
    peak = p;
    alc_db = 0.0;
}

std::vector<float> Transmitter::spectrum() const
{
    static const Fft plan(NFFT);
    static const std::vector<float> win = [] {
        std::vector<float> w(NFFT);
        for (int n = 0; n < NFFT; ++n)
            w[n] = static_cast<float>(0.5 - 0.5 * std::cos(TWO_PI * n / (NFFT - 1)));
        return w;
    }();
    static const double wsum2 = [] {
        double s = 0.0;
        for (float v : win)
            s += v;
        return s * s;
    }();
    std::vector<cfloat> x(NFFT);
    {
        std::lock_guard<std::mutex> g(lock_);
        for (int i = 0; i < NFFT; ++i)     // oldest first
            x[i] = ring_[(ring_pos_ + size_t(i)) % ring_.size()] * win[i];
    }
    plan.forward(x.data());
    std::vector<float> p(NFFT);
    for (int i = 0; i < NFFT; ++i) {
        const cfloat &v = x[(i + NFFT / 2) % NFFT];
        p[i] = static_cast<float>((double(v.real()) * v.real() + double(v.imag()) * v.imag())
                                  / wsum2);
    }
    return p;
}

namespace {

std::shared_ptr<const Taps> tx_taps(Mode mode, int band)
{
    const Transmitter::Band &b = Transmitter::TX_BANDS[std::clamp(band, 0, 2)];
    if (mode == Mode::LSB)
        return bandpass(-b.hi, -b.lo);
    if (mode == Mode::USB)
        return bandpass(b.lo, b.hi);
    if (mode == Mode::DIGI)                 // FT8 and the like use up to 3 kHz of audio
        return bandpass(100, 3000);
    return bandpass(-3000, 3000);
}

}  // namespace

void Transmitter::set_mode(Mode mode)
{
    std::shared_ptr<const Taps> taps = tx_taps(mode, band());
    std::lock_guard<std::mutex> g(lock_);
    taps_ = std::move(taps);
    mode_ = mode;
}

void Transmitter::set_band(int band)
{
    band = std::clamp(band, 0, 2);
    Mode mode;
    {
        std::lock_guard<std::mutex> g(lock_);
        if (band == band_)
            return;
        band_ = band;
        mode = mode_;
    }
    std::shared_ptr<const Taps> taps = tx_taps(mode, band);
    std::lock_guard<std::mutex> g(lock_);
    taps_ = std::move(taps);
}

int Transmitter::band() const
{
    std::lock_guard<std::mutex> g(lock_);
    return band_;
}

Mode Transmitter::mode() const
{
    std::lock_guard<std::mutex> g(lock_);
    return mode_;
}

std::vector<uint8_t> Transmitter::process(const float *mic, size_t n)
{
    std::lock_guard<std::mutex> g(lock_);
    const Mode mode = mode_;
    std::vector<cfloat> x;
    x.reserve(tail_.size() + n);
    x = tail_;
    for (size_t i = 0; i < n; ++i)
        x.emplace_back(mic[i], 0.0f);
    tail_.assign(x.end() - (CH_TAPS - 1), x.end());
    std::vector<cfloat> y = fir_valid(*taps_, x);
    const bool ssb = mode == Mode::LSB || is_usb(mode);

    // ALC: never exceed CEILING of full scale
    double in_peak = 0.0;
    for (cfloat &v : y) {
        if (ssb)
            v *= 2.0f;
        in_peak = std::max(in_peak, double(std::hypot(v.real(), v.imag())));
    }
    env_ = std::max({in_peak, env_ * 0.97, 1e-6});
    // data modes: the program's audio level as it is, only kept below clipping
    const double want = mode == Mode::DIGI ? 1.0 : double(mic_gain);
    const double alc = std::min(want, CEILING / env_);
    double gain = alc;

    // Speech compressor: past the limit by COMP_DB, the envelope clipped
    // there, and the filter again for what the clipping put outside the band.
    const int level = (mode == Mode::LSB || mode == Mode::USB) ? std::clamp(int(comp), 0, 3) : 0;
    if (level > 0) {
        if (!comp_on_) {
            comp_tail_.assign(CH_TAPS - 1, cfloat());
            out_env_ = CEILING;
        }
        const double drive = alc * std::pow(10.0, COMP_DB[level] / 20.0);
        std::vector<cfloat> z;
        z.reserve(comp_tail_.size() + y.size());
        z = comp_tail_;
        for (const cfloat &v : y) {
            const double re = v.real() * drive, im = v.imag() * drive;
            const double m = std::hypot(re, im);
            const double c = m > CEILING ? CEILING / m : 1.0;
            z.emplace_back(float(re * c), float(im * c));
        }
        comp_tail_.assign(z.end() - (CH_TAPS - 1), z.end());
        y = fir_valid(*taps_, z);
        // the filter puts back a little of what the clipper took off the peaks
        double peak_out = 0.0;
        for (const cfloat &v : y)
            peak_out = std::max(peak_out, double(std::hypot(v.real(), v.imag())));
        out_env_ = std::max({peak_out, out_env_ * 0.97, 1e-6});
        gain = std::min(1.0, CEILING / out_env_);
    }
    comp_on_ = level > 0;

    std::vector<uint8_t> out(8 * y.size(), 0);
    auto put = [&out](size_t i, int col, double v) {
        const int16_t s = static_cast<int16_t>(
            std::max(-32767.0, std::min(32767.0, std::nearbyint(v * 32767.0))));
        out[8 * i + 2 * col] = static_cast<uint8_t>(uint16_t(s) >> 8);
        out[8 * i + 2 * col + 1] = static_cast<uint8_t>(uint16_t(s) & 0xFF);
    };
    for (size_t i = 0; i < y.size(); ++i) {
        const double re = y[i].real() * gain, im = y[i].imag() * gain;
        if (mode == Mode::AM) {
            put(i, 2, 0.45 * (1.0 + std::max(-1.0, std::min(1.0, re / 0.9))));
            put(i, 3, 0.0);
        } else if (mode == Mode::FM) {
            phase_ += TWO_PI * 2500.0 / FS * re / 0.9;
            put(i, 2, 0.9 * std::cos(phase_));
            put(i, 3, 0.9 * std::sin(phase_));
        } else {
            put(i, 2, re);
            put(i, 3, im);
        }
    }
    if (mode == Mode::FM && !y.empty())
        phase_ = pymod(phase_, TWO_PI);

    // what was sent, as the DAC sees it, for the TX meter and monitor
    std::vector<cfloat> sent(y.size());
    double out_peak = 0.0;
    for (size_t i = 0; i < y.size(); ++i) {
        const auto s16 = [&](int col) {
            return double(int16_t((out[8 * i + 2 * col] << 8) | out[8 * i + 2 * col + 1])) / 32767.0;
        };
        sent[i] = cfloat(float(s16(2)), float(s16(3)));
        out_peak = std::max(out_peak, double(std::abs(sent[i])));
    }
    record(sent.data(), sent.size());
    if (!y.empty()) {
        peak = out_peak;
        // AM and FM have their own fixed levels; the ALC acts on the voice before them
        alc_db = alc < want ? 20.0 * std::log10(want / alc) : 0.0;
    }
    return out;
}

// ---- CW sidetone -----------------------------------------------------------------

Sidetone::Sidetone(int rate) : rate_(rate) {}

void Sidetone::key(bool down, double at)
{
    std::lock_guard<std::mutex> g(lock_);
    const auto later = [](double t, const std::pair<double, bool> &e) { return t < e.first; };
    events_.insert(std::upper_bound(events_.begin(), events_.end(), at, later), {at, down});
    idle_ = false;
}

void Sidetone::keys(double start, const std::vector<double> &edges)
{
    for (size_t i = 0; i < edges.size(); ++i)
        key(i % 2 == 0, start + edges[i]);
}

void Sidetone::clear()
{
    std::lock_guard<std::mutex> g(lock_);
    events_.clear();
    down_ = false;                         // the edge down is still to be rendered
    idle_ = env_ <= 0.0;
}

void Sidetone::render(double t, float *out, size_t n)
{
    std::lock_guard<std::mutex> g(lock_);
    const double step = 1.0 / (EDGE * rate_);
    const double turn = TWO_PI * double(pitch.load()) / rate_;
    const float want = level;
    for (size_t i = 0; i < n;) {
        // the key as it is at sample i, and the sample at which it next changes
        size_t until = n;
        while (!events_.empty()) {
            const double at = (events_.front().first - t) * rate_;
            if (at > double(i)) {
                if (at < double(n))
                    until = size_t(std::ceil(at));
                break;
            }
            down_ = events_.front().second;
            events_.pop_front();
        }
        for (; i < until; ++i) {
            env_ = down_ ? std::min(1.0, env_ + step) : std::max(0.0, env_ - step);
            if (env_ <= 0.0) {
                out[i] = 0.0f;
                phase_ = 0.0;              // every element starts the same way
                gain_ = want;
                continue;
            }
            gain_ += (want - gain_) * 0.002f;   // a change of level while it sounds: no step
            out[i] = float(gain_ * (0.5 - 0.5 * std::cos(M_PI * env_)) * std::sin(phase_));
            phase_ += turn;
        }
        phase_ = pymod(phase_, TWO_PI);
    }
    idle_ = events_.empty() && !down_ && env_ <= 0.0;
}

}  // namespace rigface::dsp
