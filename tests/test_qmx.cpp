// QMX CAT parsing: the IF; status, CW text for KY and menu discovery against
// a pretend menu (replies as in the CAT manual's examples); no radio needed.
//
//   make test
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "qmx_cat.h"

using namespace rigface::qmx;

namespace {

int failures = 0;

void check(const std::string &name, bool ok)
{
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", name.c_str());
    failures += !ok;
}

/// A small menu tree answering MM discovery, Get and ML like the radio.
struct FakeMenu {
    std::map<std::string, std::string> replies = {
        {"MM0?", "0|0|Audio"},
        {"MM0|0?", "0|0|AGC settings"},
        {"MM0|0|0?", "4|0|Attack"},
        {"MM0|0|0", "12"},
        {"MM0|0|1?", "3|1|Threshold S"},
        {"MM0|0|1", "4"},
        {"MM1?", "0|0|CW"},
        {"MM1|0?", "0|0|CW Keyer"},
        {"MM1|0|0?", "5|3|Keyer mode"},
        {"MM1|0|0", "IAMBIC A"},
        {"MM1|1?", "0|0|Choose filters"},
        {"MM1|1|0?", "7|6|50"},
        {"MM1|1|0", "ENABLED"},
        {"MM1|1|1?", "7|6|100"},
        {"MM1|1|1", "DISABLED"},
        {"MM1|2?", "1|0|Reset"},
        {"MM2?", "0|0|Protection"},
        {"MM2|0?", "8|4|Max. PA voltage"},
        {"MM2|0", "11.5"},
        {"MM2|1?", "9|0|Something new"},
        {"MM2|2?", "5|6|SWR protection"},
        {"MM2|2", "ENABLED"},
        {"MM3?", "0|0|Band config.[16]"},
        {"MM4?", "2|10|Callsign"},
        {"MM4", "N0CALL"},
        {"ML3", "Straight|IAMBIC A|IAMBIC B|Ultimatic"},
        {"ML6", "DISABLED|ENABLED"},
    };
    std::vector<std::string> asked;

    std::optional<std::string> operator()(const std::string &cmd)
    {
        asked.push_back(cmd);
        auto it = replies.find(cmd);
        if (it == replies.end())
            return std::nullopt;
        return it->second;
    }
};

}  // namespace

int main()
{
    // ---- IF;
    // 7.074 MHz, RIT +200 on, transmitting, USB, split
    const std::string body = "00007074000     +02001000012001000 ";
    const std::optional<Status> s = parse_if(body);
    check("IF parsed", s.has_value());
    check("IF fields", s && s->freq == 7'074'000 && s->rit == 200 && s->rit_on && s->tx
                           && s->mode == 2 && s->split);
    const std::optional<Status> rx = parse_if("00014060000     -00500000003000000 ");
    check("IF receive, RIT -50 off, CW", rx && !rx->tx && rx->rit == -50 && !rx->rit_on
                                             && rx->mode == 3 && !rx->split);
    check("IF receiving on VFO A", s && !s->rx_b && rx && !rx->rx_b);
    const std::optional<Status> vb = parse_if("00007140000     +00000000001100000 ");
    check("IF receiving on VFO B (VFO mode B)", vb && vb->rx_b && !vb->split && vb->freq == 7'140'000);
    check("IF too short refused", !parse_if("00007074000     +0200"));
    check("IF garbage refused", !parse_if("0000707400x     +02001000012001000 "));

    // ---- split within a band only
    check("same band", same_band(14'060'000, 14'065'000) && same_band(7'000'000, 7'300'000));
    check("other band", !same_band(7'100'000, 14'200'000) && !same_band(14'060'000, 21'200'000));
    check("out of band never the same", !same_band(16'000'000, 16'001'000));

    // a column count too long for an int once threw out of the radio's thread
    const std::optional<MenuItem> huge = parse_menu_item("0|0|Band config.[99999999999999999999]");
    check("menu item with an impossible column count", huge && huge->columns == 0);

    // ---- CW text
    check("cw text upper case, spaces folded", cw_text("  cq  pota de\tk1abc  ") == "CQ POTA DE K1ABC");
    check("cw text drops ; and CR", cw_text("5nn;tu\r") == "5NNTU");
    check("cw text keeps prosigns and ?", cw_text("agn? <ar> = sk>") == "AGN? <AR> = SK>");

    std::string q = "CQ POTA DE K1ABC K1ABC K";
    const std::string a = cw_chunk(q, 12);
    check("chunk cut between words", a == "CQ POTA DE" && q == " K1ABC K1ABC K");
    const std::string b = cw_chunk(q, 80);
    check("rest in one chunk, space leading", b == " K1ABC K1ABC K" && q.empty());
    std::string word = "ABCDEFGHIJ";
    check("one long word cut where it must be", cw_chunk(word, 4) == "ABCD" && word == "EFGHIJ");
    std::string none = "X";
    check("no room, nothing taken", cw_chunk(none, 0).empty() && none == "X");

    // ---- menu
    const std::optional<MenuItem> it = parse_menu_item("5|3|Keyer mode");
    check("menu item parsed", it && it->type == MenuItem::LIST && it->param == 3 && it->name == "Keyer mode");
    const std::optional<MenuItem> grid = parse_menu_item("0|0|Band config.[16]");
    check("grid page", grid && grid->columns == 16 && grid->name == "Band config.");
    check("menu item garbage refused", !parse_menu_item("IAMBIC A") && !parse_menu_item("X|0|X"));
    const std::optional<MenuItem> dec = parse_menu_item("8|4|Max. PA voltage");
    check("decimal item (type 8, firmware 1_04_009)", dec && dec->type == MenuItem::DECIMAL && dec->has_value());
    const std::optional<MenuItem> odd = parse_menu_item("9|0|X");
    check("unknown type kept, without a value", odd && odd->type == 9 && !odd->has_value());
    check("split bar", split_bar("A|B C|") == std::vector<std::string>({"A", "B C", ""}));

    FakeMenu menu;
    MenuReader reader;
    int steps = 0;
    while (reader.step(std::ref(menu)) && steps < 100)
        ++steps;
    const std::vector<MenuItem> &items = reader.items;
    std::vector<std::string> names;
    for (const MenuItem &m : items)
        names.push_back(m.path + "=" + m.name + ":" + m.value);
    const std::vector<std::string> want = {
        "0=Audio:", "0|0=AGC settings:", "0|0|0=Attack:12", "0|0|1=Threshold S:4",
        "1=CW:", "1|0=CW Keyer:", "1|0|0=Keyer mode:IAMBIC A", "1|1=Choose filters:",
        "1|1|0=50:ENABLED", "1|1|1=100:DISABLED", "1|2=Reset:", "2=Protection:",
        "2|0=Max. PA voltage:11.5", "2|1=Something new:", "2|2=SWR protection:ENABLED",
        "3=Band config.:", "4=Callsign:N0CALL",
    };
    check("menu read in order with values", names == want);
    if (names != want)
        for (const std::string &n : names)
            std::printf("     %s\n", n.c_str());
    check("menu depths", items.size() == want.size() && items[0].depth == 0 && items[2].depth == 2);
    check("list choices from ML", items.size() > 6
                                      && items[6].choices == std::vector<std::string>(
                                             {"Straight", "IAMBIC A", "IAMBIC B", "Ultimatic"}));
    int ml6 = 0, grid_asked = 0;
    for (const std::string &c : menu.asked) {
        ml6 += c == "ML6";
        grid_asked += c.rfind("MM3|", 0) == 0;
    }
    check("each list read once", ml6 == 1);
    check("grid page not walked", grid_asked == 0);

    const std::vector<std::string> set = menu_set_commands(items[6], "IAMBIC B");
    check("list set: text, then index",
          set == std::vector<std::string>({"MM1|0|0=IAMBIC B", "MM1|0|0=2"}));
    check("number set", menu_set_commands(items[3], "5") == std::vector<std::string>({"MM0|0|1=5"}));
    check("empty text set as one space",
          menu_set_commands(items.back(), "") == std::vector<std::string>({"MM4= "}));
    check("empty number left alone", menu_set_commands(items[3], "") == std::vector<std::string>({"MM0|0|1="}));

    // ---- the messages stored in the radio: found wherever their menu is, nothing else read
    {
        FakeMenu with;
        with.replies = {{"MM0?", "0|0|Audio"}, {"MM0|0?", "4|0|Volume"},
                             {"MM1?", "0|0|CW"}, {"MM1|0?", "5|3|Keyer mode"},
                             {"MM1|1?", "0|0|Messages"}, {"MM1|1|0?", "3|3|Interval"},
                             {"MM1|1|1?", "2|50|Message 1"}, {"MM1|1|1", "CQ CQ DE K1ABC K"},
                             {"MM1|1|2?", "2|50|Message 2"}, {"MM1|1|2", ""},
                             {"MM1|1|3?", "2|50|Message 3"}, {"MM1|1|3", "TU 73"},
                             {"MM1|2?", "0|0|After"}, {"MM1|2|0?", "2|10|Callsign"},
                             {"MM2?", "0|0|Band config.[16]"}, {"MM3?", "2|10|Callsign"}};
        MessageReader mr;
        int n = 0;
        while (mr.step(std::ref(with)) && n < 100)
            ++n;
        check("radio messages found", mr.messages == std::vector<std::string>({"CQ CQ DE K1ABC K", "", "TU 73"}));
        const auto asked = [&with](const std::string &cmd) {
            return std::find(with.asked.begin(), with.asked.end(), cmd) != with.asked.end();
        };
        check("radio messages: no other value read, and it stops after them",
              !asked("MM0|0") && !asked("MM1|0") && !asked("MM1|2?") && !asked("MM2?") && n < 20);

        FakeMenu without;                  // the menu of the tests above: no messages in it
        without.replies = {{"MM0?", "0|0|Audio"}, {"MM0|0?", "4|0|Attack"}, {"MM1?", "2|10|Callsign"}};
        MessageReader none;
        n = 0;
        while (none.step(std::ref(without)) && n < 100)
            ++n;
        check("a radio without messages", none.messages.empty() && n < 100);
    }

    // ---- CW timing: PARIS is 50 units (a word gap included); 20 WPM is 60 ms a unit
    check("PARIS at 20 WPM", std::abs(cw_seconds("PARIS ", 20) - 3.0) < 1e-9);
    check("E at 12 WPM", std::abs(cw_seconds("E", 12) - 0.4) < 1e-9);
    check("slower is longer", cw_seconds("CQ DE K1ABC", 15) > cw_seconds("CQ DE K1ABC", 25));

    // ---- the keying itself, for the sidetone: A is dit dah, N dah dit; 60 ms a unit
    const auto near = [](const std::vector<double> &got, const std::vector<double> &want) {
        if (got.size() != want.size())
            return false;
        for (size_t i = 0; i < got.size(); ++i)
            if (std::abs(got[i] - want[i]) > 1e-9)
                return false;
        return true;
    };
    check("A at 20 WPM", near(cw_edges("A", 20), {0.0, 0.06, 0.12, 0.30}));
    // the character gap is 3 units, the word gap 7; a leading space is the rest of one
    check("AN at 20 WPM", near(cw_edges("AN", 20), {0.0, 0.06, 0.12, 0.30, 0.48, 0.66, 0.72, 0.78}));
    check("A N at 20 WPM", near(cw_edges("A N", 20), {0.0, 0.06, 0.12, 0.30, 0.72, 0.90, 0.96, 1.02}));
    check("a leading space waits", near(cw_edges(" E", 20), {0.24, 0.30}));
    check("no text, no keying", cw_edges("", 20).empty() && cw_edges(" ", 20).empty());
    {
        const std::string text = "CQ CQ DE K1ABC K";
        const std::vector<double> e = cw_edges(text, 25);
        // ends one unit (the last element's gap) and a character gap of two more before cw_seconds
        check("keying ends as cw_seconds says", e.size() % 2 == 0
              && std::abs(e.back() + 3 * 1.2 / 25 - cw_seconds(text, 25)) < 1e-9);
    }

    std::printf(failures ? "FAILED: %d check(s)\n" : "qmx cat test passed\n", failures);
    return failures ? 1 : 0;
}
