// Custom-drawn front panel elements: frequency readout, meter, scope.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <gtk/gtk.h>

#include "plan.h"
#include "scope_model.h"

namespace rigface {

/// Remembers the pointer position over a widget and accumulates smooth scrolling.
class Pointer {
public:
    void attach(GtkWidget *widget, std::function<void(int)> on_scroll);
    std::optional<double> px, py;

private:
    GtkWidget *widget_ = nullptr;
    std::function<void(int)> on_scroll_;
    double acc_ = 0.0;
};

/// Big frequency readout. Scroll or click a digit to tune by that digit.
class FreqDisplay {
public:
    /// on_tune(delta_hz, steps): delta_hz is empty to tune by `steps` tuning steps.
    using OnTune = std::function<void(std::optional<int64_t> delta, int steps)>;
    explicit FreqDisplay(OnTune on_tune);
    FreqDisplay(const FreqDisplay &) = delete;

    GtkWidget *widget;
    int64_t freq = 0;
    std::optional<std::string> entry;      // text while typing a frequency
    bool tx = false;
    void queue_draw() { gtk_widget_queue_draw(widget); }

private:
    struct Cell {
        double x0, x1;
        int64_t place;
    };
    int64_t place_at(const std::optional<double> &x) const;    // 0: not over a digit
    void draw(cairo_t *cr, int w, int h);

    OnTune on_tune_;
    Pointer pointer_;
    std::vector<Cell> cells_;
};

/// Segmented S-meter; shows power output while transmitting.
class Meter {
public:
    Meter();
    Meter(const Meter &) = delete;

    GtkWidget *widget;
    double dbm = -140.0;
    bool tx = false;
    double po = 0.0;                       // 0..1 while transmitting
    double po_max = 0.0;                   // watts at full scale, or 0 for a % scale
    std::optional<std::string> po_text;    // readout, when the radio measures its power
    /// While transmitting, two bars instead of PO, for a transmit signal made
    /// here (HPSDR): DRV, the RF drive out of the radio (the DAC's envelope
    /// peak x the drive level, 0..1), and ALC, the gain reduction in dB.
    struct Drive {
        double drv = 0.0, drv_peak = 0.0;  // drv_peak: held, falling slowly
        double alc_db = 0.0;
        std::optional<std::string> text;   // under the bars (sensor readings)
    };
    std::optional<Drive> drive;
    static constexpr double ALC_FULL = 20.0;       // dB at the end of the ALC bar
    static constexpr double DRV_WARN = 0.8;        // DRV from here on is amber, ...
    static constexpr double ALC_WARN = 6.0;        // ... and ALC from here on, red
    void queue_draw() { gtk_widget_queue_draw(widget); }

    static std::string s_text(double dbm);

private:
    void draw(cairo_t *cr, int w, int h);
    void draw_drive(cairo_t *cr, int w, int h);
};

/// The transmitted signal's spectrum, a few kHz either side of the carrier:
/// shows splatter from overdrive and how much of the voice band is used.
class TxScope : public TxScopeModel {
public:
    TxScope();
    TxScope(const TxScope &) = delete;

    GtkWidget *widget;
    void push(const std::vector<float> &power, int rate);
    void clear();
    void queue_draw() { gtk_widget_queue_draw(widget); }

private:
    void draw(cairo_t *cr, int w, int h);
};

/// Spectrum scope with waterfall. Click to tune, drag to pan, scroll to step.
/// Drag a passband edge to set the filter width, or the strip along the top of
/// the passband to shift it; double-click that strip to restore the preset.
class Scope : public ScopeModel {
public:
    using OnTune = std::function<void(double frequency_hz, bool snap)>;
    using OnStep = std::function<void(int n_steps)>;
    Scope(OnTune on_tune, OnStep on_step);
    Scope(const Scope &) = delete;

    GtkWidget *widget;
    int mark = 0;                          // tuned frequency, Hz from the centre
    double pass_lo = 100, pass_hi = 3000;  // receiver passband
    /// The other VFO, drawn dashed: Hz from the centre and its passband; with
    /// `split` it is where the transmitter goes. Empty: not shown.
    std::optional<int> other_mark;
    double other_lo = 100, other_hi = 3000;
    std::string other_label = "B";
    bool split = false;
    /// Right click: put the other VFO (the transmit frequency in split) there.
    std::function<void(double frequency_hz)> on_tune_other;
    /// Dragging the passband: its new edges, Hz from the carrier; `shift` when
    /// both edges move together (the width should be kept).
    std::function<void(double lo, double hi, bool shift)> on_passband;
    std::function<void()> on_passband_reset;
    std::vector<PlanSegment> band_plan;    // edges and sub-bands, any order
    /// Spotted stations: flags along the top of the spectrum. Clicking one
    /// calls on_spot with its index.
    std::vector<ScopeSpot> spots;
    std::function<void(size_t index)> on_spot;
    /// The flag under (x, y), from the last draw.
    std::optional<size_t> spot_at(double x, double y) const;
    /// CW: the pitch in Hz, and a dashed zero-beat marker where a signal
    /// makes that tone (the dial: it reads the carrier). Empty: not CW.
    std::optional<int> cw_pitch;
    bool peak_hold = true;                 // the slowly decaying peak trace
    bool live = false;
    std::string message = "NOT CONNECTED";
    void queue_draw() { gtk_widget_queue_draw(widget); }

    void clear();
    void push(const std::vector<float> &power);

    static constexpr int HANDLE_H = 14;            // the passband's shift strip, px

    double hz_per_px() const;

private:
    enum class Grab { PAN, LO, HI, SHIFT, SPOT };
    Grab grab_at(double x, double y) const;
    void draw(cairo_t *cr, int w, int h);

    OnTune on_tune_;
    Pointer pointer_;
    int spec_h_ = 0;                       // height of the spectrum at the last draw
    int64_t handle_click_t_ = 0;           // last click on the shift strip, µs
    struct Drag {
        double x, y;
        int64_t center;
        bool moved;
        Grab grab;
        double lo, hi;                     // the passband when the drag began
    };
    std::optional<Drag> drag_;
    struct Flag {
        double x0, y0, x1, y1;
        size_t index;
    };
    std::vector<Flag> flags_;              // where the spots were drawn
    void draw_spots(cairo_t *cr, int w, int spec_h);
};

}  // namespace rigface
