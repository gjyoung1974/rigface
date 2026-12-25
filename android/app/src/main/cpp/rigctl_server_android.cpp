// Rig control over TCP (the rigctld protocol) is served from the GLib main
// loop on the desktop (rigctl_server.cpp). There is no Android version yet,
// as there is none on the iPad: the programs that use it (WSJT-X, loggers)
// run on other machines, which needs a listener on the network rather than
// on 127.0.0.1. Until then the server never starts here.
#include <utility>

#include "rigctl.h"

namespace rigctl {

struct Server::Client {};

Server::Server(Make make) : make_(std::move(make)) {}

Server::~Server() {}

void Server::start(const std::string &, int) {}

void Server::stop() {}

void Server::drop_client(Client *) {}

}  // namespace rigctl
