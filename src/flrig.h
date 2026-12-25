// An emulation of flrig's XML-RPC server, so that fldigi (its "flrig" rig
// control), WSJT-X and JS8Call ("FLRig FLRig") and the like can use the panel
// where they would use flrig: point them at this computer's port 12345 and do
// not run flrig itself beside it.
//
// It serves the same rigctl::Rig as the rigctld emulation, on a
// rigctl::Server of its own. Like rigctl.cpp it is the protocol only, with no
// GTK in it: HTTP/1.1 POSTs of <methodCall> documents in, <methodResponse>
// documents out, written the way flrig's own XmlRpc++ writes them, since the
// clients' parsers were only ever tried against that.
#pragma once

#include <string>
#include <vector>

#include "rigctl.h"

namespace flrig {

/// The version of flrig whose methods these are. Hamlib reads it to decide
/// which ones to use (1.3.54 on: the set_verify_ forms).
inline constexpr const char *VERSION = "2.0.05";

/// One client connection.
class Session : public rigctl::Conn {
public:
    explicit Session(rigctl::Rig &rig) : rig_(rig) {}

    std::string feed(const std::string &bytes) override;
    bool quit() const override { return quit_; }

    /// Run one <methodCall> document; returns the <methodResponse> document.
    std::string call(const std::string &xml);

private:
    rigctl::Rig &rig_;
    std::string buf_;
    bool quit_ = false;
    std::vector<std::string> told_;        // what rig.get_update last said, line by line
};

/// The methods served, as system.listMethods gives them.
const std::vector<std::string> &methods();

}  // namespace flrig
