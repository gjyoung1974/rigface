#include "hamlib_ctl.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>

namespace rigface::hamlib {

namespace {

constexpr double TWO_PI = 6.283185307179586;

std::string trim(const std::string &s)
{
    const size_t a = s.find_first_not_of(" \t\r\n");
    const size_t b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

/// A whole number or a decimal fraction, nothing after it.
std::optional<double> number(const std::string &text)
{
    const std::string t = trim(text);
    if (t.empty() || t.size() > 40)
        return std::nullopt;
    char *end = nullptr;
    const double v = std::strtod(t.c_str(), &end);
    if (end == t.c_str() || *end || !std::isfinite(v))
        return std::nullopt;
    return v;
}

/// The words of a line.
std::vector<std::string> words(const std::string &line)
{
    std::vector<std::string> out;
    size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i])))
            ++i;
        size_t j = i;
        while (j < line.size() && !std::isspace(static_cast<unsigned char>(line[j])))
            ++j;
        if (j > i)
            out.push_back(line.substr(i, j - i));
        i = j;
    }
    return out;
}

/// A mask as \dump_state writes it: 0x..., or decimal.
std::optional<uint64_t> mask(const std::string &word)
{
    if (word.empty() || word.size() > 20 || word[0] == '-')
        return std::nullopt;
    char *end = nullptr;
    const unsigned long long v = std::strtoull(word.c_str(), &end, 0);
    if (end == word.c_str() || *end)
        return std::nullopt;
    return uint64_t(v);
}

}  // namespace

std::optional<double> Reply::num() const
{
    return ok() && !values.empty() ? number(values[0]) : std::nullopt;
}

// ---- where rigctld is ------------------------------------------------------------------

std::string Target::text() const
{
    const bool v6 = host.find(':') != std::string::npos;
    return (v6 ? "[" + host + "]" : host) + ":" + std::to_string(port);
}

bool Target::local() const
{
    std::string h = host;
    std::transform(h.begin(), h.end(), h.begin(), [](unsigned char c) { return std::tolower(c); });
    return h == "localhost" || h.rfind("127.", 0) == 0 || h == "::1" || h == "0.0.0.0" || h == "::";
}

Target parse_target(const std::string &text)
{
    Target t;
    std::string s = trim(text);
    std::string port;
    if (!s.empty() && s[0] == '[') {       // [v6]:port
        const size_t close = s.find(']');
        if (close != std::string::npos) {
            port = s.size() > close + 1 && s[close + 1] == ':' ? s.substr(close + 2) : "";
            s = s.substr(1, close - 1);
        }
    } else if (const size_t colon = s.rfind(':');
               colon != std::string::npos && s.find(':') == colon) {   // one colon: host:port
        port = s.substr(colon + 1);
        s = s.substr(0, colon);
    }
    if (!s.empty())
        t.host = s;
    if (const std::optional<double> p = number(port); p && *p >= 1 && *p <= 65535 && *p == std::floor(*p))
        t.port = int(*p);
    return t;
}

// ---- \dump_state -------------------------------------------------------------------------

std::optional<State> parse_state(const std::vector<std::string> &lines)
{
    // protocol version, rig model, ITU region; receive ranges and transmit
    // ranges, each list ended by a line of zeros; tuning steps and filters,
    // each ended by "0 0"; max RIT, max XIT, max IF shift, announces, the
    // preamp and attenuator lists; then the six masks
    State st;
    size_t i = 3;
    if (lines.size() < i || !number(lines[0]) || !number(lines[1]))
        return std::nullopt;
    bool any = false;
    for (int list = 0; list < 2; ++list) {            // receive, then transmit
        for (;; ++i) {
            if (i >= lines.size())
                return std::nullopt;
            const std::vector<std::string> w = words(lines[i]);
            if (w.size() < 5)
                return std::nullopt;
            const std::optional<double> lo = number(w[0]), hi = number(w[1]);
            const std::optional<uint64_t> modes = mask(w[2]);
            if (!lo || !hi || !modes)
                return std::nullopt;
            if (*lo == 0 && *hi == 0 && *modes == 0) {
                ++i;
                break;
            }
            if (*lo < 0 || *hi < *lo || *hi > 1e12)
                continue;
            if (list == 0) {
                st.modes |= *modes;
                st.freq_lo = any ? std::min<int64_t>(st.freq_lo, int64_t(*lo)) : int64_t(*lo);
                st.freq_hi = any ? std::max<int64_t>(st.freq_hi, int64_t(*hi)) : int64_t(*hi);
                any = true;
            } else if (const std::optional<double> mw = number(w[4]); mw && *mw > 0 && *mw < 1e8) {
                st.max_power = std::max(st.max_power, *mw / 1000.0);
            }
        }
    }
    for (int list = 0; list < 2; ++list) {            // tuning steps, filters
        for (;; ++i) {
            if (i >= lines.size())
                return std::nullopt;
            const std::vector<std::string> w = words(lines[i]);
            if (w.size() < 2 || !mask(w[0]))
                return std::nullopt;
            if (*mask(w[0]) == 0 && number(w[1]) == 0.0) {
                ++i;
                break;
            }
        }
    }
    i += 6;                                // RIT, XIT, IF shift, announces, preamp, attenuator
    if (i + 4 > lines.size())
        return std::nullopt;
    uint64_t *const masks[] = {&st.get_func, &st.set_func, &st.get_level, &st.set_level};
    for (uint64_t *m : masks) {
        const std::optional<uint64_t> v = mask(trim(lines[i++]));
        if (!v)
            return std::nullopt;
        *m = *v;
    }
    return st;
}

Caps caps()
{
    Caps c;
    c.kind = "hamlib";
    c.rates = {RATE};
    c.modes = {Mode::LSB, Mode::USB, Mode::CW, Mode::DIGI};
    c.freq_lo = 30'000;
    c.freq_hi = 60'000'000;
    c.has_rf_gain = false;                 // the rig's own knobs: not set from here
    c.rf_gain_lo = c.rf_gain_hi = 0;
    c.has_drive = false;
    c.max_power = 0.0;
    c.smeter_cal = -33.0;                  // only for a rig that reads no signal strength:
    return c;                              // full-scale audio shows S9 + 40 dB
}

Caps caps(const State &st)
{
    Caps c = caps();
    if (st.modes) {
        c.modes.clear();
        for (Mode m : MODES) {
            const uint64_t bits = m == Mode::LSB ? MODE_LSB
                                  : m == Mode::USB ? MODE_USB
                                  : m == Mode::CW ? MODE_CW | MODE_CWR
                                  : m == Mode::AM ? MODE_AM
                                  : m == Mode::FM ? MODE_FM
                                  : MODE_PKTUSB | MODE_USB;      // DIGI: USB will do
            if (st.modes & bits)
                c.modes.push_back(m);
        }
        if (c.modes.empty())
            c.modes = caps().modes;
    }
    if (st.freq_hi > st.freq_lo) {
        c.freq_lo = std::max<int64_t>(st.freq_lo, 0);
        c.freq_hi = st.freq_hi;
    }
    // a power meter: in watts, or as a part of the rig's full power
    if (st.get_level & LEVEL_RFPOWER_METER_WATTS)
        c.max_power = st.max_power > 0 ? st.max_power : 100.0;
    else if ((st.get_level & LEVEL_RFPOWER_METER) && st.max_power > 0)
        c.max_power = st.max_power;
    return c;
}

std::optional<Mode> mode_of(const std::string &name)
{
    if (name == "USB") return Mode::USB;
    if (name == "LSB") return Mode::LSB;
    if (name == "CW" || name == "CWR") return Mode::CW;
    if (name == "AM") return Mode::AM;
    if (name == "FM") return Mode::FM;
    if (name == "PKTUSB") return Mode::DIGI;
    return std::nullopt;
}

const char *mode_name(Mode m, uint64_t modes)
{
    switch (m) {
    case Mode::LSB: return "LSB";
    case Mode::USB: return "USB";
    case Mode::CW: return (modes & MODE_CW) || !(modes & MODE_CWR) ? "CW" : "CWR";
    case Mode::AM: return "AM";
    case Mode::FM: return "FM";
    case Mode::DIGI: return (modes & MODE_PKTUSB) ? "PKTUSB" : "USB";
    }
    return "USB";
}

// ---- the commands -------------------------------------------------------------------------

Reply Client::ask(const std::string &cmd)
{
    // "+\get_freq" is answered "get_freq:", its values and "RPRT 0";
    // "+\set_freq 7074000" by "set_freq: 7074000" and "RPRT 0". The first line
    // is waited for: anything before it is left over from an earlier command
    // (some replies carry a line more than they should), and taking it for
    // this one's would have every later answer read as the one before it.
    const std::string name = cmd.substr(0, cmd.find(' ')) + ":";
    link_.drain();
    link_.send("+\\" + cmd + "\n");
    Reply r;
    std::string line;
    bool begun = false;
    for (size_t n = 0; n < MAX_LINES; ++n) {
        if (!link_.line(line, timeout_))
            throw IoError("rigctld does not answer");
        if (line.size() > MAX_LINE)
            break;
        if (line.rfind("RPRT ", 0) == 0) {
            const std::optional<double> code = number(line.substr(5));
            if (!code || *code > 0 || *code < -1000)
                break;
            if (!begun && *code == 0)
                continue;                  // left over
            r.code = int(*code);           // an error may come without the first line
            return r;
        }
        if (!begun) {
            begun = line.rfind(name, 0) == 0;
            continue;
        }
        const size_t colon = line.find(": ");
        r.values.push_back(trim(colon == std::string::npos ? line : line.substr(colon + 2)));
    }
    throw IoError("what answers is not rigctld");
}

bool Client::vfo_mode()
{
    // the one command whose extended reply has no RPRT line: "ChkVFO: 0", and
    // "CHKVFO 0" or a bare "0" from other versions
    link_.drain();
    link_.send("\\chk_vfo\n");
    std::string line;
    if (!link_.line(line, timeout_))
        throw IoError("rigctld does not answer");
    const std::string t = trim(line);
    if (t.empty() || t.size() > 40 || (t.back() != '0' && t.back() != '1'))
        throw IoError("what answers is not rigctld");
    return t.back() == '1';
}

std::optional<State> Client::state()
{
    // Sent plain, as Hamlib's own client does, with a second command behind it
    // whose reply marks the end: the reply to \dump_state has grown lines with
    // every version, and only some of them close it with "done" or RPRT.
    link_.drain();
    link_.send("\\dump_state\n+\\get_info\n");
    std::vector<std::string> lines;
    std::string line;
    bool ended = false;
    for (size_t n = 0; n < 2 * MAX_LINES; ++n) {
        if (!link_.line(line, timeout_))
            throw IoError("rigctld does not answer");
        if (line.size() > MAX_LINE)
            break;
        if (ended) {
            if (line.rfind("RPRT ", 0) == 0)
                return parse_state(lines);
        } else if (line.rfind("get_info:", 0) == 0) {
            ended = true;
        } else if (line.rfind("dump_state:", 0) != 0) {
            lines.push_back(line);
        }
    }
    throw IoError("what answers is not rigctld");
}

std::string Client::info()
{
    return ask("get_info").text();
}

std::optional<int64_t> Client::freq()
{
    const std::optional<double> f = ask("get_freq").num();
    return f && *f >= 1 && *f < 1e12 ? std::optional<int64_t>(int64_t(std::llround(*f))) : std::nullopt;
}

bool Client::set_freq(int64_t hz)
{
    return ask("set_freq " + std::to_string(hz)).ok();
}

std::optional<std::string> Client::mode()
{
    const Reply r = ask("get_mode");
    return r.ok() && !r.values.empty() && !r.values[0].empty() ? std::optional<std::string>(r.values[0])
                                                                 : std::nullopt;
}

bool Client::set_mode(const std::string &name)
{
    if (keep_filter_) {
        if (ask("set_mode " + name + " -1").ok())
            return true;
        keep_filter_ = false;              // or the rig has not that mode: the next line tells
    }
    return ask("set_mode " + name + " 0").ok();
}

std::optional<bool> Client::ptt()
{
    const std::optional<double> v = ask("get_ptt").num();
    return v ? std::optional<bool>(*v != 0) : std::nullopt;
}

bool Client::set_ptt(bool on)
{
    return ask(on ? "set_ptt 1" : "set_ptt 0").ok();
}

std::optional<bool> Client::split()
{
    const std::optional<double> v = ask("get_split_vfo").num();
    return v ? std::optional<bool>(*v != 0) : std::nullopt;
}

bool Client::set_split(bool on)
{
    return ask(on ? "set_split_vfo 1 VFOB" : "set_split_vfo 0 VFOA").ok();
}

bool Client::set_split_freq(int64_t hz)
{
    return ask("set_split_freq " + std::to_string(hz)).ok();
}

std::optional<double> Client::level(const char *name)
{
    return ask(std::string("get_level ") + name).num();
}

// ---- audio -> I/Q ------------------------------------------------------------------------

Remod::Remod() : h_(TAPS), ring_(TAPS)
{
    // low-pass at a quarter of the rate (Hamming window), with a gain of 2:
    // one side of a real signal's spectrum holds half of it
    const double mid = (TAPS - 1) / 2.0;
    for (size_t k = 0; k < TAPS; ++k) {
        const double x = double(k) - mid;
        const double sinc = x == 0 ? 0.5 : std::sin(TWO_PI * 0.25 * x) / (TWO_PI * 0.5 * x);
        const double win = 0.54 - 0.46 * std::cos(TWO_PI * double(k) / (TAPS - 1));
        h_[k] = float(2.0 * sinc * win);
    }
}

void Remod::process(const float *audio, size_t n, Mode mode, int pitch, std::vector<cfloat> &out)
{
    static const cfloat QUARTER[4] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}};   // e^(j pi k / 2)
    out.reserve(out.size() + n);
    for (size_t i = 0; i < n; ++i, ++n_) {
        float a = audio[i];
        if (!std::isfinite(a))
            a = 0.0f;
        if (mode == Mode::AM) {
            out.emplace_back(0.5f + 0.5f * std::clamp(a, -1.0f, 1.0f), 0.0f);
            continue;
        }
        if (mode == Mode::FM) {            // 5 kHz of deviation at full scale
            fm_phase_ = std::remainder(fm_phase_ + TWO_PI * 5000.0 / RATE * std::clamp(a, -1.0f, 1.0f),
                                       TWO_PI);
            out.emplace_back(float(0.5 * std::cos(fm_phase_)), float(0.5 * std::sin(fm_phase_)));
            continue;
        }
        // down by a quarter of the rate, where the low-pass keeps what was
        // above zero and drops what was below; then up again
        ring_[at_] = a * std::conj(QUARTER[n_ & 3]);
        at_ = (at_ + 1) % TAPS;
        float re = 0.0f, im = 0.0f;
        size_t k = 0;
        for (size_t j = at_; j < TAPS; ++j, ++k) {
            re += h_[k] * ring_[j].real();
            im += h_[k] * ring_[j].imag();
        }
        for (size_t j = 0; j < at_; ++j, ++k) {
            re += h_[k] * ring_[j].real();
            im += h_[k] * ring_[j].imag();
        }
        cfloat u = cfloat(re, im) * QUARTER[n_ & 3];
        if (mode == Mode::LSB) {
            u = std::conj(u);
        } else if (mode == Mode::CW) {
            cw_phase_ = std::remainder(cw_phase_ - TWO_PI * pitch / RATE, TWO_PI);
            u *= cfloat(float(std::cos(cw_phase_)), float(std::sin(cw_phase_)));
        }
        out.push_back(u);
    }
}

}  // namespace rigface::hamlib
