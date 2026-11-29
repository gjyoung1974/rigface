// What arrives from a DX cluster (telnet, unencrypted) and from the POTA
// feed (an HTTP response): every parser of spots.h on the same bytes, and the
// spots that come out folded into a list as the panel does.
//
//   make fuzz
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "fuzz.h"
#include "spots.h"

using namespace rigface;
using namespace rigface::spots;

namespace {

// 2026-11-28 12:00:00 UTC
constexpr int64_t NOON = 1795867200;

/// What the panel relies on when it draws a spot or tunes to it.
void check_spot(const Spot &s)
{
    FUZZ_CHECK(std::isfinite(s.freq));
    FUZZ_CHECK(s.freq > 0 && s.freq <= MAX_FREQ);
    FUZZ_CHECK(s.call.size() >= 3 && s.call.size() <= 16);
    (void)describe(s, NOON);
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const std::string in(reinterpret_cast<const char *>(data), size);
    std::vector<Spot> got;

    // DX cluster: telnet negotiation taken out, then line by line
    std::string reply;
    const std::string text = strip_telnet(in, reply);
    FUZZ_CHECK(text.size() <= in.size());
    FUZZ_CHECK(reply.size() <= in.size() && reply.size() % 3 == 0);
    size_t at = 0;
    while (at < text.size()) {
        size_t eol = text.find('\n', at);
        if (eol == std::string::npos)
            eol = text.size();
        if (std::optional<Spot> s = parse_cluster(text.substr(at, eol - at), NOON)) {
            FUZZ_CHECK(!s->pota);
            got.push_back(std::move(*s));
        }
        at = eol + 1;
    }

    // POTA: the HTTP response, and the JSON in it (or the input as the JSON)
    std::string error;
    const std::optional<std::string> body = http_body(in, &error);
    FUZZ_CHECK(body.has_value() || !error.empty());
    if (body)
        FUZZ_CHECK(body->size() <= in.size());
    for (Spot &s : parse_pota(body ? *body : in)) {
        FUZZ_CHECK(s.pota);
        got.push_back(std::move(s));
    }

    for (const Spot &s : got)
        check_spot(s);
    std::vector<Spot> list;
    merge(list, got, NOON, 1800, 20);
    merge(list, got, NOON + 60, 1800, 20);
    FUZZ_CHECK(list.size() <= 20);
    for (size_t i = 1; i < list.size(); ++i)
        FUZZ_CHECK(list[i - 1].time >= list[i].time);

    std::string host;
    int port = 0;
    if (parse_host_port(in, host, port))
        FUZZ_CHECK(!host.empty() && port > 0 && port <= 65535);
    (void)mode_of(in, 7.1e6);
    return 0;
}
