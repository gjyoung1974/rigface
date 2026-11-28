#include "widgets.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace rigface {

namespace {

const char FONT[] = "DejaVu Sans";

void font(cairo_t *cr, double size, bool bold = true)
{
    cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL,
                           bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, size);
}

double advance(cairo_t *cr, const std::string &s)
{
    cairo_text_extents_t ext;
    cairo_text_extents(cr, s.c_str(), &ext);
    return ext.x_advance;
}

/// Draw s with its baseline at y; align 0 = left, 0.5 = centre, 1 = right.
void text(cairo_t *cr, const std::string &s, double x, double y, double align = 0.0)
{
    if (align != 0.0)
        x -= advance(cr, s) * align;
    cairo_move_to(cr, x, y);
    cairo_show_text(cr, s.c_str());
}

std::string fmt(const char *format, ...) G_GNUC_PRINTF(1, 2);
std::string fmt(const char *format, ...)
{
    char buf[128];
    va_list ap;
    va_start(ap, format);
    std::vsnprintf(buf, sizeof buf, format, ap);
    va_end(ap);
    return buf;
}

/// Call `(self->*method)(cr, w, h)` to draw a GtkDrawingArea.
template <typename T>
void set_draw(GtkWidget *area, T *self, void (T::*method)(cairo_t *, int, int))
{
    struct Bound {
        T *self;
        void (T::*method)(cairo_t *, int, int);
    };
    gtk_drawing_area_set_draw_func(
        GTK_DRAWING_AREA(area),
        +[](GtkDrawingArea *, cairo_t *cr, int w, int h, gpointer data) {
            auto *b = static_cast<Bound *>(data);
            (b->self->*b->method)(cr, w, h);
        },
        new Bound{self, method}, +[](gpointer data) { delete static_cast<Bound *>(data); });
}

std::vector<uint32_t> palette()
{
    struct Stop {
        double pos;
        double rgb[3];
    };
    const Stop stops[] = {{0.00, {0, 0, 0}}, {0.18, {0, 10, 70}}, {0.40, {10, 70, 200}},
                          {0.58, {40, 190, 230}}, {0.74, {245, 235, 70}}, {0.90, {245, 60, 30}},
                          {1.00, {255, 255, 255}}};
    const int nstops = sizeof stops / sizeof stops[0];
    std::vector<uint32_t> lut(256);
    for (int i = 0; i < 256; ++i) {
        const double x = i / 255.0;
        int k = 1;
        while (k < nstops - 1 && x > stops[k].pos)
            ++k;
        const double f = (x - stops[k - 1].pos) / (stops[k].pos - stops[k - 1].pos);
        uint32_t c[3];
        for (int ch = 0; ch < 3; ++ch)
            c[ch] = uint32_t(stops[k - 1].rgb[ch] + (stops[k].rgb[ch] - stops[k - 1].rgb[ch]) * f);
        lut[i] = (c[0] << 16) | (c[1] << 8) | c[2];
    }
    return lut;
}

/// The q-th percentile with linear interpolation between neighbours.
double percentile(std::vector<double> v, double q)
{
    std::sort(v.begin(), v.end());
    const double pos = q / 100.0 * double(v.size() - 1);
    const size_t i = size_t(pos);
    if (i + 1 >= v.size())
        return v.back();
    return v[i] + (v[i + 1] - v[i]) * (pos - double(i));
}

}  // namespace

// ---- Pointer -------------------------------------------------------------------

void Pointer::attach(GtkWidget *widget, std::function<void(int)> on_scroll)
{
    widget_ = widget;
    on_scroll_ = std::move(on_scroll);
    GtkEventController *m = gtk_event_controller_motion_new();
    g_signal_connect(m, "motion",
                     G_CALLBACK(+[](GtkEventControllerMotion *, double x, double y, gpointer d) {
                         auto *self = static_cast<Pointer *>(d);
                         self->px = x;
                         self->py = y;
                         gtk_widget_queue_draw(self->widget_);
                     }),
                     this);
    g_signal_connect(m, "leave", G_CALLBACK(+[](GtkEventControllerMotion *, gpointer d) {
                         auto *self = static_cast<Pointer *>(d);
                         self->px.reset();
                         self->py.reset();
                         gtk_widget_queue_draw(self->widget_);
                     }),
                     this);
    gtk_widget_add_controller(widget, m);
    GtkEventController *s = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);
    g_signal_connect(
        s, "scroll",
        G_CALLBACK(+[](GtkEventControllerScroll *, double, double dy, gpointer d) -> gboolean {
            auto *self = static_cast<Pointer *>(d);
            self->acc_ -= dy;
            const int n = int(self->acc_);
            if (n) {
                self->acc_ -= n;
                self->on_scroll_(n);
            }
            return TRUE;
        }),
        this);
    gtk_widget_add_controller(widget, s);
}

// ---- FreqDisplay ---------------------------------------------------------------

FreqDisplay::FreqDisplay(OnTune on_tune) : on_tune_(std::move(on_tune))
{
    widget = gtk_drawing_area_new();
    gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(widget), 420);
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(widget), 72);
    gtk_widget_set_hexpand(widget, TRUE);
    set_draw(widget, this, &FreqDisplay::draw);
    pointer_.attach(widget, [this](int n) {
        const int64_t place = place_at(pointer_.px);
        on_tune_(place ? std::optional<int64_t>(n * place) : std::nullopt, n);
    });
    GtkGesture *g = gtk_gesture_click_new();
    g_signal_connect(g, "pressed",
                     G_CALLBACK(+[](GtkGestureClick *, int, double x, double y, gpointer d) {
                         auto *self = static_cast<FreqDisplay *>(d);
                         const int64_t place = self->place_at(x);
                         if (place)
                             self->on_tune_(y < gtk_widget_get_height(self->widget) / 2.0 ? place
                                                                                          : -place,
                                            0);
                     }),
                     this);
    gtk_widget_add_controller(widget, GTK_EVENT_CONTROLLER(g));
}

int64_t FreqDisplay::place_at(const std::optional<double> &x) const
{
    if (x)
        for (const Cell &c : cells_)
            if (c.x0 <= *x && *x < c.x1)
                return c.place;
    return 0;
}

void FreqDisplay::draw(cairo_t *cr, int w, int h)
{
    // at least 8 digits (10 MHz), more above 99.999.999 Hz (transverters)
    std::string s = std::to_string(std::max<int64_t>(0, std::min<int64_t>(99'999'999'999, freq)));
    if (s.size() < 8)
        s.insert(0, 8 - s.size(), '0');
    const int nd = int(s.size());
    const int ndots = (nd - 1) / 3;
    const double size = std::min(h * 0.82, (w - 12) / (0.64 * nd + 0.30 * ndots + 0.08));
    const double cw = 0.64 * size, dw = 0.30 * size;
    const double base = h / 2.0 + size * 0.36;
    font(cr, size);
    if (entry) {
        cairo_set_source_rgb(cr, 1.0, 0.75, 0.1);
        text(cr, *entry + "_", w - 6, base, 1.0);
        return;
    }
    const int lead = int(std::min(s.find_first_not_of('0'), s.size()));
    double x = w - 6 - (nd * cw + ndots * dw);
    const int64_t hover = place_at(pointer_.px);
    cells_.clear();
    const double r = tx ? 1.0 : 0.96, g = tx ? 0.45 : 0.98, b = tx ? 0.4 : 1.0;
    int64_t place = 1;
    for (int i = 1; i < nd; ++i)
        place *= 10;
    for (int i = 0; i < nd; ++i, place /= 10) {
        cells_.push_back({x, x + cw, place});
        if (place == hover) {
            cairo_set_source_rgba(cr, 0.25, 0.55, 1.0, 0.28);
            cairo_rectangle(cr, x + 1, base - size * 0.8, cw - 2, size * 0.92);
            cairo_fill(cr);
        }
        if (i >= lead || i == nd - 1) {
            // the last three digits are drawn a little dimmer, as on a rig
            cairo_set_source_rgba(cr, r, g, b, i < nd - 3 ? 1.0 : 0.72);
            const std::string ch(1, s[size_t(i)]);
            text(cr, ch, x + (cw - advance(cr, ch)) / 2, base);
        }
        x += cw;
        if (i < nd - 1 && (nd - 1 - i) % 3 == 0) {
            if (i >= lead) {
                cairo_set_source_rgba(cr, r, g, b, 0.9);
                text(cr, ".", x + dw * 0.18, base);
            }
            x += dw;
        }
    }
}

// ---- Meter ---------------------------------------------------------------------

Meter::Meter()
{
    widget = gtk_drawing_area_new();
    gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(widget), 330);
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(widget), 72);
    set_draw(widget, this, &Meter::draw);
}

std::string Meter::s_text(double dbm)
{
    if (dbm <= -73)
        return fmt("S%d", std::max(0, std::min(9, int(std::nearbyint((dbm + 127) / 6)))));
    return fmt("S9+%d", int((dbm + 73) / 5) * 5);
}

void Meter::draw(cairo_t *cr, int w, int h)
{
    if (tx && drive) {
        draw_drive(cr, w, h);
        return;
    }
    const double x0 = 26.0, x1 = w - 8.0;
    const double span = x1 - x0;
    const double bar_y = h * 0.42, bar_h = h * 0.22;
    double frac, split;
    font(cr, 10);
    if (tx) {
        frac = po;
        cairo_set_source_rgb(cr, 0.95, 0.4, 0.35);
        text(cr, "PO", 2, bar_y + bar_h - 2);
        for (int pct : {0, 25, 50, 75, 100}) {
            std::string lab;
            if (po_max > 0)
                lab = fmt("%g", po_max * pct / 100) + (pct == 100 ? "W" : "");
            else
                lab = pct == 100 ? "100%" : std::to_string(pct);
            text(cr, lab, x0 + span * pct / 100, bar_y - 6, 0.5);
        }
        split = 2.0;
    } else {
        const double d = dbm;
        frac = d <= -73 ? (d + 127) / 54 * 0.6 : 0.6 + (d + 73) / 60 * 0.4;
        cairo_set_source_rgb(cr, 0.85, 0.9, 0.96);
        text(cr, "S", 6, bar_y + bar_h - 2);
        for (int s : {1, 3, 5, 7, 9})
            text(cr, std::to_string(s), x0 + span * 0.6 * s / 9, bar_y - 6, 0.5);
        cairo_set_source_rgb(cr, 1.0, 0.35, 0.3);
        for (int over : {20, 40, 60})
            text(cr, fmt("+%d", over), x0 + span * (0.6 + 0.4 * over / 60), bar_y - 6,
                 over == 60 ? 1.0 : 0.5);
        split = 0.6;
    }
    frac = std::max(0.0, std::min(1.0, frac));
    const int nseg = 48;
    const double sw = span / nseg;
    for (int i = 0; i < nseg; ++i) {
        const double pos = (i + 0.5) / nseg;
        const bool lit = pos <= frac;
        const bool red = pos > split || tx;
        if (lit) {
            if (red)
                cairo_set_source_rgb(cr, 1.0, 0.25, 0.2);
            else
                cairo_set_source_rgb(cr, 0.45, 0.85, 1.0);
        } else {
            if (red)
                cairo_set_source_rgb(cr, 0.22, 0.07, 0.07);
            else
                cairo_set_source_rgb(cr, 0.08, 0.14, 0.2);
        }
        cairo_rectangle(cr, x0 + i * sw, bar_y, sw - 1.5, bar_h);
        cairo_fill(cr);
    }
    // scale line under the bar
    cairo_set_line_width(cr, 1.5);
    cairo_set_source_rgb(cr, 0.85, 0.9, 0.96);
    cairo_move_to(cr, x0, bar_y + bar_h + 3.5);
    cairo_line_to(cr, x0 + span * std::min(split, 1.0), bar_y + bar_h + 3.5);
    cairo_stroke(cr);
    if (split < 1.0) {
        cairo_set_source_rgb(cr, 1.0, 0.3, 0.25);
        cairo_move_to(cr, x0 + span * split, bar_y + bar_h + 3.5);
        cairo_line_to(cr, x1, bar_y + bar_h + 3.5);
        cairo_stroke(cr);
    }
    font(cr, 12);
    cairo_set_source_rgb(cr, 0.8, 0.86, 0.93);
    if (tx) {
        text(cr, po_text ? *po_text : fmt("%d %%", int(std::nearbyint(po * 100))), x1, h - 4, 1.0);
    } else {
        text(cr, s_text(dbm), x0, h - 4);
        cairo_set_source_rgb(cr, 0.5, 0.56, 0.63);
        text(cr, fmt("%d dBm", int(std::nearbyint(dbm))), x1, h - 4, 1.0);
    }
}

/// The two transmit bars: DRV above, ALC below, each with its scale under it.
void Meter::draw_drive(cairo_t *cr, int w, int h)
{
    const Drive &d = *drive;
    const double x0 = 30.0, x1 = w - 8.0, span = x1 - x0;
    const double bar_h = std::max(8.0, h * 0.15);
    const int nseg = 48;
    const double sw = span / nseg;
    auto bar = [&](double y, double frac, double held, double warn, double alarm,
                   const double lit_ok[3]) {
        for (int i = 0; i < nseg; ++i) {
            const double pos = (i + 0.5) / nseg;
            const bool lit = pos <= frac;
            const double *c = lit_ok;
            const double amber[3] = {1.0, 0.72, 0.2}, red[3] = {1.0, 0.25, 0.2};
            if (pos > alarm)
                c = red;
            else if (pos > warn)
                c = amber;
            if (lit)
                cairo_set_source_rgb(cr, c[0], c[1], c[2]);
            else
                cairo_set_source_rgb(cr, c[0] * 0.18, c[1] * 0.18, c[2] * 0.18 + 0.03);
            cairo_rectangle(cr, x0 + i * sw, y, sw - 1.5, bar_h);
            cairo_fill(cr);
        }
        if (held > 0.005) {                // the held peak: a bright tick
            const double hx = x0 + span * std::min(1.0, held);
            cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
            cairo_rectangle(cr, hx - 1, y - 1, 2, bar_h + 2);
            cairo_fill(cr);
        }
    };
    auto scale = [&](double y, std::initializer_list<std::pair<double, const char *>> marks) {
        font(cr, 9, false);
        cairo_set_source_rgb(cr, 0.6, 0.66, 0.74);
        for (const auto &[pos, lab] : marks)
            text(cr, lab, x0 + span * pos, y, pos >= 1.0 ? 1.0 : pos <= 0.0 ? 0.0 : 0.5);
    };

    const double y1 = h * 0.06, y2 = h * 0.44;
    const double cyan[3] = {0.45, 0.85, 1.0}, green[3] = {0.35, 0.9, 0.5};
    bar(y1, std::clamp(d.drv, 0.0, 1.0), d.drv_peak, DRV_WARN, 0.95, cyan);
    bar(y2, std::clamp(d.alc_db / ALC_FULL, 0.0, 1.0), 0.0, ALC_WARN / ALC_FULL * 0.5,
        ALC_WARN / ALC_FULL, green);
    font(cr, 10);
    cairo_set_source_rgb(cr, 0.95, 0.4, 0.35);
    text(cr, "DRV", 1, y1 + bar_h - 1);
    text(cr, "ALC", 1, y2 + bar_h - 1);
    scale(y1 + bar_h + 10, {{0.0, "0"}, {0.25, "25"}, {0.5, "50"}, {0.75, "75"}, {1.0, "100%"}});
    scale(y2 + bar_h + 10, {{0.0, "0"}, {0.25, "5"}, {0.5, "10"}, {0.75, "15"}, {1.0, "20 dB"}});

    font(cr, 11);
    const bool heavy = d.alc_db > ALC_WARN, hot = d.drv_peak > 0.95;
    cairo_set_source_rgb(cr, heavy || hot ? 1.0 : 0.8, heavy || hot ? 0.45 : 0.86,
                         heavy || hot ? 0.35 : 0.93);
    const std::string left = fmt("DRV %d%%  ALC %.0f dB", int(std::lround(d.drv_peak * 100)), d.alc_db)
                             + (heavy ? "  MIC HOT" : hot ? "  FULL DRIVE" : "");
    text(cr, left, 1, h - 2);
    if (d.text) {
        cairo_set_source_rgb(cr, 0.55, 0.62, 0.7);
        text(cr, *d.text, x1, h - 2, 1.0);
    }
}

// ---- TxScope -------------------------------------------------------------------

TxScope::TxScope()
{
    widget = gtk_drawing_area_new();
    gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(widget), 330);
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(widget), 58);
    set_draw(widget, this, &TxScope::draw);
}

void TxScope::clear()
{
    db.reset();
    peak_.reset();
    queue_draw();
}

void TxScope::push(const std::vector<float> &power, int rate)
{
    const size_t n = power.size();
    if (n < 2 || rate <= 0)
        return;
    std::vector<double> col(COLS, 1e-20);
    for (int c = 0; c < COLS; ++c) {       // the strongest bin in each column's span
        const double f0 = -span / 2 + span * c / COLS, f1 = -span / 2 + span * (c + 1) / COLS;
        const long b0 = std::lround(f0 / rate * double(n) + double(n) / 2);
        const long b1 = std::max(b0 + 1, std::lround(f1 / rate * double(n) + double(n) / 2));
        for (long b = std::max(0L, b0); b < std::min(long(n), b1); ++b)
            col[size_t(c)] = std::max(col[size_t(c)], double(power[size_t(b)]));
    }
    std::vector<double> level(COLS);
    for (int c = 0; c < COLS; ++c)
        level[size_t(c)] = 10 * std::log10(col[size_t(c)]);
    if (!db) {
        db = level;
        peak_ = level;
    } else {
        for (int c = 0; c < COLS; ++c) {
            (*db)[size_t(c)] += 0.5 * (level[size_t(c)] - (*db)[size_t(c)]);
            (*peak_)[size_t(c)] = std::max(level[size_t(c)], (*peak_)[size_t(c)] - 0.6);
        }
    }
    queue_draw();
}

void TxScope::draw(cairo_t *cr, int w, int h)
{
    cairo_set_source_rgb(cr, 0.012, 0.03, 0.07);
    cairo_rectangle(cr, 0, 0, w, h);
    cairo_fill(cr);
    const double top = 0.0, bottom = -90.0;
    auto fy = [&](double v) { return std::clamp(h * (top - v) / (top - bottom), 0.0, double(h)); };
    cairo_set_line_width(cr, 1);
    font(cr, 8, false);
    for (double g = -20; g > bottom; g -= 20) {
        const double y = std::nearbyint(fy(g)) + 0.5;
        cairo_set_source_rgba(cr, 0.5, 0.65, 0.9, 0.13);
        cairo_move_to(cr, 0, y);
        cairo_line_to(cr, w, y);
        cairo_stroke(cr);
        cairo_set_source_rgba(cr, 0.6, 0.68, 0.78, 0.6);
        text(cr, fmt("%d", int(g)), 2, y - 1);
    }
    for (double k = -span / 2 + 1000; k < span / 2; k += 1000) {   // 1 kHz ticks
        const double x = std::nearbyint((k / span + 0.5) * w) + 0.5;
        cairo_set_source_rgba(cr, 0.5, 0.65, 0.9, k == 0 ? 0.5 : 0.1);
        cairo_move_to(cr, x, 0);
        cairo_line_to(cr, x, h);
        cairo_stroke(cr);
    }
    if (db) {
        const double cw = double(w) / COLS;
        cairo_move_to(cr, 0, h);
        for (int c = 0; c < COLS; ++c)
            cairo_line_to(cr, (c + 0.5) * cw, fy((*db)[size_t(c)]));
        cairo_line_to(cr, w, h);
        cairo_close_path(cr);
        cairo_set_source_rgba(cr, 1.0, 0.35, 0.3, live ? 0.45 : 0.18);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 1.0, 0.7, 0.65, live ? 0.95 : 0.35);
        cairo_stroke(cr);
        if (peak_) {
            for (int c = 0; c < COLS; ++c)
                (c ? cairo_line_to : cairo_move_to)(cr, (c + 0.5) * cw, fy((*peak_)[size_t(c)]));
            cairo_set_source_rgba(cr, 1.0, 0.78, 0.3, live ? 0.6 : 0.2);
            cairo_stroke(cr);
        }
    }
    font(cr, 9);
    cairo_set_source_rgba(cr, 0.7, 0.76, 0.84, live ? 0.9 : 0.5);
    text(cr, "TX MONITOR", w - 4, 10, 1.0);
    text(cr, fmt("\xc2\xb1%g kHz", span / 2000), w - 4, h - 3, 1.0);
}

// ---- Scope ---------------------------------------------------------------------

Scope::Scope(OnTune on_tune, OnStep on_step)
    : on_tune_(std::move(on_tune)), lut_(palette()), wf_(size_t(WF_ROWS) * BINS, 0)
{
    widget = gtk_drawing_area_new();
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(widget), 260);
    gtk_widget_set_hexpand(widget, TRUE);
    gtk_widget_set_vexpand(widget, TRUE);
    set_draw(widget, this, &Scope::draw);
    pointer_.attach(widget, std::move(on_step));
    GtkGesture *d = gtk_gesture_drag_new();
    g_signal_connect(d, "drag-begin",
                     G_CALLBACK(+[](GtkGestureDrag *, double x, double y, gpointer data) {
                         auto *self = static_cast<Scope *>(data);
                         // parens: commas inside a macro argument
                         self->drag_ = (Drag{x, y, self->center, false, self->grab_at(x, y),
                                             self->pass_lo, self->pass_hi});
                     }),
                     this);
    g_signal_connect(d, "drag-update",
                     G_CALLBACK(+[](GtkGestureDrag *, double dx, double, gpointer data) {
                         auto *self = static_cast<Scope *>(data);
                         if (!self->drag_ || !(self->drag_->moved || std::fabs(dx) > 3))
                             return;
                         Drag &dr = *self->drag_;
                         const double dhz = dx * self->hz_per_px();
                         if (dr.grab == Grab::PAN || dr.grab == Grab::SPOT) {
                             if (!dr.moved && std::fabs(dx) <= 5)
                                 return;
                             dr.moved = true;
                             self->on_tune_(double(dr.center) - dhz + self->mark, false);
                             return;
                         }
                         dr.moved = true;
                         if (!self->on_passband)
                             return;
                         if (dr.grab == Grab::LO)
                             self->on_passband(dr.lo + dhz, dr.hi, false);
                         else if (dr.grab == Grab::HI)
                             self->on_passband(dr.lo, dr.hi + dhz, false);
                         else
                             self->on_passband(dr.lo + dhz, dr.hi + dhz, true);
                     }),
                     this);
    g_signal_connect(d, "drag-end",
                     G_CALLBACK(+[](GtkGestureDrag *, double, double, gpointer data) {
                         auto *self = static_cast<Scope *>(data);
                         if (self->drag_ && !self->drag_->moved) {
                             if (self->drag_->grab == Grab::SPOT) {
                                 if (const auto i = self->spot_at(self->drag_->x, self->drag_->y);
                                     i && self->on_spot)
                                     self->on_spot(*i);
                             } else if (self->drag_->grab == Grab::SHIFT) {
                                 // the shift strip does not tune; double-click it to reset
                                 const int64_t now = g_get_monotonic_time();
                                 int dbl_ms = 400;
                                 g_object_get(gtk_widget_get_settings(self->widget),
                                              "gtk-double-click-time", &dbl_ms, nullptr);
                                 if (now - self->handle_click_t_ < int64_t(dbl_ms) * 1000) {
                                     self->handle_click_t_ = 0;
                                     if (self->on_passband_reset)
                                         self->on_passband_reset();
                                 } else {
                                     self->handle_click_t_ = now;
                                 }
                             } else {
                                 const double w = std::max(1, gtk_widget_get_width(self->widget));
                                 self->on_tune_(
                                     double(self->center) + (self->drag_->x / w - 0.5) * self->rate,
                                     true);
                             }
                         }
                         self->drag_.reset();
                     }),
                     this);
    gtk_widget_add_controller(widget, GTK_EVENT_CONTROLLER(d));
    GtkGesture *rc = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(rc), GDK_BUTTON_SECONDARY);
    g_signal_connect(rc, "pressed",
                     G_CALLBACK(+[](GtkGestureClick *, int, double x, double, gpointer data) {
                         auto *self = static_cast<Scope *>(data);
                         const double w = std::max(1, gtk_widget_get_width(self->widget));
                         if (self->on_tune_other)
                             self->on_tune_other(double(self->center) + (x / w - 0.5) * self->rate);
                     }),
                     this);
    gtk_widget_add_controller(widget, GTK_EVENT_CONTROLLER(rc));
    // show what a drag would do: resize an edge, shift the passband, or pan
    GtkEventController *mo = gtk_event_controller_motion_new();
    g_signal_connect(mo, "motion",
                     G_CALLBACK(+[](GtkEventControllerMotion *, double x, double y, gpointer data) {
                         auto *self = static_cast<Scope *>(data);
                         if (self->drag_)
                             return;
                         const Grab g = self->grab_at(x, y);
                         gtk_widget_set_cursor_from_name(
                             self->widget, g == Grab::LO || g == Grab::HI ? "col-resize"
                                           : g == Grab::SHIFT             ? "grab"
                                           : g == Grab::SPOT              ? "pointer"
                                                                          : nullptr);
                     }),
                     this);
    gtk_widget_add_controller(widget, mo);
}

// ---- data

void Scope::clear()
{
    avg_.reset();
    db.reset();
    peak.reset();
    std::fill(wf_.begin(), wf_.end(), 0);
    queue_draw();
}

void Scope::push(const std::vector<float> &power)
{
    const size_t group = power.size() / BINS;
    if (!group)
        return;
    std::vector<double> p(BINS);
    for (int i = 0; i < BINS; ++i)
        p[i] = *std::max_element(power.begin() + i * group, power.begin() + (i + 1) * group);
    if (!avg_) {
        avg_ = p;
    } else {
        for (int i = 0; i < BINS; ++i)
            (*avg_)[i] += std::clamp(avg, 0.05, 1.0) * (p[i] - (*avg_)[i]);
    }
    std::vector<double> level(BINS);
    for (int i = 0; i < BINS; ++i)
        level[i] = 10 * std::log10((*avg_)[i] + 1e-20);
    if (auto_floor || !db) {
        const double noise = percentile(level, 50);
        floor += (db && !snap_floor_ ? 0.05 : 1.0) * (noise - floor);
        snap_floor_ = false;
    }
    // peak hold: each bin keeps its highest level, falling back at PEAK_DECAY
    const int64_t now = g_get_monotonic_time();
    if (!peak) {
        peak = level;
    } else {
        const double fall = PEAK_DECAY * std::min(1.0, (now - peak_t_) / 1e6);
        for (int i = 0; i < BINS; ++i)
            (*peak)[i] = std::max(level[i], (*peak)[i] - fall);
    }
    peak_t_ = now;
    db = std::move(level);
    if (++tick_ % 2 == 0) {
        std::memmove(wf_.data() + BINS, wf_.data(), size_t(WF_ROWS - 1) * BINS * sizeof(uint32_t));
        for (int i = 0; i < BINS; ++i) {
            const double v = ((*db)[i] - (floor - WF_BELOW)) * (255 / 60.0);
            wf_[i] = lut_[size_t(std::max(0.0, std::min(255.0, v)))];
        }
        queue_draw();
    }
}

void Scope::retune(int64_t new_center)
{
    frac_ += double(new_center - center) * BINS / rate;
    center = new_center;
    const long n = std::lrint(frac_);
    if (n == 0)
        return;
    frac_ -= n;
    const size_t k = size_t(std::labs(n));
    if (k >= size_t(BINS)) {
        std::fill(wf_.begin(), wf_.end(), 0);
        avg_.reset();
        peak.reset();
        return;
    }
    const size_t keep = BINS - k;
    for (int row = 0; row < WF_ROWS; ++row) {
        uint32_t *r = wf_.data() + size_t(row) * BINS;
        if (n > 0) {
            std::memmove(r, r + k, keep * sizeof(uint32_t));
            std::fill(r + keep, r + BINS, 0);
        } else {
            std::memmove(r + k, r, keep * sizeof(uint32_t));
            std::fill(r, r + k, 0);
        }
    }
    if (avg_) {
        double *a = avg_->data();
        if (n > 0)
            std::memmove(a, a + k, keep * sizeof(double));
        else
            std::memmove(a + k, a, keep * sizeof(double));
    }
    if (peak) {
        double *a = peak->data();
        if (n > 0) {
            std::memmove(a, a + k, keep * sizeof(double));
            std::fill(a + keep, a + BINS, -300.0);
        } else {
            std::memmove(a + k, a, keep * sizeof(double));
            std::fill(a, a + k, -300.0);
        }
    }
}

// ---- input

double Scope::hz_per_px() const
{
    return double(rate) / std::max(1, gtk_widget_get_width(widget));
}

/// What a press at (x, y) would grab: a passband edge anywhere in the spectrum,
/// the shift strip along the top of the passband, or else the whole display.
std::optional<size_t> Scope::spot_at(double x, double y) const
{
    for (auto f = flags_.rbegin(); f != flags_.rend(); ++f)
        if (f->x0 <= x && x <= f->x1 && f->y0 <= y && y <= f->y1)
            return f->index;
    return std::nullopt;
}

Scope::Grab Scope::grab_at(double x, double y) const
{
    if (on_spot && spot_at(x, y))
        return Grab::SPOT;
    if (!on_passband || y < 0 || y >= spec_h_)
        return Grab::PAN;
    const double w = std::max(1, gtk_widget_get_width(widget));
    const double x0 = (double(mark + pass_lo) / rate + 0.5) * w;
    const double x1 = (double(mark + pass_hi) / rate + 0.5) * w;
    const double tol = 5;
    if (y < HANDLE_H && x > x0 + 2 && x < x1 - 2 && x1 - x0 > 3 * tol)
        return Grab::SHIFT;
    const double d0 = std::fabs(x - x0), d1 = std::fabs(x - x1);
    if (std::min(d0, d1) <= tol)
        return d0 < d1 || (d0 == d1 && x < x0) ? Grab::LO : Grab::HI;
    if (y < HANDLE_H && x > x0 && x < x1)  // too narrow for a separate strip
        return Grab::SHIFT;
    return Grab::PAN;
}

// ---- drawing

void Scope::draw(cairo_t *cr, int w, int h)
{
    const int scale_h = 18;
    const int spec_h = std::max(40, int((h - scale_h) * 0.42));
    const int wf_y = spec_h + scale_h;
    spec_h_ = spec_h;
    cairo_set_source_rgb(cr, 0.012, 0.03, 0.07);
    cairo_rectangle(cr, 0, 0, w, spec_h);
    cairo_fill(cr);

    auto fx = [&](double off) { return (off / rate + 0.5) * w; };
    auto fabs_x = [&](double f) { return fx(f - double(center)); };   // absolute Hz to x

    // outside the amateur bands: a faint red wash over the spectrum
    if (!band_plan.empty()) {
        std::vector<std::pair<double, double>> in;      // band spans on screen, sorted
        for (const PlanSegment &sgm : band_plan)
            if (sgm.kind == PlanSegment::BAND)
                in.emplace_back(std::max(0.0, fabs_x(sgm.lo)), std::min(double(w), fabs_x(sgm.hi)));
        std::sort(in.begin(), in.end());
        cairo_set_source_rgba(cr, 0.6, 0.08, 0.08, 0.16);
        double x = 0;
        for (const auto &[a, b] : in) {
            if (a > x)
                cairo_rectangle(cr, x, 0, a - x, spec_h);
            x = std::max(x, b);
        }
        if (x < w)
            cairo_rectangle(cr, x, 0, w - x, spec_h);
        cairo_fill(cr);
    }

    // frequency grid and labels
    double step = 2e5;
    for (double s : {1e3, 2e3, 5e3, 1e4, 2e4, 5e4, 1e5, 2e5})
        if (rate / s <= std::max(4.0, w / 110.0)) {
            step = s;
            break;
        }
    const double lo = double(center) - rate / 2.0, hi = double(center) + rate / 2.0;
    cairo_set_source_rgb(cr, 0.05, 0.06, 0.08);
    cairo_rectangle(cr, 0, spec_h, w, scale_h);
    cairo_fill(cr);
    font(cr, 10, false);
    cairo_set_line_width(cr, 1);
    for (double f = std::ceil(lo / step) * step; f < hi; f += step) {
        const double x = std::nearbyint(fx(f - double(center))) + 0.5;
        cairo_set_source_rgba(cr, 0.5, 0.65, 0.9, 0.16);
        cairo_move_to(cr, x, 0);
        cairo_line_to(cr, x, spec_h);
        cairo_stroke(cr);
        if (28 < x && x < w - 28) {
            cairo_set_source_rgb(cr, 0.62, 0.69, 0.78);
            text(cr, fmt("%.3f", f / 1e6), x, spec_h + 13, 0.5);
        }
    }

    // band plan: sub-band bars along the bottom of the scale, band edges in red
    const double hz_lo = double(center) - rate / 2.0, hz_hi = double(center) + rate / 2.0;
    for (int pass = 0; pass < 2; ++pass)
        for (const PlanSegment &sgm : band_plan) {
            if ((sgm.kind == PlanSegment::BAND) != (pass == 0) || sgm.hi < hz_lo || sgm.lo > hz_hi)
                continue;
            switch (sgm.kind) {
            case PlanSegment::BAND: cairo_set_source_rgba(cr, 0.6, 0.65, 0.72, 0.45); break;
            case PlanSegment::CW: cairo_set_source_rgba(cr, 1.0, 0.72, 0.25, 0.8); break;
            case PlanSegment::DIGI: cairo_set_source_rgba(cr, 0.3, 0.88, 0.55, 0.8); break;
            case PlanSegment::PHONE: cairo_set_source_rgba(cr, 0.82, 0.45, 1.0, 0.8); break;
            }
            const double a = std::max(0.0, fabs_x(sgm.lo)), b = std::min(double(w), fabs_x(sgm.hi));
            cairo_rectangle(cr, a, spec_h + scale_h - 3, std::max(1.0, b - a), 3);
            cairo_fill(cr);
        }
    cairo_set_source_rgba(cr, 1.0, 0.25, 0.2, 0.7);
    for (const PlanSegment &sgm : band_plan) {
        if (sgm.kind != PlanSegment::BAND)
            continue;
        for (double e : {sgm.lo, sgm.hi})
            if (hz_lo <= e && e <= hz_hi) {
                const double x = std::nearbyint(fabs_x(e)) + 0.5;
                cairo_move_to(cr, x, 0);
                cairo_line_to(cr, x, spec_h + scale_h);
            }
    }
    cairo_stroke(cr);

    // dB grid
    const double top = floor + 62, bottom = floor - 8;
    auto fy = [&](double level) { return spec_h * (top - level) / (top - bottom); };
    for (double g = std::ceil(bottom / 10) * 10; g < top; g += 10) {
        const double y = std::nearbyint(fy(g)) + 0.5;
        cairo_set_source_rgba(cr, 0.5, 0.65, 0.9, 0.13);
        cairo_move_to(cr, 0, y);
        cairo_line_to(cr, w, y);
        cairo_stroke(cr);
        cairo_set_source_rgba(cr, 0.6, 0.68, 0.78, 0.7);
        text(cr, fmt("%d", int(g)), 3, y - 2);
    }

    // receiver passband
    const double x0 = fx(mark + pass_lo), x1 = fx(mark + pass_hi);
    cairo_set_source_rgba(cr, 0.35, 0.6, 1.0, 0.22);
    cairo_rectangle(cr, x0, 0, std::max(2.0, x1 - x0), spec_h);
    cairo_fill(cr);
    if (on_passband) {                     // the shift strip and draggable edges
        cairo_set_source_rgba(cr, 0.45, 0.7, 1.0, 0.35);
        cairo_rectangle(cr, x0, 0, std::max(2.0, x1 - x0), HANDLE_H);
        cairo_fill(cr);
        cairo_set_source_rgba(cr, 0.6, 0.8, 1.0, 0.55);
        for (double e : {x0, x1}) {
            cairo_move_to(cr, std::nearbyint(e) + 0.5, 0);
            cairo_line_to(cr, std::nearbyint(e) + 0.5, spec_h);
        }
        cairo_stroke(cr);
    }

    // spectrum trace
    if (live && db) {
        cairo_move_to(cr, 0, spec_h);
        for (int i = 0; i < BINS; ++i)
            cairo_line_to(cr, (i + 0.5) * (double(w) / BINS),
                          std::max(0.0, std::min(double(spec_h), fy((*db)[i]))));
        cairo_line_to(cr, w, spec_h);
        cairo_close_path(cr);
        cairo_pattern_t *grad = cairo_pattern_create_linear(0, 0, 0, spec_h);
        cairo_pattern_add_color_stop_rgba(grad, 0, 0.45, 0.75, 1.0, 0.85);
        cairo_pattern_add_color_stop_rgba(grad, 1, 0.05, 0.25, 0.7, 0.35);
        cairo_set_source(cr, grad);
        cairo_pattern_destroy(grad);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 0.85, 0.93, 1.0);
        cairo_set_line_width(cr, 1);
        cairo_stroke(cr);
    }

    // peak hold: a thin line above the trace
    if (live && peak_hold && peak) {
        for (int i = 0; i < BINS; ++i) {
            const double y = std::max(0.0, std::min(double(spec_h), fy((*peak)[i])));
            if (i == 0)
                cairo_move_to(cr, 0.5 * (double(w) / BINS), y);
            else
                cairo_line_to(cr, (i + 0.5) * (double(w) / BINS), y);
        }
        cairo_set_source_rgba(cr, 1.0, 0.78, 0.3, 0.55);
        cairo_set_line_width(cr, 1);
        cairo_stroke(cr);
    }

    // waterfall
    const int wf_h = h - wf_y;
    if (wf_h > 4) {
        cairo_save(cr);
        cairo_rectangle(cr, 0, wf_y, w, wf_h);
        cairo_clip(cr);
        cairo_translate(cr, 0, wf_y);
        cairo_scale(cr, double(w) / BINS, double(wf_h) / WF_ROWS);
        // GTK records the draw, so hand cairo its own copy of the pixels
        cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_RGB24, BINS, WF_ROWS);
        if (cairo_surface_status(surf) == CAIRO_STATUS_SUCCESS) {
            cairo_surface_flush(surf);
            unsigned char *data = cairo_image_surface_get_data(surf);
            const int stride = cairo_image_surface_get_stride(surf);
            for (int row = 0; row < WF_ROWS; ++row)
                std::memcpy(data + size_t(row) * stride, wf_.data() + size_t(row) * BINS,
                            BINS * sizeof(uint32_t));
            cairo_surface_mark_dirty(surf);
            cairo_set_source_surface(cr, surf, 0, 0);
            cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
            cairo_paint(cr);
        }
        cairo_surface_destroy(surf);
        cairo_restore(cr);
    }

    // the other VFO: a dashed passband and marker, red when it is the transmit frequency
    if (other_mark && std::abs(*other_mark) < rate / 2) {
        const double r = split ? 1.0 : 0.55, g = split ? 0.45 : 0.75, b = split ? 0.3 : 1.0;
        const double o0 = fx(*other_mark + other_lo), o1 = fx(*other_mark + other_hi);
        const double dash[] = {4.0, 3.0};
        cairo_save(cr);
        cairo_set_dash(cr, dash, 2, 0);
        cairo_set_line_width(cr, 1);
        cairo_set_source_rgba(cr, r, g, b, split ? 0.12 : 0.06);
        cairo_rectangle(cr, o0, 0, std::max(2.0, o1 - o0), spec_h);
        cairo_fill(cr);
        cairo_set_source_rgba(cr, r, g, b, 0.75);
        cairo_rectangle(cr, std::nearbyint(o0) + 0.5, 0.5, std::max(2.0, std::nearbyint(o1 - o0)),
                        spec_h - 1);
        cairo_stroke(cr);
        const double ox = std::nearbyint(fx(*other_mark)) + 0.5;
        cairo_set_source_rgba(cr, r, g, b, 0.5);
        cairo_move_to(cr, ox, wf_y);
        cairo_line_to(cr, ox, h);
        cairo_stroke(cr);
        cairo_restore(cr);
        font(cr, 10);
        cairo_set_source_rgba(cr, r, g, b, 0.95);
        text(cr, other_label, ox, spec_h - 4, 0.5);
    }

    // tuned frequency marker
    const double cx = std::nearbyint(fx(mark)) + 0.5;
    cairo_set_source_rgba(cr, 1.0, 0.3, 0.25, 0.95);
    cairo_set_line_width(cr, 1);
    cairo_move_to(cr, cx, 0);
    cairo_line_to(cr, cx, spec_h);
    cairo_stroke(cr);
    cairo_set_source_rgba(cr, 1.0, 0.3, 0.25, 0.35);
    cairo_move_to(cr, cx, wf_y);
    cairo_line_to(cr, cx, h);
    cairo_stroke(cr);

    // CW: the zero-beat marker, dashed, with the pitch a signal there makes
    if (cw_pitch) {
        const double dash[] = {3.0, 3.0};
        cairo_save(cr);
        cairo_set_dash(cr, dash, 2, 0);
        cairo_set_source_rgba(cr, 1.0, 0.82, 0.35, 0.9);
        cairo_move_to(cr, cx, HANDLE_H);
        cairo_line_to(cr, cx, spec_h);
        cairo_move_to(cr, cx, wf_y);
        cairo_line_to(cr, cx, h);
        cairo_stroke(cr);
        cairo_restore(cr);
        font(cr, 10);
        const std::string pitch = fmt("%d Hz", *cw_pitch);
        const double right = std::max(x1, cx) + 4;     // beside the passband, else its left
        const double pw = advance(cr, pitch);
        const double px = right + pw < w - 2 ? right : std::min(x0, cx) - 4 - pw;
        cairo_set_source_rgba(cr, 0, 0, 0, 0.55);
        cairo_rectangle(cr, px - 2, HANDLE_H + 2, pw + 4, 14);
        cairo_fill(cr);
        cairo_set_source_rgba(cr, 1.0, 0.82, 0.35, 0.95);
        text(cr, pitch, px, HANDLE_H + 13);
    }

    draw_spots(cr, w, spec_h);

    // cursor frequency readout, or what a spot flag under the pointer is
    const std::optional<size_t> over =
        pointer_.px && pointer_.py ? spot_at(*pointer_.px, *pointer_.py) : std::nullopt;
    if (pointer_.px && (live || over)) {
        font(cr, 11);
        const double f = double(center) + (*pointer_.px / w - 0.5) * rate;
        std::string label = fmt("%.3f kHz", f / 1e3);
        if (over) {
            const ScopeSpot &sp = spots[*over];
            label = sp.call + "  " + fmt("%.1f", sp.freq / 1e3) + (sp.info.empty() ? "" : "  " + sp.info);
        } else if (!band_plan.empty()) {          // which part of the band plan it is in
            const char *where = "OUT OF BAND";
            for (const PlanSegment &sgm : band_plan)
                if (sgm.lo <= f && f < sgm.hi) {
                    if (sgm.kind == PlanSegment::BAND && std::strcmp(where, "OUT OF BAND") == 0)
                        where = "";
                    else if (sgm.kind == PlanSegment::CW)
                        where = "CW";
                    else if (sgm.kind == PlanSegment::DIGI)
                        where = "DIGI";
                    else if (sgm.kind == PlanSegment::PHONE)
                        where = "PHONE";
                }
            if (*where)
                label += std::string("  ") + where;
        }
        const double tw = advance(cr, label);
        const double tx = std::max(2.0, std::min(*pointer_.px + 10, w - tw - 8));
        const double ty = over ? std::min(spec_h - 20.0, *pointer_.py + 14) : 4.0;
        cairo_save(cr);
        cairo_translate(cr, 0, ty - 4);
        cairo_set_source_rgba(cr, 0, 0, 0, over ? 0.85 : 0.7);
        cairo_rectangle(cr, tx - 4, 4, tw + 8, 17);
        cairo_fill(cr);
        cairo_set_source_rgb(cr, 1.0, 0.85, 0.3);
        text(cr, label, tx, 17);
        cairo_restore(cr);
    }

    if (!live) {
        font(cr, 15);
        cairo_set_source_rgba(cr, 0.7, 0.76, 0.84, 0.8);
        text(cr, message, w / 2.0, spec_h / 2.0, 0.5);
    }
}

/// Spots: a flag with the callsign along the top of the spectrum, in up to
/// three rows so neighbours do not cover each other, on a faint pole down to
/// the frequency. Spots that do not fit get the pole only.
void Scope::draw_spots(cairo_t *cr, int w, int spec_h)
{
    flags_.clear();
    if (spots.empty())
        return;
    std::vector<size_t> order;
    const double lo = double(center) - rate / 2.0, hi = double(center) + rate / 2.0;
    for (size_t i = 0; i < spots.size(); ++i)
        if (lo <= spots[i].freq && spots[i].freq <= hi)
            order.push_back(i);
    std::sort(order.begin(), order.end(),
              [&](size_t a, size_t b) { return spots[a].freq < spots[b].freq; });
    constexpr int ROWS = 3, FLAG_H = 13;
    double row_end[ROWS];
    std::fill(std::begin(row_end), std::end(row_end), -1e9);
    font(cr, 9);
    cairo_set_line_width(cr, 1);
    const std::optional<size_t> hover =
        pointer_.px && pointer_.py ? spot_at(*pointer_.px, *pointer_.py) : std::nullopt;
    for (size_t i : order) {
        const ScopeSpot &sp = spots[i];
        const double x = std::nearbyint((sp.freq - double(center)) / rate * w + w / 2.0) + 0.5;
        const double tw = advance(cr, sp.call) + 6;
        const double r = sp.pota ? 0.3 : 1.0, g = sp.pota ? 0.88 : 0.68, b = sp.pota ? 0.5 : 0.25;
        int row = -1;
        for (int k = 0; k < ROWS && row < 0; ++k)
            if (x > row_end[k] + 2 && x + tw < w)
                row = k;
        const double y0 = HANDLE_H + 3 + (row < 0 ? 0 : row) * (FLAG_H + 2);
        cairo_set_source_rgba(cr, r, g, b, 0.35);
        cairo_move_to(cr, x, row < 0 ? HANDLE_H + 3 : y0 + FLAG_H);
        cairo_line_to(cr, x, spec_h);
        cairo_stroke(cr);
        if (row < 0)
            continue;
        row_end[row] = x + tw;
        const bool lit = hover && *hover == i;
        cairo_set_source_rgba(cr, r * 0.25, g * 0.25, b * 0.25, 0.9);
        cairo_rectangle(cr, x, y0, tw, FLAG_H);
        cairo_fill(cr);
        cairo_set_source_rgba(cr, r, g, b, lit ? 1.0 : 0.85);
        cairo_rectangle(cr, x, y0, tw, FLAG_H);
        if (lit)
            cairo_fill(cr);
        else
            cairo_stroke(cr);
        cairo_set_source_rgb(cr, lit ? 0.0 : r, lit ? 0.0 : g, lit ? 0.0 : b);
        text(cr, sp.call, x + 3, y0 + FLAG_H - 3);
        flags_.push_back({x, y0, x + tw, y0 + FLAG_H, i});
    }
}

}  // namespace rigface
