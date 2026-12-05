// The scope's data, with no drawing in it: the smoothed trace, the peak-hold
// trace, the noise floor and the waterfall's pixels. Each front end draws these
// its own way (cairo in widgets.cpp, Core Graphics on the iPad).
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace rigface {

constexpr int BINS = 1024;                 // scope resolution (columns)
constexpr int WF_ROWS = 240;               // waterfall history

/// "S7", "S9+20": the S-meter reading for a level in dBm (S9 is -73 dBm).
std::string s_units(double dbm);
/// Where that level sits along the meter's bar, 0..1 (S9 at 0.6).
double s_fraction(double dbm);

class ScopeModel {
public:
    ScopeModel();
    virtual ~ScopeModel() = default;

    int rate = 192000;                     // Hz across the display
    int64_t center = 7100000;              // frequency in the middle of the display
    /// Zoom: the display is 1/zoom of the spectrum push() is given (which is
    /// rate x zoom Hz wide), and its middle is `focus` Hz from that one's.
    int zoom = 1;
    double focus = 0.0;
    /// The waterfall's colours run from black to white over this many dB:
    /// fewer, and weak signals come up brighter.
    double wf_range = 60.0;
    /// The noise floor follows the median of the trace, and the waterfall's
    /// darkest colour sits 3 dB under it; off, it stays where it was.
    bool auto_floor = true;
    /// Put the floor straight onto the current noise, rather than easing there.
    void snap_floor() { snap_floor_ = true; }
    double avg = 0.45;                     // trace smoothing: weight of each new frame
    std::optional<std::vector<double>> db; // the trace, BINS values in dBFS
    std::optional<std::vector<double>> peak;   // the peak-hold trace, likewise
    double floor = -110.0;

    void clear();
    /// Feed one linear power spectrum (BINS values or more, DC centred).
    /// True when the waterfall moved on a row (every other frame).
    bool push(const std::vector<float> &power);
    /// Slide the history sideways so signals stay put when the VFO moves.
    void retune(int64_t new_center);
    /// The waterfall: WF_ROWS x BINS pixels, 0x00RRGGBB, newest row first.
    const std::vector<uint32_t> &waterfall() const { return wf_; }

    static constexpr double PEAK_DECAY = 10.0;     // dB per second
    static constexpr double WF_BELOW = 3.0;        // waterfall black, dB under the floor

protected:
    std::optional<std::vector<double>> avg_;
    double frac_ = 0.0;
    long tick_ = 0;
    double peak_t_ = 0.0;                  // when the peak trace last decayed, s
    bool snap_floor_ = false;
    std::vector<uint32_t> lut_;
    std::vector<uint32_t> wf_;             // WF_ROWS x BINS, newest row first
};

/// The transmitted signal's spectrum, a few kHz either side of the carrier.
class TxScopeModel {
public:
    virtual ~TxScopeModel() = default;
    double span = 12000.0;                 // Hz shown, centred on the carrier
    bool live = false;                     // transmitting; else the trace fades out
    /// Feed one power spectrum (linear, DC centred, `rate` Hz wide; 1.0 = full scale).
    bool push(const std::vector<float> &power, int rate);
    void clear();
    std::optional<std::vector<double>> db; // the trace across the span, dBFS
    static constexpr int COLS = 240;

protected:
    std::optional<std::vector<double>> peak_;
};

}  // namespace rigface
