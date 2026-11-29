// Spotted stations from a DX cluster (telnet) or the POTA spots feed (JSON):
// parsing and bookkeeping, with no network or GTK, so the tests can run it.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "radio.h"

namespace rigface::spots {

/// The public POTA feed of current activator spots.
constexpr const char *POTA_HOST = "api.pota.app";
constexpr const char *POTA_PATH = "/spot/activator";
constexpr int POTA_POLL_S = 60;

/// No spot is taken to be above this (Hz): a spot's frequency is tuned to.
constexpr double MAX_FREQ = 300e9;

struct Spot {
    double freq = 0;               // Hz
    std::string call;
    std::optional<Mode> mode;      // as the spot says, if it says
    std::string mode_text;         // the spot's own word for it ("FT8")
    std::string ref;               // POTA park reference ("US-1234")
    std::string text;              // park name, or the cluster comment
    std::string spotter;
    int64_t time = 0;              // when spotted, Unix seconds; 0: not known
    bool pota = false;
};

/// The mode a spot's text names (FT8, CW, SSB...); SSB is LSB below 10 MHz
/// (but USB on 60 m), USB above.
std::optional<Mode> mode_of(const std::string &text, double freq);

/// The POTA feed's JSON array; entries that make no sense are skipped.
std::vector<Spot> parse_pota(const std::string &json);

/// One line from a DX cluster: "DX de SPOTTER:  14025.0  CALL  comment  1234Z".
/// `now` (Unix seconds) supplies the date for the HHMMZ time.
std::optional<Spot> parse_cluster(const std::string &line, int64_t now);

/// The body of an HTTP/1.x response, de-chunked; empty and `error` set if the
/// status was not 200 or the response is malformed.
std::optional<std::string> http_body(const std::string &response, std::string *error = nullptr);

/// Fold fresh spots into `list`: a station spotted again within 3 kHz of an
/// earlier spot replaces it. Cluster spots older than max_age seconds are
/// dropped (POTA spots stay until the feed stops listing them), and the list
/// is kept to `max_spots`, newest first.
void merge(std::vector<Spot> &list, const std::vector<Spot> &fresh, int64_t now, int64_t max_age,
           size_t max_spots = 300);

/// "US-1234 Some Park  FT8  4 min" for the scope's flag.
std::string describe(const Spot &s, int64_t now);

/// "host:port" -> its parts; port defaults to 7300 (the usual for clusters).
bool parse_host_port(const std::string &text, std::string &host, int &port);

/// Telnet negotiation (IAC sequences) out of a DX cluster's stream; `reply`
/// gets the answer to send back, which refuses every option.
std::string strip_telnet(const std::string &in, std::string &reply);

}  // namespace rigface::spots
