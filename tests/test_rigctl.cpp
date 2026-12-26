// The rigctld protocol against a pretend radio; no display or network needed.
//
//   make test
#include <cstdio>
#include <map>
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

    // a rig with a volume knob, a keyer, AGC, a noise blanker and a notch,
    // and a power meter; no RF gain, no power control
    std::map<std::string, double> lv = {{"AF", 0.35}, {"KEYSPD", 20}, {"AGC", rigctl::AGC_MEDIUM},
                                        {"NR", 0.0},  {"SWR", 1.0},   {"RFPOWER_METER", 0.0}};
    std::map<std::string, bool> fn = {{"NB", false}, {"ANF", true}};
    int ts = 100, rit_hz = 0;
    std::string sent, last_op;
    bool keyer = true;
    std::optional<double> level(const std::string &n) override
    {
        return lv.count(n) ? std::optional<double>(lv[n]) : std::nullopt;
    }
    bool set_level(const std::string &n, double v) override
    {
        if (!lv.count(n) || (n == "KEYSPD" && (v < 5 || v > 60)))
            return false;
        lv[n] = v;
        return true;
    }
    std::optional<bool> func(const std::string &n) override
    {
        return fn.count(n) ? std::optional<bool>(fn[n]) : std::nullopt;
    }
    bool set_func(const std::string &n, bool on) override
    {
        fn[n] = on;
        return true;
    }
    std::vector<std::string> vfo_ops() override { return {"CPY", "XCHG", "BAND_UP"}; }
    bool vfo_op(const std::string &op) override
    {
        last_op = op;
        return op != "BAND_UP";            // as from the highest band
    }
    int step() override { return ts; }
    bool set_step(int hz) override
    {
        if (hz != 10 && hz != 100 && hz != 1000)
            return false;
        ts = hz;
        return true;
    }
    int rit() override { return rit_hz; }
    // RIT that can be set, once max is: as the panel's own
    int max = 0, xit_hz = 0;
    int max_rit() override { return max; }
    int max_xit() override { return max; }
    int xit() override { return xit_hz; }
    bool set_rit(int hz) override
    {
        rit_hz = hz;
        return true;
    }
    bool set_xit(int hz) override
    {
        xit_hz = hz;
        return true;
    }
    bool send_morse(const std::string &text) override
    {
        if (keyer)
            sent += text;
        return keyer;
    }
    bool stop_morse() override
    {
        sent.clear();
        return keyer;
    }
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
    expect(s, "l RFPOWER\n", "RPRT -11\n");     // a level, but not one this rig has
    expect(s, "l NOSUCH\n", "RPRT -1\n");

    // levels: 0..1 for the knobs, whole numbers for the rest
    expect(s, "l AF\n", "0.350000\n");
    expect(s, "L AF 0.5\n", "RPRT 0\n");
    check("volume set", rig.lv["AF"] == 0.5);
    expect(s, "L AF 0.500000\n", "RPRT 0\n");     // as Hamlib's NET rigctl sends it
    expect(s, "L AF 1.5\n", "RPRT -1\n");
    expect(s, "L AF -0.1\n", "RPRT -1\n");
    expect(s, "L AF nan\n", "RPRT -1\n");
    expect(s, "L AF\n", "RPRT -1\n");
    check("volume unchanged by nonsense", rig.lv["AF"] == 0.5);
    expect(s, "l KEYSPD\n", "20\n");
    expect(s, "L KEYSPD 25\n", "RPRT 0\n");
    expect(s, "L KEYSPD 500\n", "RPRT -1\n");    // the rig said no
    check("keyer speed set", rig.lv["KEYSPD"] == 25);
    expect(s, "l AGC\n", "5\n");
    expect(s, "L RFPOWER 0.5\n", "RPRT -11\n");
    expect(s, "L STRENGTH 0\n", "RPRT -11\n");   // a meter
    expect(s, "L SWR 0.5\n", "RPRT -11\n");
    expect(s, "l SWR\n", "1.000000\n");
    expect(s, "l ?\n", "AF NR KEYSPD AGC SWR STRENGTH RFPOWER_METER \n");
    expect(s, "L ?\n", "AF NR KEYSPD AGC \n");
    expect(s, "\\set_level AF 0.25 \\get_level AF\n", "RPRT 0\n0.250000\n");

    // functions
    expect(s, "u NB\n", "0\n");
    expect(s, "u ANF\n", "1\n");
    expect(s, "U NB 1\n", "RPRT 0\n");
    check("noise blanker on", rig.fn["NB"]);
    expect(s, "U NB 2\n", "RPRT -1\n");
    expect(s, "U VOX 1\n", "RPRT -1\n");
    expect(s, "U APF 1\n", "RPRT -11\n");
    expect(s, "u APF\n", "RPRT -11\n");
    expect(s, "u ?\n", "NB ANF \n");

    // VFO operations
    expect(s, "G CPY\n", "RPRT 0\n");
    check("CPY reached the rig", rig.last_op == "CPY");
    expect(s, "G BAND_UP\n", "RPRT -9\n");
    expect(s, "G TOGGLE\n", "RPRT -11\n");       // not one this rig does
    expect(s, "G TUNE\n", "RPRT -1\n");
    expect(s, "G ?\n", "CPY XCHG BAND_UP \n");

    // tuning step, RIT and XIT
    expect(s, "n\n", "100\n");
    expect(s, "N 1000\n", "RPRT 0\n");
    expect(s, "N 37\n", "RPRT -11\n");
    expect(s, "N 0\n", "RPRT -1\n");
    check("tuning step set", rig.ts == 1000);
    rig.rit_hz = -120;
    expect(s, "j\n", "-120\n");
    expect(s, "J 0\n", "RPRT 0\n");
    expect(s, "J 100\n", "RPRT -11\n");
    expect(s, "z\n", "0\n");
    expect(s, "Z 0\n", "RPRT 0\n");
    expect(s, "Z 100\n", "RPRT -11\n");
    rig.max = 9990;                             // a rig whose RIT and XIT can be set
    expect(s, "J 100\n", "RPRT 0\n");
    expect(s, "j\n", "100\n");
    expect(s, "Z -9990\n", "RPRT 0\n");
    expect(s, "z\n", "-9990\n");
    expect(s, "J 10000\n", "RPRT -1\n");       // further than it goes
    expect(s, "J 0\n", "RPRT 0\n");
    check("RIT and XIT set", rig.rit_hz == 0 && rig.xit_hz == -9990);
    rig.max = 0;

    // CW text: the rest of the line
    expect(s, "b CQ CQ DE W1AW  \n", "RPRT 0\n");
    check("Morse text passed on whole", rig.sent == "CQ CQ DE W1AW");
    expect(s, "\\send_morse TEST\n", "RPRT 0\n");
    expect(s, "b\n", "RPRT -1\n");
    expect(s, "\\stop_morse\n", "RPRT 0\n");
    check("Morse stopped", rig.sent.empty());
    rig.keyer = false;
    expect(s, "b CQ\n", "RPRT -9\n");
    rig.keyer = true;

    // split frequency and mode in one
    expect(s, "K 14030000 CW 500\n", "RPRT 0\n");
    check("split frequency and mode set", rig.tf == 14'030'000 && rig.m == Mode::CW && rig.last_width == 500);
    expect(s, "k\n", "14030000\nCW\n2400\n");
    expect(s, "K 14031000 RTTY 0\n", "RPRT -1\n");
    check("nothing changed when part of it could not be", rig.tf == 14'030'000);
    rig.tf = 14'025'500;
    expect(s, "\\chk_vfo\n", "0\n");
    expect(s, "\\get_powerstat\n", "1\n");
    expect(s, "\\get_lock_mode\n", "0\nRPRT 0\n");
    expect(s, "Y 1 0\n", "RPRT -4\n");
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
    expect(s, "+l AF\n", "get_level: AF\nLevel Value: 0.250000\nRPRT 0\n");
    expect(s, "+u NB\n", "get_func: NB\nFunc Status: 1\nRPRT 0\n");
    expect(s, "+L AF 0.3\n", "set_level: AF 0.3\nRPRT 0\n");

    const std::string dump = s.feed("\\dump_state\n");
    check("dump_state: protocol 1, NET rigctl model",
          dump.rfind("1\n2\n1\n100000.000000 30000000.000000 0x", 0) == 0);
    check("dump_state: PTT by command, ends with done",
          dump.find("ptt_type=0x1\n") != std::string::npos && dump.size() > 5
              && dump.compare(dump.size() - 5, 5, "done\n") == 0);
    check("dump_state: modes LSB USB CW + data and reverse",
          dump.find(" 0xc8e -1 -1 ") != std::string::npos);
    // no AM or FM here: a filter line for no modes would end Hamlib's list early
    check("dump_state: filters for the modes there are, and no others",
          dump.find("\n0xc0c 2400\n0x82 500\n0 0\n0\n0\n0\n0\n0\n0\n0x102\n") != std::string::npos);
    // functions NB ANF; levels AF NR KEYSPD AGC SWR STRENGTH RFPOWER_METER, the
    // first four of them to set; operations CPY XCHG BAND_UP
    check("dump_state: functions, levels and VFO operations",
          dump.find("\n0x102\n0x102\n0x150024108\n0x24108\n0x0\n0x0\nvfo_ops=0x83\n") != std::string::npos);

    expect(s, "q\nf\n", "RPRT 0\n");
    check("q ends the session", s.quit());

    // a web page making a browser post to the port is not a rig control program
    rigctl::Session web(rig);
    rig.tx = false;
    check("an HTTP request gets no answer",
          web.feed("POST / HTTP/1.1\r\nHost: 127.0.0.1:4532\r\n\r\nT 1\n") == "" && web.quit() && !rig.tx);

    rigctl::Session junk(rig);
    junk.feed(std::string(5000, 'x'));
    check("a client that sends no lines is dropped", junk.quit());

    std::printf(failures ? "FAILED: %d check(s)\n" : "rigctl test passed\n", failures);
    return failures ? 1 : 0;
}
