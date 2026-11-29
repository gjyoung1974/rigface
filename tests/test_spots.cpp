// DX cluster lines, the POTA feed's JSON and HTTP replies, parsed without a
// network; no display or packages needed.
//
//   make test
#include <cstdio>
#include <string>

#include "spots.h"

using namespace rigface;
using namespace rigface::spots;

namespace {

int failures = 0;

void check(const std::string &name, bool ok)
{
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", name.c_str());
    failures += !ok;
}

// 2026-11-28 12:00:00 UTC
constexpr int64_t NOON = 1795867200;

void test_cluster()
{
    auto s = parse_cluster("DX de W3LPL:     14025.0  JA1ABC       CW 599 up 2      1154Z JN", NOON);
    check("cluster: CW spot", s && s->call == "JA1ABC" && s->freq == 14'025'000 && s->spotter == "W3LPL"
                                  && s->mode == Mode::CW && s->text.find("599") != std::string::npos);
    check("cluster: HHMMZ is today", s && s->time == NOON - 6 * 60);

    s = parse_cluster("DX de K1TTT-#:   7074.0  ve3xyz  FT8 -12 dB 1500 Hz  2350Z", NOON);
    check("cluster: skimmer, FT8, lower-case call", s && s->call == "VE3XYZ" && s->mode == Mode::DIGI
                                                        && s->mode_text == "FT8");
    check("cluster: a time ahead of now is yesterday", s && s->time == NOON - 12 * 3600 - 10 * 60);

    s = parse_cluster("DX de N1MM:      3790.0  W1AW        SSB nice sig\r", NOON);
    check("cluster: SSB on 80 m is LSB, no time is now",
          s && s->mode == Mode::LSB && s->time == NOON && s->text == "SSB nice sig");
    s = parse_cluster("DX de N1MM:      5357.0  W1AW        SSB", NOON);
    check("cluster: SSB on 60 m is USB", s && s->mode == Mode::USB);
    s = parse_cluster("DX de N1MM:     21300.0  W1AW        cq cq", NOON);
    check("cluster: no mode named", s && !s->mode);
    s = parse_cluster("DX de N1MM:     14250.0  W1AW        CWOPS member  1200Z", NOON);
    check("cluster: CW only as a word", s && !s->mode);

    check("cluster: chatter is not a spot", !parse_cluster("To ALL de G4ABC: hello all", NOON));
    check("cluster: a prompt is not a spot", !parse_cluster("N0CALL de GB7DXC 28-Nov-2026 1200Z >", NOON));
    check("cluster: nonsense call", !parse_cluster("DX de W3LPL:  14025.0  ###   x 1200Z", NOON));
}

void test_pota()
{
    const std::string json = R"([
      {"spotId": 1, "activator": "k4swl", "frequency": "14062", "mode": "CW",
       "reference": "US-1234", "name": "Some State Park", "spotTime": "2026-11-28T11:50:00",
       "spotter": "W1AW"},
      {"spotId": 2, "activator": "VE3ABC/P", "frequency": 7074.5, "mode": "FT8",
       "reference": "CA-0001", "name": "Algonquin", "spotTime": "2026-11-28T11:58:30.123"},
      {"spotId": 3, "activator": "N0SSB", "frequency": "7185", "mode": "SSB",
       "reference": "US-2222", "name": "", "spotTime": "2026-11-28T11:40:00"},
      {"spotId": 4, "activator": "", "frequency": "14000"},
      {"spotId": 5, "activator": "W1AW", "frequency": "abc"},
      "not an object"
    ])";
    const std::vector<Spot> v = parse_pota(json);
    check("POTA: three good spots of six", v.size() == 3);
    if (v.size() != 3)
        return;
    // a fraction of a hertz is above nought and rounds to it (found by fuzzing)
    check("POTA: a frequency that rounds to nothing is no spot",
          parse_pota(R"([{"activator": "K4SWL", "frequency": 1e-300}, {"activator": "K4SWL", "frequency": 0.0004}])").empty());
    check("POTA: string frequency in kHz", v[0].freq == 14'062'000 && v[0].call == "K4SWL" && v[0].pota);
    check("POTA: mode, park and time", v[0].mode == Mode::CW && v[0].ref == "US-1234"
                                           && v[0].text == "Some State Park" && v[0].time == NOON - 600);
    check("POTA: numeric frequency, portable call, FT8", v[1].freq == 7'074'500 && v[1].call == "VE3ABC/P"
                                                             && v[1].mode == Mode::DIGI);
    check("POTA: SSB on 40 m is LSB", v[2].mode == Mode::LSB);
    check("POTA: not JSON", parse_pota("<html>busy</html>").empty());
    check("POTA: describe", describe(v[0], NOON) == "US-1234  Some State Park  CW  10 min");
}

void test_http()
{
    std::string err;
    auto b = http_body("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 2\r\n\r\n[]", &err);
    check("HTTP: plain body", b && *b == "[]");
    b = http_body("HTTP/1.1 200 OK\r\nTransfer-Encoding: Chunked\r\n\r\n4\r\n[{}]\r\n3\r\n,{}\r\n0\r\n\r\n", &err);
    check("HTTP: chunked body", b && *b == "[{}],{}");
    b = http_body("HTTP/1.1 503 Service Unavailable\r\n\r\nbusy", &err);
    check("HTTP: an error status", !b && err == "HTTP 503");
    b = http_body("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n10\r\nshort", &err);
    check("HTTP: truncated chunk", !b);
    check("HTTP: not HTTP", !http_body("SSH-2.0\r\n\r\n", &err));
    // a chunk size that wraps the position back to its own line once looped
    // for ever, the body growing each time round
    b = http_body("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n1\r\n[\r\nffffffffffffffec\r\n{}]", &err);
    check("HTTP: a chunk size near 2^64", !b);
}

// What a hostile or broken feed could send: found by make fuzz or by reading.
void test_hostile()
{
    check("cluster: an impossible frequency",
          !parse_cluster("DX de W3LPL: 99999999999999999999999999999999.0 JA1ABC CW 1154Z", NOON));
    check("cluster: a very long line",
          !parse_cluster("DX de W3LPL: 14025.0 JA1ABC " + std::string(100000, 'x') + " 1154Z", NOON));
    auto ok = parse_cluster("DX de W3LPL: 10368100.0 JA1ABC 3 cm", NOON);
    check("cluster: 10 GHz is a frequency", ok && ok->freq == 10'368'100'000.0);

    auto got = parse_pota(R"([{"activator": "K4SWL", "frequency": "nan"},
                              {"activator": "K4SWL", "frequency": "inf"},
                              {"activator": "K4SWL", "frequency": 1e300},
                              {"activator": "K4SWL", "frequency": 123456789012345678901234567890},
                              {"activator": "K4SWL", "frequency": "14062",
                               "spotTime": "-2147483648-01-01T00:00:00"},
                              {"activator": "K4SWL", "frequency": "7031",
                               "spotTime": "2026-99-99T99:99:99"}])");
    check("POTA: NaN, infinite and impossible frequencies skipped", got.size() == 2);
    check("POTA: an impossible time is no time", got.size() == 2 && got[0].time == 0 && got[1].time == 0);
}

void test_merge()
{
    std::vector<Spot> list;
    Spot a;
    a.call = "JA1ABC";
    a.freq = 14'025'000;
    a.time = NOON - 600;
    Spot b = a;
    b.freq = 14'026'000;                   // the same station, spotted again
    b.time = NOON - 60;
    Spot c = a;
    c.freq = 21'025'000;                   // on another band: a spot of its own
    Spot old = a;
    old.call = "W1AW";
    old.time = NOON - 3600;
    Spot park = old;
    park.call = "K4SWL";
    park.pota = true;                      // the POTA feed decides when these go
    merge(list, {a, c, old, park}, NOON, 900);
    check("merge: old cluster spots dropped, POTA kept", list.size() == 3);
    merge(list, {b}, NOON, 900);
    check("merge: a respot replaces the spot", list.size() == 3 && list[0].freq == 14'026'000);
    merge(list, {a}, NOON, 900);
    check("merge: an older spot does not", list[0].freq == 14'026'000);
}

void test_host_port()
{
    std::string host;
    int port = 0;
    check("host:port", parse_host_port(" dxc.nc7j.com:7373 ", host, port) && host == "dxc.nc7j.com" && port == 7373);
    check("host alone: port 7300", parse_host_port("gb7mbc.spoo.org", host, port) && port == 7300);
    check("bad port", !parse_host_port("host:telnet", host, port) && !parse_host_port("host:", host, port)
                          && !parse_host_port("host:70000", host, port));
    check("no host", !parse_host_port(":7300", host, port) && !parse_host_port("", host, port));
}

}  // namespace

int main()
{
    test_cluster();
    test_pota();
    test_http();
    test_hostile();
    test_merge();
    test_host_port();
    std::printf(failures ? "FAILED: %d check(s)\n" : "spot tests passed\n", failures);
    return failures ? 1 : 0;
}
