// The rigctld protocol against a pretend radio; no display or network needed.
//
//   make test
#include <cstdio>
#include <string>

#include "rigctl.h"

using namespace rigface;

namespace {

int failures = 0;

void check(const std::string &name, bool ok)
{
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", name.c_str());
    failures += !ok;
}

void expect(rigctl::Session &s, const std::string &sent, const std::string &want)
{
    const std::string got = s.feed(sent);
    check(sent.substr(0, sent.find('\n')) + " -> " + want.substr(0, want.find('\n')), got == want);
    if (got != want)
        std::printf("     got: \"%s\"\n", got.c_str());
}

struct FakeRig : rigctl::Rig {
    int64_t f = 7'100'000;
    Mode m = Mode::LSB;
    int width = 2400, last_width = -99;
    bool tx = false, can_tx = true;
    int cur = 0;
    bool sp = false;
    int64_t tf = 14'000'000;

    int64_t freq() override { return f; }
    void set_freq(int64_t hz) override { f = hz; }
    Mode mode() override { return m; }
    int passband() override { return width; }
    bool set_mode(Mode x, int w) override
    {
        if (x == Mode::FM)
            return false;                  // like a QMX
        m = x;
        last_width = w;
        return true;
    }
    bool ptt() override { return tx; }
    bool set_ptt(bool on) override
    {
        if (on && !can_tx)
            return false;
        tx = on;
        return true;
    }
    int vfo() override { return cur; }
    void set_vfo(int v) override { cur = v; }
    bool split() override { return sp; }
    void set_split(bool on) override { sp = on; }
    int64_t tx_freq() override { return tf; }
    void set_tx_freq(int64_t hz) override { tf = hz; }
    double strength() override { return -12.4; }
    Caps caps() override
    {
        return Caps{"fake", {48000}, {Mode::LSB, Mode::USB, Mode::CW}, 100'000, 30'000'000,
                    false, 0, 0, false, 5.0, -20.0};
    }
};

}  // namespace

int main()
{
    FakeRig rig;
    rigctl::Session s(rig);

    expect(s, "f\n", "7100000\n");
    expect(s, "F 14074000\n", "RPRT 0\n");
    check("frequency set", rig.f == 14'074'000);
    expect(s, "F 14074500.000000\n", "RPRT 0\n");     // as Hamlib's NET rigctl sends it
    check("fractional frequency", rig.f == 14'074'500);
    expect(s, "\\set_freq 7074000\n", "RPRT 0\n");
    expect(s, "\\get_freq\n", "7074000\n");
    expect(s, "F 99999999999\n", "RPRT -1\n");
    expect(s, "F banana\n", "RPRT -1\n");
    expect(s, "F 1e300\n", "RPRT -1\n");
    expect(s, "F nan\n", "RPRT -1\n");
    expect(s, "M USB 1e300\n", "RPRT -1\n");
    check("frequency unchanged by nonsense", rig.f == 7'074'000);
    expect(s, "F\n", "RPRT -1\n");

    expect(s, "m\n", "LSB\n2400\n");
    expect(s, "M USB 0\n", "RPRT 0\n");
    check("mode set", rig.m == Mode::USB && rig.last_width == 0);
    expect(s, "M PKTUSB 3000\n", "RPRT 0\n");
    check("data mode maps to USB", rig.m == Mode::USB && rig.last_width == 3000);
    expect(s, "M CW -1\n", "RPRT 0\n");
    check("passband -1 is passed on", rig.m == Mode::CW && rig.last_width == -1);
    expect(s, "M FM 0\n", "RPRT -11\n");
    expect(s, "M RTTY 0\n", "RPRT -1\n");

    expect(s, "t\n", "0\n");
    expect(s, "T 1\n", "RPRT 0\n");
    expect(s, "t\n", "1\n");
    expect(s, "T 0\n", "RPRT 0\n");
    rig.can_tx = false;
    expect(s, "T 1\n", "RPRT -9\n");
    check("PTT refused leaves receive", !rig.tx);

    expect(s, "v\n", "VFOA\n");
    expect(s, "V VFOB\n", "RPRT 0\n");
    expect(s, "v\n", "VFOB\n");
    expect(s, "V Main\n", "RPRT 0\n");
    check("Main is VFO A", rig.cur == 0);
    expect(s, "V VFOC\n", "RPRT -1\n");
    expect(s, "s\n", "0\nVFOA\n");
    expect(s, "S 0 VFOA\n", "RPRT 0\n");
    expect(s, "S 1 VFOB\n", "RPRT 0\n");
    check("split on", rig.sp);
    expect(s, "s\n", "1\nVFOB\n");
    expect(s, "S 1 VFOA\n", "RPRT -11\n");     // transmit on the receive VFO: no
    expect(s, "S 1 TX\n", "RPRT 0\n");
    expect(s, "I 14025500\n", "RPRT 0\n");
    check("split frequency set", rig.tf == 14'025'500);
    expect(s, "i\n", "14025500\n");
    expect(s, "I 99999999999\n", "RPRT -1\n");
    expect(s, "X CW 0\n", "RPRT 0\n");
    expect(s, "x\n", "CW\n2400\n");
    // Hamlib's NET rigctl (WSJT-X "Split Operation: Rig") selects the transmit VFO
    // around the command: "V VFOB", "I ...", "V VFOA". The frequency is VFO B's,
    // which is then the current one
    {
        const int64_t f0 = rig.f;
        expect(s, "V VFOB\n", "RPRT 0\n");
        expect(s, "s\n", "1\nVFOB\n");
        expect(s, "I 14074000\n", "RPRT 0\n");
        check("split frequency goes to the transmit VFO while it is selected",
              rig.f == 14'074'000 && rig.tf == 14'025'500);
        expect(s, "i\n", "14074000\n");
        expect(s, "V VFOA\n", "RPRT 0\n");
        expect(s, "i\n", "14025500\n");
        rig.f = f0;
    }
    expect(s, "S 0 VFOA\n", "RPRT 0\n");
    check("split off", !rig.sp);
    expect(s, "S 2 VFOB\n", "RPRT -1\n");

    expect(s, "l STRENGTH\n", "-12\n");
    expect(s, "l RFPOWER\n", "RPRT -11\n");
    expect(s, "\\chk_vfo\n", "0\n");
    expect(s, "\\get_powerstat\n", "1\n");
    expect(s, "\\get_lock_mode\n", "0\nRPRT 0\n");
    expect(s, "Z\n", "RPRT -4\n");
    expect(s, "\\no_such_thing\n", "RPRT -4\n");

    // several commands to a line, CR LF, and a line split across reads
    expect(s, "fmv\r\n", "7074000\nCW\n2400\nVFOA\n");
    expect(s, "F 7075000 f\n", "RPRT 0\n7075000\n");
    expect(s, "f", "");
    expect(s, "\n", "7075000\n");

    // extended responses
    expect(s, "+f\n", "get_freq:\nFrequency: 7075000\nRPRT 0\n");
    expect(s, "+F 7076000\n", "set_freq: 7076000\nRPRT 0\n");
    expect(s, ";m\n", "get_mode:;Mode: CW;Passband: 2400;RPRT 0\n");
    expect(s, "+\\get_ptt\n", "get_ptt:\nPTT: 0\nRPRT 0\n");

    const std::string dump = s.feed("\\dump_state\n");
    check("dump_state: protocol 1, NET rigctl model",
          dump.rfind("1\n2\n1\n100000.000000 30000000.000000 0x", 0) == 0);
    check("dump_state: PTT by command, ends with done",
          dump.find("ptt_type=0x1\n") != std::string::npos && dump.size() > 5
              && dump.compare(dump.size() - 5, 5, "done\n") == 0);
    check("dump_state: modes LSB USB CW + data and reverse",
          dump.find(" 0xc8e -1 -1 ") != std::string::npos);

    expect(s, "q\nf\n", "RPRT 0\n");
    check("q ends the session", s.quit());

    rigctl::Session junk(rig);
    junk.feed(std::string(5000, 'x'));
    check("a client that sends no lines is dropped", junk.quit());

    std::printf(failures ? "FAILED: %d check(s)\n" : "rigctl test passed\n", failures);
    return failures ? 1 : 0;
}
