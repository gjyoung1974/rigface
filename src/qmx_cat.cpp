#include "qmx_cat.h"

#include <algorithm>
#include <cctype>

namespace rigface::qmx {

namespace {

bool digits(const std::string &s, size_t at, size_t n)
{
    if (at + n > s.size())
        return false;
    for (size_t i = at; i < at + n; ++i)
        if (!std::isdigit(static_cast<unsigned char>(s[i])))
            return false;
    return true;
}

}  // namespace

std::optional<Status> parse_if(const std::string &b)
{
    // 11 frequency, 5 spaces, 5 RIT (+0200), RIT on, XIT, bank, 2 channel,
    // TX, mode, RX VFO, scan, split, tone, tone number, space
    if (b.size() < 31 || !digits(b, 0, 11) || (b[16] != '+' && b[16] != '-') || !digits(b, 17, 4)
        || !digits(b, 21, 1) || !digits(b, 26, 2) || !digits(b, 30, 1))
        return std::nullopt;
    Status s;
    s.freq = std::stoll(b.substr(0, 11));
    s.rit = std::stoi(b.substr(17, 4)) * (b[16] == '-' ? -1 : 1);
    s.rit_on = b[21] == '1';
    s.tx = b[26] == '1';
    s.mode = b[27] - '0';
    s.rx_b = b[28] == '1';
    s.split = b[30] == '1';
    return s;
}

bool same_band(int64_t a, int64_t b)
{
    // amateur band edges, Hz (as the front panel's band keys)
    static const int64_t edges[][2] = {
        {1'800'000, 2'000'000},   {3'500'000, 4'000'000},   {5'250'000, 5'450'000},
        {7'000'000, 7'300'000},   {10'100'000, 10'150'000}, {14'000'000, 14'350'000},
        {18'068'000, 18'168'000}, {21'000'000, 21'450'000}, {24'890'000, 24'990'000},
        {28'000'000, 29'700'000}, {50'000'000, 54'000'000},
    };
    for (const auto &e : edges)
        if (e[0] <= a && a <= e[1])
            return e[0] <= b && b <= e[1];
    return false;
}

std::string cw_text(const std::string &text)
{
    static const std::string ok = "/?.,=+-'\"()[_<#>\\%!@:&$";
    std::string out;
    for (char c : text) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (std::isspace(u)) {
            if (!out.empty() && out.back() != ' ')
                out += ' ';
        } else if (std::isalnum(u)) {
            out += char(std::toupper(u));
        } else if (ok.find(c) != std::string::npos) {
            out += c;
        }
    }
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    return out;
}

std::string cw_chunk(std::string &queue, size_t room)
{
    if (room == 0 || queue.empty())
        return "";
    size_t n = std::min(room, queue.size());
    if (n < queue.size()) {
        // cut before the last space that fits; a single long word is cut where it must be
        const size_t sp = queue.rfind(' ', n);
        if (sp != std::string::npos && sp > 0)
            n = sp;
    }
    std::string out = queue.substr(0, n);
    queue.erase(0, n);
    return out;
}

namespace {

/// Morse for what cw_text lets through; prosigns are the radio's characters.
const char *morse(char c)
{
    static const char *letters[26] = {".-", "-...", "-.-.", "-..", ".", "..-.", "--.", "....", "..",
                                      ".---", "-.-", ".-..", "--", "-.", "---", ".--.", "--.-", ".-.",
                                      "...", "-", "..-", "...-", ".--", "-..-", "-.--", "--.."};
    static const char *figures[10] = {"-----", ".----", "..---", "...--", "....-",
                                      ".....", "-....", "--...", "---..", "----."};
    if (c >= 'A' && c <= 'Z')
        return letters[c - 'A'];
    if (c >= '0' && c <= '9')
        return figures[c - '0'];
    switch (c) {
    case '/': return "-..-.";
    case '?': return "..--..";
    case '.': return ".-.-.-";
    case ',': return "--..--";
    case '=': return "-.--.";              // KN
    case '+': return ".-.-.";
    case '-': return "-....-";
    case '\'': return ".----.";
    case '"': return ".-..-.";
    case '(': return "-.--.";
    case ')': return "-.--.-";
    case '[': return "-...-";              // BT
    case '_': return ".-.-.";              // AR
    case '<': return ".-...";              // AS
    case '#': return "........";           // HH
    case '>': return "...-.-";             // SK
    case '\\': return "-...-.-";            // BK
    case '%': return "...-.";              // SN
    case '!': return "-.-.--";
    case '@': return ".--.-.";
    case ':': return "---...";
    case '&': return ".-...";
    case '$': return "...-..-";
    }
    return "-----";                        // unknown: as long as a long character
}

}  // namespace

double cw_seconds(const std::string &text, int wpm)
{
    int units = 0;
    for (char c : text) {
        if (c == ' ') {
            units += 4;                    // a word gap is 7, the character gap before it 3
            continue;
        }
        for (const char *m = morse(c); *m; ++m)
            units += *m == '.' ? 2 : 4;    // the element and the gap after it
        units += 2;                        // character gap: 3 in all
    }
    return units * 1.2 / std::max(wpm, 5);
}

std::vector<double> cw_edges(const std::string &text, int wpm)
{
    const double unit = 1.2 / std::max(wpm, 5);
    std::vector<double> out;
    int units = 0;
    for (char c : text) {
        if (c == ' ') {
            units += 4;
            continue;
        }
        for (const char *m = morse(c); *m; ++m) {
            const int mark = *m == '.' ? 1 : 3;
            out.push_back(units * unit);
            out.push_back((units + mark) * unit);
            units += mark + 1;
        }
        units += 2;
    }
    return out;
}

std::vector<std::string> split_bar(const std::string &text)
{
    std::vector<std::string> out;
    size_t at = 0;
    for (;;) {
        const size_t bar = text.find('|', at);
        out.push_back(text.substr(at, bar == std::string::npos ? std::string::npos : bar - at));
        if (bar == std::string::npos)
            return out;
        at = bar + 1;
    }
}

std::optional<MenuItem> parse_menu_item(const std::string &body)
{
    const size_t a = body.find('|');
    const size_t b = a == std::string::npos ? a : body.find('|', a + 1);
    if (b == std::string::npos || !digits(body, 0, a) || a == 0 || !digits(body, a + 1, b - a - 1)
        || b == a + 1 || a > 2 || b - a > 4)
        return std::nullopt;
    MenuItem it;
    it.type = std::stoi(body.substr(0, a));
    it.param = std::stoi(body.substr(a + 1, b - a - 1));
    it.name = body.substr(b + 1);
    // a grid page says how many columns it has: "Band config.[16]"
    const size_t open = it.name.rfind('[');
    if (!it.name.empty() && it.name.back() == ']' && open != std::string::npos
        && digits(it.name, open + 1, it.name.size() - open - 2) && it.name.size() - open > 2
        && it.name.size() - open <= 6) {   // four digits at most: stoi throws on what does not fit
        it.columns = std::stoi(it.name.substr(open + 1, it.name.size() - open - 2));
        it.name.erase(open);
    }
    return it;
}

MenuReader::MenuReader()
{
    stack_.push_back({"", 0, 0});
}

bool MenuReader::step(const Query &query)
{
    while (!stack_.empty()) {
        Level &lv = stack_.back();
        if (lv.next >= 64 || items.size() >= size_t(MENU_MAX_ITEMS)) {
            stack_.pop_back();
            continue;
        }
        const std::string path = lv.prefix + std::to_string(lv.next);
        const std::optional<std::string> r = query("MM" + path + "?");
        std::optional<MenuItem> it = r ? parse_menu_item(*r) : std::nullopt;
        if (!it) {                         // past the last item of this menu
            stack_.pop_back();
            continue;
        }
        ++lv.next;
        const int depth = lv.depth;        // lv may move once the stack grows
        it->path = path;
        it->depth = depth;
        if (it->type == MenuItem::LIST || it->type == MenuItem::MASK) {
            auto known = lists_.find(it->param);
            if (known == lists_.end()) {
                const std::optional<std::string> l = query("ML" + std::to_string(it->param));
                known = lists_.emplace(it->param, l ? split_bar(*l) : std::vector<std::string>{}).first;
            }
            it->choices = known->second;
        }
        if (it->has_value())
            it->value = query("MM" + path).value_or("");
        const bool descend = it->type == MenuItem::SUBMENU && !it->columns
                             && depth + 1 < MENU_MAX_DEPTH;
        items.push_back(std::move(*it));
        if (descend)
            stack_.push_back({path + "|", depth + 1, 0});
        return true;
    }
    return false;
}

MessageReader::MessageReader()
{
    stack_.push_back({"", 0, 0, false});
}

bool MessageReader::step(const Query &query)
{
    const auto named = [](const std::string &name, const char *word) {
        std::string low;
        for (char c : name)
            low += char(std::tolower(static_cast<unsigned char>(c)));
        return low.find(word) != std::string::npos;
    };
    while (!stack_.empty()) {
        Level &lv = stack_.back();
        const std::string path = lv.prefix + std::to_string(lv.next);
        const std::optional<std::string> r =
            lv.next < 64 && seen_ < MENU_MAX_ITEMS ? query("MM" + path + "?") : std::nullopt;
        const std::optional<MenuItem> it = r ? parse_menu_item(*r) : std::nullopt;
        if (!it) {                         // past the last item of this menu
            const bool done = lv.messages || (!messages.empty() && stack_.size() == 1);
            stack_.pop_back();
            if (done && !messages.empty())
                stack_.clear();            // they are all in the one menu
            continue;
        }
        ++lv.next;
        ++seen_;
        if (it->type == MenuItem::STRING && (lv.messages || named(it->name, "message"))) {
            messages.push_back(query("MM" + path).value_or(""));
        } else if (it->type == MenuItem::SUBMENU && !it->columns && lv.depth + 1 < MENU_MAX_DEPTH) {
            const int depth = lv.depth;    // lv may move once the stack grows
            const bool in = lv.messages || named(it->name, "message");
            stack_.push_back({path + "|", depth + 1, 0, in});
        }
        return true;
    }
    return false;
}

std::vector<std::string> menu_set_commands(const MenuItem &item, const std::string &value)
{
    const std::string v = value.empty() && item.type == MenuItem::STRING ? " " : value;
    std::vector<std::string> out = {"MM" + item.path + "=" + v};
    if (item.type == MenuItem::LIST || item.type == MenuItem::MASK) {
        auto at = std::find(item.choices.begin(), item.choices.end(), value);
        if (at != item.choices.end())
            out.push_back("MM" + item.path + "=" + std::to_string(at - item.choices.begin()));
    }
    return out;
}

}  // namespace rigface::qmx
