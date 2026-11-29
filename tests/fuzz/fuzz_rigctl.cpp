// The rigctld protocol, fed whatever a program on the network might send to
// the TCP port. The first byte says how the bytes are cut into reads.
//
//   make fuzz
#include <algorithm>
#include <cstdint>
#include <string>

#include "fuzz.h"
#include "rigctl.h"

using namespace rigface;

namespace {

struct FakeRig : rigctl::Rig {
    int64_t f = 7'100'000, tf = 14'000'000;
    Mode m = Mode::LSB;
    int width = 2400;
    bool tx = false, sp = false;
    int cur = 0;

    int64_t freq() override { return f; }
    void set_freq(int64_t hz) override
    {
        FUZZ_CHECK(hz >= caps().freq_lo && hz <= caps().freq_hi);
        f = hz;
    }
    Mode mode() override { return m; }
    int passband() override { return width; }
    bool set_mode(Mode x, int) override
    {
        if (x == Mode::FM)
            return false;
        m = x;
        return true;
    }
    bool ptt() override { return tx; }
    bool set_ptt(bool on) override
    {
        tx = on;
        return true;
    }
    int vfo() override { return cur; }
    void set_vfo(int v) override
    {
        FUZZ_CHECK(v == 0 || v == 1);
        cur = v;
    }
    bool split() override { return sp; }
    void set_split(bool on) override { sp = on; }
    int64_t tx_freq() override { return tf; }
    void set_tx_freq(int64_t hz) override
    {
        FUZZ_CHECK(hz >= caps().freq_lo && hz <= caps().freq_hi);
        tf = hz;
    }
    double strength() override { return -12.4; }
    Caps caps() override
    {
        return Caps{"fake", {48000}, {Mode::LSB, Mode::USB, Mode::CW}, 100'000, 30'000'000,
                    false, 0, 0, false, 5.0, -20.0};
    }
};

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size == 0)
        return 0;
    // the server reads at most 1024 bytes at a time
    const size_t chunk = data[0] ? std::min<size_t>(data[0] * 5, 1024) : 1024;
    const std::string in(reinterpret_cast<const char *>(data + 1), size - 1);

    FakeRig rig;
    rigctl::Session s(rig);
    size_t sent = 0;
    for (size_t at = 0; at < in.size() && !s.quit(); at += chunk) {
        const std::string part = in.substr(at, chunk);
        const std::string reply = s.feed(part);
        sent += part.size();
        // a reply is a few lines for each command, dump_state the longest
        FUZZ_CHECK(reply.size() <= (sent + 1) * 1024);
    }

    rigctl::Session line(rig);             // and as one command line
    line.command(in.substr(0, in.find('\n')));

    Mode m;
    if (rigctl::mode_from_hamlib(in, m))
        FUZZ_CHECK(rigctl::hamlib_mode(m) != nullptr);
    return 0;
}
