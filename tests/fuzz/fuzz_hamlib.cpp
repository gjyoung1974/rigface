// The Hamlib backend's rigctld client, fed whatever the program at the other
// end of the connection might answer: the first bytes choose the commands,
// the rest is cut into the lines "rigctld" sends back.
//
//   make fuzz
#include <cmath>
#include <cstdint>
#include <deque>
#include <string>

#include "fuzz.h"
#include "hamlib_ctl.h"

using namespace rigface;

namespace {

struct Canned : hamlib::Link {
    std::deque<std::string> lines;
    size_t sent = 0;
    void send(const std::string &text) override
    {
        FUZZ_CHECK(!text.empty() && text.back() == '\n' && text.size() < 100);
        sent += text.size();
    }
    bool line(std::string &out, double) override
    {
        if (lines.empty())
            return false;
        out = std::move(lines.front());
        lines.pop_front();
        return true;
    }
};

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 2)
        return 0;
    const unsigned first = data[0], count = 1 + data[1] % 12;
    Canned link;
    std::vector<std::string> all;
    {
        std::string line;
        for (size_t i = 2; i < size; ++i) {
            if (data[i] == '\n') {
                all.push_back(line);
                line.clear();
            } else {
                line.push_back(char(data[i]));
            }
        }
        if (!line.empty())
            all.push_back(line);
    }
    link.lines.assign(all.begin(), all.end());

    // the lines as a \dump_state: whatever they say, a panel can be made of it
    if (const std::optional<hamlib::State> st = hamlib::parse_state(all)) {
        const Caps caps = hamlib::caps(*st);
        FUZZ_CHECK(!caps.modes.empty() && caps.modes.size() <= 6);
        FUZZ_CHECK(caps.freq_lo >= 0 && caps.freq_hi > caps.freq_lo);
        FUZZ_CHECK(caps.max_power >= 0 && caps.max_power <= 1e5);
        for (Mode m : caps.modes)
            FUZZ_CHECK(hamlib::mode_of(hamlib::mode_name(m, st->modes)).has_value());
    }

    hamlib::Client c(link, 0.0);
    try {
        for (unsigned i = 0; i < count; ++i) {
            switch ((first + i) % 12) {
            case 0:
                if (const std::optional<int64_t> f = c.freq())
                    FUZZ_CHECK(*f >= 1 && *f < 1'000'000'000'000);
                break;
            case 1:
                if (const std::optional<std::string> m = c.mode())
                    FUZZ_CHECK(!m->empty() && m->size() <= hamlib::MAX_LINE);
                break;
            case 2: c.ptt(); break;
            case 3: c.split(); break;
            case 4:
                if (const std::optional<double> v = c.level("STRENGTH"))
                    FUZZ_CHECK(std::isfinite(*v));
                break;
            case 5: c.state(); break;
            case 6: c.vfo_mode(); break;
            case 7: FUZZ_CHECK(c.info().size() <= hamlib::MAX_LINE); break;
            case 8: c.set_freq(7'074'000); break;
            case 9: c.set_mode("USB"); break;
            case 10: c.set_ptt(false); break;
            default: c.set_split(true) && c.set_split_freq(7'080'000); break;
            }
        }
    } catch (const IoError &) {            // no rigctld: the connection is given up
    }
    // a command or two for each call, and nothing made up from what was answered
    FUZZ_CHECK(link.sent <= count * 2 * 64);

    // the address a user typed
    const hamlib::Target t = hamlib::parse_target(std::string(reinterpret_cast<const char *>(data), size));
    FUZZ_CHECK(t.port >= 1 && t.port <= 65535 && !t.host.empty());
    return 0;
}
