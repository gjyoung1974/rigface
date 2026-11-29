// A Hamlib rigctld emulation, so that WSJT-X, JS8Call, fldigi, GridTracker,
// CQRLog and the like can read and set frequency, mode and PTT. In those
// programs choose the radio "Hamlib NET rigctl" at localhost:4532.
//
// Rigctl is the text protocol only, with no GTK in it, so that it can be
// tested on its own; RigctlServer puts it on a TCP port in the GLib main loop.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "radio.h"

typedef struct _GSocketService GSocketService;

namespace rigctl {

using rigface::Mode;

/// What the protocol reads and changes. Called on the thread that feeds lines.
struct Rig {
    virtual ~Rig() = default;
    virtual int64_t freq() = 0;
    virtual void set_freq(int64_t hz) = 0;
    virtual Mode mode() = 0;
    virtual int passband() = 0;                        // Hz
    /// passband: Hz, 0 for the mode's normal width, -1 to leave it as it is.
    /// False if the radio cannot do the mode.
    virtual bool set_mode(Mode m, int passband) = 0;
    virtual bool ptt() = 0;
    /// False if transmit could not be turned on (no radio, say).
    virtual bool set_ptt(bool on) = 0;
    virtual int vfo() = 0;                             // 0 = A, 1 = B
    virtual void set_vfo(int v) = 0;
    /// Split: receive on the current VFO, transmit on the other one.
    virtual bool split() = 0;
    virtual void set_split(bool on) = 0;
    virtual int64_t tx_freq() = 0;                     // the other VFO's frequency
    virtual void set_tx_freq(int64_t hz) = 0;
    virtual double strength() = 0;                     // dB relative to S9
    virtual rigface::Caps caps() = 0;
};

/// One client connection's protocol state.
class Session {
public:
    explicit Session(Rig &rig) : rig_(rig) {}

    /// Feed received bytes; returns what to send back.
    std::string feed(const std::string &bytes);
    /// The client asked to close the connection (q).
    bool quit() const { return quit_; }

    /// Run one command line (without its newline).
    std::string command(const std::string &line);

private:
    Rig &rig_;
    std::string buf_;
    bool quit_ = false;
    int tx_vfo_ = -1;                      // the VFO named for transmit by S 1 ...; -1: none
};

/// Hamlib's name for a mode, and the reverse (accepting PKTLSB, CWR and the like;
/// PKTUSB is DIGI).
const char *hamlib_mode(Mode m);
bool mode_from_hamlib(const std::string &name, Mode &out);

/// The rigctld protocol on a TCP port, served from the GLib main loop.
class Server {
public:
    explicit Server(Rig &rig);
    ~Server();
    Server(const Server &) = delete;
    Server &operator=(const Server &) = delete;

    /// Listen on address:port. Throws std::runtime_error if it cannot.
    void start(const std::string &address, int port);
    void stop();
    bool running() const { return service_ != nullptr; }
    int clients() const { return int(clients_.size()); }

    struct Client;                         // one connection, in rigctl_server.cpp
    void drop_client(Client *c);

private:
    Rig &rig_;
    GSocketService *service_ = nullptr;
    std::vector<std::unique_ptr<Client>> clients_;
};

}  // namespace rigctl
