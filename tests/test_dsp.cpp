// The noise blanker, noise reduction and DIGI transmit on synthetic signals;
// no display, sound or radio needed.
//
//   make test
#include <cmath>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include "dsp.h"

using namespace rigface;
using namespace rigface::dsp;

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

}  // namespace

int main()
{
    test_blanker();
    test_noise_reduction();
    test_receiver_paths();
    test_digi_transmit();
    std::printf(failures ? "FAILED: %d check(s)\n" : "dsp test passed\n", failures);
    return failures ? 1 : 0;
}
