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
constexpr unsigned LEVEL_STRENGTH = 0x40000000;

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
std::string dump_state(const rigface::Caps &c)
{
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
    std::snprintf(buf, sizeof buf, "0x%x 2400\n0x%x 500\n0x%x 6000\n0x%x 12000\n0 0\n",
                  modes & (M_USB | M_LSB | M_PKTUSB | M_PKTLSB), modes & (M_CW | M_CWR),
                  modes & M_AM, modes & M_FM);
    s += buf;                              // filters
    s += "0\n0\n0\n";                      // max RIT, XIT, IF shift
    s += "0\n";                            // announces
    s += "0\n0\n";                         // preamp, attenuator lists
    s += "0x0\n0x0\n";                     // get / set functions
    std::snprintf(buf, sizeof buf, "0x%x\n0x0\n", LEVEL_STRENGTH);
    s += buf;                              // get / set levels
    s += "0x0\n0x0\n";                     // get / set parameters
    s += "vfo_ops=0x0\n";
    s += "ptt_type=0x1\n";                 // RIG_PTT_RIG: PTT by command
    s += "has_set_vfo=1\nhas_get_vfo=1\nhas_set_freq=1\nhas_get_freq=1\n";
    s += "done\n";
    return s;
}

struct Command {
    char abbrev;                           // 0: only the long form exists
    const char *name;
    int nargs;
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
    {'l', "get_level", 1, {""}},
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
        for (int i = 0; i < cmd->nargs; ++i)
            args.push_back(word());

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

        if (missing) {
            err = RIG_EINVAL;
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
            // one mode for receive and transmit, so the split mode is the mode
            Mode m;
            long long pb = 0;
            if (!mode_from_hamlib(args[0], m) || !parse_int(args[1], pb)) {
                err = RIG_EINVAL;
            } else {
                if (m == Mode::DIGI && !rig_.caps().has_mode(m))
                    m = Mode::USB;
                if (!rig_.set_mode(m, int(pb)))
                    err = RIG_ENAVAIL;
            }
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
            long long hz;
            const rigface::Caps c = rig_.caps();
            if (!parse_int(args[0], hz) || hz < c.freq_lo || hz > c.freq_hi)
                err = RIG_EINVAL;
            else if (tx_is_current)
                rig_.set_freq(hz);
            else
                rig_.set_tx_freq(hz);
        } else if (n == "get_level") {
            if (args[0] == "STRENGTH")
                values.push_back(std::to_string(int(std::lround(rig_.strength()))));
            else
                err = RIG_ENAVAIL;
        } else if (n == "get_info") {
            values.push_back("Rigface");
        } else if (n == "quit") {         // rigctld says goodbye, and Hamlib waits for it
            quit_ = true;
            return out + "RPRT 0\n";
        } else if (n == "dump_state") {
            out += dump_state(rig_.caps());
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

        const bool get = !cmd->labels.empty();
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
