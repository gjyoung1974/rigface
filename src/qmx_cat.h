// QMX CAT replies and requests that need more than a number: the composite
// IF; status, CW text for the radio's keyer (KY) and the configuration menu
// (MM / ML). No I/O here; the radio's thread (qmx.cpp) does the talking.
//
// Command reference: "QMX CAT programming manual", firmware 1_04_004.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace rigface::qmx {

/// IF; (TS-480 format): what the radio is doing, in one reply.
struct Status {
    int64_t freq = 0;                      // VFO A or B, whichever receives / transmits now
    int rit = 0;                           // Hz
    bool rit_on = false;
    bool tx = false;                       // keyed, by whoever (CAT, PTT, key, paddle, KY)
    int mode = 0;                          // MD code
    bool rx_b = false;                     // receiving on VFO B (VFO mode B)
    bool split = false;
};

/// The IF reply without its "IF"; nothing if it is not one.
std::optional<Status> parse_if(const std::string &body);

/// Both frequencies in the same amateur band. Split with FB only works within
/// a band: an FB on another band moves VFO A to that band too (the radio's own
/// band memory), whatever FT says. Firmware 1_04_009.
bool same_band(int64_t a, int64_t b);

constexpr size_t KY_BUFFER = 80;           // the radio's CW text buffer, characters

/// Text the radio's keyer can send: upper case, CAT-safe, runs of spaces
/// folded. Prosigns are the radio's own characters: [ BT, _ AR, < AS, # HH,
/// > SK, = KN, \ BK, % SN.
std::string cw_text(const std::string &text);

/// Take the next KY message of at most `room` characters off the front of
/// `queue`. Long text is cut between words, the space going with the next
/// message, so no message ends in a space the radio might trim.
std::string cw_chunk(std::string &queue, size_t room);

/// How long the radio's keyer takes to send `text` (as cw_text makes it) at
/// `wpm`, in seconds, counting the gap after each character.
double cw_seconds(const std::string &text, int wpm);

/// The keying of `text` at `wpm`: seconds from its start at which the key goes
/// down, up, down ... (an even number of them). A leading space is the rest
/// of a word gap, as in cw_seconds(), which is how long all of it takes.
std::vector<double> cw_edges(const std::string &text, int wpm);

/// One item of the configuration menu, as menu discovery (MM...?;) tells it.
struct MenuItem {
    // 0-7 as in the CAT manual; 8 is not in it, but firmware 1_04_009 uses it
    // for numbers with a decimal point ("Max. PA voltage" = 11.5). Types
    // beyond these are kept in the menu, but shown only.
    enum Type { SUBMENU = 0, ACTION, STRING, NUMBER, BYTE, LIST, INFO, MASK, DECIMAL };

    std::string path;                      // by index ("1|0|2"): exact even for numeric names
    std::string name;
    int depth = 0;                         // 0: top level
    int type = SUBMENU;
    int param = 0;                         // LIST / MASK: list type; STRING / NUMBER: field length
    int columns = 0;                       // a grid page (Band config.), not read further
    std::vector<std::string> choices;      // LIST / MASK: from ML
    std::string value;                     // as the radio gave it

    bool has_value() const
    {
        return type == STRING || type == NUMBER || type == BYTE || type == LIST || type == MASK
               || type == DECIMAL;
    }
};

/// "MM" reply body of a discovery query ("5|3|Keyer mode") -> the item, path and depth unset.
std::optional<MenuItem> parse_menu_item(const std::string &body);

/// '|'-separated values, as ML returns them.
std::vector<std::string> split_bar(const std::string &text);

/// CAT access for menu work: query sends "cmd;" and returns the reply without
/// its two-letter code, or nothing on "?;" or no answer.
using Query = std::function<std::optional<std::string>(const std::string &cmd)>;

/// Reads the whole menu a few items at a time, so the radio's thread can keep
/// up with everything else between steps.
class MenuReader {
public:
    MenuReader();
    /// Read the next item; false once the menu is read.
    bool step(const Query &query);

    std::vector<MenuItem> items;           // in menu order, each submenu followed by its items

private:
    struct Level {
        std::string prefix;                // "" or "1|0|"
        int depth;
        int next;
    };
    std::vector<Level> stack_;
    std::map<int, std::vector<std::string>> lists_;
};

/// Finds the CW messages stored in the radio (its "Messages" menu: "Message
/// 1" and so on) without reading the rest of the menu's values: it looks
/// through the menu for text items in a menu named for messages, or named
/// "Message ..." themselves, and stops once it is past them.
class MessageReader {
public:
    MessageReader();
    /// Look at the next item; false once the messages are read, or there are none.
    bool step(const Query &query);

    /// As the radio has them, in its order; one never filled in is empty.
    std::vector<std::string> messages;

private:
    struct Level {
        std::string prefix;
        int depth;
        int next;
        bool messages;                     // a menu named for messages
    };
    std::vector<Level> stack_;
    int seen_ = 0;
};

constexpr int MENU_MAX_DEPTH = 4;
constexpr int MENU_MAX_ITEMS = 600;        // a guard against a radio that never says '?'

/// The MM commands that set `value` for this item, best guess first: a list
/// value as its text, then as its index. The radio refuses an empty text,
/// so an empty string is written as one space (it reads back empty).
std::vector<std::string> menu_set_commands(const MenuItem &item, const std::string &value);

}  // namespace rigface::qmx
