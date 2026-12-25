// The Hamlib backend's protocol half (hamlib_ctl.h): its rigctld client against
// this program's own rigctld server and against replies as Hamlib's rigctld
// writes them, what it reads from \dump_state, and the audio -> I/Q conversion
// against the panel's receiver. No rigctld, network or sound card needed.
//
//   make test
#include <cmath>
#include <cstdio>
#include <deque>
#include <string>

#include "dsp.h"
#include "hamlib_ctl.h"
#include "rigctl.h"

using namespace rigface;

namespace {

int failures = 0;

void check(const std::string &name, bool ok)
{
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", name.c_str());
    failures += !ok;
}

struct FakeRig : rigctl::Rig {
    int64_t f = 7'100'000, tf = 7'100'000;
    Mode m = Mode::LSB;
    bool tx = false, sp = false;
    int cur = 0;

    int64_t freq() override { return f; }
    void set_freq(int64_t hz) override { f = hz; }
    Mode mode() override { return m; }
    int passband() override { return 2400; }
    bool set_mode(Mode x, int) override
    {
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
    void set_vfo(int v) override { cur = v; }
    bool split() override { return sp; }
    void set_split(bool on) override { sp = on; }
    int64_t tx_freq() override { return tf; }
    void set_tx_freq(int64_t hz) override { tf = hz; }
    double strength() override { return -12.0; }
    Caps caps() override
    {
        return Caps{"fake", {48000}, {Mode::LSB, Mode::USB, Mode::CW, Mode::DIGI}, 100'000, 30'000'000,
                    false, 0, 0, false, 5.0, -20.0};
    }
};

/// The client talking to this program's own rigctld server.
struct Loop : hamlib::Link {
    rigctl::Session session;
    std::deque<std::string> lines;
    std::string sent;
    explicit Loop(rigctl::Rig &rig) : session(rig) {}
    void send(const std::string &text) override
    {
        sent += text;
        std::string reply = session.feed(text);
        for (size_t end; (end = reply.find('\n')) != std::string::npos; reply.erase(0, end + 1))
            lines.push_back(reply.substr(0, end));
    }
    bool line(std::string &out, double) override
    {
        if (lines.empty())
            return false;
        out = lines.front();
        lines.pop_front();
        return true;
    }
};

/// Replies written out beforehand; `stale` is what lies there before a command is sent.
struct Script : hamlib::Link {
    std::deque<std::string> lines;
    std::string sent;
    bool keep = true;                      // drain() leaves the lines: they come "late"
    void add(const std::string &text)
    {
        std::string t = text;
        for (size_t end; (end = t.find('\n')) != std::string::npos; t.erase(0, end + 1))
            lines.push_back(t.substr(0, end));
    }
    void send(const std::string &text) override { sent += text; }
    bool line(std::string &out, double) override
    {
        if (lines.empty())
            return false;
        out = lines.front();
        lines.pop_front();
        return true;
    }
    void drain() override
    {
        if (!keep)
            lines.clear();
    }
};

bool throws(const std::function<void()> &fn)
{
    try {
        fn();
    } catch (const IoError &) {
        return true;
    }
    return false;
}

/// Power of `x` at `hz` (positive or negative), against its whole power.
double share(const std::vector<cfloat> &x, double hz)
{
    std::complex<double> acc = 0;
    double all = 0;
    for (size_t n = 0; n < x.size(); ++n) {
        const double ph = -6.283185307179586 * hz * double(n) / hamlib::RATE;
        acc += std::complex<double>(x[n]) * std::complex<double>(std::cos(ph), std::sin(ph));
        all += std::norm(x[n]);
    }
    return std::norm(acc) / double(x.size()) / (all + 1e-30);
}

std::vector<float> tone(double hz, size_t n, double amp = 0.5)
{
    std::vector<float> a(n);
    for (size_t i = 0; i < n; ++i)
        a[i] = float(amp * std::sin(6.283185307179586 * hz * double(i) / hamlib::RATE));
    return a;
}

/// Audio through Remod and then the panel's receiver in the same mode: the
/// tone's share of what comes out, and the gain it had.
std::pair<double, double> round_trip(Mode mode, double hz, double lo, double hi, int pitch, bool agc = false)
{
    hamlib::Remod remod;
    dsp::Receiver rx;
    rx.agc = agc ? dsp::Agc::FAST : dsp::Agc::OFF;
    rx.volume = agc ? 0.1f : 1.0f;
    rx.cw_pitch = pitch;
    rx.set_mode(mode, lo, hi);
    // quiet: with the AGC off the receiver has a fixed gain of 300
    const std::vector<float> in = tone(hz, 4 * 48000, agc ? 0.25 : 0.001);
    std::vector<float> out;
    for (size_t at = 0; at + hamlib::BLOCK <= in.size(); at += hamlib::BLOCK) {
        std::vector<cfloat> iq;
        remod.process(in.data() + at, hamlib::BLOCK, mode, pitch, iq);
        const std::vector<float> a = rx.process(hamlib::RATE, std::move(iq));
        out.insert(out.end(), a.begin(), a.end());
    }
    if (out.size() < 24000)
        return {0.0, 0.0};
    const std::vector<float> tail(out.end() - 16384, out.end());   // past the filters' start
    std::vector<cfloat> c(tail.begin(), tail.end());
    double p = 0;
    for (float v : tail)
        p += double(v) * v;
    // a real tone has half its power at +hz
    return {2.0 * share(c, hz), std::sqrt(2.0 * p / double(tail.size())) / 0.001};
}

}  // namespace

int main()
{
    // ---- addresses
    {
        const RadioAddr a = parse_radio("hamlib"), b = parse_radio("Hamlib:radio.lan:4534"),
                        c = parse_radio("hamlib: [::1]:4000 ");
        check("hamlib is a radio address", a.hamlib && !a.qmx && a.target.empty());
        check("hamlib:host:port", b.hamlib && b.target == "radio.lan:4534");
        check("an HPSDR address is not", !parse_radio("192.168.1.50").hamlib && !parse_radio("qmx").hamlib);
        hamlib::Target t = hamlib::parse_target(a.target);
        check("no host: localhost, rigctld's port", t.host == "localhost" && t.port == 4532 && t.local());
        t = hamlib::parse_target(b.target);
        check("host and port", t.host == "radio.lan" && t.port == 4534 && !t.local() && t.text() == "radio.lan:4534");
        t = hamlib::parse_target(c.target);
        check("IPv6 in brackets", t.host == "::1" && t.port == 4000 && t.local() && t.text() == "[::1]:4000");
        t = hamlib::parse_target("10.0.0.7");
        check("host alone", t.host == "10.0.0.7" && t.port == 4532);
        t = hamlib::parse_target("host:99999");
        check("a port that is none: the usual one", t.host == "host" && t.port == 4532);
        check("127.0.0.1 is this machine", hamlib::parse_target("127.0.0.1:4532").local());
    }

    // ---- against this program's own rigctld server
    {
        FakeRig rig;
        Loop link(rig);
        hamlib::Client c(link);
        check("chk_vfo: not in VFO mode", !c.vfo_mode());
        check("get_freq", c.freq() == 7'100'000);
        check("set_freq", c.set_freq(14'074'000) && rig.f == 14'074'000 && c.freq() == 14'074'000);
        check("get_mode", c.mode() == std::string("LSB"));
        check("set_mode", c.set_mode("PKTUSB") && rig.m == Mode::DIGI && c.mode() == std::string("PKTUSB"));
        check("the filter is kept (passband -1)", link.sent.find("set_mode PKTUSB -1\n") != std::string::npos);
        check("a mode it has not is refused", !c.set_mode("RTTY") && rig.m == Mode::DIGI);
        check("get_ptt", c.ptt() == false);
        check("set_ptt", c.set_ptt(true) && rig.tx && c.ptt() == true && c.set_ptt(false) && !rig.tx);
        check("get_split_vfo", c.split() == false);
        check("split on, with its frequency",
              c.set_split(true) && c.set_split_freq(14'080'000) && rig.sp && rig.tf == 14'080'000
                  && c.split() == true);
        check("split off", c.set_split(false) && !rig.sp);
        const std::optional<double> s = c.level("STRENGTH");
        check("the signal strength", s && std::fabs(*s + 12.0) < 0.51);
        check("a level it has not", !c.level("SWR"));
        check("get_info", c.info() == "Rigface");
        const std::optional<hamlib::State> st = c.state();
        check("dump_state is read", st.has_value());
        check("... and the next command is answered as itself", c.freq() == 14'074'000);
        if (st) {
            const Caps caps = hamlib::caps(*st);
            check("... its modes", caps.modes == std::vector<Mode>({Mode::LSB, Mode::USB, Mode::CW, Mode::DIGI}));
            check("... its frequency range", caps.freq_lo == 100'000 && caps.freq_hi == 30'000'000);
            check("... its levels", (st->get_level & hamlib::LEVEL_STRENGTH) && !(st->get_level & hamlib::LEVEL_SWR));
            check("... DIGI is PKTUSB there", std::string(hamlib::mode_name(Mode::DIGI, st->modes)) == "PKTUSB");
        }
        check("every command was sent extended, by its long name",
              link.sent.find("+\\get_freq\n") == 0 + std::string("\\chk_vfo\n").size());
    }

    // ---- replies as Hamlib's rigctld (4.6.2, dummy rig) writes them
    {
        Script link;
        hamlib::Client c(link);
        link.add("get_freq:\nFrequency: 145000000\nRPRT 0\n");
        check("Frequency: 145000000", c.freq() == 145'000'000);
        link.add("get_mode:\nMode: FM\nPassband: 15000\nRPRT 0\n");
        check("Mode: FM", c.mode() == std::string("FM"));
        link.add("get_level: STRENGTH\n-44\nRPRT 0\n");
        check("a level is a bare line", c.level("STRENGTH") == -44.0);
        link.add("get_ptt:\nRPRT -11\n");
        check("a rig that cannot tell its PTT", !c.ptt());
        link.add("get_split_vfo:\nSplit: 1\nTX VFO: VFOB\nRPRT 0\n");
        check("Split: 1", c.split() == true);
        link.add("get_info:\nInfo: Nothing much (dummy)\nRPRT 0\n");
        check("Info", c.info() == "Nothing much (dummy)");
        link.add("set_freq: 7074000\nRPRT 0\n");
        check("set_freq: 7074000", c.set_freq(7'074'000));
        link.add("set_mode: USB -1\nRPRT -1\nset_mode: USB 0\nRPRT 0\n");
        check("a rigctld without passband -1 is given 0", c.set_mode("USB") && link.sent.find("set_mode USB 0\n") != std::string::npos);
        link.sent.clear();
        link.add("set_mode: LSB 0\nRPRT 0\n");
        check("... from then on", c.set_mode("LSB") && link.sent == "+\\set_mode LSB 0\n");
        link.add("dump_state:\n1\n1\n0\n150000.000000 30000000.000000 0x1ff -1 -1 0x3 0xf\n0 0 0 0 0 0 0\n"
                 "0 0 0 0 0 0 0\n0 0\n0 0\n0\n0\n0\n0\n\n\n0x0\n0x0\n0x40000000\n0x0\n0x0\n0x0\nRPRT 0\n"
                 "get_info:\nInfo: x\nRPRT 0\n");
        std::optional<hamlib::State> st = c.state();
        check("dump_state with a first line and RPRT (Hamlib 4.6)", st && st->modes == 0x1ff && st->get_level == 0x40000000);
        link.add("0\n2\n2\n150000.000000 30000000.000000 0x1ff -1 -1 0x3 0xf\n0 0 0 0 0 0 0\n"
                 "0 0 0 0 0 0 0\n0 0\n0 0\n0\n0\n0\n0\n\n\n0x0\n0x0\n0x40000000\n0x0\n0x0\n0x0\n"
                 "vfo_ops=0x83\ndone\nget_info:\nInfo: x\nRPRT 0\n");
        st = c.state();
        check("... plain, with more lines after the masks", st && st->freq_hi == 30'000'000 && st->get_level == 0x40000000);
        link.add("RPRT -11\nget_info:\nRPRT -11\n");
        check("... refused: no state, and no harm", !c.state());
        link.add("ChkVFO: 0\n");
        check("ChkVFO: 0", !c.vfo_mode());
        link.add("CHKVFO 1\n");
        check("CHKVFO 1: started with --vfo", c.vfo_mode());
        link.add("0\n");
        check("a bare 0", !c.vfo_mode());

        // one RPRT too many after an error: the next answer is still the next command's
        link.add("get_level: FOO\nRPRT -1\nRPRT 0\nget_freq:\nFrequency: 7030000\nRPRT 0\n");
        check("an error", !c.level("FOO"));
        check("a line left over does not shift the replies", c.freq() == 7'030'000);
        link.add("RPRT 0\nget_mode:\nMode: USB\nPassband: 2400\nget_freq:\nFrequency: 7030000\nRPRT 0\n");
        check("... nor a whole stale reply", c.freq() == 7'030'000);
        link.add("RPRT -1\n");
        check("an error without its first line", !c.freq());

        check("no answer: the connection is given up", throws([&] { c.freq(); }));
        link.add("get_freq:\nFrequency: 1\n");
        check("half an answer likewise", throws([&] { c.freq(); }));
        link.add("get_freq:\n" + std::string(5000, 'x') + "\nRPRT 0\n");
        check("a line too long is not rigctld", throws([&] { c.freq(); }));
        link.lines.clear();
        link.add("SSH-2.0-OpenSSH_9.6\n");
        check("nor is another service", throws([&] { c.vfo_mode(); }));
        link.add("get_freq:\nFrequency: 1e40\nRPRT 0\n");
        check("a frequency out of this world", !c.freq());
        link.add("get_freq:\nFrequency: banana\nRPRT 0\n");
        check("... or no number", !c.freq());
        link.add("get_freq:\nRPRT 5\n");
        check("RPRT with a positive number is no reply", throws([&] { c.freq(); }));
        for (int i = 0; i < 500; ++i)
            link.add("get_freq:\n");
        check("an endless reply is given up", throws([&] { c.freq(); }));
    }

    // ---- \dump_state of Hamlib's dummy rig
    {
        const std::vector<std::string> dummy = {
            "1", "1", "0",
            "150000.000000 1500000000.000000 0x1ff -1 -1 0x17e00007 0xf", "0 0 0 0 0 0 0",
            "150000.000000 1500000000.000000 0x1ff 5000 100000 0x17e00007 0xf", "0 0 0 0 0 0 0",
            "0x1ff 1", "0x1ff 0", "0 0",
            "0xc 2400", "0xc 1800", "0xc 3000", "0xc 0", "0x2 500", "0x1 8000", "0x20 15000", "0 0",
            "9990", "9990", "10000", "0", "10 ", "10 20 30 ",
            "0xffffffffffffffff", "0xffffffffffffffff", "0xfffffffff7ffffff", "0xfffeff7083ffffff",
            "0xffffffffffffffff", "0xffffffffffffffbf"};
        const std::optional<hamlib::State> st = hamlib::parse_state(dummy);
        check("the dummy rig's state", st.has_value());
        if (st) {
            check("... modes 0x1ff", st->modes == 0x1ff);
            check("... 150 kHz to 1.5 GHz", st->freq_lo == 150'000 && st->freq_hi == 1'500'000'000);
            check("... 100 W", st->max_power == 100.0);
            check("... levels", st->get_level == 0xfffffffff7ffffffull && st->set_level == 0xfffeff7083ffffffull);
            const Caps caps = hamlib::caps(*st);
            check("... all six modes (DIGI as USB)", caps.modes.size() == 6
                  && std::string(hamlib::mode_name(Mode::DIGI, st->modes)) == "USB");
            check("... a power meter in watts", caps.max_power == 100.0);
            check("... its own power and RF gain left alone", !caps.has_drive && !caps.has_rf_gain);
            check("... kind", std::string(caps.kind) == "hamlib");
        }
        std::vector<std::string> cut = dummy;
        cut.resize(20);
        check("half a state is none", !hamlib::parse_state(cut));
        check("nor is an empty one", !hamlib::parse_state({}));
        std::vector<std::string> odd = dummy;
        odd[3] = "banana 1 2 3 4 5 6";
        check("nor one with words for numbers", !hamlib::parse_state(odd));
        std::vector<std::string> none = dummy;
        none[3] = "0 0 0 0 0 0 0";
        none.erase(none.begin() + 4);
        const std::optional<hamlib::State> bare = hamlib::parse_state(none);
        check("a rig that lists no ranges: the usual modes and range",
              bare && hamlib::caps(*bare).modes == hamlib::caps().modes && hamlib::caps(*bare).freq_hi == 60'000'000);
    }

    // ---- modes
    check("CWR is CW", hamlib::mode_of("CWR") == Mode::CW && hamlib::mode_of("CW") == Mode::CW);
    check("PKTUSB is DIGI", hamlib::mode_of("PKTUSB") == Mode::DIGI);
    check("RTTY is none of ours", !hamlib::mode_of("RTTY") && !hamlib::mode_of("PKTLSB") && !hamlib::mode_of(""));
    check("CW where there is only CWR",
          std::string(hamlib::mode_name(Mode::CW, hamlib::MODE_CWR)) == "CWR"
              && std::string(hamlib::mode_name(Mode::CW, 0)) == "CW");

    // ---- audio -> I/Q
    {
        const std::vector<float> a = tone(1000.0, 48000);
        const auto side = [&a](Mode mode, int pitch, double hz) {
            hamlib::Remod r;
            std::vector<cfloat> iq;
            r.process(a.data(), a.size(), mode, pitch, iq);
            const std::vector<cfloat> tail(iq.end() - 16000, iq.end());
            return share(tail, hz);
        };
        check("USB: a 1 kHz note is 1 kHz above the centre", side(Mode::USB, 0, 1000) > 0.99);
        check("... with nothing left below it", side(Mode::USB, 0, -1000) < 1e-6);
        check("LSB: 1 kHz below", side(Mode::LSB, 0, -1000) > 0.99 && side(Mode::LSB, 0, 1000) < 1e-6);
        check("DIGI as USB", side(Mode::DIGI, 0, 1000) > 0.99);
        check("CW: a note at the pitch is on the dial", side(Mode::CW, 1000, 0) > 0.99);
        check("... one 300 Hz higher is 300 Hz up", side(Mode::CW, 700, 300) > 0.99);
        hamlib::Remod r;
        std::vector<cfloat> iq;
        const float bad[4] = {NAN, INFINITY, -INFINITY, 0.5f};
        r.process(bad, 4, Mode::USB, 0, iq);
        r.process(bad, 4, Mode::AM, 0, iq);
        r.process(bad, 4, Mode::FM, 0, iq);
        bool finite = iq.size() == 12;
        for (const cfloat &v : iq)
            finite = finite && std::isfinite(v.real()) && std::isfinite(v.imag());
        check("samples that are no numbers do no harm", finite);
    }
    {
        // through the panel's own receiver: what the rig gave is what is heard
        const auto [usb, usb_gain] = round_trip(Mode::USB, 1000.0, 200, 2800, 600);
        check("USB through the receiver: the same note", usb > 0.98);
        const auto [lsb, lsb_gain] = round_trip(Mode::LSB, 1000.0, -2800, -200, 600);
        check("LSB likewise", lsb > 0.98);
        check("... at the same level", usb_gain > 100 && std::fabs(lsb_gain / usb_gain - 1.0) < 0.02);
        const auto [cw, cw_gain] = round_trip(Mode::CW, 700.0, -250, 250, 700);
        check("CW: the rig's note at the rig's pitch", cw > 0.98 && std::fabs(cw_gain / usb_gain - 1.0) < 0.05);
        // AM with the AGC, as it is used: the carrier is a level the receiver takes a while to find
        const auto [am, am_gain] = round_trip(Mode::AM, 1000.0, -3000, 3000, 600, true);
        check("AM: the same note", am > 0.95 && am_gain > 0);
        const auto [fm, fm_gain] = round_trip(Mode::FM, 1000.0, -6000, 6000, 600);
        check("FM: the same note", fm > 0.9 && fm_gain > 0.05);
    }

    std::printf(failures ? "%d FAILED\n" : "all hamlib tests passed\n", failures);
    return failures ? 1 : 0;
}
