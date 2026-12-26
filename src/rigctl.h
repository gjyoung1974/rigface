// A Hamlib rigctld emulation, so that WSJT-X, JS8Call, fldigi, GridTracker,
// CQRLog and the like can read and set frequency, mode and PTT. In those
// programs choose the radio "Hamlib NET rigctl" at localhost:4532.
//
// Rigctl is the text protocol only, with no GTK in it, so that it can be
// tested on its own; Server puts it on a TCP port in the GLib main loop. The
// same Rig and Server carry flrig's protocol (flrig.h).
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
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

    // ---- the rest a rig may leave out: as written here, it has none of it
    /// The other VFO's mode and filter width; setting its mode leaves this
    /// VFO as it is.
    virtual Mode other_mode() { return mode(); }
    virtual int other_passband() { return passband(); }
    virtual bool set_other_mode(Mode) { return false; }
    /// The widths of a mode's filters, Hz, in the order of their keys.
    virtual std::vector<int> filters(Mode) { return {}; }
    /// A level by Hamlib's name, in Hamlib's units: AF, RF, RFPOWER, NR, NB,
    /// SQL, COMP and RFPOWER_METER 0..1; CWPITCH Hz; KEYSPD WPM; AGC one of AGC_*
    /// below; SWR; RFPOWER_METER_WATTS. Nothing: this rig has no such level.
    virtual std::optional<double> level(const std::string &) { return std::nullopt; }
    /// False if the level cannot be set, or not to that. The meters never are.
    virtual bool set_level(const std::string &, double) { return false; }
    /// A function that is on or off, by Hamlib's name: NB, NR, ANF, APF, COMP,
    /// RIT, XIT.
    virtual std::optional<bool> func(const std::string &) { return std::nullopt; }
    virtual bool set_func(const std::string &, bool) { return false; }
    /// CPY (the other VFO becomes this one), XCHG and TOGGLE (the other VFO),
    /// UP and DOWN (one tuning step), BAND_UP and BAND_DOWN. False: not done.
    virtual bool vfo_op(const std::string &) { return false; }
    /// The ones of those this rig does.
    virtual std::vector<std::string> vfo_ops() { return {}; }
    virtual int step() { return 0; }                   // tuning step, Hz; 0: not known
    virtual bool set_step(int) { return false; }
    virtual int rit() { return 0; }                    // Hz; 0 while it is off
    /// RIT and XIT, Hz either way: on at that offset, or off with 0. False
    /// if this rig has none to set, or not that far (max_rit(), max_xit():
    /// the furthest each goes, 0 if it cannot be set).
    virtual bool set_rit(int) { return false; }
    virtual int xit() { return 0; }
    virtual bool set_xit(int) { return false; }
    virtual int max_rit() { return 0; }
    virtual int max_xit() { return 0; }
    /// Send text in Morse with the rig's keyer, after what it is sending.
    virtual bool send_morse(const std::string &) { return false; }
    virtual bool stop_morse() { return false; }
    virtual bool morse_busy() { return false; }
    virtual int morse_wpm() { return int(level("KEYSPD").value_or(0)); }
    /// What the radio is called.
    virtual std::string name() { return "Rigface"; }
};

/// Hamlib's numbers for the AGC level.
enum { AGC_OFF = 0, AGC_SUPERFAST = 1, AGC_FAST = 2, AGC_SLOW = 3, AGC_USER = 4, AGC_MEDIUM = 5,
       AGC_AUTO = 6, AGC_LONG = 7, AGC_ON = 8 };

/// One client connection's protocol state: bytes in, bytes out.
struct Conn {
    virtual ~Conn() = default;
    /// Feed received bytes; returns what to send back.
    virtual std::string feed(const std::string &bytes) = 0;
    /// The connection is to be closed, once the reply has been sent.
    virtual bool quit() const = 0;
};

/// A rigctld connection.
class Session : public Conn {
public:
    explicit Session(Rig &rig) : rig_(rig) {}

    std::string feed(const std::string &bytes) override;
    /// The client asked to close the connection (q).
    bool quit() const override { return quit_; }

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

/// A protocol on a TCP port, served from the GLib main loop: `make` gives
/// each connection its Conn (a rigctl::Session, a flrig::Session).
class Server {
public:
    using Make = std::function<std::unique_ptr<Conn>()>;
    explicit Server(Make make);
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
    Make make_;
    GSocketService *service_ = nullptr;
    std::vector<std::unique_ptr<Client>> clients_;
};

}  // namespace rigctl
