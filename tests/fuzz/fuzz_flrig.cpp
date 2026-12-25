// flrig's XML-RPC protocol, fed whatever a program on the network might send
// to the TCP port. The first byte says how the bytes are cut into reads.
//
//   make fuzz
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

#include "flrig.h"
#include "fuzz.h"

using namespace rigface;

namespace {

struct FakeRig : rigctl::Rig {
    int64_t f = 7'100'000, tf = 14'000'000;
    Mode m = Mode::LSB, om = Mode::USB;
    bool tx = false, sp = false;
    int cur = 0;
    double af = 0.35, wpm = 20;
    size_t sent = 0;

    int64_t freq() override { return f; }
    void set_freq(int64_t hz) override
    {
        FUZZ_CHECK(hz >= caps().freq_lo && hz <= caps().freq_hi);
        f = hz;
    }
    Mode mode() override { return m; }
    int passband() override { return 2400; }
    bool set_mode(Mode x, int w) override
    {
        FUZZ_CHECK(caps().has_mode(x) && w >= -1 && w <= 1'000'000);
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
    Mode other_mode() override { return om; }
    bool set_other_mode(Mode x) override
    {
        FUZZ_CHECK(caps().has_mode(x));
        om = x;
        return true;
    }
    std::vector<int> filters(Mode) override { return {3000, 2400, 1800}; }
    std::optional<double> level(const std::string &n) override
    {
        return n == "AF" ? std::optional<double>(af) : n == "KEYSPD" ? std::optional<double>(wpm) : std::nullopt;
    }
    bool set_level(const std::string &n, double v) override
    {
        FUZZ_CHECK(!std::isnan(v));
        if (n == "AF") {
            FUZZ_CHECK(v >= 0.0 && v <= 1.0);
            af = v;
        } else if (n == "KEYSPD" && v >= 5 && v <= 60) {
            wpm = v;
        } else {
            return false;
        }
        return true;
    }
    bool send_morse(const std::string &text) override
    {
        FUZZ_CHECK(text.find('[') == std::string::npos && text.find(']') == std::string::npos);
        sent += text.size();
        return true;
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
    flrig::Session s(rig);
    size_t got = 0;
    for (size_t at = 0; at < in.size() && !s.quit(); at += chunk) {
        const std::string part = in.substr(at, chunk);
        const std::string reply = s.feed(part);
        got += part.size();
        // a reply is a few hundred bytes for each call, the list of methods the longest
        FUZZ_CHECK(reply.size() <= (got / 16 + 1) * 8192);
    }
    // nobody can have sent more Morse than they sent bytes
    FUZZ_CHECK(rig.sent <= in.size());

    FakeRig again;
    flrig::Session one(again);             // and as the body of one call
    const std::string reply = one.call(in);
    FUZZ_CHECK(reply.rfind("<?xml version=\"1.0\"?>\r\n<methodResponse>", 0) == 0);
    FUZZ_CHECK(reply.size() >= 19 && reply.compare(reply.size() - 19, 19, "</methodResponse>\r\n") == 0);
    return 0;
}
