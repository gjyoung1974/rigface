// What a QMX (or whatever answers on its serial port) may reply: the IF
// status, menu discovery against a radio whose every answer is fuzzed, and
// the CW text typed for its keyer.
//
//   make fuzz
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "fuzz.h"
#include "qmx_cat.h"

using namespace rigface::qmx;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const std::string in(reinterpret_cast<const char *>(data), size);

    // replies as the radio sends them: text ending in ';'
    std::vector<std::string> replies;
    for (size_t at = 0; at <= in.size();) {
        size_t end = in.find(';', at);
        if (end == std::string::npos)
            end = in.size();
        replies.push_back(in.substr(at, end - at));
        at = end + 1;
    }

    for (const std::string &r : replies) {
        if (std::optional<Status> s = parse_if(r)) {
            FUZZ_CHECK(s->freq >= 0 && s->freq <= 99'999'999'999);
            FUZZ_CHECK(s->rit >= -9999 && s->rit <= 9999);
        }
        if (std::optional<MenuItem> it = parse_menu_item(r)) {
            FUZZ_CHECK(it->type >= 0 && it->type <= 99);
            FUZZ_CHECK(it->param >= 0 && it->param <= 999);
            FUZZ_CHECK(it->columns >= 0);
            for (const std::string &c : menu_set_commands(*it, r))
                FUZZ_CHECK(c.rfind("MM", 0) == 0);
        }
        FUZZ_CHECK(!split_bar(r).empty());
    }

    // menu discovery: each query takes the next reply, "?" answers nothing
    size_t next = 0, asked = 0;
    MenuReader reader;
    const Query query = [&](const std::string &) -> std::optional<std::string> {
        ++asked;
        const std::string &r = replies[next++ % replies.size()];
        return r == "?" ? std::nullopt : std::optional<std::string>(r);
    };
    size_t steps = 0;
    while (reader.step(query))
        FUZZ_CHECK(++steps <= size_t(MENU_MAX_ITEMS));
    FUZZ_CHECK(reader.items.size() <= size_t(MENU_MAX_ITEMS));
    FUZZ_CHECK(asked <= 4 * size_t(MENU_MAX_ITEMS) + 400);
    for (const MenuItem &it : reader.items)
        FUZZ_CHECK(it.depth >= 0 && it.depth < MENU_MAX_DEPTH);

    // CW text: cleaned, then cut into KY messages that fit the radio's buffer
    std::string queue = cw_text(in);
    FUZZ_CHECK(queue.size() <= in.size());
    FUZZ_CHECK(queue.find(';') == std::string::npos);      // would end the KY command
    FUZZ_CHECK(std::isfinite(cw_seconds(queue, size ? data[0] : 20)));
    const size_t room = size ? 1 + data[size - 1] % KY_BUFFER : KY_BUFFER;
    size_t total = queue.size(), chunks = 0;
    while (!queue.empty()) {
        const std::string c = cw_chunk(queue, room);
        FUZZ_CHECK(!c.empty() && c.size() <= room);
        total -= c.size();
        FUZZ_CHECK(++chunks <= in.size());
    }
    FUZZ_CHECK(total == 0);
    return 0;
}
