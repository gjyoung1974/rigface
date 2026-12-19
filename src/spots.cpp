#include "spots.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <regex>

#include "json.h"

namespace rigface::spots {

namespace {

std::string upper(std::string s)
{
    for (char &c : s)
        c = char(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string lower(std::string s)
{
    for (char &c : s)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string &s)
{
    const size_t a = s.find_first_not_of(" \t\r\n");
    const size_t b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

/// "2024-05-01T12:34:56" (UTC, with or without Z or fractions) -> Unix seconds.
int64_t parse_iso(const std::string &t)
{
    std::tm tm{};
    if (std::sscanf(t.c_str(), "%4d-%2d-%2dT%2d:%2d:%2d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
                    &tm.tm_hour, &tm.tm_min, &tm.tm_sec) != 6)
        return 0;
    if (tm.tm_year < 1970 || tm.tm_mon < 1 || tm.tm_mon > 12 || tm.tm_mday < 1 || tm.tm_mday > 31
        || tm.tm_hour < 0 || tm.tm_hour > 23 || tm.tm_min < 0 || tm.tm_min > 59 || tm.tm_sec < 0
        || tm.tm_sec > 60)
        return 0;
    tm.tm_year -= 1900;
    tm.tm_mon -= 1;
#ifdef _WIN32
    return int64_t(_mkgmtime(&tm));
#else
    return int64_t(timegm(&tm));
#endif
}

/// A number given as a string or as a number.
std::optional<double> number(const Json &j)
{
    if (j.is_number())
        return j.num();
    const std::string s = trim(j.str());
    if (s.empty())
        return std::nullopt;
    char *end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (end == s.c_str() || *end)
        return std::nullopt;
    return v;
}

bool plausible_call(const std::string &c)
{
    if (c.size() < 3 || c.size() > 16)
        return false;
    bool digit = false, alpha = false;
    for (char ch : c) {
        const unsigned char u = static_cast<unsigned char>(ch);
        if (std::isdigit(u))
            digit = true;
        else if (std::isalpha(u))
            alpha = true;
        else if (ch != '/' && ch != '-')
            return false;
    }
    return digit && alpha;
}

}  // namespace

std::optional<Mode> mode_of(const std::string &text, double freq)
{
    // whole words only: "CW" but not the CW in "CWOPS"
    const std::string t = upper(text);
    std::vector<std::string> words;
    std::string w;
    for (char c : t + " ") {
        if (std::isalnum(static_cast<unsigned char>(c))) {
            w += c;
        } else if (!w.empty()) {
            words.push_back(w);
            w.clear();
        }
    }
    auto has = [&](std::initializer_list<const char *> any) {
        for (const std::string &x : words)
            for (const char *a : any)
                if (x == a)
                    return true;
        return false;
    };
    if (has({"FT8", "FT4", "JS8", "RTTY", "PSK", "PSK31", "DATA", "DIGI", "OLIVIA", "JT65", "JT9",
             "MSK144", "Q65", "FST4", "VARAC", "SSTV"}))
        return Mode::DIGI;
    if (has({"CW"}))
        return Mode::CW;
    if (has({"USB"}))
        return Mode::USB;
    if (has({"LSB"}))
        return Mode::LSB;
    if (has({"SSB", "PHONE", "PH"})) {
        const bool sixty = freq >= 5.25e6 && freq <= 5.45e6;
        return freq < 10e6 && !sixty ? Mode::LSB : Mode::USB;
    }
    if (has({"AM"}))
        return Mode::AM;
    if (has({"FM"}))
        return Mode::FM;
    return std::nullopt;
}

std::vector<Spot> parse_pota(const std::string &json)
{
    std::vector<Spot> out;
    const std::optional<Json> doc = Json::parse(json);
    if (!doc || !doc->is_array())
        return out;
    for (size_t i = 0; i < doc->size(); ++i) {
        const Json &e = doc->at(i);
        if (!e.is_object())
            continue;
        const std::optional<double> khz = number(e.get("frequency"));
        Spot s;
        s.call = upper(trim(e.get("activator").str()));
        if (!khz)
            continue;
        s.freq = std::round(*khz * 1000.0);
        // not NaN, not a fraction of a hertz that rounds to none, and not
        // beyond what can be tuned to: the bounds of a cluster spot
        if (!(s.freq >= 100e3 && s.freq <= MAX_FREQ) || !plausible_call(s.call))
            continue;
        s.mode_text = upper(trim(e.get("mode").str()));
        s.mode = mode_of(s.mode_text, s.freq);
        s.ref = trim(e.get("reference").str());
        s.text = trim(e.get("name").str());
        s.spotter = trim(e.get("spotter").str());
        s.time = parse_iso(e.get("spotTime").str());
        s.pota = true;
        out.push_back(std::move(s));
    }
    return out;
}

std::optional<Spot> parse_cluster(const std::string &line, int64_t now)
{
    static const std::regex re(
        R"(^DX de ([A-Za-z0-9/#\-]+)[:\s]+\s*([0-9]+(?:\.[0-9]+)?)\s+([A-Za-z0-9/\-]+)\s*(.*?)\s*(?:([0-2][0-9])([0-5][0-9])Z.*)?$)",
        std::regex::icase);
    std::smatch m;
    const std::string l = trim(line);
    // a spot is 75 characters or so; a regex match over a very long line can
    // run the stack out (libstdc++ recurses for each character)
    if (l.size() > 512 || !std::regex_match(l, m, re))
        return std::nullopt;
    Spot s;
    s.spotter = upper(m[1].str());
    s.freq = std::round(std::strtod(m[2].str().c_str(), nullptr) * 1000.0);
    s.call = upper(m[3].str());
    s.text = trim(m[4].str());
    if (!(s.freq >= 100e3 && s.freq <= MAX_FREQ) || !plausible_call(s.call))
        return std::nullopt;
    s.mode = mode_of(s.text, s.freq);
    if (s.mode) {                          // the word the spotter used
        const std::string t = upper(s.text);
        for (const char *w : {"FT8", "FT4", "JS8", "RTTY", "PSK31", "CW", "SSB", "USB", "LSB", "AM", "FM"})
            if (t.find(w) != std::string::npos) {
                s.mode_text = w;
                break;
            }
    }
    if (m[5].matched) {                    // HHMMZ: today, or yesterday if that is in the future
        const int64_t day = now - now % 86400;
        int64_t t = day + std::atoi(m[5].str().c_str()) * 3600 + std::atoi(m[6].str().c_str()) * 60;
        if (t > now + 3600)
            t -= 86400;
        s.time = t;
    } else {
        s.time = now;
    }
    return s;
}

std::optional<std::string> http_body(const std::string &response, std::string *error)
{
    auto fail = [&](const std::string &why) -> std::optional<std::string> {
        if (error)
            *error = why;
        return std::nullopt;
    };
    const size_t head_end = response.find("\r\n\r\n");
    if (head_end == std::string::npos)
        return fail("incomplete HTTP response");
    const std::string head = response.substr(0, head_end);
    int status = 0;
    if (std::sscanf(head.c_str(), "HTTP/%*d.%*d %d", &status) != 1)
        return fail("not an HTTP response");
    if (status != 200)
        return fail("HTTP " + std::to_string(status));
    std::string body = response.substr(head_end + 4);
    if (lower(head).find("transfer-encoding: chunked") == std::string::npos)
        return body;
    std::string out;
    size_t pos = 0;
    for (;;) {
        const size_t eol = body.find("\r\n", pos);
        if (eol == std::string::npos)
            return fail("truncated chunked body");
        const unsigned long n = std::strtoul(body.substr(pos, eol - pos).c_str(), nullptr, 16);
        pos = eol + 2;
        if (n == 0)
            return out;
        if (n > body.size() - pos)         // not pos + n, which a huge n wraps around
            return fail("truncated chunked body");
        out.append(body, pos, n);
        pos += n + 2;                      // the chunk and its CRLF
    }
}

void merge(std::vector<Spot> &list, const std::vector<Spot> &fresh, int64_t now, int64_t max_age,
           size_t max_spots)
{
    for (const Spot &f : fresh) {
        auto same = std::find_if(list.begin(), list.end(), [&](const Spot &s) {
            return s.call == f.call && std::fabs(s.freq - f.freq) < 3000;
        });
        if (same == list.end())
            list.push_back(f);
        else if (f.time >= same->time)
            *same = f;
    }
    list.erase(std::remove_if(list.begin(), list.end(),
                              [&](const Spot &s) { return !s.pota && s.time && now - s.time > max_age; }),
               list.end());
    std::stable_sort(list.begin(), list.end(), [](const Spot &a, const Spot &b) { return a.time > b.time; });
    if (list.size() > max_spots)
        list.resize(max_spots);
}

std::string describe(const Spot &s, int64_t now)
{
    std::string out;
    auto add = [&](const std::string &part) {
        if (part.empty())
            return;
        if (!out.empty())
            out += "  ";
        out += part;
    };
    add(s.ref);
    add(s.text.size() > 40 ? s.text.substr(0, 39) + "…" : s.text);
    if (s.mode_text != "" && upper(s.text).find(s.mode_text) == std::string::npos)
        add(s.mode_text);
    if (s.time) {
        const int64_t min = std::max<int64_t>(0, (now - s.time) / 60);
        add(min < 1 ? "now" : std::to_string(min) + " min");
    }
    return out;
}

bool parse_host_port(const std::string &text, std::string &host, int &port)
{
    const std::string t = trim(text);
    const size_t colon = t.rfind(':');
    host = colon == std::string::npos ? t : t.substr(0, colon);
    port = 7300;
    if (colon != std::string::npos) {
        char *end = nullptr;
        const long p = std::strtol(t.c_str() + colon + 1, &end, 10);
        if (!*(t.c_str() + colon + 1) || *end || p <= 0 || p > 65535)
            return false;
        port = int(p);
    }
    return !host.empty() && host.find_first_of(" \t/") == std::string::npos;
}

/// Telnet negotiation (IAC sequences) out of the stream; refuse every option.
std::string strip_telnet(const std::string &in, std::string &reply)
{
    std::string out;
    for (size_t i = 0; i < in.size(); ++i) {
        const unsigned char ch = static_cast<unsigned char>(in[i]);
        if (ch != 255) {
            out += char(ch);
            continue;
        }
        if (i + 1 >= in.size())
            break;
        const unsigned char cmd = static_cast<unsigned char>(in[i + 1]);
        if (cmd >= 251 && cmd <= 254 && i + 2 < in.size()) {    // WILL WONT DO DONT
            const unsigned char opt = static_cast<unsigned char>(in[i + 2]);
            if (cmd == 251)                // WILL -> DONT
                reply += std::string{char(255), char(254), char(opt)};
            else if (cmd == 253)           // DO -> WONT
                reply += std::string{char(255), char(252), char(opt)};
            i += 2;
        } else {
            i += 1;
        }
    }
    return out;
}

}  // namespace rigface::spots
