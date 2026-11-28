// Fetching spots in the background with GIO: the POTA feed over HTTPS every
// minute, or a DX cluster's telnet stream. The network work runs in GTask
// threads; results come back on the GTK main thread.
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "spots.h"

namespace rigface {

class SpotFeed {
public:
    /// New spots; with `replace`, they are the whole current list (POTA).
    using OnSpots = std::function<void(std::vector<spots::Spot> spots, bool replace)>;
    /// What went wrong, for the status line; "" once it works again.
    using OnStatus = std::function<void(const std::string &error)>;

    SpotFeed(OnSpots on_spots, OnStatus on_status);
    ~SpotFeed();
    SpotFeed(const SpotFeed &) = delete;

    /// Poll the POTA feed now and every POTA_POLL_S seconds.
    void start_pota();
    /// Stay connected to a DX cluster ("host:port"), logging in as `call`;
    /// reconnects after a failure.
    void start_cluster(const std::string &host, int port, const std::string &call);
    void stop();
    bool running() const;

    struct State;                          // shared with the worker threads

private:
    void poll_pota();
    std::shared_ptr<State> state_;
    unsigned timer_ = 0;
};

}  // namespace rigface
