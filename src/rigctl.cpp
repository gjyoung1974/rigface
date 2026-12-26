// The rigctld text protocol; see rigctl.h. The socket side is in rigctl_server.cpp.
#include "rigctl.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace rigctl {

namespace {

// Hamlib error numbers, sent negated in "RPRT n" lines.
constexpr int RIG_OK = 0;
constexpr int RIG_EINVAL = 1;
constexpr int RIG_ENIMPL = 4;
constexpr int RIG_ERJCTED = 9;
constexpr int RIG_ENAVAIL = 11;

// Hamlib's RIG_MODE_* bits.
constexpr unsigned M_AM = 0x1, M_CW = 0x2, M_USB = 0x4, M_LSB = 0x8, M_FM = 0x20, M_CWR = 0x80,
                   M_PKTLSB = 0x400, M_PKTUSB = 0x800;

/// A level or function: Hamlib's name for it and its bit in RIG_LEVEL_* / RIG_FUNC_*.
struct Setting {
    const char *name;
    int bit;
    bool is_float = false;                 // else a whole number
    bool meter = false;                    // read only
};
const Setting LEVELS[] = {
    {"AF", 3, true},        {"RF", 4, true},       {"SQL", 5, true},      {"NR", 8, true},
    {"CWPITCH", 11},        {"RFPOWER", 12, true}, {"KEYSPD", 14},        {"COMP", 16, true},
    {"AGC", 17},            {"SWR", 28, true, true},
    {"STRENGTH", 30, false, true},                 {"RFPOWER_METER", 32, true, true},
    {"NB", 38, true},       {"RFPOWER_METER_WATTS", 39, true, true},
};
const Setting FUNCS[] = {{"NB", 1}, {"COMP", 2}, {"ANF", 8}, {"NR", 9}, {"APF", 11}, {"RIT", 24}, {"XIT", 31}};
/// RIG_OP_*.
const Setting OPS[] = {{"CPY", 0},     {"XCHG", 1},      {"UP", 5},     {"DOWN", 6},
                       {"BAND_UP", 7}, {"BAND_DOWN", 8}, {"TOGGLE", 12}};

template <size_t N> const Setting *setting(const Setting (&table)[N], const std::string &name)
{
    for (const Setting &s : table)
        if (name == s.name)
            return &s;
    return nullptr;
}

std::optional<double> level(Rig &rig, const std::string &name)
{
    if (name == "STRENGTH")
        return rig.strength();
    return rig.level(name);
}

/// What the rig has of a table: the names, and their bits for \dump_state.
template <size_t N, class Has>
std::pair<std::string, unsigned long long> have(const Setting (&table)[N], Has has)
{
    std::string names;
    unsigned long long bits = 0;
    for (const Setting &s : table)
        if (has(s)) {
            names += std::string(s.name) + " ";
            bits |= 1ull << s.bit;
        }
    return {names, bits};
}

auto levels(Rig &rig, bool settable)
{
    return have(LEVELS, [&](const Setting &s) { return !(settable && s.meter) && level(rig, s.name); });
}

auto funcs(Rig &rig)
{
    return have(FUNCS, [&](const Setting &s) { return rig.func(s.name).has_value(); });
}

auto ops(Rig &rig)
{
    const std::vector<std::string> does = rig.vfo_ops();
    return have(OPS, [&](const Setting &s) {
        for (const std::string &d : does)
            if (d == s.name)
                return true;
        return false;
    });
}

unsigned mode_bits(const rigface::Caps &c)
{
    unsigned bits = 0;
    for (Mode m : c.modes)
        switch (m) {
        case Mode::LSB: bits |= M_LSB | M_PKTLSB; break;
        case Mode::USB: bits |= M_USB | M_PKTUSB; break;
        case Mode::CW: bits |= M_CW | M_CWR; break;
        case Mode::AM: bits |= M_AM; break;
        case Mode::FM: bits |= M_FM; break;
        case Mode::DIGI: bits |= M_PKTUSB; break;
        }
    return bits;
}

/// The reply to \dump_state, which Hamlib's NET rigctl backend reads on opening.
std::string dump_state(Rig &rig)
{
    const rigface::Caps c = rig.caps();
    const unsigned modes = mode_bits(c);
    const long long lo = c.freq_lo, hi = c.freq_hi;
    char buf[256];
    std::string s;
    s += "1\n";                            // protocol version: key=value lines follow
    s += "2\n";                            // rig model: NET rigctl
    s += "1\n";                            // ITU region
    std::snprintf(buf, sizeof buf, "%lld.000000 %lld.000000 0x%x -1 -1 0x3 0x1\n", lo, hi, modes);
    s += buf;                              // receive range
    s += "0 0 0 0 0 0 0\n";
    const int mw = c.max_power > 0 ? int(c.max_power * 1000) : 100000;
    std::snprintf(buf, sizeof buf, "%lld.000000 %lld.000000 0x%x 1 %d 0x3 0x1\n", lo, hi, modes, mw);
    s += buf;                              // transmit range
    s += "0 0 0 0 0 0 0\n";
    std::snprintf(buf, sizeof buf, "0x%x 1\n0 0\n", modes);
    s += buf;                              // tuning steps
    // filters: a line with no modes would end the list, as "0 0" does
    const std::pair<unsigned, int> widths[] = {{M_USB | M_LSB | M_PKTUSB | M_PKTLSB, 2400},
                                               {M_CW | M_CWR, 500}, {M_AM, 6000}, {M_FM, 12000}};
    for (const auto &[mask, hz] : widths)
        if (modes & mask) {
            std::snprintf(buf, sizeof buf, "0x%x %d\n", modes & mask, hz);
            s += buf;
        }
    s += "0 0\n";
    std::snprintf(buf, sizeof buf, "%d\n%d\n0\n", rig.max_rit(), rig.max_xit());
    s += buf;                              // max RIT, XIT, IF shift
    s += "0\n";                            // announces
    s += "0\n0\n";                         // preamp, attenuator lists
    std::snprintf(buf, sizeof buf, "0x%llx\n0x%llx\n", funcs(rig).second, funcs(rig).second);
    s += buf;                              // get / set functions
    std::snprintf(buf, sizeof buf, "0x%llx\n0x%llx\n", levels(rig, false).second,
                  levels(rig, true).second);
    s += buf;                              // get / set levels
    s += "0x0\n0x0\n";                     // get / set parameters
    std::snprintf(buf, sizeof buf, "vfo_ops=0x%llx\n", ops(rig).second);
    s += buf;
    s += "ptt_type=0x1\n";                 // RIG_PTT_RIG: PTT by command
    s += "has_set_vfo=1\nhas_get_vfo=1\nhas_set_freq=1\nhas_get_freq=1\n";
    s += "done\n";
    return s;
}

struct Command {
    char abbrev;                           // 0: only the long form exists
    const char *name;
    int nargs;                             // -1: the rest of the line
    std::vector<const char *> labels;      // what a get command's values are called
};

const Command COMMANDS[] = {
    {'f', "get_freq", 0, {"Frequency"}},
    {'F', "set_freq", 1, {}},
    {'m', "get_mode", 0, {"Mode", "Passband"}},
    {'M', "set_mode", 2, {}},
    {'t', "get_ptt", 0, {"PTT"}},
    {'T', "set_ptt", 1, {}},
    {'v', "get_vfo", 0, {"VFO"}},
    {'V', "set_vfo", 1, {}},
    {'s', "get_split_vfo", 0, {"Split", "TX VFO"}},
    {'S', "set_split_vfo", 2, {}},
    {'i', "get_split_freq", 0, {"TX Frequency"}},
    {'I', "set_split_freq", 1, {}},
    {'x', "get_split_mode", 0, {"TX Mode", "TX Passband"}},
    {'X', "set_split_mode", 2, {}},
    {'k', "get_split_freq_mode", 0, {"TX Frequency", "TX Mode", "TX Passband"}},
    {'K', "set_split_freq_mode", 3, {}},
    {'l', "get_level", 1, {"Level Value"}},
    {'L', "set_level", 2, {}},
    {'u', "get_func", 1, {"Func Status"}},
    {'U', "set_func", 2, {}},
    {'G', "vfo_op", 1, {}},
    {'n', "get_ts", 0, {"Tuning Step"}},
    {'N', "set_ts", 1, {}},
    {'j', "get_rit", 0, {"RIT"}},
    {'J', "set_rit", 1, {}},
    {'z', "get_xit", 0, {"XIT"}},
    {'Z', "set_xit", 1, {}},
    {'b', "send_morse", -1, {}},
    {0, "stop_morse", 0, {}},
    {'_', "get_info", 0, {"Info"}},
    {'q', "quit", 0, {}},
    {'Q', "quit", 0, {}},
    {0, "dump_state", 0, {""}},
    {0, "chk_vfo", 0, {""}},
    {0, "get_powerstat", 0, {"Power Status"}},
    {0, "set_powerstat", 1, {}},
    {0, "get_lock_mode", 0, {"Locked"}},    // Hamlib 4.5+ asks before changing the mode
    {0, "set_lock_mode", 1, {}},
};

const Command *find(char abbrev, const std::string &name)
{
    for (const Command &c : COMMANDS)
        if ((abbrev && c.abbrev == abbrev) || (!abbrev && name == c.name))
            return &c;
    return nullptr;
}

bool parse_num(const std::string &s, double &out)
{
    char *end = nullptr;
    out = std::strtod(s.c_str(), &end);
    return !s.empty() && !*end && std::fabs(out) < 1e15;   // so not NaN either
}

bool parse_int(const std::string &s, long long &out)
{
    char *end = nullptr;
    const double v = std::strtod(s.c_str(), &end);     // "14074000.000000" is sent too
    if (s.empty() || *end || !(std::fabs(v) < 1e15))   // not NaN, and well inside a long long
        return false;
    out = std::llround(v);
    return true;
}

const char *vfo_name(int v)
{
    return v ? "VFOB" : "VFOA";
}

bool vfo_from(const std::string &s, int current, int &out)
{
    if (s == "VFOA" || s == "Main" || s == "MainA" || s == "A")
        out = 0;
    else if (s == "VFOB" || s == "Sub" || s == "MainB" || s == "B")
        out = 1;
    else if (s == "currVFO" || s == "VFO" || s == "RX")
        out = current;
    else if (s == "TX")
        out = 1 - current;
    else
        return false;
    return true;
}

}  // namespace

const char *hamlib_mode(Mode m)
{
    if (m == Mode::DIGI)
        return "PKTUSB";
    return rigface::mode_name(m);          // LSB USB CW AM FM: the same names
}

bool mode_from_hamlib(const std::string &name, Mode &out)
{
    static const std::pair<const char *, Mode> names[] = {
        {"USB", Mode::USB},    {"LSB", Mode::LSB},    {"CW", Mode::CW},      {"CWR", Mode::CW},
        {"AM", Mode::AM},      {"AMS", Mode::AM},     {"SAM", Mode::AM},     {"FM", Mode::FM},
        {"FMN", Mode::FM},     {"PKTUSB", Mode::DIGI}, {"PKTLSB", Mode::LSB}, {"PKTFM", Mode::FM},
        {"PKTAM", Mode::AM},   {"ECSSUSB", Mode::USB}, {"ECSSLSB", Mode::LSB},
    };
    for (const auto &[n, m] : names)
        if (name == n) {
            out = m;
            return true;
        }
    return false;
}

std::string Session::feed(const std::string &bytes)
{
    buf_ += bytes;
    std::string out;
    size_t nl;
    while (!quit_ && (nl = buf_.find('\n')) != std::string::npos) {
        std::string line = buf_.substr(0, nl);
        buf_.erase(0, nl + 1);
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        // A web page can make a browser send an HTTP request here, with lines
        // of its choosing in the body: such a connection is closed unread.
        const size_t http = line.rfind(" HTTP/1.");
        if (http != std::string::npos && http + 9 == line.size()) {
            quit_ = true;
            break;
        }
        out += command(line);
    }
    if (buf_.size() > 4096)                // no line is that long: not a rigctl client
        quit_ = true;
    return out;
}

/// A line may hold several commands ("fmv", or "F 7074000 f"): like rigctld,
/// each command takes as many of the following words as it needs.
std::string Session::command(const std::string &line)
{
    std::string out;
    size_t p = 0;
    auto skip_space = [&] {
        while (p < line.size() && (line[p] == ' ' || line[p] == '\t'))
            ++p;
    };
    auto word = [&]() -> std::string {
        skip_space();
        const size_t a = p;
        while (p < line.size() && line[p] != ' ' && line[p] != '\t')
            ++p;
        return line.substr(a, p - a);
    };

    for (;;) {
        skip_space();
        if (p >= line.size() || quit_)
            return out;
        char sep = 0;                      // extended response: the separator; 0 for plain
        if (std::strchr("+;|,", line[p])) {
            sep = line[p] == '+' ? '\n' : line[p];
            ++p;
        }
        const Command *cmd;
        std::string name;
        if (p < line.size() && line[p] == '\\') {
            ++p;
            const size_t a = p;
            while (p < line.size() && line[p] != ' ' && line[p] != '\t')
                ++p;
            name = line.substr(a, p - a);
            cmd = find(0, name);
            if (!cmd)                      // the long form of a one-letter command
                for (const Command &c : COMMANDS)
                    if (name == c.name)
                        cmd = &c;
        } else {
            if (p >= line.size())
                return out;
            name = std::string(1, line[p++]);
            cmd = find(name[0], "");
        }
        if (!cmd) {
            out += "RPRT -" + std::to_string(RIG_ENIMPL) + "\n";
            return out;                    // the rest of the line cannot be parsed
        }
        std::vector<std::string> args;
        if (cmd->nargs < 0) {              // text, to the end of the line
            skip_space();
            size_t end = line.size();
            while (end > p && (line[end - 1] == ' ' || line[end - 1] == '\t'))
                --end;
            args.push_back(line.substr(p, end - p));
            p = line.size();
        }
        for (int i = 0; i < cmd->nargs; ++i) {
            args.push_back(word());
            if (i == 0 && args[0] == "?")  // "L ?": which levels there are
                break;
        }

        std::vector<std::string> values;
        int err = RIG_OK;
        const std::string n = cmd->name;
        bool missing = false;
        for (const std::string &a : args)
            missing |= a.empty();

        // Hamlib sets the split frequency with the transmit VFO selected ("V VFOB",
        // "I ...", "V VFOA"): the VFO it named for transmit is then the current one,
        // not the other one
        const bool tx_is_current = rig_.split() && tx_vfo_ == rig_.vfo();

        // one mode for receive and transmit, so the split mode is the mode
        auto set_mode = [&](const std::string &name, const std::string &width) {
            Mode m;
            long long pb = 0;
            if (!mode_from_hamlib(name, m) || !parse_int(width, pb))
                return RIG_EINVAL;
            if (m == Mode::DIGI && !rig_.caps().has_mode(m))
                m = Mode::USB;
            return rig_.set_mode(m, int(pb)) ? RIG_OK : RIG_ENAVAIL;
        };
        auto set_split_freq = [&](const std::string &freq) {
            long long hz;
            const rigface::Caps c = rig_.caps();
            if (!parse_int(freq, hz) || hz < c.freq_lo || hz > c.freq_hi)
                return RIG_EINVAL;
            if (tx_is_current)
                rig_.set_freq(hz);
            else
                rig_.set_tx_freq(hz);
            return RIG_OK;
        };
        const bool list = !args.empty() && args[0] == "?";

        if (missing) {
            err = RIG_EINVAL;
        } else if (list && (n == "get_level" || n == "set_level")) {
            values.push_back(levels(rig_, n == "set_level").first);
        } else if (list && (n == "get_func" || n == "set_func")) {
            values.push_back(funcs(rig_).first);
        } else if (list && n == "vfo_op") {
            values.push_back(ops(rig_).first);
        } else if (n == "get_freq") {
            values.push_back(std::to_string(rig_.freq()));
        } else if (n == "set_freq") {
            long long hz;
            const rigface::Caps c = rig_.caps();
            if (!parse_int(args[0], hz) || hz < c.freq_lo || hz > c.freq_hi)
                err = RIG_EINVAL;
            else
                rig_.set_freq(hz);
        } else if (n == "get_mode") {
            values.push_back(hamlib_mode(rig_.mode()));
            values.push_back(std::to_string(rig_.passband()));
        } else if (n == "set_mode" || n == "set_split_mode") {
            err = set_mode(args[0], args[1]);
        } else if (n == "get_split_mode") {
            values.push_back(hamlib_mode(rig_.mode()));
            values.push_back(std::to_string(rig_.passband()));
        } else if (n == "get_ptt") {
            values.push_back(rig_.ptt() ? "1" : "0");
        } else if (n == "set_ptt") {
            long long v;
            if (!parse_int(args[0], v) || v < 0 || v > 3)
                err = RIG_EINVAL;
            else if (!rig_.set_ptt(v != 0))
                err = RIG_ERJCTED;
        } else if (n == "get_vfo") {
            values.push_back(vfo_name(rig_.vfo()));
        } else if (n == "set_vfo") {
            int v;
            if (!vfo_from(args[0], rig_.vfo(), v))
                err = RIG_EINVAL;
            else
                rig_.set_vfo(v);
        } else if (n == "get_split_vfo") {
            const bool on = rig_.split();
            values.push_back(on ? "1" : "0");
            values.push_back(vfo_name(!on ? rig_.vfo() : tx_vfo_ >= 0 ? tx_vfo_ : 1 - rig_.vfo()));
        } else if (n == "set_split_vfo") {
            // transmit is always on the other VFO; a client naming its receive
            // VFO for transmit with split on cannot be obliged
            long long on;
            int tx;
            if (!parse_int(args[0], on) || on < 0 || on > 1 || !vfo_from(args[1], rig_.vfo(), tx))
                err = RIG_EINVAL;
            else if (on && tx == rig_.vfo() && args[1] != "currVFO" && args[1] != "VFO")
                err = RIG_ENAVAIL;
            else {
                rig_.set_split(on != 0);
                tx_vfo_ = on && tx != rig_.vfo() ? tx : -1;
            }
        } else if (n == "get_split_freq") {
            values.push_back(std::to_string(tx_is_current ? rig_.freq() : rig_.tx_freq()));
        } else if (n == "set_split_freq") {
            err = set_split_freq(args[0]);
        } else if (n == "get_split_freq_mode") {
            values.push_back(std::to_string(tx_is_current ? rig_.freq() : rig_.tx_freq()));
            values.push_back(hamlib_mode(rig_.mode()));
            values.push_back(std::to_string(rig_.passband()));
        } else if (n == "set_split_freq_mode") {
            // nothing is changed unless all of it can be
            Mode m;
            long long hz, pb;
            const rigface::Caps c = rig_.caps();
            if (!parse_int(args[0], hz) || hz < c.freq_lo || hz > c.freq_hi
                || !mode_from_hamlib(args[1], m) || !parse_int(args[2], pb))
                err = RIG_EINVAL;
            else if ((err = set_mode(args[1], args[2])) == RIG_OK)
                err = set_split_freq(args[0]);
        } else if (n == "get_level") {
            const Setting *s = setting(LEVELS, args[0]);
            const std::optional<double> v = s ? level(rig_, s->name) : std::nullopt;
            char buf[64];
            if (!s) {
                err = RIG_EINVAL;
            } else if (!v || !(std::fabs(*v) < 1e9)) {
                err = RIG_ENAVAIL;
            } else {
                if (s->is_float)
                    std::snprintf(buf, sizeof buf, "%f", *v);
                else
                    std::snprintf(buf, sizeof buf, "%ld", std::lround(*v));
                values.push_back(buf);
            }
        } else if (n == "set_level") {
            const Setting *s = setting(LEVELS, args[0]);
            double v;
            if (!s || !parse_num(args[1], v) || (s->is_float && (v < 0.0 || v > 1.0)))
                err = RIG_EINVAL;
            else if (s->meter || !level(rig_, s->name))
                err = RIG_ENAVAIL;
            else if (!rig_.set_level(s->name, v))
                err = RIG_EINVAL;
        } else if (n == "get_func") {
            const Setting *s = setting(FUNCS, args[0]);
            const std::optional<bool> on = s ? rig_.func(s->name) : std::nullopt;
            if (!s)
                err = RIG_EINVAL;
            else if (!on)
                err = RIG_ENAVAIL;
            else
                values.push_back(*on ? "1" : "0");
        } else if (n == "set_func") {
            const Setting *s = setting(FUNCS, args[0]);
            long long on;
            if (!s || !parse_int(args[1], on) || on < 0 || on > 1)
                err = RIG_EINVAL;
            else if (!rig_.func(s->name) || !rig_.set_func(s->name, on != 0))
                err = RIG_ENAVAIL;
        } else if (n == "vfo_op") {
            const Setting *s = setting(OPS, args[0]);
            if (!s)
                err = RIG_EINVAL;
            else if (!(ops(rig_).second & (1ull << s->bit)))
                err = RIG_ENAVAIL;
            else if (!rig_.vfo_op(s->name))
                err = RIG_ERJCTED;
        } else if (n == "get_ts") {
            values.push_back(std::to_string(rig_.step()));
        } else if (n == "set_ts") {
            long long hz;
            if (!parse_int(args[0], hz) || hz < 1 || hz > 1'000'000)
                err = RIG_EINVAL;
            else if (!rig_.set_step(int(hz)))
                err = RIG_ENAVAIL;
        } else if (n == "get_rit") {
            values.push_back(std::to_string(rig_.rit()));
        } else if (n == "get_xit") {
            values.push_back(std::to_string(rig_.xit()));
        } else if (n == "set_rit" || n == "set_xit") {
            // a rig with none to set: 0 is what it already is
            const bool r = n == "set_rit";
            const int max = r ? rig_.max_rit() : rig_.max_xit();
            long long hz;
            if (!parse_int(args[0], hz))
                err = RIG_EINVAL;
            else if (!max)
                err = hz != 0 ? RIG_ENAVAIL : RIG_OK;
            else if (hz < -max || hz > max || !(r ? rig_.set_rit(int(hz)) : rig_.set_xit(int(hz))))
                err = RIG_EINVAL;
        } else if (n == "send_morse") {
            if (!rig_.send_morse(args[0]))
                err = RIG_ERJCTED;
        } else if (n == "stop_morse") {
            if (!rig_.stop_morse())
                err = RIG_ERJCTED;
        } else if (n == "get_info") {
            values.push_back("Rigface");
        } else if (n == "quit") {         // rigctld says goodbye, and Hamlib waits for it
            quit_ = true;
            return out + "RPRT 0\n";
        } else if (n == "dump_state") {
            out += dump_state(rig_);
            continue;                      // a block of its own, never extended
        } else if (n == "chk_vfo") {
            values.push_back("0");         // commands carry no VFO argument
        } else if (n == "get_powerstat") {
            values.push_back("1");
        } else if (n == "set_powerstat") {
            if (args[0] != "1")
                err = RIG_ENAVAIL;
        } else if (n == "get_lock_mode") {
            values.push_back("0");
        } else if (n == "set_lock_mode") {
            if (args[0] != "0")
                err = RIG_ENAVAIL;
        }

        const bool get = !cmd->labels.empty() || list;
        if (sep) {
            std::string head = n + ":";
            for (const std::string &a : args)
                head += " " + a;
            out += head + sep;
            for (size_t i = 0; err == RIG_OK && i < values.size(); ++i) {
                const char *label = i < cmd->labels.size() ? cmd->labels[i] : "";
                out += (*label ? std::string(label) + ": " : "") + values[i] + sep;
            }
            out += "RPRT " + std::to_string(-err) + "\n";
        } else if (get && err == RIG_OK) {
            for (const std::string &v : values)
                out += v + "\n";
            if (n == "get_lock_mode")      // rigctld (4.6) does, and Hamlib waits for it
                out += "RPRT 0\n";
        } else {
            out += "RPRT " + std::to_string(-err) + "\n";
        }
    }
}

}  // namespace rigctl
