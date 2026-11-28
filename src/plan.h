// What the scope is told to draw besides the spectrum: the band plan and the
// spotted stations. Plain data, shared by the operating logic and each front end.
#pragma once

#include <string>

namespace rigface {

/// A station spotted on a DX cluster or POTA, drawn as a flag on the scope.
struct ScopeSpot {
    double freq;                           // Hz
    std::string call;
    std::string info;                      // shown while the pointer is over it
    bool pota = false;                     // a park activation (drawn green)
};

/// One stretch of the band plan drawn under the scope. BAND is a whole band
/// (its edges); the others are sub-bands within it.
struct PlanSegment {
    enum Kind { BAND, CW, DIGI, PHONE };
    double lo, hi;                         // Hz
    Kind kind;
};

}  // namespace rigface
