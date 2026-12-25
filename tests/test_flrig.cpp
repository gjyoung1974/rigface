// flrig's XML-RPC protocol against a pretend radio; no display or network needed.
//
//   make test
#include <cstdio>
#include <map>
#include <string>

#include "flrig.h"

using namespace rigface;

namespace {

int failures = 0;

void check(const std::string &name, bool ok)
{
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", name.c_str());
    failures += !ok;
}

struct FakeRig : rigctl::Rig {
    int64_t f[2] = {7'100'000, 14'200'000};
    Mode m[2] = {Mode::LSB, Mode::USB};
    int fil = 1;                           // which of 3000 / 2400 / 1800
    bool tx = false, can_tx = true, sp = false;
    int cur = 0;
    double db = 0.0;                       // S9
    std::map<std::string, double> lv = {{"AF", 0.35}, {"KEYSPD", 20}, {"RFPOWER_METER_WATTS", 4.4},
                                        {"SWR", 1.5}};
    std::string sent;
    bool stopped = false;

    int64_t freq() override { return f[cur]; }
    void set_freq(int64_t hz) override { f[cur] = hz; }
    Mode mode() override { return m[cur]; }
    int passband() override { return filters(m[cur])[size_t(fil)]; }
    bool set_mode(Mode x, int w) override
    {
        if (x == Mode::FM)
            return false;
        m[cur] = x;
        for (int i = 0; w > 0 && i < 3; ++i)
            if (filters(x)[size_t(i)] == w)
                fil = i;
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
    int64_t tx_freq() override { return f[1 - cur]; }
    void set_tx_freq(int64_t hz) override { f[1 - cur] = hz; }
    double strength() override { return db; }
    Caps caps() override
    {
        return Caps{"fake", {48000}, {Mode::LSB, Mode::USB, Mode::CW, Mode::DIGI}, 100'000, 30'000'000,
                    false, 0, 0, false, 5.0, -20.0};
    }
    Mode other_mode() override { return m[1 - cur]; }
    bool set_other_mode(Mode x) override
    {
        m[1 - cur] = x;
        return true;
    }
    std::vector<int> filters(Mode) override { return {3000, 2400, 1800}; }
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
    bool send_morse(const std::string &text) override
    {
        sent += text;
        return true;
    }
    bool stop_morse() override
    {
        stopped = true;
        return true;
    }
    std::string name() override { return "Fake <1>"; }
};

std::string post(const std::string &body, const std::string &extra = "")
{
    return "POST /RPC2 HTTP/1.1\r\nUser-Agent: XMLRPC++ 0.8\r\nHost: 127.0.0.1:12345\r\n"
           "Content-type: text/xml\r\n" + extra + "Content-length: " + std::to_string(body.size())
           + "\r\n\r\n" + body;
}

/// A call as Hamlib's flrig backend writes it; `arg` is the <params> element.
std::string hamlib(const std::string &method, const std::string &arg = "")
{
    return "<?xml version=\"1.0\"?>\r\n<?clientid=\"hamlib(1234)\"?>\r\n<methodCall><methodName>" + method
           + "</methodName>\r\n" + arg + "</methodCall>\r\n";
}

/// ... and as XmlRpc++ (fldigi) does.
std::string xmlrpcpp(const std::string &method, const std::string &value = "")
{
    return "<?xml version=\"1.0\"?>\r\n<methodCall><methodName>" + method + "</methodName>\r\n<params>"
           + (value.empty() ? "" : "<param>" + value + "</param>") + "</params></methodCall>\r\n";
}

std::string i4(long v) { return "<params><param><value><i4>" + std::to_string(v) + "</i4></value></param></params>"; }
std::string dbl(double v)
{
    char buf[96];
    std::snprintf(buf, sizeof buf, "<params><param><value><double>%.0f</double></value></param></params>", v);
    return buf;
}
std::string str(const std::string &v) { return "<params><param><value>" + v + "</value></param></params>"; }

/// The <value> of a reply, or "FAULT: text".
std::string result(const std::string &reply)
{
    const size_t fault = reply.find("<name>faultString</name><value>");
    if (fault != std::string::npos)
        return "FAULT: " + reply.substr(fault + 31, reply.find("</value>", fault + 31) - fault - 31);
    const size_t a = reply.find("<param>\r\n\t"), b = reply.find("\r\n</param>");
    if (a == std::string::npos || b == std::string::npos)
        return "MALFORMED: " + reply;
    return reply.substr(a + 10, b - a - 10);
}

void expect(flrig::Session &s, const std::string &name, const std::string &call, const std::string &want)
{
    const std::string got = result(s.call(call));
    check(name + " -> " + want, got == want);
    if (got != want)
        std::printf("     got: \"%s\"\n", got.c_str());
}

std::string text(const std::string &v) { return "<value>" + v + "</value>"; }
std::string whole(long v) { return "<value><i4>" + std::to_string(v) + "</i4></value>"; }

}  // namespace

int main()
{
    FakeRig rig;
    flrig::Session s(rig);

    // ---- over HTTP, as Hamlib reads it: a line at a time, to </methodResponse>
    {
        const std::string reply = s.feed(post(hamlib("rig.get_vfoA")));
        const std::string body = "<?xml version=\"1.0\"?>\r\n<methodResponse><params><param>\r\n\t"
                                 "<value>7100000</value>\r\n</param></params></methodResponse>\r\n";
        check("a reply is XmlRpc++'s, byte for byte",
              reply == "HTTP/1.1 200 OK\r\nServer: Rigface\r\nContent-Type: text/xml\r\nContent-length: "
                           + std::to_string(body.size()) + "\r\n\r\n" + body);
        check("the connection stays open", !s.quit());
    }
    {
        // two calls in one read, then one split across three
        const std::string two = s.feed(post(hamlib("rig.get_AB")) + post(hamlib("rig.get_ptt")));
        check("two calls in one read",
              two.find("<value>A</value>") != std::string::npos
                  && two.find("<value><i4>0</i4></value>") != std::string::npos);
        const std::string req = post(hamlib("rig.get_vfoB"));
        check("half a header: nothing yet", s.feed(req.substr(0, 40)) == "");
        check("header, half a body: nothing yet", s.feed(req.substr(40, req.size() - 60)) == "");
        check("the rest: the reply", s.feed(req.substr(req.size() - 20)).find("<value>14200000</value>") != std::string::npos);
    }
    {
        flrig::Session h(rig);
        const std::string r = h.feed("GET / HTTP/1.1\r\nHost: 127.0.0.1:12345\r\n\r\n");
        check("GET is refused and the connection closed", r.rfind("HTTP/1.1 405 ", 0) == 0 && h.quit());
        flrig::Session web(rig);
        rig.tx = false;
        const std::string w = web.feed(post(hamlib("rig.set_ptt", i4(1)), "Origin: http://example.com\r\n"));
        check("a web page's call is refused, unrun", w.rfind("HTTP/1.1 403 ", 0) == 0 && web.quit() && !rig.tx);
        flrig::Session nolen(rig);
        check("no Content-length: refused",
              nolen.feed("POST /RPC2 HTTP/1.1\r\n\r\n").rfind("HTTP/1.1 411 ", 0) == 0 && nolen.quit());
        flrig::Session big(rig);
        check("a huge call is refused before it is read",
              big.feed("POST /RPC2 HTTP/1.1\r\nContent-length: 999999\r\n\r\n").rfind("HTTP/1.1 413 ", 0) == 0
                  && big.quit());
        flrig::Session junk(rig);
        junk.feed(std::string(10000, 'x'));
        check("a client that sends no header is dropped", junk.quit());
        flrig::Session old(rig);
        const std::string o = old.feed("POST /RPC2 HTTP/1.0\r\ncontent-length: "
                                       + std::to_string(hamlib("rig.get_AB").size()) + "\r\n\r\n"
                                       + hamlib("rig.get_AB"));
        check("HTTP/1.0: answered, then closed", o.find("<value>A</value>") != std::string::npos && old.quit());
    }

    // ---- what Hamlib's flrig backend asks on opening
    expect(s, "version", hamlib("main.get_version"), text("2.0.05"));
    expect(s, "name, XML-escaped", hamlib("rig.get_xcvr"), text("Fake &lt;1&gt;"));
    expect(s, "power meter scale", hamlib("rig.get_pwrmeter_scale"), whole(1));
    expect(s, "mode A", hamlib("rig.get_modeA"), text("LSB"));
    expect(s, "mode B", hamlib("rig.get_modeB"), text("USB"));
    expect(s, "bandwidth A", hamlib("rig.get_bwA"),
           "<value><array><data><value>2400</value><value></value></data></array></value>");
    expect(s, "no rig.set_bwA, as flrig has none", hamlib("rig.set_bwA"), "FAULT: rig.set_bwA: unknown method name");
    expect(s, "modes", hamlib("rig.get_modes"),
           "<value><array><data><value>LSB</value><value>USB</value><value>CW</value><value>DIGI</value>"
           "</data></array></value>");

    // ---- frequency
    expect(s, "set VFO A", hamlib("rig.set_verify_vfoA", dbl(7074000)), "<value><double>7074000</double></value>");
    check("VFO A set", rig.f[0] == 7'074'000);
    expect(s, "set VFO B", hamlib("rig.set_vfoB", dbl(7076000)), "<value><double>7076000</double></value>");
    check("VFO B set, VFO A still in use", rig.f[1] == 7'076'000 && rig.cur == 0);
    expect(s, "fldigi sets the VFO in use", xmlrpcpp("rig.set_vfo", "<value><double>14070000</double></value>"),
           "<value><double>14070000</double></value>");
    expect(s, "fldigi reads it", xmlrpcpp("rig.get_vfo"), text("14070000"));
    expect(s, "out of range", hamlib("rig.set_vfoA", dbl(99e9)), "FAULT: rig.set_vfoA: invalid argument");
    expect(s, "not a number", hamlib("rig.set_vfoA", str("banana")), "FAULT: rig.set_vfoA: invalid argument");
    expect(s, "nan", hamlib("rig.set_vfoA", str("nan")), "FAULT: rig.set_vfoA: invalid argument");
    expect(s, "no argument", hamlib("rig.set_vfoA"), "FAULT: rig.set_vfoA: invalid argument");
    check("frequency unchanged by nonsense", rig.f[0] == 14'070'000);
    expect(s, "nudge", hamlib("rig.mod_vfoA", dbl(-500)), "<value><double>14069500</double></value>");

    // ---- VFOs and split
    expect(s, "to VFO B", hamlib("rig.set_verify_AB", str("B")), text("B"));
    expect(s, "VFO in use", hamlib("rig.get_AB"), text("B"));
    expect(s, "VFO A while B is in use", hamlib("rig.get_vfoA"), text("14069500"));
    expect(s, "the VFO in use", hamlib("rig.get_vfo"), text("7076000"));
    expect(s, "back to A", hamlib("rig.set_AB", str("A")), text("A"));
    expect(s, "VFO C", hamlib("rig.set_AB", str("C")), "FAULT: rig.set_AB: invalid argument");
    expect(s, "split on", hamlib("rig.set_split", i4(1)), whole(1));
    check("split on", rig.sp);
    expect(s, "split", hamlib("rig.get_split"), whole(1));
    expect(s, "split off", hamlib("rig.set_verify_split", i4(0)), whole(0));
    expect(s, "swap", hamlib("rig.swap"), whole(1));
    check("the VFOs changed places, A still in use",
          rig.cur == 0 && rig.f[0] == 7'076'000 && rig.f[1] == 14'069'500 && rig.m[0] == Mode::USB
              && rig.m[1] == Mode::LSB);
    expect(s, "A to B", hamlib("rig.vfoA2B"), whole(1));
    check("VFO B is VFO A", rig.f[1] == 7'076'000 && rig.m[1] == Mode::USB);

    // ---- mode and bandwidth
    expect(s, "set mode", hamlib("rig.set_mode", str("CW")), whole(1));
    check("mode set", rig.m[0] == Mode::CW);
    expect(s, "Hamlib's PKTUSB is DIGI", hamlib("rig.set_modeA", str("DIGI")), whole(1));
    expect(s, "mode", xmlrpcpp("rig.get_mode"), text("DIGI"));
    expect(s, "a mode the radio has not", hamlib("rig.set_mode", str("FM")), whole(0));
    expect(s, "no such mode", hamlib("rig.set_mode", str("RTTY")), whole(0));
    expect(s, "mode B alone", hamlib("rig.set_modeB", str("LSB")), whole(1));
    check("only VFO B's mode changed", rig.m[0] == Mode::DIGI && rig.m[1] == Mode::LSB);
    expect(s, "sideband", xmlrpcpp("rig.get_sideband"), text("U"));
    expect(s, "bandwidths", xmlrpcpp("rig.get_bws"),
           "<value><array><data><value><array><data><value>Bandwidth</value><value>3000</value>"
           "<value>2400</value><value>1800</value></data></array></value></data></array></value>");
    expect(s, "fldigi picks the third", xmlrpcpp("rig.set_bw", "<value><i4>2</i4></value>"), whole(1));
    expect(s, "bandwidth", xmlrpcpp("rig.get_bw"),
           "<value><array><data><value>1800</value><value></value></data></array></value>");
    expect(s, "no fourth", xmlrpcpp("rig.set_bw", "<value><i4>3</i4></value>"), whole(0));
    expect(s, "Hamlib asks for 3000 Hz", hamlib("rig.set_bandwidth", i4(3000)), whole(1));
    check("bandwidth set", rig.fil == 0);
    expect(s, "0 Hz", hamlib("rig.set_bandwidth", i4(0)), "FAULT: rig.set_bandwidth: invalid argument");

    // ---- transmit
    expect(s, "PTT on", hamlib("rig.set_ptt", i4(1)), whole(1));
    check("transmitting", rig.tx);
    expect(s, "PTT", hamlib("rig.get_ptt"), whole(1));
    expect(s, "PTT off", xmlrpcpp("rig.set_ptt", "<value><i4>0</i4></value>"), whole(1));
    check("receiving", !rig.tx);
    rig.can_tx = false;
    expect(s, "PTT refused", hamlib("rig.set_ptt_fast", i4(1)), whole(0));
    check("still receiving", !rig.tx);
    rig.can_tx = true;
    expect(s, "no tuner cycle to start", hamlib("rig.tune"), "FAULT: rig.tune: unknown method name");
    expect(s, "nor a way to close the panel", hamlib("rig.shutdown"), "FAULT: rig.shutdown: unknown method name");

    // ---- meters: flrig's 0..100, 50 at S9
    expect(s, "S9", xmlrpcpp("rig.get_smeter"), text("50"));
    expect(s, "S9 in dBm", hamlib("rig.get_DBM"), text("-73"));
    rig.db = 30;
    expect(s, "S9 + 30", xmlrpcpp("rig.get_smeter"), text("75"));
    expect(s, "S9 + 30 dB", hamlib("rig.get_Sunits"), text("S9 + 30dB"));
    rig.db = -54;
    expect(s, "S0", xmlrpcpp("rig.get_smeter"), text("0"));
    rig.db = NAN;
    expect(s, "no reading", xmlrpcpp("rig.get_smeter"), text("0"));
    rig.db = -24;
    expect(s, "S5", hamlib("rig.get_Sunits"), text("S 5"));
    expect(s, "watts", xmlrpcpp("rig.get_pwrmeter"), text("4"));
    expect(s, "SWR 1.5 on flrig's scale", hamlib("rig.get_swrmeter"), text("11"));
    expect(s, "SWR", hamlib("rig.get_SWR"), text("1.5"));
    rig.lv["SWR"] = 99;
    expect(s, "SWR off the scale", hamlib("rig.get_swrmeter"), text("100"));

    // ---- knobs: 0..100
    expect(s, "volume", hamlib("rig.get_volume"), whole(35));
    expect(s, "set volume", hamlib("rig.set_volume", i4(60)), whole(1));
    check("volume set", rig.lv["AF"] == 0.6);
    expect(s, "volume past the end", hamlib("rig.set_volume", i4(500)), whole(1));
    check("volume full", rig.lv["AF"] == 1.0);
    expect(s, "volume down", hamlib("rig.mod_vol", i4(-30)), whole(1));
    check("volume down", rig.lv["AF"] == 0.7);
    expect(s, "no power control: reads 0", hamlib("rig.get_power"), whole(0));
    expect(s, "... and takes nothing", hamlib("rig.set_power", i4(50)), whole(0));
    expect(s, "no manual notch", xmlrpcpp("rig.get_notch"), whole(0));

    // ---- CW text
    expect(s, "keyer speed", xmlrpcpp("rig.cwio_get_wpm"), whole(20));
    expect(s, "set keyer speed", xmlrpcpp("rig.cwio_set_wpm", "<value><i4>25</i4></value>"), whole(25));
    expect(s, "an impossible speed", xmlrpcpp("rig.cwio_set_wpm", "<value><i4>500</i4></value>"),
           "FAULT: rig.cwio_set_wpm: invalid argument");
    expect(s, "text", xmlrpcpp("rig.cwio_text", "<value>[CQ DE W1AW &lt;AR&gt;]</value>"), whole(1));
    check("flrig's transmit marks are not text; entities are", rig.sent == "CQ DE W1AW <AR>");
    expect(s, "marks alone send nothing", xmlrpcpp("rig.cwio_text", "<value>]</value>"), whole(0));
    expect(s, "stop", xmlrpcpp("rig.cwio_send", "<value><i4>0</i4></value>"), whole(0));
    check("stopped", rig.stopped);

    // ---- everything at once
    rig.f[0] = 7'074'000;
    rig.db = 0;
    expect(s, "info", hamlib("rig.get_info"),
           text("R:Fake &lt;1&gt;\nT:R\nFA:7074000\nM:DIGI\nL:3000\nU:n/a\nN:0\nVol:70\nMic:0\nRfg:0\n"));
    s.call(hamlib("rig.get_update"));
    expect(s, "update: the meter alone when nothing changed", hamlib("rig.get_update"), text("S:   50\n"));
    rig.f[0] = 7'075'000;
    expect(s, "update: what changed", hamlib("rig.get_update"), text("S:   50\nFA:7075000\n"));

    // ---- the list, and that every method on it is served
    {
        const std::string list = s.call(xmlrpcpp("system.listMethods"));
        check("listMethods is an array with rig.get_vfo in it",
              list.find("<value><array><data><value>") != std::string::npos
                  && list.find("<value>rig.get_vfo</value>") != std::string::npos);
        bool all = true;
        for (const std::string &m : flrig::methods()) {
            FakeRig scratch;
            flrig::Session t(scratch);
            const std::string r = t.call(hamlib(m, i4(1)));
            if (r.find("unknown method name") != std::string::npos || r.find("</methodResponse>\r\n") == std::string::npos) {
                std::printf("     not served: %s\n", m.c_str());
                all = false;
            }
        }
        check("every listed method is served", all && flrig::methods().size() > 80);
    }
    expect(s, "unknown method", hamlib("rig.no_such_thing"), "FAULT: rig.no_such_thing: unknown method name");
    expect(s, "not XML at all", "hello", "FAULT: : unknown method name");
    expect(s, "a method name cut short", "<methodCall><methodName>rig.get_vfo", "FAULT: : unknown method name");
    expect(s, "markup in a method name comes back escaped",
           "<methodCall><methodName>a&b\"c</methodName></methodCall>", "FAULT: a&amp;b&quot;c: unknown method name");

    std::printf(failures ? "FAILED: %d check(s)\n" : "flrig test passed\n", failures);
    return failures ? 1 : 0;
}
