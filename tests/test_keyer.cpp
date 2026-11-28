// The CW keyer's timing on scripted paddle presses; no serial port or radio needed.
//
//   make test
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

#include "keyer.h"

using namespace rigface::keyer;

namespace {

int failures = 0;

void check(const std::string &name, bool ok)
{
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", name.c_str());
    failures += !ok;
}

struct Mark {
    double start, length;                  // milliseconds
};

/// Run the keyer at 1 ms steps for `ms` with the paddles as `paddles(t)` says;
/// the key-down periods it makes.
std::vector<Mark> run(Mode mode, double wpm, double ms,
                      const std::function<std::pair<bool, bool>(double)> &paddles)
{
    Keyer k;
    k.mode = mode;
    k.wpm = wpm;
    std::vector<Mark> out;
    bool down = false;
    for (int i = 0; i <= int(ms); ++i) {
        const double t = i;
        const auto [dit, dah] = paddles(t);
        const bool key = k.step(t / 1000.0, dit, dah);
        if (key && !down)
            out.push_back({t, 0});
        if (!key && down)
            out.back().length = t - out.back().start;
        down = key;
    }
    if (down)
        out.back().length = ms - out.back().start;
    return out;
}

/// Marks as dits and dahs ('.' / '-'), checking each length is right within 1 ms.
std::string pattern(const std::vector<Mark> &marks, double unit_ms)
{
    std::string s;
    for (const Mark &m : marks) {
        if (std::fabs(m.length - unit_ms) <= 1.0)
            s += '.';
        else if (std::fabs(m.length - 3 * unit_ms) <= 1.0)
            s += '-';
        else
            s += '?';
    }
    return s;
}

void test_names()
{
    bool ok = true;
    for (Mode m : MODES)
        ok = ok && mode_from(mode_name(m)) == m;
    check("mode names round trip", ok && !mode_from("bug"));
}

void test_straight()
{
    // pressed 10..110 ms, with contact bounce at 10..12 and 110..111
    auto marks = run(Mode::STRAIGHT, 20, 200, [](double t) {
        const bool bounce = t == 11 || t == 111;
        const bool on = t >= 10 && t < 110;
        return std::pair{on != bounce, false};
    });
    check("straight key follows the contact, debounced",
          marks.size() == 1 && std::fabs(marks[0].start - 15) <= 1 && std::fabs(marks[0].length - 100) <= 2);
    if (!marks.empty())
        std::printf("     down at %.0f ms for %.0f ms\n", marks[0].start, marks[0].length);
}

void test_iambic()
{
    const double unit = 60.0;              // 20 WPM
    // a held dit paddle: dits a unit long with a unit between them
    // (held 0..900 ms: dits start at 0, 120 ... 840)
    auto dits = run(Mode::IAMBIC_B, 20, 1100, [](double t) { return std::pair{t < 900, false}; });
    bool spaced = dits.size() >= 2;
    for (size_t i = 1; i < dits.size(); ++i)
        spaced = spaced && std::fabs(dits[i].start - dits[i - 1].start - 2 * unit) <= 1;
    check("held dit paddle repeats dits", pattern(dits, unit) == std::string(dits.size(), '.')
                                              && dits.size() == 8 && spaced);

    auto dahs = run(Mode::IAMBIC_B, 20, 470, [](double t) { return std::pair{false, t < 470}; });
    check("held dah paddle repeats dahs three units long", pattern(dahs, unit) == "--");

    // squeezed from rest and released during the dah (120..300 ms)
    auto squeeze = [](double t) { return std::pair{t < 250, t < 250}; };
    const std::string a = pattern(run(Mode::IAMBIC_A, 20, 800, squeeze), unit);
    const std::string b = pattern(run(Mode::IAMBIC_B, 20, 800, squeeze), unit);
    std::printf("     squeeze released mid-dah: mode A \"%s\", mode B \"%s\"\n", a.c_str(), b.c_str());
    check("iambic A: squeeze ends with the element being sent", a == ".-");
    check("iambic B: squeeze sends one more alternate element", b == ".-.");

    // dah tapped and let go while a dit is still being sent: remembered
    const std::string mem = pattern(run(Mode::IAMBIC_A, 20, 600, [](double t) {
                                        return std::pair{t < 30, t >= 20 && t < 40};
                                    }),
                                    unit);
    check("paddle memory: a dah tapped during a dit follows it", mem == ".-");

    auto fast = run(Mode::IAMBIC_B, 30, 200, [](double t) { return std::pair{t < 30, false}; });
    check("speed sets the element length", pattern(fast, 40.0) == ".");
}

}  // namespace

int main()
{
    test_names();
    test_straight();
    test_iambic();
    std::printf(failures ? "FAILED: %d check(s)\n" : "keyer test passed\n", failures);
    return failures ? 1 : 0;
}
