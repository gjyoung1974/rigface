// flrig's XML-RPC protocol; see flrig.h. The socket side is rigctl_server.cpp.
#include "flrig.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>

namespace flrig {

using rigctl::Rig;
using rigface::Mode;

namespace {

constexpr size_t MAX_HEADER = 8192;        // bytes of HTTP header
constexpr size_t MAX_BODY = 65536;         // and of the call: flrig's are a few hundred
constexpr size_t MAX_PARAMS = 8;

// ---- values, and the XML XmlRpc++ makes of them ------------------------------------

struct Value {
    enum Type { WHOLE, TEXT, HZ, LIST } type = WHOLE;
    long long i = 0;
    double d = 0.0;
    std::string s;
    std::vector<Value> list;

    static Value whole(long long v)
    {
        Value x;
        x.i = v;
        return x;
    }
    static Value text(std::string v)
    {
        Value x;
        x.type = TEXT;
        x.s = std::move(v);
        return x;
    }
    static Value hz(double v)
    {
        Value x;
        x.type = HZ;
        x.d = v;
        return x;
    }
    static Value array(std::vector<Value> v)
    {
        Value x;
        x.type = LIST;
        x.list = std::move(v);
        return x;
    }
};

std::string encode(const std::string &s)
{
    std::string out;
    for (const char ch : s) {
        const unsigned char u = static_cast<unsigned char>(ch);
        switch (ch) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '\'': out += "&apos;"; break;
        case '"': out += "&quot;"; break;
        default:
            if (u >= 0x20 || ch == '\n' || ch == '\t')     // nothing XML 1.0 has no way to say
                out += ch;
        }
    }
    return out;
}

std::string decode(const std::string &s)
{
    static const std::pair<const char *, char> entities[] = {
        {"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&apos;", '\''}, {"&quot;", '"'}};
    std::string out;
    for (size_t p = 0; p < s.size();) {
        bool found = false;
        if (s[p] == '&')
            for (const auto &[name, ch] : entities)
                if (s.compare(p, std::char_traits<char>::length(name), name) == 0) {
                    out += ch;
                    p += std::char_traits<char>::length(name);
                    found = true;
                    break;
                }
        if (!found)
            out += s[p++];
    }
    return out;
}

std::string to_xml(const Value &v)
{
    char buf[64];
    switch (v.type) {
    case Value::WHOLE:
        std::snprintf(buf, sizeof buf, "<value><i4>%lld</i4></value>", v.i);
        return buf;
    case Value::HZ:
        std::snprintf(buf, sizeof buf, "<value><double>%.0f</double></value>", v.d);
        return buf;
    case Value::TEXT:                      // XmlRpc++ leaves <string> out
        return "<value>" + encode(v.s) + "</value>";
    case Value::LIST: {
        std::string xml = "<value><array><data>";
        for (const Value &e : v.list)
            xml += to_xml(e);
        return xml + "</data></array></value>";
    }
    }
    return "";
}

std::string response(const Value &v)
{
    return "<?xml version=\"1.0\"?>\r\n<methodResponse><params><param>\r\n\t" + to_xml(v)
           + "\r\n</param></params></methodResponse>\r\n";
}

std::string fault(const std::string &text)
{
    return "<?xml version=\"1.0\"?>\r\n<methodResponse><fault>\r\n\t"
           "<value><struct><member><name>faultCode</name><value><i4>-1</i4></value></member>"
           "<member><name>faultString</name><value>"
           + encode(text) + "</value></member></struct></value>\r\n</fault></methodResponse>\r\n";
}

std::string http(const std::string &status, const std::string &body, bool close = false)
{
    return "HTTP/1.1 " + status + "\r\nServer: Rigface\r\nContent-Type: text/xml\r\n"
           + (close ? "Connection: close\r\n" : "") + "Content-length: " + std::to_string(body.size())
           + "\r\n\r\n" + body;
}

// ---- a call -----------------------------------------------------------------------------

std::string trim(const std::string &s)
{
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a])))
        ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
        --b;
    return s.substr(a, b - a);
}

struct Call {
    std::string method;
    std::vector<std::string> params;       // each one's text, whatever type it was sent as
};

/// What flrig's clients send: a method name and a few numbers or strings, each
/// <value>text</value> or <value><i4>text</i4></value>. Not an XML parser.
Call parse(const std::string &xml)
{
    Call c;
    size_t a = xml.find("<methodName>");
    if (a == std::string::npos)
        return c;
    a += 12;
    const size_t b = xml.find('<', a);
    if (b == std::string::npos)
        return c;
    c.method = trim(xml.substr(a, b - a)).substr(0, 64);
    for (size_t p = b; c.params.size() < MAX_PARAMS;) {
        p = xml.find("<param>", p);
        if (p == std::string::npos)
            break;
        size_t v = xml.find("<value>", p);
        if (v == std::string::npos)
            break;
        v += 7;
        size_t t = v;
        while (t < xml.size() && std::isspace(static_cast<unsigned char>(xml[t])))
            ++t;
        if (t < xml.size() && xml[t] == '<') {             // <i4>, <double>, <string> ...
            const size_t close = xml.find('>', t);
            if (close == std::string::npos)
                break;
            if (xml[t + 1] == '/' || xml[close - 1] == '/') {   // </value>, <string/>: empty
                c.params.push_back("");
                p = close;
                continue;
            }
            v = close + 1;
        }
        const size_t e = xml.find('<', v);
        if (e == std::string::npos)
            break;
        c.params.push_back(decode(xml.substr(v, e - v)));
        p = e;
    }
    return c;
}

/// A call being answered.
struct Ctx {
    Rig &rig;
    const std::vector<std::string> &args;
    std::vector<std::string> &told;
    bool bad = false;                      // an argument was missing or not what it has to be

    double num()
    {
        const std::string s = args.empty() ? "" : trim(args[0]);
        char *end = nullptr;
        const double v = std::strtod(s.c_str(), &end);
        if (s.empty() || *end || !(std::fabs(v) < 1e15)) {     // so not NaN either
            bad = true;
            return 0.0;
        }
        return v;
    }
    long long whole() { return std::llround(num()); }
    std::string text()
    {
        if (args.empty())
            bad = true;
        return args.empty() ? "" : args[0];
    }
};

// ---- the rig, the way flrig shows one -------------------------------------------------

int64_t freq_of(Rig &rig, int vfo)
{
    return vfo == rig.vfo() ? rig.freq() : rig.tx_freq();
}

bool set_freq_of(Rig &rig, int vfo, double hz)
{
    const rigface::Caps c = rig.caps();
    if (!(hz >= double(c.freq_lo) && hz <= double(c.freq_hi)))
        return false;
    if (vfo == rig.vfo())
        rig.set_freq(std::llround(hz));
    else
        rig.set_tx_freq(std::llround(hz));
    return true;
}

Mode mode_of(Rig &rig, int vfo)
{
    return vfo == rig.vfo() ? rig.mode() : rig.other_mode();
}

bool set_mode_of(Rig &rig, int vfo, Mode m)
{
    return vfo == rig.vfo() ? rig.set_mode(m, -1) : rig.set_other_mode(m);     // -1: its filter stays
}

int width_of(Rig &rig, int vfo)
{
    return vfo == rig.vfo() ? rig.passband() : rig.other_passband();
}

/// The panel's own names (LSB USB CW DIGI AM FM), which are flrig names that
/// Hamlib knows too; and Hamlib's, for a client that sends PKTUSB.
std::optional<Mode> mode_named(const std::string &name)
{
    const std::string n = trim(name);
    if (const std::optional<Mode> m = rigface::mode_from(n))
        return m;
    Mode m;
    if (rigctl::mode_from_hamlib(n, m))
        return m;
    return std::nullopt;
}

/// flrig's S-meter: 0..100, 50 at S9, 100 at S9 + 60 dB.
int smeter(Rig &rig)
{
    double db = rig.strength();
    if (std::isnan(db))
        db = -54.0;
    const double v = db >= 0 ? 50.0 + db * 5.0 / 6.0 : 50.0 + db * 50.0 / 54.0;
    return int(std::lround(std::clamp(v, 0.0, 100.0)));
}

/// flrig's SWR meter, 0..100, as Hamlib reads it back (interpolateSWR in its flrig.c).
int swr_meter(double swr)
{
    static const double table[][2] = {{0, 1}, {10.5, 1.5}, {23, 2}, {35, 2.5}, {48, 3}, {100, 10}};
    if (!(swr > 1.0))
        return 0;
    for (size_t i = 0; i + 1 < std::size(table); ++i)
        if (swr <= table[i + 1][1])
            return int(std::lround(table[i][0] + (swr - table[i][1]) * (table[i + 1][0] - table[i][0])
                                                     / (table[i + 1][1] - table[i][1])));
    return 100;
}

/// A knob flrig has as 0..100: 0 where the rig has none.
long long percent(Rig &rig, const char *level)
{
    return std::llround(std::clamp(rig.level(level).value_or(0.0), 0.0, 1.0) * 100.0);
}

Value set_percent(Ctx &c, const char *level, bool add)
{
    const long long v = c.whole();
    if (c.bad)
        return {};
    if (!c.rig.level(level))               // flrig takes it and does nothing, too
        return Value::whole(0);
    const long long to = std::clamp<long long>(add ? percent(c.rig, level) + v : v, 0, 100);
    return Value::whole(c.rig.set_level(level, double(to) / 100.0));
}

double watts(Rig &rig)
{
    const double w = rig.level("RFPOWER_METER_WATTS").value_or(0.0);
    return std::isnan(w) ? 0.0 : std::clamp(w, 0.0, 1e6);
}

/// rig.get_info, a line to each element; rig.get_update sends the ones that changed.
std::vector<std::string> info(Rig &rig)
{
    return {
        "R:" + rig.name(),
        std::string("T:") + (rig.ptt() ? "X" : "R"),
        std::string("F") + (rig.vfo() ? "B:" : "A:") + std::to_string(rig.freq()),
        std::string("M:") + rigface::mode_name(rig.mode()),
        "L:" + std::to_string(rig.passband()),
        "U:n/a",
        "N:0",
        "Vol:" + std::to_string(percent(rig, "AF")),
        "Mic:0",
        "Rfg:" + std::to_string(percent(rig, "RF")),
    };
}

Value get_freq(Ctx &c, int vfo)
{
    return Value::text(std::to_string(freq_of(c.rig, vfo)));
}

Value set_freq(Ctx &c, int vfo, bool add = false)
{
    const double hz = c.num() + (add ? double(freq_of(c.rig, vfo)) : 0.0);
    if (!c.bad && !set_freq_of(c.rig, vfo, hz))
        c.bad = true;
    return Value::hz(double(freq_of(c.rig, vfo)));
}

Value get_mode(Ctx &c, int vfo)
{
    return Value::text(rigface::mode_name(mode_of(c.rig, vfo)));
}

Value set_mode(Ctx &c, int vfo)
{
    const std::optional<Mode> m = mode_named(c.text());
    return Value::whole(!c.bad && m && c.rig.caps().has_mode(*m) && set_mode_of(c.rig, vfo, *m));
}

Value get_bw(Ctx &c, int vfo)
{
    return Value::array({Value::text(std::to_string(width_of(c.rig, vfo))), Value::text("")});
}

Value set_ptt(Ctx &c)
{
    const long long on = c.whole();
    return Value::whole(!c.bad && c.rig.set_ptt(on != 0));
}

Value set_split(Ctx &c)
{
    const long long on = c.whole();
    if (!c.bad)
        c.rig.set_split(on != 0);
    return Value::whole(c.rig.split());
}

Value set_ab(Ctx &c)
{
    const std::string v = trim(c.text());
    if (v != "A" && v != "B" && v != "a" && v != "b")
        c.bad = true;
    else
        c.rig.set_vfo(v == "B" || v == "b");
    return Value::text(c.rig.vfo() ? "B" : "A");
}

/// VFO A's frequency and/or mode to VFO B, whichever is in use.
Value a_to_b(Ctx &c, bool freq, bool mode)
{
    if (freq)
        set_freq_of(c.rig, 1, double(freq_of(c.rig, 0)));
    if (mode)
        set_mode_of(c.rig, 1, mode_of(c.rig, 0));
    return Value::whole(1);
}

/// flrig's swap: the two VFOs change places, and the one in use stays in use.
Value swap(Ctx &c)
{
    Rig &r = c.rig;
    const int64_t f = r.freq(), g = r.tx_freq();
    const Mode m = r.mode(), n = r.other_mode();
    r.set_freq(g);
    r.set_tx_freq(f);
    if (m != n) {
        r.set_mode(n, -1);
        r.set_other_mode(m);
    }
    return Value::whole(1);
}

Value set_wpm(Ctx &c, bool add)
{
    const long long v = c.whole() + (add ? c.rig.morse_wpm() : 0);
    if (!c.bad && !c.rig.set_level("KEYSPD", double(v)))
        c.bad = true;
    return Value::whole(c.rig.morse_wpm());
}

/// rig.set_bw: the nth filter of rig.get_bws; rig.set_bandwidth: the nearest to so many Hz.
Value set_width(Ctx &c, bool index)
{
    const long long v = c.whole();
    if (c.bad)
        return {};
    const Mode m = c.rig.mode();
    if (index) {
        const std::vector<int> widths = c.rig.filters(m);
        if (v < 0 || size_t(v) >= widths.size())
            return Value::whole(0);
        return Value::whole(c.rig.set_mode(m, widths[size_t(v)]));
    }
    if (v < 1 || v > 1'000'000) {
        c.bad = true;
        return {};
    }
    return Value::whole(c.rig.set_mode(m, int(v)));
}

struct Method {
    const char *name;
    Value (*run)(Ctx &);
};

// Left out, so that a client is told "unknown method name" as by an flrig too
// old to have them: rig.tune (the panel's TUNE is a carrier until it is
// released, not a tuner's cycle), rig.shutdown, rig.cat_string and
// rig.cat_priority, the microphone gain, passband tuning and FSK.
const Method METHODS[] = {
    {"main.get_version", [](Ctx &) { return Value::text(VERSION); }},
    {"rig.get_xcvr", [](Ctx &c) { return Value::text(c.rig.name()); }},
    {"rig.get_info",
     [](Ctx &c) {
         std::string all;
         for (const std::string &line : info(c.rig))
             all += line + "\n";
         return Value::text(all);
     }},
    {"rig.get_update",
     [](Ctx &c) {
         char meter[32];
         if (c.rig.ptt())
             std::snprintf(meter, sizeof meter, "P:%5.0f\n", watts(c.rig));
         else
             std::snprintf(meter, sizeof meter, "S:%5d\n", smeter(c.rig));
         std::string changed = meter;
         const std::vector<std::string> now = info(c.rig);
         for (size_t i = 0; i < now.size(); ++i)
             if (i >= c.told.size() || c.told[i] != now[i])
                 changed += now[i] + "\n";
         c.told = now;
         return Value::text(changed);
     }},

    {"rig.get_vfo", [](Ctx &c) { return get_freq(c, c.rig.vfo()); }},
    {"rig.get_vfoA", [](Ctx &c) { return get_freq(c, 0); }},
    {"rig.get_vfoB", [](Ctx &c) { return get_freq(c, 1); }},
    {"rig.set_vfo", [](Ctx &c) { return set_freq(c, c.rig.vfo()); }},
    {"rig.set_verify_vfo", [](Ctx &c) { return set_freq(c, c.rig.vfo()); }},
    {"rig.set_frequency", [](Ctx &c) { return set_freq(c, c.rig.vfo()); }},
    {"rig.set_verify_frequency", [](Ctx &c) { return set_freq(c, c.rig.vfo()); }},
    {"main.set_frequency", [](Ctx &c) { return set_freq(c, c.rig.vfo()); }},
    {"rig.set_vfoA", [](Ctx &c) { return set_freq(c, 0); }},
    {"rig.set_verify_vfoA", [](Ctx &c) { return set_freq(c, 0); }},
    {"rig.set_vfoA_fast", [](Ctx &c) { return set_freq(c, 0); }},
    {"rig.set_vfoB", [](Ctx &c) { return set_freq(c, 1); }},
    {"rig.set_verify_vfoB", [](Ctx &c) { return set_freq(c, 1); }},
    {"rig.set_vfoB_fast", [](Ctx &c) { return set_freq(c, 1); }},
    {"rig.mod_vfoA", [](Ctx &c) { return set_freq(c, 0, true); }},
    {"rig.mod_vfoB", [](Ctx &c) { return set_freq(c, 1, true); }},

    {"rig.get_AB", [](Ctx &c) { return Value::text(c.rig.vfo() ? "B" : "A"); }},
    {"rig.set_AB", set_ab},
    {"rig.set_verify_AB", set_ab},
    {"rig.swap", swap},
    {"rig.set_swap", swap},
    {"rig.set_verify_swap", swap},
    {"rig.vfoA2B", [](Ctx &c) { return a_to_b(c, true, true); }},
    {"rig.freqA2B", [](Ctx &c) { return a_to_b(c, true, false); }},
    {"rig.modeA2B", [](Ctx &c) { return a_to_b(c, false, true); }},
    {"rig.get_split", [](Ctx &c) { return Value::whole(c.rig.split()); }},
    {"rig.set_split", set_split},
    {"rig.set_verify_split", set_split},

    {"rig.get_modes",
     [](Ctx &c) {
         std::vector<Value> names;
         for (const Mode m : c.rig.caps().modes)
             names.push_back(Value::text(rigface::mode_name(m)));
         return Value::array(std::move(names));
     }},
    {"rig.get_mode", [](Ctx &c) { return get_mode(c, c.rig.vfo()); }},
    {"rig.get_modeA", [](Ctx &c) { return get_mode(c, 0); }},
    {"rig.get_modeB", [](Ctx &c) { return get_mode(c, 1); }},
    {"rig.set_mode", [](Ctx &c) { return set_mode(c, c.rig.vfo()); }},
    {"rig.set_verify_mode", [](Ctx &c) { return set_mode(c, c.rig.vfo()); }},
    {"rig.set_modeA", [](Ctx &c) { return set_mode(c, 0); }},
    {"rig.set_verify_modeA", [](Ctx &c) { return set_mode(c, 0); }},
    {"rig.set_modeB", [](Ctx &c) { return set_mode(c, 1); }},
    {"rig.set_verify_modeB", [](Ctx &c) { return set_mode(c, 1); }},
    {"rig.get_sideband", [](Ctx &c) { return Value::text(c.rig.mode() == Mode::LSB ? "L" : "U"); }},

    // one bandwidth control: the mode's three filters, by their widths in Hz
    {"rig.get_bw", [](Ctx &c) { return get_bw(c, c.rig.vfo()); }},
    {"rig.get_bwA", [](Ctx &c) { return get_bw(c, 0); }},
    {"rig.get_bwB", [](Ctx &c) { return get_bw(c, 1); }},
    {"rig.get_bws",
     [](Ctx &c) {
         std::vector<Value> table = {Value::text("Bandwidth")};
         for (const int w : c.rig.filters(c.rig.mode()))
             table.push_back(Value::text(std::to_string(w)));
         if (table.size() == 1)
             table.push_back(Value::text("NONE"));
         return Value::array({Value::array(std::move(table))});
     }},
    {"rig.set_bw", [](Ctx &c) { return set_width(c, true); }},
    {"rig.set_verify_bw", [](Ctx &c) { return set_width(c, true); }},
    {"rig.set_bandwidth", [](Ctx &c) { return set_width(c, false); }},
    {"rig.set_verify_bandwidth", [](Ctx &c) { return set_width(c, false); }},

    {"rig.get_ptt", [](Ctx &c) { return Value::whole(c.rig.ptt()); }},
    {"rig.set_ptt", set_ptt},
    {"rig.set_ptt_fast", set_ptt},
    {"rig.set_verify_ptt", set_ptt},

    {"rig.get_smeter", [](Ctx &c) { return Value::text(std::to_string(smeter(c.rig))); }},
    {"rig.get_DBM",
     [](Ctx &c) {
         const double db = c.rig.strength();
         return Value::text(std::to_string(std::isnan(db) ? -127 : std::lround(std::clamp(db, -80.0, 80.0)) - 73));
     }},
    {"rig.get_Sunits",
     [](Ctx &c) {
         const int v = smeter(c.rig);
         char buf[32];
         if (v > 50)
             std::snprintf(buf, sizeof buf, "S9 + %lddB", std::lround((v - 50) * 6.0 / 5.0));
         else
             std::snprintf(buf, sizeof buf, "S %ld", std::lround(v * 9.0 / 50.0));
         return Value::text(buf);
     }},
    {"rig.get_pwrmeter", [](Ctx &c) { return Value::text(std::to_string(std::lround(watts(c.rig)))); }},
    {"rig.get_pwrmeter_scale", [](Ctx &) { return Value::whole(1); }},
    {"rig.get_pwrmax",
     [](Ctx &c) { return Value::whole(std::lround(std::clamp(c.rig.caps().max_power, 0.0, 1e6))); }},
    {"rig.get_maxpwr",
     [](Ctx &c) { return Value::whole(std::lround(std::clamp(c.rig.caps().max_power, 0.0, 1e6))); }},
    {"rig.get_swrmeter",
     [](Ctx &c) { return Value::text(std::to_string(swr_meter(c.rig.level("SWR").value_or(1.0)))); }},
    {"rig.get_SWR",
     [](Ctx &c) {
         const double swr = c.rig.level("SWR").value_or(1.0);
         char buf[32];
         std::snprintf(buf, sizeof buf, "%.1f", std::isnan(swr) ? 1.0 : std::clamp(swr, 1.0, 99.9));
         return Value::text(buf);
     }},

    {"rig.get_power", [](Ctx &c) { return Value::whole(percent(c.rig, "RFPOWER")); }},
    {"rig.set_power", [](Ctx &c) { return set_percent(c, "RFPOWER", false); }},
    {"rig.set_verify_power", [](Ctx &c) { return set_percent(c, "RFPOWER", false); }},
    {"rig.mod_pwr", [](Ctx &c) { return set_percent(c, "RFPOWER", true); }},
    {"rig.get_volume", [](Ctx &c) { return Value::whole(percent(c.rig, "AF")); }},
    {"rig.set_volume", [](Ctx &c) { return set_percent(c, "AF", false); }},
    {"rig.set_verify_volume", [](Ctx &c) { return set_percent(c, "AF", false); }},
    {"rig.mod_vol", [](Ctx &c) { return set_percent(c, "AF", true); }},
    {"rig.get_rfgain", [](Ctx &c) { return Value::whole(percent(c.rig, "RF")); }},
    {"rig.set_rfgain", [](Ctx &c) { return set_percent(c, "RF", false); }},
    {"rig.set_verify_rfgain", [](Ctx &c) { return set_percent(c, "RF", false); }},
    {"rig.mod_rfg", [](Ctx &c) { return set_percent(c, "RF", true); }},
    // fldigi asks for the manual notch with everything else: there is none, so it is off
    {"rig.get_notch", [](Ctx &) { return Value::whole(0); }},

    // CW text, for the rig's own keyer
    {"rig.cwio_get_wpm", [](Ctx &c) { return Value::whole(c.rig.morse_wpm()); }},
    {"rig.cwio_set_wpm", [](Ctx &c) { return set_wpm(c, false); }},
    {"rig.mod_cwio_wpm", [](Ctx &c) { return set_wpm(c, true); }},
    {"rig.cwio_text",
     [](Ctx &c) {
         // [ and ] are flrig's own marks for transmit on and off, not text
         std::string text = c.text();
         text.erase(std::remove_if(text.begin(), text.end(), [](char ch) { return ch == '[' || ch == ']'; }),
                    text.end());
         if (c.bad || trim(text).empty())
             return Value::whole(0);
         return Value::whole(c.rig.send_morse(text));
     }},
    {"rig.cwio_send",
     [](Ctx &c) {
         const long long on = c.whole();
         if (!c.bad && !on)
             c.rig.stop_morse();
         return Value::whole(c.rig.morse_busy());
     }},
};

Value run(const std::string &method, Ctx &c, bool &known)
{
    known = true;
    if (method == "system.listMethods") {
        std::vector<Value> names;
        for (const std::string &n : methods())
            names.push_back(Value::text(n));
        return Value::array(std::move(names));
    }
    for (const Method &m : METHODS)
        if (method == m.name)
            return m.run(c);
    known = false;
    return {};
}

/// The value of a header, lower case; empty if it is not there.
std::string header(const std::string &head, const char *name)
{
    const std::string key = std::string(name) + ":";
    for (size_t at = 0; at < head.size();) {
        size_t end = head.find('\n', at);
        if (end == std::string::npos)
            end = head.size();
        std::string line = head.substr(at, end - at);
        std::transform(line.begin(), line.end(), line.begin(),
                       [](unsigned char ch) { return char(std::tolower(ch)); });
        if (line.compare(0, key.size(), key) == 0)
            return trim(line.substr(key.size()));
        at = end + 1;
    }
    return "";
}

}  // namespace

const std::vector<std::string> &methods()
{
    static const std::vector<std::string> list = [] {
        std::vector<std::string> v;
        for (const Method &m : METHODS)
            v.push_back(m.name);
        v.push_back("system.listMethods");
        std::sort(v.begin(), v.end());
        return v;
    }();
    return list;
}

std::string Session::call(const std::string &xml)
{
    const Call c = parse(xml);
    Ctx ctx{rig_, c.params, told_};
    bool known = false;
    const Value v = run(c.method, ctx, known);
    if (!known)                            // XmlRpc++'s words; Hamlib looks for "unknown"
        return fault(c.method + ": unknown method name");
    if (ctx.bad)
        return fault(c.method + ": invalid argument");
    return response(v);
}

/// HTTP/1.1 with the connection kept open, as XmlRpc++ and Hamlib use it: a
/// POST with a Content-length, the call in its body, one after another.
std::string Session::feed(const std::string &bytes)
{
    buf_ += bytes;
    std::string out;
    while (!quit_) {
        size_t head = buf_.find("\r\n\r\n"), skip = 4;
        if (const size_t bare = buf_.find("\n\n"); bare < head) {
            head = bare;
            skip = 2;
        }
        if (head == std::string::npos) {
            if (buf_.size() > MAX_HEADER)  // no header is that long: not one of ours
                quit_ = true;
            break;
        }
        const std::string h = buf_.substr(0, head);
        auto refuse = [&](const char *status) {
            out += http(status, "", true);
            quit_ = true;
        };
        if (head > MAX_HEADER || h.compare(0, 5, "POST ") != 0) {
            refuse("405 Method Not Allowed");
            break;
        }
        // A web page can make a browser post to this port, but not without
        // the browser saying so; no rig control program sends these.
        if (!header(h, "origin").empty() || !header(h, "sec-fetch-site").empty()
            || !header(h, "sec-fetch-mode").empty()) {
            refuse("403 Forbidden");
            break;
        }
        const std::string length = header(h, "content-length");
        if (length.empty() || length.size() > 6
            || length.find_first_not_of("0123456789") != std::string::npos) {
            refuse("411 Length Required");
            break;
        }
        const size_t n = size_t(std::atol(length.c_str()));
        if (n > MAX_BODY) {
            refuse("413 Content Too Large");
            break;
        }
        if (buf_.size() < head + skip + n)
            break;                         // the rest is still to come
        const std::string body = buf_.substr(head + skip, n);
        buf_.erase(0, head + skip + n);
        const size_t eol = h.find('\n');
        const std::string first = h.substr(0, eol);
        const std::string conn = header(h, "connection");
        const bool close = conn == "close" || (first.find("HTTP/1.0") != std::string::npos && conn != "keep-alive");
        out += http("200 OK", call(body), close);
        quit_ = close;
    }
    return out;
}

}  // namespace flrig
