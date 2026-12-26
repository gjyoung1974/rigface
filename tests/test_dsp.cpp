// The noise blanker, noise reduction and DIGI transmit on synthetic signals;
// no display, sound or radio needed.
//
//   make test
#include <algorithm>
#include <cmath>
#include <memory>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include "dsp.h"

using namespace rigface;
using namespace rigface::dsp;

constexpr double TWO_PI_T = 2.0 * M_PI;

namespace {

int failures = 0;

void check(const std::string &name, bool ok)
{
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", name.c_str());
    failures += !ok;
}

/// Power of x at `hz` (a single DFT bin) relative to its total power, as a ratio.
double tone_fraction(const std::vector<float> &x, double hz)
{
    double re = 0, im = 0, total = 0;
    for (size_t i = 0; i < x.size(); ++i) {
        const double ph = 2 * M_PI * hz * double(i) / FS;
        re += x[i] * std::cos(ph);
        im -= x[i] * std::sin(ph);
        total += double(x[i]) * x[i];
    }
    const double tone = 2.0 * (re * re + im * im) / double(x.size());
    return tone / std::max(total, 1e-20);
}

double rms(const std::vector<float> &x, size_t from = 0)
{
    double s = 0;
    for (size_t i = from; i < x.size(); ++i)
        s += double(x[i]) * x[i];
    return std::sqrt(s / double(x.size() - from));
}

void test_blanker()
{
    const int rate = 192000;
    std::mt19937 rng(7);
    std::normal_distribution<float> g(0.0f, 0.01f);
    // a steady carrier in noise, then impulses 60 dB above the noise every 10 ms
    auto make = [&](bool impulses) {
        std::vector<cfloat> x(rate / 2);
        for (size_t i = 0; i < x.size(); ++i) {
            const double ph = 2 * M_PI * 3000.0 * double(i) / rate;
            x[i] = cfloat(g(rng), g(rng)) + 0.02f * cfloat(float(std::cos(ph)), float(std::sin(ph)));
            if (impulses && i % 1920 == 1000)
                x[i] += cfloat(10.0f, -10.0f);
        }
        return x;
    };

    NoiseBlanker clean_nb;
    std::vector<cfloat> clean = make(false);
    for (size_t i = 0; i < clean.size(); i += 2048) {
        std::vector<cfloat> block(clean.begin() + long(i),
                                  clean.begin() + long(std::min(clean.size(), i + 2048)));
        clean_nb.process(block, rate, 3);
    }
    check("blanker leaves a clean signal alone (most sensitive level)",
          clean_nb.blanked < long(clean.size() / 1000));

    NoiseBlanker nb;
    std::vector<cfloat> noisy = make(true);
    double peak_in = 0, peak_out = 0;
    for (const cfloat &v : noisy)
        peak_in = std::max(peak_in, double(std::abs(v)));
    for (size_t i = 0; i < noisy.size(); i += 2048) {
        std::vector<cfloat> block(noisy.begin() + long(i),
                                  noisy.begin() + long(std::min(noisy.size(), i + 2048)));
        nb.process(block, rate, 1);         // least sensitive level still catches these
        for (const cfloat &v : block)
            peak_out = std::max(peak_out, double(std::abs(v)));
    }
    std::printf("     impulses: peak %.2f in, %.3f out, %ld samples blanked\n", peak_in, peak_out,
                nb.blanked);
    check("blanker removes impulses", peak_out < 0.1 && peak_in > 10);
    const long impulses = long(noisy.size() / 1920);
    check("blanker blanks only around the impulses", nb.blanked <= impulses * 2 * 24 + 48);

    // a real jump in level (a strong station keying up) is let through within a few ms
    NoiseBlanker step_nb;
    std::vector<cfloat> step(rate / 5);
    for (size_t i = 0; i < step.size(); ++i)
        step[i] = cfloat(g(rng), g(rng)) * (i < step.size() / 2 ? 1.0f : 100.0f);
    step_nb.process(step, rate, 3);
    check("blanker adapts to a step in level within 10 ms", step_nb.blanked < rate / 100);
}

void test_noise_reduction()
{
    std::mt19937 rng(3);
    std::normal_distribution<float> g(0.0f, 0.1f);
    const size_t n = FS * 3;                // three seconds: noise floor settles in the first
    std::vector<float> in(n);
    // CW: a 700 Hz tone keyed 120 ms on, 120 ms off, 9 dB below the noise in 24 kHz
    auto keyed = [](size_t i) { return (i / (FS * 12 / 100)) % 2 == 0; };
    for (size_t i = 0; i < n; ++i)
        in[i] = g(rng) + (keyed(i) ? 0.05f * float(std::sin(2 * M_PI * 700.0 * double(i) / FS)) : 0.0f);

    NoiseReduction nr;
    std::vector<float> out;
    const size_t block = 1008;              // the receiver's block length, not a multiple of HOP
    for (size_t i = 0; i < n; i += block) {
        std::vector<float> b(in.begin() + long(i), in.begin() + long(std::min(n, i + block)));
        std::vector<float> y = nr.process(b, 2);
        if (y.size() != b.size()) {
            check("noise reduction returns as many samples as given", false);
            return;
        }
        out.insert(out.end(), y.begin(), y.end());
    }
    const std::vector<float> in_tail(in.begin() + FS, in.end());
    const std::vector<float> out_tail(out.begin() + FS, out.end());
    const double before = tone_fraction(in_tail, 700), after = tone_fraction(out_tail, 700);
    std::printf("     tone/total power %.3f before, %.3f after (%+.1f dB)\n", before, after,
                10 * std::log10(after / before));
    check("noise reduction returns as many samples as given", out.size() == n);
    check("noise reduction improves the tone-to-noise ratio by 6 dB or more", after > 4 * before);
    check("noise reduction keeps the tone", rms(out_tail) > 0.02);

    // with no noise, keyed tone passes at full level (only delayed)
    NoiseReduction pass;
    std::vector<float> tone(FS), got;
    for (size_t i = 0; i < tone.size(); ++i)
        tone[i] = keyed(i) ? 0.3f * float(std::sin(2 * M_PI * 1000.0 * double(i) / FS)) : 0.0f;
    for (size_t i = 0; i < tone.size(); i += block) {
        std::vector<float> b(tone.begin() + long(i),
                             tone.begin() + long(std::min(tone.size(), i + block)));
        std::vector<float> y = pass.process(b, 1);
        got.insert(got.end(), y.begin(), y.end());
    }
    const double level = rms(got, FS / 4) / rms(tone, FS / 4);
    std::printf("     clean tone level after noise reduction: %.3f\n", level);
    check("noise reduction passes a clean tone (within 1 dB)", level > 0.89 && level < 1.12);

    // "Musical noise": on plain noise, bins that pop open for a frame or two
    // sound as ticks. Count the 512-point frames x bins (300 Hz - 3 kHz) of the
    // output more than 10x their bin's median power: plain noise has 0.1%.
    for (int lvl = 1; lvl <= 3; ++lvl) {
        NoiseReduction q;
        std::vector<float> o;
        for (size_t i = 0; i + block <= size_t(FS) * 3; i += block) {
            std::vector<float> b(block);
            for (float &v : b)
                v = g(rng);
            std::vector<float> y = q.process(b, lvl);
            o.insert(o.end(), y.begin(), y.end());
        }
        const int N = 512;
        std::vector<std::vector<double>> cols(30);
        for (size_t s = FS * 3 / 2; s + N <= o.size(); s += N / 2)
            for (int k = 0; k < 30; ++k) {
                const int bin = 4 + k;     // 375 Hz .. 3 kHz
                double re = 0, im = 0;
                for (int t = 0; t < N; ++t) {
                    const double w = (0.5 - 0.5 * std::cos(2 * M_PI * t / N)) * o[s + t];
                    re += w * std::cos(2 * M_PI * bin * t / N);
                    im -= w * std::sin(2 * M_PI * bin * t / N);
                }
                cols[k].push_back(re * re + im * im);
            }
        size_t pops = 0, total = 0;
        for (std::vector<double> c : cols) {
            std::vector<double> sorted = c;
            std::nth_element(sorted.begin(), sorted.begin() + long(sorted.size() / 2), sorted.end());
            const double med = sorted[sorted.size() / 2];
            for (double v : c) {
                pops += v > 10 * med;
                ++total;
            }
        }
        const double pct = 100.0 * double(pops) / double(total);
        std::printf("     NR%d on noise: %.2f%% of bins pop out\n", lvl, pct);
        check("NR" + std::to_string(lvl) + " leaves little musical noise (under 2% of bins pop out)",
              pct < 2.0);
    }
}

void test_receiver_paths()
{
    // NB and NR switched on and off mid-stream keep the block lengths steady
    Receiver rx;
    rx.agc = Agc::OFF;
    rx.set_mode(Mode::USB, 100, 3000);
    std::mt19937 rng(5);
    std::normal_distribution<float> g(0.0f, 0.01f);
    bool steady = true;
    size_t first = 0;
    for (int b = 0; b < 60; ++b) {
        rx.nb = (b / 10) % 2 ? 2 : 0;
        rx.nr = (b / 15) % 2 ? 3 : 0;
        std::vector<cfloat> iq(4032);
        for (cfloat &v : iq)
            v = cfloat(g(rng), g(rng));
        const std::vector<float> a = rx.process(192000, std::move(iq));
        if (b == 0)
            first = a.size();
        steady &= a.size() == first;
    }
    check("receiver block length steady while NB/NR toggle", steady && first == 1008);

    Receiver digi;
    digi.set_mode(Mode::DIGI, 100, 3000);
    check("DIGI receives as a mode of its own", digi.mode() == Mode::DIGI);
}

void test_digi_transmit()
{
    // a quiet tone: USB applies the microphone gain, DIGI sends the level as it is
    std::vector<float> tone(4800);
    for (size_t i = 0; i < tone.size(); ++i)
        tone[i] = 0.05f * float(std::sin(2 * M_PI * 1500.0 * double(i) / FS));
    auto peak = [&](Mode m) {
        Transmitter tx;
        tx.set_mode(m);
        tx.mic_gain = 8.0;
        std::vector<uint8_t> out;
        for (int r = 0; r < 4; ++r)
            out = tx.process(tone.data(), tone.size());
        int p = 0;
        for (size_t i = 0; i + 7 < out.size(); i += 8) {
            const int16_t v = int16_t((out[i + 4] << 8) | out[i + 5]);
            p = std::max(p, std::abs(int(v)));
        }
        return p / 32767.0;
    };
    const double usb = peak(Mode::USB), digi = peak(Mode::DIGI);
    std::printf("     I peak: USB %.3f, DIGI %.3f\n", usb, digi);
    check("DIGI transmit has flat gain (no microphone gain)", digi > 0.045 && digi < 0.055 && usb > 0.3);
}


/// Amplitude of the tone at `hz` in x[from..].
double tone_amp(const std::vector<float> &x, double hz, size_t from = 0)
{
    double re = 0, im = 0;
    for (size_t i = from; i < x.size(); ++i) {
        const double ph = 2 * M_PI * hz * double(i) / FS;
        re += x[i] * std::cos(ph);
        im -= x[i] * std::sin(ph);
    }
    return 2.0 * std::hypot(re, im) / double(x.size() - from);
}

/// Run `x` through `f` in receiver-sized blocks.
template <class F> std::vector<float> blocks(std::vector<float> x, F &&f)
{
    std::vector<float> out;
    for (size_t at = 0; at < x.size(); at += 1008) {
        std::vector<float> b(x.begin() + long(at), x.begin() + long(std::min(x.size(), at + 1008)));
        f(b);
        out.insert(out.end(), b.begin(), b.end());
    }
    return out;
}

void test_auto_notch()
{
    std::mt19937 rng(11);
    std::normal_distribution<float> g(0.0f, 0.01f);
    std::vector<float> noise(FS * 6 / 10), with_tone(noise.size());
    for (size_t i = 0; i < noise.size(); ++i) {
        noise[i] = g(rng);
        with_tone[i] = noise[i] + 0.1f * float(std::sin(2 * M_PI * 1000.0 * double(i) / FS));
    }
    AutoNotch anf;
    // the carrier switches on at t = 0; judge 100..200 ms after
    std::vector<float> out = blocks(with_tone, [&](std::vector<float> &b) { anf.process(b); });
    const size_t t100 = FS / 10, t200 = FS / 5;
    std::vector<float> in_w(with_tone.begin() + t100, with_tone.begin() + t200);
    std::vector<float> out_w(out.begin() + t100, out.begin() + t200);
    const double cut = 20 * std::log10(tone_amp(out_w, 1000) / tone_amp(in_w, 1000));
    std::printf("     ANF: carrier %.1f dB at 100-200 ms, %.1f dB after 300 ms\n", cut,
                20 * std::log10(tone_amp(out, 1000, FS * 3 / 10) / tone_amp(with_tone, 1000, FS * 3 / 10)));
    check("ANF takes a carrier down 20 dB within 100 ms", cut < -20);

    // a carrier no stronger than the noise, judged 50..100 ms after it appears
    std::vector<float> weak(noise.size());
    for (size_t i = 0; i < noise.size(); ++i)
        weak[i] = noise[i] + 0.0141f * float(std::sin(2 * M_PI * 1300.0 * double(i) / FS));
    AutoNotch anf2;
    std::vector<float> wout = blocks(weak, [&](std::vector<float> &b) { anf2.process(b); });
    const size_t t50 = FS / 20;
    std::vector<float> wi(weak.begin() + t50, weak.begin() + t100), wo(wout.begin() + t50, wout.begin() + t100);
    const double wcut = 20 * std::log10(tone_amp(wo, 1300) / tone_amp(wi, 1300));
    std::printf("     ANF: carrier at 0 dB SNR %.1f dB at 50-100 ms\n", wcut);
    check("ANF takes a carrier as strong as the noise down 15 dB within 100 ms", wcut < -15);

    AutoNotch quiet;
    std::vector<float> nout = blocks(noise, [&](std::vector<float> &b) { quiet.process(b); });
    const double kept = 20 * std::log10(rms(nout, FS / 10) / rms(noise, FS / 10));
    std::printf("     ANF: white noise %+.2f dB\n", kept);
    check("ANF passes noise (within 1 dB)", std::fabs(kept) < 1.0);

    // through the receiver: a tone 1 kHz up in USB is notched, the same in CW is not
    auto run = [](Mode mode, double lo, double hi) {
        Receiver rx;
        rx.agc = Agc::OFF;
        rx.anf = true;
        rx.set_mode(mode, lo, hi);
        std::vector<float> all;
        for (int b = 0; b < 30; ++b) {
            std::vector<cfloat> iq(1008);
            for (size_t i = 0; i < iq.size(); ++i) {
                const double ph = 2 * M_PI * (mode == Mode::CW ? 0.0 : 1000.0) * double(b * 1008 + long(i)) / FS;
                iq[i] = 0.01f * cfloat(float(std::cos(ph)), float(std::sin(ph)));
            }
            const std::vector<float> a = rx.process(FS, std::move(iq));
            all.insert(all.end(), a.begin(), a.end());
        }
        return rms(all, all.size() / 2);
    };
    const double usb = run(Mode::USB, 100, 3000), cw = run(Mode::CW, -250, 250);
    std::printf("     ANF in the receiver: USB tone rms %.4f, CW tone rms %.4f\n", usb, cw);
    check("ANF works in USB and stands aside in CW", usb < 0.1 * cw);
}

void test_peak_filter()
{
    PeakFilter apf;
    apf.set(600, apf_q(2));
    const double on = 20 * std::log10(apf.response(600));
    const double off_hi = 20 * std::log10(apf.response(750)), off_lo = 20 * std::log10(apf.response(450));
    std::printf("     APF: %+.1f dB at the pitch, %+.1f / %+.1f dB 150 Hz either side\n", on, off_lo, off_hi);
    check("APF lifts the pitch 12 dB", std::fabs(on - PeakFilter::GAIN_DB) < 0.1);
    check("APF leaves 150 Hz away within 1 dB", off_hi < 1.0 && off_lo < 1.0);

    // and in time: a 600 Hz tone comes out 12 dB up once settled
    std::vector<float> tone(FS / 2);
    for (size_t i = 0; i < tone.size(); ++i)
        tone[i] = 0.01f * float(std::sin(2 * M_PI * 600.0 * double(i) / FS));
    PeakFilter run;
    run.set(600, apf_q(3));
    std::vector<float> out = blocks(tone, [&](std::vector<float> &b) { run.process(b); });
    const double gain = 20 * std::log10(tone_amp(out, 600, FS / 4) / 0.01);
    check("APF tone gain in time", std::fabs(gain - PeakFilter::GAIN_DB) < 0.3);

    // the CW pitch moves the tone a signal on the dial makes
    Receiver rx;
    rx.agc = Agc::OFF;
    rx.cw_pitch = 700;
    rx.set_mode(Mode::CW, -250, 250);
    std::vector<float> all;
    for (int b = 0; b < 20; ++b) {
        std::vector<cfloat> iq(1008, cfloat(0.01f, 0.0f));
        const std::vector<float> a = rx.process(FS, std::move(iq));
        all.insert(all.end(), a.begin(), a.end());
    }
    std::vector<float> tail(all.begin() + long(all.size() / 2), all.end());
    check("CW pitch 700 Hz", tone_fraction(tail, 700) > 0.9);
}

/// The CW sidetone: keyed where it is told to be, at the pitch, without clicks.
void test_sidetone()
{
    Sidetone tone(FS);
    tone.pitch = 700;
    tone.level = 0.25f;
    check("sidetone starts idle", tone.idle());
    // a dit of 60 ms from 10 ms on, rendered in blocks of an awkward length
    tone.key(true, 100.010);
    tone.key(false, 100.070);
    check("sidetone with a key to come is not idle", !tone.idle());
    std::vector<float> x(FS / 5);
    for (size_t at = 0; at < x.size(); at += 97)
        tone.render(100.0 + double(at) / FS, x.data() + at, std::min<size_t>(97, x.size() - at));
    const auto peak = [&x](double from, double to) {
        float p = 0;
        for (size_t i = size_t(from * FS); i < size_t(to * FS); ++i)
            p = std::max(p, std::fabs(x[i]));
        return p;
    };
    check("sidetone silent before the key", peak(0, 0.010) == 0.0f);
    check("sidetone at its level while keyed", std::fabs(peak(0.020, 0.065) - 0.25f) < 0.005f);
    check("sidetone silent after the key, and idle",
          peak(0.070 + Sidetone::EDGE + 0.0005, 0.2) == 0.0f && tone.idle());
    const std::vector<float> mid(x.begin() + size_t(0.020 * FS), x.begin() + size_t(0.065 * FS));
    check("sidetone is the pitch", tone_fraction(mid, 700) > 0.95);
    float step = 0;                        // the largest change from one sample to the next
    for (size_t i = 1; i < x.size(); ++i)
        step = std::max(step, std::fabs(x[i] - x[i - 1]));
    std::printf("     sidetone: largest step %.4f (a 700 Hz tone at 0.25: %.4f)\n", step,
                0.25 * 2 * M_PI * 700 / FS);
    check("sidetone edges do not click", step < 0.25 * 2 * M_PI * 700 / FS * 1.05);

    // the same keying gives the same samples however it is cut into blocks
    Sidetone again(FS);
    again.pitch = 700;
    again.level = 0.25f;
    again.keys(100.0, {0.010, 0.070});
    std::vector<float> y(x.size());
    again.render(100.0, y.data(), y.size());
    double diff = 0;
    for (size_t i = 0; i < x.size(); ++i)
        diff = std::max(diff, double(std::fabs(x[i] - y[i])));
    check("sidetone does not depend on the block size", diff < 1e-6);

    // key changes that are late happen at once; clear() lets go of a held key
    Sidetone held(FS);
    held.key(true, 5.0);
    std::vector<float> z(FS / 10);
    held.render(50.0, z.data(), z.size());
    check("a late key down sounds at once", std::fabs(z[size_t(0.008 * FS)]) + std::fabs(z[size_t(0.0085 * FS)]) > 0.01f
                                                && !held.idle());
    held.key(true, 99.0);
    held.clear();
    held.render(50.1, z.data(), z.size());
    check("clear() ends the tone and what was to come", z.back() == 0.0f && held.idle());
}

void test_find_peak()
{
    std::mt19937 rng(3);
    std::normal_distribution<float> g(0.0f, 0.001f);
    auto spectrum_of = [&](int rate, double hz, float amp) {
        Receiver rx;
        for (int b = 0; b < 2; ++b) {
            std::vector<cfloat> iq(NFFT);
            for (size_t i = 0; i < iq.size(); ++i) {
                const double ph = 2 * M_PI * hz * double(b * NFFT + long(i)) / rate;
                iq[i] = cfloat(g(rng), g(rng)) + amp * cfloat(float(std::cos(ph)), float(std::sin(ph)));
            }
            rx.process(rate, std::move(iq));
        }
        return rx.spectrum();
    };
    double worst = 0;
    bool all_found = true;
    for (const auto &[rate, hz] : {std::pair{192000, 1234.5}, {192000, -8711.2}, {48000, 12345.6},
                                  {48000, -321.7}, {384000, 700.0}}) {
        const std::optional<double> f = find_peak(spectrum_of(rate, hz, 0.01f), rate, hz - 300, hz + 300);
        all_found &= f.has_value();
        if (f)
            worst = std::max(worst, std::fabs(*f - hz) / (double(rate) / NFFT));
    }
    std::printf("     spot: worst error %.3f bins\n", worst);
    check("spot finds a carrier to within a tenth of a bin", all_found && worst < 0.1);
    check("spot finds nothing in noise",
          !find_peak(spectrum_of(192000, 0, 0.0f), 192000, -500, 500).has_value());
    check("spot ignores the skirt of a signal outside the window",
          !find_peak(spectrum_of(192000, 2000, 0.05f), 192000, 1000, 1850).has_value());
}

}  // namespace

void test_tx_telemetry()
{
    // a quiet tone with little gain (0.05 x 2 = 0.1 of full scale): no ALC; loud with lots of gain: the ALC
    // holds the peak at the ceiling and says by how much it cut the gain
    auto run = [](double level, double gain, Mode m = Mode::USB) {
        std::vector<float> tone(4800);
        for (size_t i = 0; i < tone.size(); ++i)
            tone[i] = float(level * std::sin(2 * M_PI * 1000.0 * double(i) / FS));
        auto tx = std::make_unique<Transmitter>();
        tx->set_mode(m);
        tx->mic_gain = gain;
        for (int r = 0; r < 4; ++r)
            tx->process(tone.data(), tone.size());
        return tx;
    };
    auto quiet = run(0.05, 2.0);
    std::printf("     quiet: peak %.3f, ALC %.1f dB\n", quiet->peak.load(), quiet->alc_db.load());
    check("TX telemetry: no ALC on a quiet signal", quiet->alc_db < 0.01 && quiet->peak > 0.09 && quiet->peak < 0.11);
    auto loud = run(0.5, 8.0);
    std::printf("     loud: peak %.3f, ALC %.1f dB\n", loud->peak.load(), loud->alc_db.load());
    check("TX telemetry: ALC holds the ceiling and reports the cut",
          loud->peak > 0.85 && loud->peak <= Transmitter::CEILING + 0.01
              && loud->alc_db > 12.0 && loud->alc_db < 14.0);      // 0.5 x 8 = 4.0 held to 0.9: 13 dB
    auto digi = run(0.05, 8.0, Mode::DIGI);
    check("TX telemetry: DIGI sends the level as given", digi->alc_db < 0.01 && digi->peak < 0.12);

    // the monitor: an upper-sideband 1 kHz tone shows at +1 kHz, nothing at -1 kHz
    const std::vector<float> p = quiet->spectrum();
    const double bin = double(FS) / NFFT;
    auto at = [&](double hz) {
        const long i = std::lround(hz / bin) + NFFT / 2;
        return 10 * std::log10(std::max({p[size_t(i - 1)], p[size_t(i)], p[size_t(i + 1)]}) + 1e-20);
    };
    std::printf("     monitor: +1 kHz %.1f dBFS, -1 kHz %.1f dBFS\n", at(1000), at(-1000));
    check("TX monitor: the tone on its own sideband", at(1000) > -22 && at(1000) < -19 && at(-1000) < at(1000) - 40);

    // the TUNE carrier goes through monitor(): full peak, no ALC, at DC
    Transmitter carrier;
    std::vector<cfloat> c(NFFT, cfloat(0.9f, 0.0f));
    carrier.monitor(c.data(), c.size());
    const std::vector<float> pc = carrier.spectrum();
    check("TX monitor: a carrier", std::fabs(carrier.peak - 0.9) < 1e-3 && carrier.alc_db == 0.0
                                       && std::fabs(10 * std::log10(pc[NFFT / 2]) - 20 * std::log10(0.9)) < 0.5);
}

/// The AGC held through an over: what the receiver hears then (a click 50 dB
/// over the noise) must not turn the gain down for what comes after.
void test_agc_hold()
{
    auto after_click = [](bool hold) {
        Receiver rx;
        rx.agc = Agc::MID;
        rx.volume = 1.0f;
        rx.set_mode(Mode::USB, 200, 2800);
        std::mt19937 rng(9);
        std::normal_distribution<float> g(0.0f, 1e-4f);
        double before = 0.0, after = 0.0;
        for (int b = 0; b < 200; ++b) {    // 21 ms each: 2 s of noise, the click, 0.3 s on
            std::vector<cfloat> iq(1024);
            for (cfloat &v : iq)
                v = cfloat(g(rng), g(rng));
            if (b == 100)
                for (size_t i = 0; i < 64; ++i)
                    iq[i] += cfloat(0.03f, 0.0f);
            rx.hold = hold && b >= 95 && b < 106;
            double s = 0.0;
            for (float v : rx.process(48000, std::move(iq)))
                s += double(v) * v;
            if (b >= 80 && b < 95)
                before += s;
            if (b >= 106 && b < 121)
                after += s;
        }
        return 10.0 * std::log10(after / before);
    };
    const double pumped = after_click(false), held = after_click(true);
    std::printf("     audio after a click: %+.1f dB with the AGC running, %+.1f dB held\n", pumped, held);
    check("a click turns the running AGC down (the test is one)", pumped < -10.0);
    check("AGC held through a click: the gain is as before", std::fabs(held) < 1.5);
}

/// I/Q balance: a signal's copy on the other side of the centre goes, with
/// nothing known but the I/Q; a tone on both sides alike does not mislead it.
void test_iq_balance()
{
    const std::complex<double> a(0.045, -0.025);   // as a QMX: the copy 26 dB down
    std::mt19937 rng(11);
    std::normal_distribution<double> g(0.0, 1e-4);
    auto copy_db = [&](bool correct, bool pickup, bool spur = false) {
        IqBalance bal;
        const size_t n = 48000 * 12, tail = 48000 * 2;
        double sig_re = 0, sig_im = 0, img_re = 0, img_im = 0;
        std::vector<cfloat> blk;
        for (size_t at = 0; at < n; at += 1024) {
            blk.assign(1024, cfloat());
            for (size_t i = 0; i < 1024; ++i) {
                const double t = double(at + i) / 48000.0;
                // keyed, as CW: a steady carrier is taken for one of the radio's own
                const double key1 = std::fmod(t, 0.31) < 0.2 ? 1.0 : 0.3, key2 = std::fmod(t, 0.47) < 0.25 ? 1.0 : 0.2;
                std::complex<double> x = std::polar(0.01 * key1, TWO_PI_T * 5000.0 * t)        // a signal 5 kHz up
                                         + std::polar(0.003 * key2, -TWO_PI_T * 9000.0 * t)   // another, 9 kHz down
                                         + std::complex<double>(g(rng), g(rng));
                std::complex<double> z = x + a * std::conj(x);
                if (spur) {                 // the radio's own: stronger, steady, its copy another matter
                    const std::complex<double> s = std::polar(0.03, -TWO_PI_T * 7000.0 * t);
                    z += s + std::complex<double>(-0.05, 0.04) * std::conj(s);
                }
                if (pickup)                 // after the mixer, in I alone: both sides alike
                    z += 0.02 * std::cos(TWO_PI_T * 1500.0 * t);
                blk[i] = cfloat(float(z.real()), float(z.imag()));
            }
            if (correct)
                bal.process(blk.data(), blk.size());
            if (at >= n - tail)
                for (size_t i = 0; i < 1024; ++i) {
                    const double ph = TWO_PI_T * 5000.0 * double(at + i) / 48000.0;
                    sig_re += blk[i].real() * std::cos(ph) + blk[i].imag() * std::sin(ph);
                    sig_im += blk[i].imag() * std::cos(ph) - blk[i].real() * std::sin(ph);
                    img_re += blk[i].real() * std::cos(ph) - blk[i].imag() * std::sin(ph);
                    img_im += blk[i].imag() * std::cos(ph) + blk[i].real() * std::sin(ph);
                }
        }
        return 10.0 * std::log10((img_re * img_re + img_im * img_im) / (sig_re * sig_re + sig_im * sig_im));
    };
    const double raw = copy_db(false, false), fixed = copy_db(true, false), with_tone = copy_db(true, true);
    std::printf("     I/Q balance: copy %.1f dB as it comes, %.1f dB corrected, %.1f dB with a tone on both sides\n",
                raw, fixed, with_tone);
    check("uncorrected, the copy is 26 dB down (the test is one)", raw > -27.0 && raw < -25.0);
    check("I/Q balance takes the copy 20 dB further down", fixed < raw - 20.0);
    check("... also with a tone picked up after the mixer", with_tone < raw - 20.0);
    const double with_spur = copy_db(true, false, true);
    std::printf("     ... and %.1f dB beside a stronger spur with a copy of its own\n", with_spur);
    check("... and beside one of the radio's own spurs, stronger and with another copy", with_spur < raw - 20.0);
}

/// The squelch: shut on the band's noise, open for a signal from its first
/// block, and shut again a moment after it has gone.
void test_squelch()
{
    const int rate = 48000;
    std::mt19937 rng(11);
    std::normal_distribution<float> g(0.0f, 0.001f);
    // one receiver block of noise, with a carrier `amp` strong 1 kHz up or without
    long n = 0;
    auto block = [&](double amp) {
        std::vector<cfloat> x(1008);
        for (cfloat &v : x) {
            const double ph = 2 * M_PI * 1000.0 * double(n++) / rate;
            v = cfloat(g(rng), g(rng)) + float(amp) * cfloat(float(std::cos(ph)), float(std::sin(ph)));
        }
        return x;
    };
    auto power = [](const std::vector<float> &a) {
        double s = 0;
        for (float v : a)
            s += double(v) * v;
        return s / double(std::max<size_t>(a.size(), 1));
    };

    Receiver rx;
    rx.set_mode(Mode::USB, 100, 3000);
    rx.agc = Agc::OFF;
    double est = 0;
    for (int i = 0; i < 100; ++i) {
        rx.process(rate, block(0));
        if (i >= 50)
            est += Receiver::noise_dbfs(rx.spectrum(), rate, 2900) / 50;
    }
    // 2 x 0.001^2 over 48 kHz, of which 2.9 kHz: -69.2 dBFS
    std::printf("     noise in the passband: measured %.1f dBFS, from the spectrum %.1f\n",
                rx.level_dbfs.load(), est);
    check("squelch: the noise floor from the spectrum is the passband's", std::fabs(est + 69.2) < 1.0);

    rx.squelch = est + 10.0;
    int open = 0;
    double shut_power = 0;
    for (int i = 0; i < 100; ++i) {
        const std::vector<float> a = rx.process(rate, block(0));
        open += !rx.squelched;
        if (i >= 50)
            shut_power += power(a);
    }
    check("squelch: shut on noise, and silent", open <= 30 && rx.squelched && shut_power == 0.0);

    // a signal 20 dB over the noise: heard from its first block on (the audio
    // is a block behind, so the block that opens it carries the one before)
    const std::vector<float> first = rx.process(rate, block(0.0035));
    const bool at_once = !rx.squelched;
    const std::vector<float> second = rx.process(rate, block(0.0035));
    check("squelch: a signal opens it at once", at_once && power(second) > 0.0);
    for (int i = 0; i < 20; ++i)
        rx.process(rate, block(0.0035));
    int held = 0;
    while (held < 200 && !rx.squelched) {
        rx.process(rate, block(0));
        ++held;
    }
    const double hang = held * 1008.0 / rate;
    std::printf("     it stayed open %.2f s after the signal\n", hang);
    check("squelch: it hangs open for a moment, then shuts", hang > 0.4 && hang < 0.9);

    // a narrow CW filter has few samples of noise a block: 5 dB over the
    // noise must still not be opened by it
    Receiver cw;
    cw.set_mode(Mode::CW, -125, 125);
    for (int i = 0; i < 50; ++i)
        cw.process(rate, block(0));
    cw.squelch = Receiver::noise_dbfs(cw.spectrum(), rate, 250) + 5.0;
    for (int i = 0; i < 50; ++i)
        cw.process(rate, block(0));
    int falsely = 0;
    for (int i = 0; i < 1500; ++i) {        // half a minute
        cw.process(rate, block(0));
        falsely += !cw.squelched;
    }
    std::printf("     250 Hz filter, 5 dB over the noise: open %d of 1500 blocks\n", falsely);
    check("squelch: noise in a narrow filter does not open it", falsely < 45);

    rx.squelch = Receiver::SQUELCH_OFF;
    rx.process(rate, block(0));
    check("squelch: off is open", !rx.squelched && power(rx.process(rate, block(0))) > 0.0);
}

/// The speech compressor: more average power from the same peaks, and what
/// its clipping makes stays inside the transmitted band.
void test_compressor()
{
    // something like speech: three tones under a 4 Hz syllable envelope,
    // peaking at the ALC's ceiling with this microphone gain
    std::vector<float> voice(FS * 2);
    for (size_t i = 0; i < voice.size(); ++i) {
        const double t = double(i) / FS;
        const double env = 0.5 - 0.5 * std::cos(2 * M_PI * 4.0 * t);
        voice[i] = float(0.1 * env * env
                         * (std::sin(2 * M_PI * 700 * t) + 0.7 * std::sin(2 * M_PI * 1130 * t)
                            + 0.4 * std::sin(2 * M_PI * 1910 * t)));
    }
    struct Sent {
        double mean = 0, peak = 0, outside = 0, alc = 0;
    };
    auto run = [&](int comp, Mode mode = Mode::USB, int band = Transmitter::TX_BAND_DEFAULT) {
        Transmitter tx;
        tx.set_mode(mode);
        tx.set_band(band);
        tx.mic_gain = 4.0;
        tx.comp = comp;
        std::vector<cfloat> iq;
        for (size_t at = 0; at + 480 <= voice.size(); at += 480) {
            const std::vector<uint8_t> out = tx.process(voice.data() + at, 480);
            for (size_t i = 0; i + 7 < out.size(); i += 8)
                iq.emplace_back(float(int16_t((out[i + 4] << 8) | out[i + 5])) / 32767.0f,
                                float(int16_t((out[i + 6] << 8) | out[i + 7])) / 32767.0f);
        }
        Sent s;
        s.alc = tx.alc_db;
        const size_t from = FS / 2;        // once the ALC has settled
        for (size_t i = from; i < iq.size(); ++i) {
            s.mean += std::norm(iq[i]) / double(iq.size() - from);
            s.peak = std::max(s.peak, double(std::abs(iq[i])));
        }
        // the strongest thing outside the band (and on the other sideband), of the whole
        static const Fft plan(NFFT);
        const Transmitter::Band &b = Transmitter::TX_BANDS[band];
        double out = 0, all = 0;
        for (size_t at = from; at + NFFT <= iq.size(); at += NFFT) {
            std::vector<cfloat> x(iq.begin() + long(at), iq.begin() + long(at) + NFFT);
            for (int i = 0; i < NFFT; ++i)
                x[size_t(i)] *= float(0.5 - 0.5 * std::cos(2 * M_PI * i / (NFFT - 1)));
            plan.forward(x.data());
            for (int i = 0; i < NFFT; ++i) {
                const double hz = (i < NFFT / 2 ? i : i - NFFT) * double(FS) / NFFT;
                const double side = mode == Mode::LSB ? -hz : hz;
                all += std::norm(x[size_t(i)]);
                if (side < b.lo - 250 || side > b.hi + 250)
                    out += std::norm(x[size_t(i)]);
            }
        }
        s.outside = 10 * std::log10(out / all + 1e-20);
        return s;
    };
    const Sent off = run(0), mid = run(2), hard = run(3);
    const double up2 = 10 * std::log10(mid.mean / off.mean), up3 = 10 * std::log10(hard.mean / off.mean);
    std::printf("     comp off: peak %.3f, outside the band %.1f dB\n", off.peak, off.outside);
    std::printf("     comp 2: +%.1f dB average, peak %.3f, outside %.1f dB\n", up2, mid.peak, mid.outside);
    std::printf("     comp 3: +%.1f dB average, peak %.3f, outside %.1f dB\n", up3, hard.peak, hard.outside);
    check("compressor: off leaves the signal as it was", off.peak > 0.8 && off.peak <= Transmitter::CEILING + 0.01);
    check("compressor: more average power, level by level", up2 > 3.0 && up3 > up2 + 0.5 && up3 < 15.0);
    check("compressor: the peaks stay under the ceiling",
          mid.peak <= Transmitter::CEILING + 0.02 && hard.peak <= Transmitter::CEILING + 0.02);
    check("compressor: nothing added outside the band", mid.outside < -45 && hard.outside < -45);
    const Sent lsb = run(3, Mode::LSB);
    check("compressor: the same on the lower sideband",
          lsb.outside < -45 && std::fabs(10 * std::log10(lsb.mean / hard.mean)) < 0.5);
    const Sent digi = run(3, Mode::DIGI);
    const Sent digi_off = run(0, Mode::DIGI);
    check("compressor: not in DIGI", std::fabs(digi.mean - digi_off.mean) < 1e-9);

    // the transmit band: a 250 Hz tone goes out WIDE and not NAR
    std::vector<float> low(FS / 2);
    for (size_t i = 0; i < low.size(); ++i)
        low[i] = float(0.05 * std::sin(2 * M_PI * 250.0 * double(i) / FS));
    auto level = [&](int band) {
        Transmitter tx;
        tx.set_mode(Mode::USB);
        tx.set_band(band);
        tx.mic_gain = 2.0;
        for (size_t at = 0; at + 480 <= low.size(); at += 480)
            tx.process(low.data() + at, 480);
        return tx.peak.load();
    };
    std::printf("     250 Hz tone: WIDE %.4f, NAR %.4f\n", level(2), level(0));
    check("transmit band: WIDE passes 250 Hz, NAR does not", level(2) > 0.09 && level(0) < 0.001);
}

int main()
{
    test_squelch();
    test_compressor();
    test_iq_balance();
    test_agc_hold();
    test_tx_telemetry();
    test_blanker();
    test_noise_reduction();
    test_receiver_paths();
    test_digi_transmit();
    test_auto_notch();
    test_peak_filter();
    test_sidetone();
    test_find_peak();
    std::printf(failures ? "FAILED: %d check(s)\n" : "dsp test passed\n", failures);
    return failures ? 1 : 0;
}
