// Rigface: the window. The operating logic is in core.cpp.
#include "app.h"

#include <algorithm>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <unistd.h>
#ifdef __APPLE__
#include <sys/stat.h>
#endif

#ifndef _WIN32
#include <glib-unix.h>
#endif

#include "protocol.h"
#include "qmx.h"
#include "style_css.h"
#if __has_include("version.h")
#include "version.h"                      // the Makefile's, from packaging/version.sh
#endif
#ifndef RIGFACE_VERSION
#define RIGFACE_VERSION ""
#endif

namespace rigface {

namespace {

void set_class(GtkWidget *w, const char *name, bool on)
{
    if (on)
        gtk_widget_add_css_class(w, name);
    else
        gtk_widget_remove_css_class(w, name);
}

void set_label(GtkWidget *label, const std::string &text)
{
    gtk_label_set_label(GTK_LABEL(label), text.c_str());
}

GtkWidget *new_label(const char *text, const char *css, float xalign = 0.5f)
{
    GtkWidget *l = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(l), xalign);
    gtk_widget_add_css_class(l, css);
    return l;
}

GtkWidget *badge(const char *text, const char *extra = nullptr)
{
    GtkWidget *l = new_label(text, "badge");
    if (extra)
        gtk_widget_add_css_class(l, extra);
    return l;
}

GtkWidget *row(GtkWidget *parent, const char *caption)
{
    GtkWidget *r = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_append(GTK_BOX(r), new_label(caption, "rowcap", 0.0f));
    gtk_box_append(GTK_BOX(parent), r);
    return r;
}

// ---- signal handlers carrying a std::function -----------------------------------

using Fn = std::function<void()>;

void call_fn(GtkWidget *, gpointer data)
{
    (*static_cast<Fn *>(data))();
}

void free_fn(gpointer data, GClosure *)
{
    delete static_cast<Fn *>(data);
}

/// Connect a (widget, user_data) signal such as "clicked" to fn.
void on_signal(gpointer object, const char *signal, Fn fn)
{
    g_signal_connect_data(object, signal, G_CALLBACK(call_fn), new Fn(std::move(fn)), free_fn,
                          GConnectFlags(0));
}

/// Scrolling over a widget: fn(+1) a click up, fn(-1) a click down.
void on_scroll(GtkWidget *widget, std::function<void(int)> fn)
{
    using Step = std::function<void(int)>;
    GtkEventController *c = gtk_event_controller_scroll_new(GtkEventControllerScrollFlags(
        GTK_EVENT_CONTROLLER_SCROLL_VERTICAL | GTK_EVENT_CONTROLLER_SCROLL_DISCRETE));
    g_signal_connect_data(c, "scroll",
                          G_CALLBACK(+[](GtkEventControllerScroll *, double, double dy, gpointer p) -> gboolean {
                              if (dy != 0)
                                  (*static_cast<Step *>(p))(dy < 0 ? 1 : -1);
                              return TRUE;
                          }),
                          new Step(std::move(fn)),
                          +[](gpointer p, GClosure *) { delete static_cast<Step *>(p); },
                          GConnectFlags(0));
    gtk_widget_add_controller(widget, c);
}

gboolean run_idle(gpointer data)
{
    (*static_cast<Fn *>(data))();
    return G_SOURCE_REMOVE;
}

void free_idle(gpointer data)
{
    delete static_cast<Fn *>(data);
}

/// Run fn on the GTK thread. Any thread.
void post_to_gtk(Fn fn)
{
    g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, run_idle, new Fn(std::move(fn)), free_idle);
}

gboolean key_pressed(GtkEventControllerKey *, guint keyval, guint, GdkModifierType state,
                     gpointer data)
{
    return static_cast<Panel *>(data)->on_key(keyval, state);
}

#ifdef __APPLE__
/// In Rigface.app as packaging/build-macapp.sh makes it, GTK, GStreamer and
/// GIO are the copies inside the bundle. Point each at its files there, and
/// away from any installed on this Mac (Homebrew's are built against other
/// copies of the same libraries, and two GLibs in one process do not mix).
/// Does nothing for a program run from the build directory.
void use_bundle()
{
    const std::string dir = exe_dir();
    const std::string tail = "/Contents/MacOS/";
    if (dir.size() < tail.size() || dir.compare(dir.size() - tail.size(), tail.size(), tail) != 0)
        return;
    const std::string res = dir.substr(0, dir.size() - 6) + "Resources";
    if (access((res + "/lib/gstreamer-1.0").c_str(), R_OK) != 0)
        return;
    auto set = [](const char *name, const std::string &value) { setenv(name, value.c_str(), 1); };
    // GStreamer: only the bundled plugins, read in this process (no scanner
    // program to ship), their list kept in the user's cache
    for (const char *name : {"GST_PLUGIN_PATH", "GST_PLUGIN_PATH_1_0", "GST_PLUGIN_SYSTEM_PATH",
                             "GST_PLUGIN_SCANNER", "GST_PLUGIN_SCANNER_1_0", "GST_REGISTRY",
                             "GTK_PATH", "GTK_THEME", "GIO_EXTRA_MODULES"})
        unsetenv(name);
    set("GST_PLUGIN_SYSTEM_PATH_1_0", res + "/lib/gstreamer-1.0");
    set("GST_REGISTRY_FORK", "no");
    if (const char *home = getenv("HOME")) {
        const std::string cache = std::string(home) + "/Library/Caches/io.github.rigface";
        mkdir(cache.c_str(), 0755);
        set("GST_REGISTRY_1_0", cache + "/gst-registry.bin");
    }
    set("GIO_MODULE_DIR", res + "/lib/gio/modules");
    set("GSETTINGS_SCHEMA_DIR", res + "/share/glib-2.0/schemas");
    set("GDK_PIXBUF_MODULE_FILE", res + "/lib/gdk-pixbuf-2.0/loaders.cache");
    set("GTK_EXE_PREFIX", res);
    set("GTK_DATA_PREFIX", res);
    set("XDG_DATA_DIRS", res + "/share");
    // the certificate authorities for the POTA feed (see https_get)
    if (access((res + "/etc/cert.pem").c_str(), R_OK) == 0)
        set("RIGFACE_CA_FILE", res + "/etc/cert.pem");
}
#endif

#ifdef _WIN32
/// In the folder packaging/build-winzip.sh makes, GTK, GStreamer and GIO find
/// their files next to their DLLs by themselves. What is left is to keep
/// GStreamer off another copy's plugins that the environment may name, and to
/// give it a list of plugins of its own (the default one is shared by every
/// program built this way). Does nothing for a program run from the build
/// directory.
void use_bundle()
{
    const std::string plugins = exe_dir() + "lib\\gstreamer-1.0";
    if (!g_file_test(plugins.c_str(), G_FILE_TEST_IS_DIR))
        return;
    for (const char *name : {"GST_PLUGIN_PATH", "GST_PLUGIN_PATH_1_0", "GST_PLUGIN_SYSTEM_PATH",
                             "GST_REGISTRY", "GTK_PATH", "GTK_THEME", "GIO_EXTRA_MODULES"})
        g_unsetenv(name);
    g_setenv("GST_PLUGIN_SYSTEM_PATH_1_0", plugins.c_str(), TRUE);
    const std::string cache = std::string(g_get_user_cache_dir()) + "\\rigface";
    g_mkdir_with_parents(cache.c_str(), 0755);
    g_setenv("GST_REGISTRY_1_0", (cache + "\\gst-registry.bin").c_str(), TRUE);
}
#endif

}  // namespace

// ---- construction -------------------------------------------------------------------

Panel::Panel(GtkApplication *app_, const Args &args_) : PanelCore(args_, post_to_gtk), app(app_)
{
    shown_addr_ = cfg["radio"].str();
    build();
    tick_id_ = g_timeout_add(
        33, +[](gpointer p) -> gboolean { return static_cast<Panel *>(p)->tick(); }, this);
    start();
}

Panel::~Panel()
{
    on_close();
}

Key &Panel::band_key(const std::string &name)
{
    for (auto &[n, k] : band_keys)
        if (n == name)
            return k;
    return band_keys.front().second;
}

Key &Panel::mode_key(Mode m)
{
    for (auto &[mode, k] : mode_keys)
        if (mode == m)
            return k;
    return mode_keys.front().second;
}

Key Panel::key(const std::string &label, std::function<void()> cb, const char *cap,
               std::initializer_list<const char *> classes)
{
    Key k;
    k.button = gtk_button_new();
    gtk_widget_set_focusable(k.button, FALSE);
    gtk_widget_add_css_class(k.button, "key");
    for (const char *c : classes)
        gtk_widget_add_css_class(k.button, c);
    if (cap) {
        GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(box), new_label(cap, "cap"));
        k.value = new_label(label.c_str(), "val");
        gtk_box_append(GTK_BOX(box), k.value);
        gtk_button_set_child(GTK_BUTTON(k.button), box);
    } else {
        gtk_button_set_label(GTK_BUTTON(k.button), label.c_str());
    }
    on_signal(k.button, "clicked", std::move(cb));
    gtk_widget_set_hexpand(k.button, TRUE);
    return k;
}

void Panel::build()
{
    GtkCssProvider *prov = gtk_css_provider_new();
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS       // the replacement needs GTK 4.12
    gtk_css_provider_load_from_data(prov, STYLE_CSS, -1);
    G_GNUC_END_IGNORE_DEPRECATIONS
    gtk_style_context_add_provider_for_display(gdk_display_get_default(),
                                               GTK_STYLE_PROVIDER(prov),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(prov);

    // The dark variant of whatever theme the desktop uses. GTK 4.20 deprecated
    // this switch for gtk-interface-color-scheme, but setting that one makes
    // GTK (4.22 still) parse the theme again after dropping the theme's own
    // resources: with Ubuntu's Yaru every import then fails, and switches,
    // drop-downs and tooltips are left without any style, the switches invisible.
    g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", TRUE, nullptr);

    win = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(win), RIGFACE_VERSION[0] ? "Rigface " RIGFACE_VERSION : "Rigface");
    gtk_widget_add_css_class(win, "rb");
    gtk_window_set_default_size(GTK_WINDOW(win), 1120, 720);
    g_signal_connect(win, "close-request", G_CALLBACK(+[](GtkWindow *, gpointer p) -> gboolean {
                         static_cast<Panel *>(p)->on_close();
                         return FALSE;
                     }),
                     this);
    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(key_pressed), this);
    gtk_widget_add_controller(win, keys);

    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_margin_top(root, 10);
    gtk_widget_set_margin_bottom(root, 10);
    gtk_widget_set_margin_start(root, 10);
    gtk_widget_set_margin_end(root, 10);
    gtk_window_set_child(GTK_WINDOW(win), root);

    // --- bezel strip: brand, connection ---
    GtkWidget *bezel = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_add_css_class(bezel, "bezel");
    gtk_box_append(GTK_BOX(bezel), new_label("RIGFACE", "brand"));
    // the version on the panel itself: a title bar is not always there to read it from
    version_label = new_label(RIGFACE_VERSION[0] ? "v" RIGFACE_VERSION : "", "status");
    gtk_widget_set_tooltip_text(version_label, "Rigface version");
    gtk_widget_set_visible(version_label, RIGFACE_VERSION[0] != 0);
    gtk_box_append(GTK_BOX(bezel), version_label);
    status_label = new_label("", "status", 0.0f);
    gtk_widget_set_hexpand(status_label, TRUE);
    gtk_box_append(GTK_BOX(bezel), status_label);
    gtk_box_append(GTK_BOX(bezel), build_conn_menu());
    gtk_box_append(GTK_BOX(root), bezel);

    // --- the QMX's SWR protection: a banner until it is reset ---
    swr_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_add_css_class(swr_bar, "alarm");
    GtkWidget *swr_text = new_label("SWR PROTECTION TRIPPED — the QMX will not transmit. "
                                    "Check the antenna, then reset.", "alarmtext", 0.0f);
    gtk_widget_set_hexpand(swr_text, TRUE);
    gtk_box_append(GTK_BOX(swr_bar), swr_text);
    GtkWidget *swr_reset = gtk_button_new_with_label("RESET");
    gtk_widget_add_css_class(swr_reset, "key");
    gtk_widget_set_focusable(swr_reset, FALSE);
    on_signal(swr_reset, "clicked", [this] { reset_swr(); });
    gtk_box_append(GTK_BOX(swr_bar), swr_reset);
    gtk_widget_set_visible(swr_bar, FALSE);
    gtk_box_append(GTK_BOX(root), swr_bar);

    // --- the "LCD" ---
    GtkWidget *screen = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class(screen, "screen");
    gtk_widget_set_vexpand(screen, TRUE);
    gtk_box_append(GTK_BOX(root), screen);

    GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    b_trx = badge("RX", "rx");
    b_mode = badge("USB", "mode");
    b_fil = badge("");
    b_agc = badge("");
    b_gain = badge("");
    b_ovf = badge("OVF", "off");
    b_split = badge("SPLIT", "warn");
    b_nb = badge("NB");
    b_nr = badge("NR");
    b_anf = badge("ANF");
    b_apf = badge("APF");
    b_rit = badge("RIT", "warn");
    gtk_widget_set_visible(b_rit, FALSE);
    b_xit = badge("XIT", "warn");
    gtk_widget_set_visible(b_xit, FALSE);
    b_sub = badge("SUB");
    b_sql = badge("SQL");
    b_comp = badge("COMP");
    b_xvtr = badge("XVTR", "warn");
    gtk_widget_set_visible(b_xvtr, FALSE);
    for (GtkWidget *b : {b_trx, b_mode, b_xvtr, b_fil, b_agc, b_gain, b_split, b_sub, b_rit, b_xit, b_nb, b_nr,
                         b_anf, b_apf, b_sql, b_comp, b_ovf})
        gtk_box_append(GTK_BOX(top), b);
    clock = new_label("", "clock", 1.0f);
    gtk_widget_set_hexpand(clock, TRUE);
    gtk_box_append(GTK_BOX(top), clock);
    gtk_box_append(GTK_BOX(screen), top);

    GtkWidget *mid = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_valign(vbox, GTK_ALIGN_CENTER);
    vfo_label = new_label("VFO A", "vfo", 0.0f);
    sub_label = new_label("", "sub", 0.0f);
    gtk_box_append(GTK_BOX(vbox), vfo_label);
    gtk_box_append(GTK_BOX(vbox), sub_label);
    gtk_box_append(GTK_BOX(mid), vbox);
    freq = std::make_unique<FreqDisplay>(
        [this](std::optional<int64_t> delta, int steps) { on_digit_tune(delta, steps); });
    gtk_box_append(GTK_BOX(mid), freq->widget);
    meter = std::make_unique<Meter>();
    txscope = std::make_unique<TxScope>();
    GtkWidget *meters = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_valign(meters, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(meters), meter->widget);
    gtk_box_append(GTK_BOX(meters), txscope->widget);
    gtk_box_append(GTK_BOX(mid), meters);
    gtk_box_append(GTK_BOX(screen), mid);

    scope = std::make_unique<Scope>([this](double f, bool snap) { on_scope_tune(f, snap); },
                                    [this](int n) { tune(double(n) * step()); });
    scope->on_tune_other = [this](double f) {
        set_other_freq(std::round(f / std::max(step(), 100)) * std::max(step(), 100));
    };
    // the passband is drawn where the receiver is: with RIT, that far off the dial
    scope->on_passband = [this](double lo, double hi, bool shift) {
        set_passband(lo - display.rx_shift, hi - display.rx_shift, shift);
    };
    scope->on_passband_reset = [this] { reset_passband(); };
    scope->band_plan = band_plan();
    scope->on_spot = [this](size_t n) { tune_spot(n); };
    gtk_box_append(GTK_BOX(screen), scope->widget);

    // --- keys and knobs ---
    GtkWidget *controls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
    gtk_box_append(GTK_BOX(root), controls);
    GtkWidget *left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_hexpand(left, TRUE);
    gtk_box_append(GTK_BOX(controls), left);

    GtkWidget *r = band_row_ = row(left, "BAND");
    for (const BandKey &b : hf_bands()) {
        const std::string name = b.name;
        band_keys.emplace_back(name, key(name, [this, name] { select_band(name); }));
        gtk_box_append(GTK_BOX(r), band_keys.back().second.button);
    }

    r = row(left, "MODE");
    for (Mode m : MODES) {
        mode_keys.emplace_back(m, key(mode_name(m), [this, m] { set_mode(m); }));
        gtk_box_append(GTK_BOX(r), mode_keys.back().second.button);
    }
    GtkWidget *gap = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_size_request(gap, 10, -1);
    gtk_box_append(GTK_BOX(r), gap);
    k_ab = key("A/B", [this] { swap_vfo(); });
    k_aeqb = key("A=B", [this] { copy_vfo(); });
    k_split = key("SPLIT", [this] { toggle_split(); });
    k_sub = key("SUB RX", [this] { toggle_sub(); });
    gtk_widget_set_tooltip_text(k_sub.button, "The other VFO as well, in the right ear, while it is "
                                              "inside the scope's span");
    for (const Key *k : {&k_ab, &k_aeqb, &k_split, &k_sub})
        gtk_box_append(GTK_BOX(r), k->button);

    r = row(left, "FUNC");
    k_fil = key("", [this] { cycle_filter(); }, "FILTER");
    k_agc = key("", [this] { cycle_agc(); }, "AGC");
    k_nb = key("", [this] { cycle_nb(); }, "NB");
    k_nr = key("", [this] { cycle_nr(); }, "NR");
    k_anf = key("", [this] { toggle_anf(); }, "ANF");
    k_apf = key("", [this] { cycle_apf(); }, "APF");
    k_sql = key("", [this] { cycle_squelch(); }, "SQL");
    k_step = key("", [this] { cycle_step(); }, "STEP");
    k_span = key("", [this] { cycle_span(); }, "SPAN");
    for (const Key *k : {&k_fil, &k_agc, &k_nb, &k_nr, &k_anf, &k_apf, &k_sql, &k_step, &k_span})
        gtk_box_append(GTK_BOX(r), k->button);

    r = row(left, "SCOPE");
    k_peak = key("", [this] { toggle_peak(); }, "PEAK");
    k_avg = key("", [this] { cycle_avg(); }, "AVG");
    k_floor = key("", [this] { toggle_floor(); }, "FLOOR");
    k_zoom = key("", [this] { cycle_zoom(); }, "ZOOM");
    k_wf = key("", [this] { cycle_wf_sens(); }, "WF SENS");
    for (const Key *k : {&k_peak, &k_avg, &k_floor, &k_zoom, &k_wf})
        gtk_box_append(GTK_BOX(r), k->button);
    // scroll over ZOOM and WF SENS: in and out, up and down, without wrapping round
    on_scroll(k_zoom.button, [this](int d) { set_zoom(d > 0 ? display.zoom * 2 : display.zoom / 2); });
    on_scroll(k_wf.button, [this](int d) { set_wf_sens(display.wf_sens + d); });
    gap = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_size_request(gap, 10, -1);
    gtk_box_append(GTK_BOX(r), gap);
    gtk_box_append(GTK_BOX(r), new_label("CW", "rowcap", 0.0f));
    k_spot = key("ZERO-BEAT", [this] { zero_beat(); }, "SPOT");
    gtk_box_append(GTK_BOX(r), k_spot.button);
    gap = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_size_request(gap, 10, -1);
    gtk_box_append(GTK_BOX(r), gap);
    gtk_box_append(GTK_BOX(r), new_label("AUDIO", "rowcap", 0.0f));
    k_rec = key("OFF", [this] { toggle_record(); }, "REC", {"rec"});
    gtk_box_append(GTK_BOX(r), k_rec.button);

    // RIT and XIT, the speech processing, and the voice message
    r = row(left, "RIT");
    k_rit = key("", [this] { toggle_rit(); }, "RIT");
    k_xit = key("", [this] { toggle_xit(); }, "XIT");
    k_ritclr = key("CLEAR", [this] { set_rit(0); }, "OFFSET");
    for (const Key *k : {&k_rit, &k_xit, &k_ritclr})
        gtk_box_append(GTK_BOX(r), k->button);
    // scroll over either: the offset, 10 Hz a click; over RIT with neither on, RIT goes on
    on_scroll(k_rit.button, [this](int d) {
        if (!display.rit_on && !display.xit_on)
            cfg["rit_on"] = true;
        set_rit(display.rit + 10 * d);
    });
    on_scroll(k_xit.button, [this](int d) { set_rit(display.rit + 10 * d); });
    gap = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_size_request(gap, 10, -1);
    gtk_box_append(GTK_BOX(r), gap);
    tx_cap = new_label("TX", "rowcap", 0.0f);
    gtk_box_append(GTK_BOX(r), tx_cap);
    k_comp = key("", [this] { cycle_comp(); }, "COMP");
    k_txbw = key("", [this] { cycle_tx_band(); }, "TX BW");
    gtk_box_append(GTK_BOX(r), k_comp.button);
    gtk_box_append(GTK_BOX(r), k_txbw.button);
    gap = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_size_request(gap, 10, -1);
    gtk_box_append(GTK_BOX(r), gap);
    gtk_box_append(GTK_BOX(r), new_label("VOICE", "rowcap", 0.0f));
    k_vrec = key("", [this] { voice_record(); }, "MSG REC", {"rec"});
    k_vplay = key("", [this] { voice_play(); }, "MSG SEND");
    k_vrpt = key("", [this] { cycle_voice_repeat(); }, "REPEAT");
    gtk_widget_set_tooltip_text(k_vrec.button, "Record a message from the microphone (not on the air)");
    gtk_widget_set_tooltip_text(k_vplay.button, "Transmit the message; again to stop");
    gtk_widget_set_tooltip_text(k_vrpt.button, "Send it again after this long listening");
    for (const Key *k : {&k_vrec, &k_vplay, &k_vrpt})
        gtk_box_append(GTK_BOX(r), k->button);

    // the QMX's own keyer sends these (KY): F1..F8 on the keyboard too
    cw_row = row(left, "CW MEM");
    for (int i = 0; i < CW_MEMORIES; ++i) {
        const std::string cap = fmt("F%d", i + 1);
        cw_keys.push_back(key("", [this, i] { send_cw_memory(i); }, cap.c_str()));
        gtk_box_append(GTK_BOX(cw_row), cw_keys.back().button);
    }
    gap = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_size_request(gap, 10, -1);
    gtk_box_append(GTK_BOX(cw_row), gap);
    k_wpm = key("", [this] { cycle_wpm(); }, "WPM");
    k_cwstop = key("STOP", [this] { stop_cw(); }, "SEND");
    gtk_box_append(GTK_BOX(cw_row), k_wpm.button);
    gtk_box_append(GTK_BOX(cw_row), k_cwstop.button);
    // scroll over WPM: 1 WPM a click
    GtkEventController *ws = gtk_event_controller_scroll_new(GtkEventControllerScrollFlags(
        GTK_EVENT_CONTROLLER_SCROLL_VERTICAL | GTK_EVENT_CONTROLLER_SCROLL_DISCRETE));
    g_signal_connect(ws, "scroll",
                     G_CALLBACK(+[](GtkEventControllerScroll *, double, double dy, gpointer p) -> gboolean {
                         auto *self = static_cast<Panel *>(p);
                         self->set_cw_wpm(int(self->cfg["keyer_wpm"].integer(20)) + (dy < 0 ? 1 : -1));
                         return TRUE;
                     }),
                     this);
    gtk_widget_add_controller(k_wpm.button, ws);
    gtk_widget_set_visible(cw_row, FALSE);
    show_cw_keys();

    GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_box_append(GTK_BOX(controls), right);
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
    gtk_box_append(GTK_BOX(right), grid);
    struct Knob {
        const char *name, *key;
        int lo, hi;
        std::string (*text)(int);
        int step = 1;
    };
    const Knob knobs[] = {
        {"AF", "af", 0, 100, +[](int v) { return fmt("%d", v); }},
        // the CW sidetone's level, under the AF it is apart from: there in CW only (show())
        {"TONE", "sidetone", 0, 100, +[](int v) { return v ? fmt("%d", v) : std::string("OFF"); }},
        // and its frequency, which is the CW pitch: the tone a signal on the dial makes as well
        {"PITCH", "cw_pitch", dsp::CW_PITCH_MIN, dsp::CW_PITCH_MAX, +[](int v) { return fmt("%d Hz", v); }, 10},
        {"RF", "rf_gain", -12, 48, +[](int v) { return fmt("%+d dB", v); }},
        {"PWR", "power", 0, 100, +[](int v) { return fmt("%d %%", v); }},
    };
    int line = 0;
    for (const Knob &k : knobs) {
        GtkWidget *sc = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, k.lo, k.hi, k.step);
        gtk_scale_set_draw_value(GTK_SCALE(sc), FALSE);
        gtk_widget_set_focusable(sc, FALSE);
        gtk_widget_set_hexpand(sc, TRUE);
        gtk_widget_set_size_request(sc, 190, -1);
        const std::string name = k.key;
        const bool tone = name == "sidetone";          // its default is the core's, per platform
        const int start = tone ? sidetone() : int(std::clamp<int64_t>(cfg[k.key].integer(), k.lo, k.hi));
        cfg[k.key] = start;
        gtk_range_set_value(GTK_RANGE(sc), start);
        GtkWidget *val = new_label(k.text(start).c_str(), "knobval", 1.0f);
        sliders[k.key] = sc;
        auto text = k.text;
        const int step = k.step;
        on_signal(sc, "value-changed", [this, sc, val, name, text, tone, step] {
            int v = int(std::lround(gtk_range_get_value(GTK_RANGE(sc))));
            if (!syncing_gain_)            // a drag lands on the knob's own steps
                v = int(std::lround(double(v) / step)) * step;
            set_label(val, text(v));
            if (syncing_gain_) {           // following the core: show() is under way
                cfg[name] = v;
                return;
            }
            if (tone)
                set_sidetone(v);           // opens or closes its stream as well
            else if (name == "cw_pitch")
                set_cw_pitch(v);
            else
                set_knob(name, v);
        });
        GtkWidget *cap = new_label(k.name, "rowcap", 0.0f);
        knob_rows[k.key] = {cap, sc, val};
        gtk_grid_attach(GTK_GRID(grid), cap, 0, line, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), sc, 1, line, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), val, 2, line, 1, 1);
        ++line;
    }
    GtkWidget *txrow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_set_homogeneous(GTK_BOX(txrow), TRUE);
    k_tune = key("TUNE", [this] { set_tx(!tx_on, true); }, nullptr, {"tx", "tune"});
    k_tx = key("TRANSMIT", [this] { set_tx(!tx_on); }, nullptr, {"tx"});
    gtk_box_append(GTK_BOX(txrow), k_tune.button);
    gtk_box_append(GTK_BOX(txrow), k_tx.button);
    gtk_box_append(GTK_BOX(right), txrow);
}

GtkWidget *Panel::build_conn_menu()
{
    GtkWidget *mb = gtk_menu_button_new();
    gtk_menu_button_set_label(GTK_MENU_BUTTON(mb), "RADIO");
    gtk_widget_add_css_class(mb, "conn");
    gtk_widget_set_focusable(mb, FALSE);
    GtkWidget *pop = gtk_popover_new();
    gtk_widget_add_css_class(pop, "connpop");
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *cap = gtk_label_new("Radio address");
    gtk_label_set_xalign(GTK_LABEL(cap), 0.0f);
    gtk_box_append(GTK_BOX(box), cap);
    addr_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(addr_entry), "192.168.1.50, qmx, or hamlib:localhost:4534");
    gtk_editable_set_text(GTK_EDITABLE(addr_entry), cfg["radio"].str().c_str());
    gtk_box_append(GTK_BOX(box), addr_entry);

    Fn typed = [this] { connect(trim(gtk_editable_get_text(GTK_EDITABLE(addr_entry)))); };
    auto go = [pop](Fn fn) {
        return [pop, fn] {
            gtk_popover_popdown(GTK_POPOVER(pop));
            fn();
        };
    };
    on_signal(addr_entry, "activate", go(typed));
    struct Item {
        const char *label;
        Fn fn;
        bool demo = false;                 // offered only with the demo features on
    };
    const Item items[] = {
        {"Connect", typed},
        {"Search network and USB", [this] { search(); }},
        {"Demo (simulated band)", [this] { start_demo(); }, true},
        {"Demo (simulated QMX)", [this] { start_demo("qmx"); }, true},
        {"Disconnect", [this] { disconnect(); }},
        {"Audio devices…", [this] { show_audio_settings(); }},
        {"QMX settings…", [this] { show_qmx_settings(); }},
        {"QMX menu…", [this] { show_qmx_menu(); }},
        {"CW memories…", [this] { show_cw_memories(); }},
        {"Spots (POTA, DX cluster)…", [this] { show_spots_settings(); }},
        {"Transverters…", [this] { show_transverters(); }},
    };
    for (const Item &item : items) {
        GtkWidget *b = gtk_button_new_with_label(item.label);
        on_signal(b, "clicked", go(item.fn));
        gtk_box_append(GTK_BOX(box), b);
        if (item.demo) {
            gtk_widget_set_visible(b, demo_features());
            demo_items.push_back(b);
        }
    }
    // the simulated radios are for trying the panel out: off until asked for
    demo_switch = gtk_check_button_new_with_label("Demo features");
    gtk_widget_set_tooltip_text(demo_switch, "Offer the simulated band and the simulated QMX in this menu.");
    gtk_check_button_set_active(GTK_CHECK_BUTTON(demo_switch), demo_features());
    on_signal(demo_switch, "toggled", [this] {
        set_demo_features(gtk_check_button_get_active(GTK_CHECK_BUTTON(demo_switch)));
        for (GtkWidget *b : demo_items)
            gtk_widget_set_visible(b, demo_features());
    });
    gtk_box_append(GTK_BOX(box), demo_switch);
    gtk_popover_set_child(GTK_POPOVER(pop), box);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(mb), pop);
    return mb;
}


// ---- the core's state -> the widgets ---------------------------------------------------

/// Fit the keys and knobs to the connected radio.
void Panel::show_caps()
{
    const Caps c = caps();
    for (auto &[m, k] : mode_keys)         // a mode the radio lacks (FM on a QMX) is not offered
        gtk_widget_set_visible(k.button, c.has_mode(m));
    for (auto &[name, k] : band_keys)
        gtk_widget_set_sensitive(k.button, band_usable(name));
    for (auto &[name, k] : xvtr_keys)      // a transverter's IF must be in the radio's range
        gtk_widget_set_sensitive(k.button, band_usable(name));
    // the TX meter's DRV / ALC bars and the TX monitor: transmit made here (HPSDR)
    gtk_widget_set_visible(txscope->widget, std::strcmp(c.kind, "hpsdr") == 0);
    // knobs the radio has no use for (RF and PWR on a QMX) are hidden, caption and all
    for (GtkWidget *w : knob_rows["rf_gain"])
        gtk_widget_set_visible(w, c.has_rf_gain);
    for (GtkWidget *w : knob_rows["power"])
        gtk_widget_set_visible(w, c.has_drive);
    gtk_widget_set_sensitive(k_span.button, c.rates.size() > 1);
    gtk_widget_set_visible(b_gain, c.has_rf_gain);
    // XIT, COMP and TX BW: a transmit signal made here (HPSDR)
    for (GtkWidget *w : {k_xit.button, k_comp.button, k_txbw.button, tx_cap})
        gtk_widget_set_visible(w, c.tx_dsp);
    // RIT, SQL and the second receiver work in the radio's I/Q: not a rig behind Hamlib
    const bool iq = std::strcmp(c.kind, "hamlib") != 0;
    for (GtkWidget *w : {k_rit.button, k_ritclr.button, k_sql.button, k_sub.button})
        gtk_widget_set_sensitive(w, iq);
    meter->po_max = c.max_power;
    // the address in the RADIO menu follows the radio connected to
    if (const std::string addr = cfg["radio"].str(); addr != shown_addr_) {
        shown_addr_ = addr;
        gtk_editable_set_text(GTK_EDITABLE(addr_entry), addr.c_str());
    }
}

void Panel::sync_scope()
{
    if (scope->live != now.live || scope->message != scope_message) {
        scope->live = now.live;
        scope->message = scope_message;
        scope->queue_draw();
    }
}

/// Every readout, badge and key, from `display`.
void Panel::show()
{
    const Display &d = display;
    const bool cw = d.mode == Mode::CW;
    sync_scope();
    // the RF knob follows the band's own gain
    if (GtkWidget *sc = sliders["rf_gain"]; int(gtk_range_get_value(GTK_RANGE(sc))) != d.rf_gain) {
        syncing_gain_ = true;
        gtk_range_set_value(GTK_RANGE(sc), d.rf_gain);
        syncing_gain_ = false;
    }
    // the TONE knob: the sidetone's level, in CW only
    if (GtkWidget *sc = sliders["sidetone"]; int(gtk_range_get_value(GTK_RANGE(sc))) != d.sidetone) {
        syncing_gain_ = true;
        gtk_range_set_value(GTK_RANGE(sc), d.sidetone);
        syncing_gain_ = false;
    }
    // the PITCH knob: the sidetone's frequency and the CW pitch, in CW only
    if (GtkWidget *sc = sliders["cw_pitch"]; int(gtk_range_get_value(GTK_RANGE(sc))) != d.pitch) {
        syncing_gain_ = true;
        gtk_range_set_value(GTK_RANGE(sc), d.pitch);
        syncing_gain_ = false;
    }
    // AF and PWR, when a rig control program set them
    for (const char *knob : {"af", "power"})
        if (GtkWidget *sc = sliders[knob]; int(gtk_range_get_value(GTK_RANGE(sc))) != cfg[knob].integer()) {
            syncing_gain_ = true;
            gtk_range_set_value(GTK_RANGE(sc), double(cfg[knob].integer()));
            syncing_gain_ = false;
        }
    for (const char *knob : {"sidetone", "cw_pitch"})
        for (GtkWidget *w : knob_rows[knob])
            gtk_widget_set_visible(w, cw);

    scope->pass_lo = d.lo + d.rx_shift;
    scope->pass_hi = d.hi + d.rx_shift;
    // zoomed in, the scope is d.span wide about d.focus, not the whole of the I/Q
    const int mark = d.offset - d.focus;
    scope->mark = mark;
    scope->cw_pitch = cw ? std::optional<int>(d.pitch) : std::nullopt;
    if (scope->rate != d.span || scope->zoom != d.zoom) {
        scope->rate = d.span;
        scope->zoom = d.zoom;
        scope->clear();
    }
    scope->focus = d.focus;
    scope->wf_range = d.wf_range;
    // the other VFO on the scope
    scope->other_mark = int(std::clamp<int64_t>(d.other_freq - d.freq + mark, -10'000'000, 10'000'000));
    scope->other_lo = d.other_lo;
    scope->other_hi = d.other_hi;
    scope->split = d.split;
    scope->other_label = std::string(d.split ? "TX " : "") + (d.cur ? "A" : "B");
    scope->peak_hold = d.peak;
    scope->avg = d.avg_weight;
    scope->auto_floor = d.floor_auto;
    scope->retune(d.freq - mark);
    scope->queue_draw();
    freq->freq = d.readout;
    freq->tx = meter->tx = d.tx;
    freq->queue_draw();
    meter->queue_draw();

    // TX or RX, whichever keyed it: this panel, or the radio's own PTT, key or paddle
    set_label(b_trx, d.tx ? (d.tx_here ? "TX" : "TX (RADIO)") : "RX");
    set_class(b_trx, "rx", !d.tx);
    set_class(b_trx, "tx", d.tx);
    set_class(k_tx.button, "on", d.tx_key == 1);
    set_class(k_tune.button, "on", d.tx_key == 2);

    set_label(vfo_label, std::string(d.cur ? "VFO B" : "VFO A") + (d.split ? "  RX" : ""));
    set_label(sub_label, fmt("%s%s  %s  %s", d.split ? "TX " : "", d.cur ? "A" : "B",
                             fmt_freq(d.other_freq).c_str(), mode_name(d.other_mode)));
    set_class(sub_label, "split", d.split);
    gtk_widget_set_visible(b_split, d.split);
    set_class(k_split.button, "on", d.split);
    // the second receiver: dim while the other VFO is outside the I/Q
    gtk_widget_set_visible(b_sub, d.sub);
    set_class(b_sub, "off", !d.sub_live);
    set_class(k_sub.button, "on", d.sub);
    // squelch (the badge dims while it is shut: tick()), RIT / XIT, compressor
    gtk_widget_set_visible(b_sql, d.squelch_live);
    set_label(b_sql, fmt("SQL%d", d.squelch));
    set_label(k_sql.value, d.squelch ? fmt("%d", d.squelch) : "OFF");
    set_class(k_sql.button, "on", d.squelch_live);
    const std::string offset = fmt("%+d Hz", d.rit);
    set_label(k_rit.value, d.rit_on ? offset : "OFF");
    set_class(k_rit.button, "on", d.rit_on);
    set_label(k_xit.value, d.xit_on ? offset : "OFF");
    set_class(k_xit.button, "on", d.xit_on);
    set_label(k_ritclr.value, d.rit ? offset : "0 Hz");
    gtk_widget_set_visible(b_xit, d.xit_on);
    set_label(b_xit, fmt("XIT %+d", d.rit));
    gtk_widget_set_visible(b_comp, d.comp_live);
    set_label(b_comp, fmt("COMP%d", d.comp));
    set_label(k_comp.value, d.comp ? fmt("%d", d.comp) : "OFF");
    set_class(k_comp.button, "on", d.comp_live);
    set_label(k_txbw.value, dsp::Transmitter::TX_BANDS[d.tx_band].name);
    show_voice();
    gtk_widget_set_visible(b_nb, d.nb > 0);
    gtk_widget_set_visible(b_nr, d.nr > 0);
    set_label(b_nb, fmt("NB%d", d.nb));
    set_label(b_nr, fmt("NR%d", d.nr));
    set_label(k_nb.value, d.nb ? fmt("%d", d.nb) : "OFF");
    set_label(k_nr.value, d.nr ? fmt("%d", d.nr) : "OFF");
    set_class(k_nb.button, "on", d.nb > 0);
    set_class(k_nr.button, "on", d.nr > 0);
    // ANF is for voice and AM (it would notch a CW signal); APF, PITCH and SPOT for CW
    const std::string apf_width = fmt("%d Hz", int(std::lround(d.pitch / dsp::apf_q(d.apf))));
    gtk_widget_set_visible(b_anf, d.anf_live);
    gtk_widget_set_visible(b_apf, d.apf_live > 0);
    set_label(b_apf, "APF " + apf_width);
    set_label(k_anf.value, d.anf ? "ON" : "OFF");
    set_class(k_anf.button, "on", d.anf_live);
    set_label(k_apf.value, d.apf ? apf_width : "OFF");
    set_class(k_apf.button, "on", d.apf_live > 0);
    gtk_widget_set_sensitive(k_anf.button, !cw && d.mode != Mode::FM);
    gtk_widget_set_sensitive(k_apf.button, cw);
    gtk_widget_set_sensitive(k_spot.button, cw);
    set_label(k_spot.value, d.spot);
    // the CW memories: the QMX's own keyer, in CW mode only
    gtk_widget_set_visible(cw_row, d.cw_memories);
    set_label(b_mode, mode_name(d.mode));
    const char *edited = d.filter_edited ? "*" : "";
    set_label(b_fil, fmt("FIL%d%s %s", d.filter + 1, edited, fmt_width(d.lo, d.hi).c_str()));
    set_label(b_agc, d.agc == "OFF" ? "AGC OFF" : "AGC-" + d.agc.substr(0, 1));
    set_label(b_gain, d.rf_gain < 0 ? fmt("ATT %d dB", -d.rf_gain) : fmt("RF %+d dB", d.rf_gain));
    gtk_widget_set_visible(b_xvtr, d.xvtr.has_value());
    if (d.xvtr)
        set_label(b_xvtr, fmt("XVTR %s  IF %s", d.xvtr->name.c_str(),
                              fmt_freq(d.freq - d.xvtr->lo).c_str()));
    set_label(k_fil.value, fmt("FIL%d%s  %s", d.filter + 1, edited, fmt_width(d.lo, d.hi).c_str()));
    set_label(k_floor.value, d.floor_auto ? "AUTO" : "HOLD");
    set_class(k_floor.button, "on", d.floor_auto);
    set_label(k_peak.value, d.peak ? "ON" : "OFF");
    set_class(k_peak.button, "on", d.peak);
    set_label(k_avg.value, avg_name(d.avg));
    set_label(k_zoom.value, fmt("x%d", d.zoom));
    set_class(k_zoom.button, "on", d.zoom > 1);
    set_label(k_wf.value, wf_sens_name(d.wf_sens));
    show_rec();
    set_label(k_agc.value, d.agc);
    set_label(k_step.value, fmt_step(d.step));
    set_label(k_span.value, fmt("%d kHz", d.rate / 1000));
    for (auto &[m, k] : mode_keys)
        set_class(k.button, "on", m == d.mode);
    for (auto &[name, k] : band_keys)
        set_class(k.button, "on", name == d.band);
    for (auto &[name, k] : xvtr_keys)
        set_class(k.button, "on", name == d.band);
}

void Panel::show_status()
{
    set_label(status_label, status_line());
}

void Panel::show_voice()
{
    const Display &d = display;
    const int s = int(voice_seconds());
    const bool voice_mode = d.mode != Mode::CW && d.mode != Mode::DIGI;
    set_label(k_vrec.value, d.voice == VOICE_REC ? fmt("%d:%02d", s / 60, s % 60)
                            : voice_seconds() > 0 ? fmt("%.0f s", std::ceil(voice_seconds())) : "NONE");
    set_class(k_vrec.button, "on", d.voice == VOICE_REC);
    set_label(k_vplay.value, d.voice == VOICE_PLAY ? "SENDING" : d.voice == VOICE_WAIT ? "WAITING" : "SEND");
    set_class(k_vplay.button, "on", d.voice == VOICE_PLAY || d.voice == VOICE_WAIT);
    gtk_widget_set_sensitive(k_vplay.button, voice_mode);
    set_label(k_vrpt.value, d.voice_repeat ? fmt("%d s", d.voice_repeat) : "OFF");
    set_class(k_vrpt.button, "on", d.voice_repeat > 0);
}

void Panel::show_rec()
{
    const int s = int(recording_seconds());
    set_label(k_rec.value, recording() ? fmt("%d:%02d", s / 60, s % 60) : "OFF");
    set_class(k_rec.button, "on", recording());
}

std::string Panel::recordings_dir()
{
    if (const std::string dir = cfg["rec_dir"].str(); !dir.empty())
        return dir;
    const char *music = g_get_user_special_dir(G_USER_DIRECTORY_MUSIC);
    return std::string(music ? music : g_get_home_dir()) + G_DIR_SEPARATOR_S "Rigface";
}

void Panel::toggle_record()
{
    if (recording())
        stop_recording();
    else
        start_recording(recordings_dir());
}

void Panel::on_spectrum(const std::vector<float> &power)
{
    sync_scope();
    scope->push(power);
}

void Panel::on_tx_spectrum(const std::vector<float> &power, int rate_)
{
    txscope->live = true;
    txscope->push(power, rate_);
}

void Panel::snap_floor()
{
    scope->snap_floor();
}

// ---- keyboard --------------------------------------------------------------------------

bool Panel::on_key(guint keyval, GdkModifierType state)
{
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(win));
    if (focus && GTK_IS_EDITABLE(focus))
        return false;
    if (state & (GDK_CONTROL_MASK | GDK_ALT_MASK))
        return false;
    const char *raw = gdk_keyval_name(keyval);
    std::string name = raw ? raw : "";
    // the number pad types digits too
    std::string ch = name.rfind("KP_", 0) == 0 ? name.substr(3) : name;
    if (ch == "period" || ch == "Decimal" || ch == "comma")
        ch = ".";
    if (ch.size() == 1 && (g_ascii_isdigit(ch[0]) || ch[0] == '.'))
        name = ch;
    else if (name == "KP_Enter")
        name = "Return";
    if (!press(name))
        return false;
    freq->entry = entry;
    freq->queue_draw();
    return true;
}

namespace {

/// A drop-down of sound devices: the default first, then what GstDeviceMonitor
/// finds, then the saved setting if it is none of those (a hand-written element).
struct DeviceChoice {
    GtkWidget *widget = nullptr;
    std::vector<std::string> elements;     // what each line stands for

    DeviceChoice(const std::vector<AudioDevice> &devices, const std::string &current,
                 const char *default_label)
    {
        std::vector<std::string> names = {default_label};
        elements = {""};
        guint selected = 0;
        for (const AudioDevice &d : devices) {
            if (d.element == current)
                selected = guint(elements.size());
            names.push_back(d.name);
            elements.push_back(d.element);
        }
        if (!current.empty() && !selected) {
            selected = guint(elements.size());
            names.push_back("Custom: " + current);
            elements.push_back(current);
        }
        std::vector<const char *> strings;
        for (const std::string &n : names)
            strings.push_back(n.c_str());
        strings.push_back(nullptr);
        widget = gtk_drop_down_new_from_strings(strings.data());
        // long device names are cut short rather than make the window as wide as they are
        GtkListItemFactory *f = gtk_signal_list_item_factory_new();
        g_signal_connect(f, "setup", G_CALLBACK(+[](GtkListItemFactory *, GtkListItem *item) {
                             GtkWidget *l = gtk_label_new(nullptr);
                             gtk_label_set_xalign(GTK_LABEL(l), 0.0f);
                             gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_MIDDLE);
                             gtk_label_set_max_width_chars(GTK_LABEL(l), 44);
                             gtk_list_item_set_child(item, l);
                         }),
                         nullptr);
        g_signal_connect(f, "bind", G_CALLBACK(+[](GtkListItemFactory *, GtkListItem *item) {
                             const char *text =
                                 gtk_string_object_get_string(GTK_STRING_OBJECT(gtk_list_item_get_item(item)));
                             gtk_label_set_label(GTK_LABEL(gtk_list_item_get_child(item)), text);
                             gtk_widget_set_tooltip_text(gtk_list_item_get_child(item), text);
                         }),
                         nullptr);
        gtk_drop_down_set_factory(GTK_DROP_DOWN(widget), f);
        g_object_unref(f);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(widget), selected);
    }

    std::string get() const
    {
        const guint at = gtk_drop_down_get_selected(GTK_DROP_DOWN(widget));
        return at < elements.size() ? elements[at] : "";
    }
};

/// A modal settings window: captions and controls in a grid, buttons below.
struct Dialog {
    GtkWidget *win, *box, *grid, *buttons;
    int line = 0;

    Dialog(Panel *panel, const char *title)
    {
        win = panel->settings_win = gtk_window_new();
        gtk_window_set_title(GTK_WINDOW(win), title);
        gtk_window_set_transient_for(GTK_WINDOW(win), GTK_WINDOW(panel->win));
        gtk_window_set_modal(GTK_WINDOW(win), TRUE);
        gtk_window_set_resizable(GTK_WINDOW(win), FALSE);
        gtk_widget_add_css_class(win, "rb");
        gtk_widget_add_css_class(win, "settings");
        g_signal_connect(win, "destroy", G_CALLBACK(+[](GtkWidget *, gpointer p) {
                             static_cast<Panel *>(p)->settings_win = nullptr;
                         }),
                         panel);
        GtkEventController *keys = gtk_event_controller_key_new();
        g_signal_connect(keys, "key-pressed",
                         G_CALLBACK(+[](GtkEventControllerKey *, guint keyval, guint, GdkModifierType,
                                        gpointer w) -> gboolean {
                             if (keyval != GDK_KEY_Escape)
                                 return FALSE;
                             gtk_window_destroy(GTK_WINDOW(w));
                             return TRUE;
                         }),
                         win);
        gtk_widget_add_controller(win, keys);

        box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
        gtk_widget_set_margin_top(box, 18);
        gtk_widget_set_margin_bottom(box, 18);
        gtk_widget_set_margin_start(box, 20);
        gtk_widget_set_margin_end(box, 20);
        gtk_window_set_child(GTK_WINDOW(win), box);
        grid = gtk_grid_new();
        gtk_grid_set_column_spacing(GTK_GRID(grid), 14);
        gtk_grid_set_row_spacing(GTK_GRID(grid), 10);
        gtk_box_append(GTK_BOX(box), grid);
        buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_halign(buttons, GTK_ALIGN_END);
        gtk_box_append(GTK_BOX(box), buttons);
    }

    /// The hint's label, if there is one.
    GtkWidget *add(const char *caption, GtkWidget *control, const char *hint)
    {
        gtk_grid_attach(GTK_GRID(grid), new_label(caption, "setcap", 0.0f), 0, line, 1, 1);
        gtk_widget_set_halign(control, GTK_IS_SWITCH(control) ? GTK_ALIGN_START : GTK_ALIGN_FILL);
        gtk_widget_set_valign(control, GTK_ALIGN_CENTER);
        gtk_widget_set_hexpand(control, TRUE);
        gtk_grid_attach(GTK_GRID(grid), control, 1, line++, 1, 1);
        if (hint) {
            GtkWidget *h = new_label(hint, "hint", 0.0f);
            gtk_label_set_wrap(GTK_LABEL(h), TRUE);
            gtk_label_set_width_chars(GTK_LABEL(h), 46);      // a fixed width, so the
            gtk_label_set_max_width_chars(GTK_LABEL(h), 46);  // window's height is known
            gtk_widget_set_margin_bottom(h, 6);
            gtk_grid_attach(GTK_GRID(grid), h, 1, line++, 1, 1);
            return h;
        }
        return nullptr;
    }

    void button(const char *label, bool primary, Fn fn)
    {
        GtkWidget *b = gtk_button_new_with_label(label);
        gtk_widget_add_css_class(b, "key");
        if (primary)
            gtk_widget_add_css_class(b, "on");
        on_signal(b, "clicked", std::move(fn));
        gtk_box_append(GTK_BOX(buttons), b);
    }
};

struct SettingsForm {
    Panel *panel;
    GtkWidget *win, *port, *usb_tx, *start_radio, *iq_swap, *cal, *mic;
    GtkWidget *kport, *kmode, *kwpm, *kswap, *kprompt;
    std::vector<std::string> ports;        // what each line of the port list stands for
    std::vector<std::string> kports;       // ... and of the CW key's
    std::optional<DeviceChoice> audio_in, audio_out;

    QmxSettings read() const
    {
        QmxSettings s;
        const guint at = gtk_drop_down_get_selected(GTK_DROP_DOWN(port));
        s.port = at < ports.size() ? ports[at] : "";
        s.usb_tx_audio = gtk_switch_get_active(GTK_SWITCH(usb_tx));
        s.start_at_radio = gtk_switch_get_active(GTK_SWITCH(start_radio));
        s.iq_swap = gtk_switch_get_active(GTK_SWITCH(iq_swap));
        s.smeter_cal = gtk_spin_button_get_value(GTK_SPIN_BUTTON(cal));
        s.mic_gain = gtk_spin_button_get_value(GTK_SPIN_BUTTON(mic));
        s.audio_in = audio_in->get();
        s.audio_out = audio_out->get();
        const guint k = gtk_drop_down_get_selected(GTK_DROP_DOWN(kport));
        s.keyer_port = k < kports.size() ? kports[k] : "";
        const guint m = gtk_drop_down_get_selected(GTK_DROP_DOWN(kmode));
        s.keyer_mode = keyer::MODES[std::min<size_t>(m, std::size(keyer::MODES) - 1)];
        s.keyer_wpm = gtk_spin_button_get_value(GTK_SPIN_BUTTON(kwpm));
        s.keyer_swap = gtk_switch_get_active(GTK_SWITCH(kswap));
        s.key_prompt = gtk_switch_get_active(GTK_SWITCH(kprompt));
        return s;
    }
};

}  // namespace

void Panel::show_qmx_settings()
{
    if (settings_win) {
        gtk_window_present(GTK_WINDOW(settings_win));
        return;
    }
    const QmxSettings now = qmx_settings();
    auto form = std::make_shared<SettingsForm>();
    form->panel = this;
    Dialog d(this, "QMX settings");
    form->win = d.win;

    // Serial port: what is plugged in now, plus the saved choice if it is not.
    std::vector<std::string> names = {"Automatic"};
    form->ports = {""};
    for (const qmx::Port &p : qmx::find()) {
        form->ports.push_back(p.tty);
        names.push_back(p.tty + "   " + p.name);
    }
    guint selected = 0;
    for (size_t i = 1; i < form->ports.size(); ++i)
        if (form->ports[i] == now.port)
            selected = guint(i);
    if (!now.port.empty() && !selected) {
        form->ports.push_back(now.port);
        names.push_back(now.port + "   (not connected)");
        selected = guint(form->ports.size() - 1);
    }
    std::vector<const char *> strings;
    for (const std::string &n : names)
        strings.push_back(n.c_str());
    strings.push_back(nullptr);
    form->port = gtk_drop_down_new_from_strings(strings.data());
    gtk_drop_down_set_selected(GTK_DROP_DOWN(form->port), selected);
    d.add("Serial port", form->port,
          form->ports.size() > 1 ? nullptr : "No QMX is plugged in at the moment.");

    form->usb_tx = gtk_switch_new();
    gtk_switch_set_active(GTK_SWITCH(form->usb_tx), now.usb_tx_audio);
    d.add("Transmit computer audio", form->usb_tx,
          "On: voice comes from this computer's microphone over USB. "
          "Off: the radio uses its own microphone setting.");

    form->start_radio = gtk_switch_new();
    gtk_switch_set_active(GTK_SWITCH(form->start_radio), now.start_at_radio);
    d.add("Start on the radio's frequency", form->start_radio,
          "On: connecting takes the band, frequency and mode the radio is on. "
          "Off: the radio is moved to where this panel was last used.");

    form->mic = gtk_spin_button_new_with_range(0.5, 20.0, 0.5);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(form->mic), now.mic_gain);
    d.add("Microphone gain", form->mic, nullptr);

    form->iq_swap = gtk_switch_new();
    gtk_switch_set_active(GTK_SWITCH(form->iq_swap), now.iq_swap);
    d.add("Swap I and Q", form->iq_swap, "Turn on if the scope is mirrored.");

    form->cal = gtk_spin_button_new_with_range(-140.0, 60.0, 0.5);
    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(form->cal), 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(form->cal), now.smeter_cal);
    GtkWidget *cal_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_hexpand(form->cal, TRUE);
    gtk_box_append(GTK_BOX(cal_row), form->cal);
    GtkWidget *cal_btn = gtk_button_new_with_label("Calibrate S9 (−73 dBm)");
    gtk_widget_add_css_class(cal_btn, "key");
    gtk_box_append(GTK_BOX(cal_row), cal_btn);
    GtkWidget *cal_hint = d.add("S-meter calibration", cal_row,
                                "Signal level in dBm that reads full scale. To calibrate, tune "
                                "a −73 dBm signal (signal generator, QRP Labs XG3) into the "
                                "passband and press Calibrate; it is stored at once.");
    on_signal(cal_btn, "clicked", [form, cal_hint] {
        const std::optional<double> cal = form->panel->calibrate_smeter(S9_DBM);
        if (cal) {
            gtk_spin_button_set_value(GTK_SPIN_BUTTON(form->cal), *cal);
            gtk_label_set_label(GTK_LABEL(cal_hint),
                                fmt("Calibrated and stored: the signal now reads S9 (%.0f dBm).",
                                    S9_DBM).c_str());
        } else {
            gtk_label_set_label(GTK_LABEL(cal_hint),
                                "Nothing to calibrate against: connect the QMX and tune a −73 dBm "
                                "signal into the passband (receiving, without overload).");
        }
    });

    form->audio_in.emplace(audio_devices(true), now.audio_in, "QMX sound card, directly");
    d.add("I/Q audio source", form->audio_in->widget, nullptr);
    form->audio_out.emplace(audio_devices(false), now.audio_out, "QMX sound card, directly");
    d.add("Transmit audio sink", form->audio_out->widget,
          "If the desktop sound server (PipeWire, PulseAudio) holds the QMX card, "
          "choose the QMX here as that server's device.");

    // CW key: serial ports that are not a QMX, plus the saved choice if it is gone.
    std::vector<std::string> knames = {"None"};
    form->kports = {""};
    for (const std::string &p : keyer::ports())
        if (std::find(form->ports.begin(), form->ports.end(), p) == form->ports.end()) {
            form->kports.push_back(p);
            knames.push_back(p);
        }
    guint ksel = 0;
    for (size_t i = 1; i < form->kports.size(); ++i)
        if (form->kports[i] == now.keyer_port)
            ksel = guint(i);
    if (!now.keyer_port.empty() && !ksel) {
        form->kports.push_back(now.keyer_port);
        knames.push_back(now.keyer_port + "   (not connected)");
        ksel = guint(form->kports.size() - 1);
    }
    std::vector<const char *> kstrings;
    for (const std::string &n : knames)
        kstrings.push_back(n.c_str());
    kstrings.push_back(nullptr);
    form->kport = gtk_drop_down_new_from_strings(kstrings.data());
    gtk_drop_down_set_selected(GTK_DROP_DOWN(form->kport), ksel);
    d.add("CW key port", form->kport,
          "A USB serial adapter: dit (or a straight key) to CTS, dah to DSR, the common to "
          "RTS. Keys the QMX in CW mode.");

    const char *const kmodes[] = {"Straight key / bug", "Iambic A", "Iambic B", nullptr};
    form->kmode = gtk_drop_down_new_from_strings(kmodes);
    for (size_t i = 0; i < std::size(keyer::MODES); ++i)
        if (keyer::MODES[i] == now.keyer_mode)
            gtk_drop_down_set_selected(GTK_DROP_DOWN(form->kmode), guint(i));
    d.add("Keyer", form->kmode, nullptr);
    form->kwpm = gtk_spin_button_new_with_range(5.0, 60.0, 1.0);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(form->kwpm), now.keyer_wpm);
    d.add("Keyer speed (WPM)", form->kwpm, nullptr);
    form->kswap = gtk_switch_new();
    gtk_switch_set_active(GTK_SWITCH(form->kswap), now.keyer_swap);
    d.add("Swap paddles", form->kswap, nullptr);
    form->kprompt = gtk_switch_new();
    gtk_switch_set_active(GTK_SWITCH(form->kprompt), now.key_prompt);
    d.add("Radio's key: early sidetone", form->kprompt,
          "For a key or paddle plugged into the QMX itself: the sidetone starts 10 ms "
          "sooner, and every dit and dah sounds 10 ms longer than it was sent.");

    // Read the form before the window goes, apply after: applying may reconnect.
    auto finish = [form](bool connect_now) {
        const QmxSettings s = form->read();
        Panel *panel = form->panel;
        gtk_window_destroy(GTK_WINDOW(form->win));
        panel->apply_qmx_settings(s, connect_now);
    };
    d.button("Cancel", false, [form] { gtk_window_destroy(GTK_WINDOW(form->win)); });
    d.button("Save", false, [finish] { finish(false); });
    d.button("Save and connect", true, [finish] { finish(true); });
    gtk_window_present(GTK_WINDOW(d.win));
}

// ---- the QMX's own features ------------------------------------------------------------

void Panel::show_cw_keys()
{
    for (int i = 0; i < CW_MEMORIES && size_t(i) < cw_keys.size(); ++i) {
        set_label(cw_keys[size_t(i)].value, cw_memory_label(i));
        set_class(cw_keys[size_t(i)].button, "on", i == cw_memory_on());
        // the radio's own messages: a key for each one it has, the rest are dead
        gtk_widget_set_sensitive(cw_keys[size_t(i)].button,
                                 !(cw_radio_memories() && qmx_radio()) || !cw_memory_text(i).empty());
    }
    set_label(k_wpm.value, fmt("%d", int(cfg["keyer_wpm"].integer(20))));
    set_class(k_cwstop.button, "on", cw_memory_on() >= 0);
}

void Panel::show_cw_memories()
{
    if (settings_win) {
        gtk_window_present(GTK_WINDOW(settings_win));
        return;
    }
    Dialog d(this, "CW memories");
    GtkWidget *call = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(call), cfg["cw_call"].str().c_str());
    gtk_entry_set_placeholder_text(GTK_ENTRY(call), "N0CALL");
    d.add("Callsign", call,
          "Stands in for {CALL} below. Sent by the QMX's own keyer in CW mode at the WPM "
          "key's speed; Esc or STOP ends it. Prosigns: [ BT, _ AR, < AS, > SK, = KN, # HH.");
    GtkWidget *from_radio = gtk_switch_new();
    gtk_switch_set_active(GTK_SWITCH(from_radio), cw_radio_memories());
    gtk_widget_set_halign(from_radio, GTK_ALIGN_START);
    d.add("Use the radio's messages", from_radio,
          "On: with a QMX, F1 to F8 send the messages stored in the radio (its Messages menu; "
          "RADIO → QMX menu… edits them) in place of the ones below.");
    struct Line {
        GtkWidget *label, *text;
    };
    auto lines = std::make_shared<std::vector<Line>>();
    for (int i = 0; i < CW_MEMORIES; ++i) {
        const Json &m = cfg.get("cw_mem").at(size_t(i));
        Line l{gtk_entry_new(), gtk_entry_new()};
        gtk_editable_set_text(GTK_EDITABLE(l.label), m.at(0).str().c_str());
        gtk_editable_set_text(GTK_EDITABLE(l.text), m.at(1).str().c_str());
        gtk_editable_set_width_chars(GTK_EDITABLE(l.label), 8);
        gtk_entry_set_max_length(GTK_ENTRY(l.label), 10);
        gtk_entry_set_placeholder_text(GTK_ENTRY(l.label), "key label");
        gtk_editable_set_width_chars(GTK_EDITABLE(l.text), 30);
        GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_widget_set_hexpand(l.text, TRUE);
        gtk_box_append(GTK_BOX(box), l.label);
        gtk_box_append(GTK_BOX(box), l.text);
        lines->push_back(l);
        d.add(fmt("F%d", i + 1).c_str(), box, nullptr);
    }
    GtkWidget *win = d.win;
    d.button("Cancel", false, [win] { gtk_window_destroy(GTK_WINDOW(win)); });
    d.button("Save", true, [this, win, call, lines, from_radio] {
        cfg["cw_call"] = trim(gtk_editable_get_text(GTK_EDITABLE(call)));
        set_cw_radio_memories(gtk_switch_get_active(GTK_SWITCH(from_radio)));
        Json::Array mem;
        for (const Line &l : *lines)
            mem.push_back(Json(Json::Array{Json(trim(gtk_editable_get_text(GTK_EDITABLE(l.label)))),
                                           Json(trim(gtk_editable_get_text(GTK_EDITABLE(l.text))))}));
        cfg["cw_mem"] = Json(mem);
        cw_error.clear();
        save_config();
        show_cw_keys();
        gtk_window_destroy(GTK_WINDOW(win));
    });
    gtk_window_present(GTK_WINDOW(d.win));
}

namespace {

/// The QMX menu window: one line per menu item, values editable, written on demand.
struct MenuForm {
    Panel *panel;
    GtkWidget *win, *list, *status, *write;
    struct Row {
        qmx::MenuItem item;
        std::function<std::string()> get;
        std::function<void(const std::string &)> put;
    };
    std::vector<Row> rows;
    std::shared_ptr<bool> open = std::make_shared<bool>(true);

    void say(const std::string &text) { gtk_label_set_label(GTK_LABEL(status), text.c_str()); }

    void fill()
    {
        while (GtkWidget *c = gtk_widget_get_first_child(list))
            gtk_box_remove(GTK_BOX(list), c);
        rows.clear();
        for (const qmx::MenuItem &it : panel->qmx_menu) {
            const int indent = 18 * it.depth;
            if (it.type == qmx::MenuItem::SUBMENU || it.type == qmx::MenuItem::INFO) {
                std::string text = it.name;
                if (it.columns)
                    text += "   (a table: edit it on the radio)";
                GtkWidget *h = new_label(text.c_str(), it.depth ? "menusub" : "menuhead", 0.0f);
                gtk_widget_set_margin_start(h, indent);
                gtk_widget_set_margin_top(h, it.depth ? 4 : 12);
                gtk_box_append(GTK_BOX(list), h);
                continue;
            }
            if (!it.has_value())           // actions (factory reset...) stay on the radio
                continue;
            GtkWidget *line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
            gtk_widget_set_margin_start(line, indent);
            GtkWidget *cap = new_label(it.name.c_str(), "setcap", 0.0f);
            gtk_widget_set_hexpand(cap, TRUE);
            gtk_box_append(GTK_BOX(line), cap);
            Row row{it, nullptr, nullptr};
            GtkWidget *w;
            if ((it.type == qmx::MenuItem::LIST || it.type == qmx::MenuItem::MASK) && !it.choices.empty()) {
                std::vector<std::string> choices = it.choices;
                if (std::find(choices.begin(), choices.end(), it.value) == choices.end())
                    choices.push_back(it.value);
                std::vector<const char *> strs;
                for (const std::string &c : choices)
                    strs.push_back(c.c_str());
                strs.push_back(nullptr);
                w = gtk_drop_down_new_from_strings(strs.data());
                auto pick = [w, choices](const std::string &v) {
                    for (size_t i = 0; i < choices.size(); ++i)
                        if (g_ascii_strcasecmp(choices[i].c_str(), v.c_str()) == 0)
                            gtk_drop_down_set_selected(GTK_DROP_DOWN(w), guint(i));
                };
                pick(it.value);
                row.get = [w, choices] {
                    const guint at = gtk_drop_down_get_selected(GTK_DROP_DOWN(w));
                    return at < choices.size() ? choices[at] : std::string();
                };
                row.put = pick;
            } else if (it.type == qmx::MenuItem::BYTE) {
                w = gtk_spin_button_new_with_range(0, 255, 1);
                gtk_spin_button_set_value(GTK_SPIN_BUTTON(w), g_ascii_strtod(it.value.c_str(), nullptr));
                row.get = [w] { return fmt("%d", gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(w))); };
                row.put = [w](const std::string &v) {
                    gtk_spin_button_set_value(GTK_SPIN_BUTTON(w), g_ascii_strtod(v.c_str(), nullptr));
                };
            } else {                       // string, number: as the radio writes it
                w = gtk_entry_new();
                gtk_editable_set_text(GTK_EDITABLE(w), it.value.c_str());
                if (it.param > 0) {
                    gtk_entry_set_max_length(GTK_ENTRY(w), it.param);
                    gtk_editable_set_width_chars(GTK_EDITABLE(w), std::min(it.param + 2, 24));
                }
                if (it.type == qmx::MenuItem::NUMBER)
                    gtk_entry_set_input_purpose(GTK_ENTRY(w), GTK_INPUT_PURPOSE_NUMBER);
                row.get = [w] { return trim(gtk_editable_get_text(GTK_EDITABLE(w))); };
                row.put = [w](const std::string &v) { gtk_editable_set_text(GTK_EDITABLE(w), v.c_str()); };
            }
            gtk_widget_set_size_request(w, 170, -1);
            gtk_box_append(GTK_BOX(line), w);
            gtk_box_append(GTK_BOX(list), line);
            rows.push_back(std::move(row));
        }
    }
};

}  // namespace

void Panel::show_qmx_menu()
{
    if (settings_win) {
        gtk_window_present(GTK_WINDOW(settings_win));
        return;
    }
    auto form = std::make_shared<MenuForm>();
    form->panel = this;
    GtkWidget *win = form->win = settings_win = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(win), "QMX menu");
    gtk_window_set_transient_for(GTK_WINDOW(win), GTK_WINDOW(this->win));
    gtk_window_set_modal(GTK_WINDOW(win), TRUE);
    gtk_window_set_default_size(GTK_WINDOW(win), 560, 640);
    gtk_widget_add_css_class(win, "rb");
    gtk_widget_add_css_class(win, "settings");
    on_signal(win, "destroy", [this, form] {
        *form->open = false;
        settings_win = nullptr;
    });
    GtkEventController *keys = gtk_event_controller_key_new();
    g_signal_connect(keys, "key-pressed",
                     G_CALLBACK(+[](GtkEventControllerKey *, guint keyval, guint, GdkModifierType,
                                    gpointer w) -> gboolean {
                         if (keyval != GDK_KEY_Escape)
                             return FALSE;
                         gtk_window_destroy(GTK_WINDOW(w));
                         return TRUE;
                     }),
                     win);
    gtk_widget_add_controller(win, keys);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_top(box, 14);
    gtk_widget_set_margin_bottom(box, 14);
    gtk_widget_set_margin_start(box, 16);
    gtk_widget_set_margin_end(box, 16);
    gtk_window_set_child(GTK_WINDOW(win), box);
    GtkWidget *hint = new_label("The QMX's configuration menu, read over CAT. Changes are written "
                                "to the radio's memory when you press Write, and take effect at once.",
                                "hint", 0.0f);
    gtk_label_set_wrap(GTK_LABEL(hint), TRUE);
    gtk_box_append(GTK_BOX(box), hint);
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(scroll, TRUE);
    form->list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_margin_end(form->list, 12);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), form->list);
    gtk_box_append(GTK_BOX(box), scroll);
    form->status = new_label("", "hint", 0.0f);
    gtk_label_set_wrap(GTK_LABEL(form->status), TRUE);
    gtk_box_append(GTK_BOX(box), form->status);
    GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(buttons, GTK_ALIGN_END);
    gtk_box_append(GTK_BOX(box), buttons);
    auto button = [buttons](const char *label, bool primary) {
        GtkWidget *b = gtk_button_new_with_label(label);
        gtk_widget_add_css_class(b, "key");
        if (primary)
            gtk_widget_add_css_class(b, "on");
        gtk_box_append(GTK_BOX(buttons), b);
        return b;
    };
    GtkWidget *reload = button("Reload", false);
    GtkWidget *close = button("Close", false);
    form->write = button("Write to radio", true);

    auto read = [form] {
        if (!form->panel->qmx_radio()) {
            form->say("Connect a QMX to read its menu.");
            return;
        }
        form->say("Reading the menu from the radio…");
        gtk_widget_set_sensitive(form->write, FALSE);
        form->panel->read_qmx_menu([form](bool ok) {
            if (!*form->open)
                return;
            form->fill();
            gtk_widget_set_sensitive(form->write, !form->rows.empty());
            form->say(!ok ? "The radio went away before the menu was read."
                      : form->panel->qmx_menu.empty()
                          ? "The radio did not answer the menu commands (MM needs firmware 1_02_006 or later)."
                          : fmt("%zu settings read.", form->rows.size()));
        });
    };
    on_signal(reload, "clicked", read);
    on_signal(close, "clicked", [win] { gtk_window_destroy(GTK_WINDOW(win)); });
    on_signal(form->write, "clicked", [form] {
        std::vector<std::pair<qmx::MenuItem, std::string>> changes;
        for (const MenuForm::Row &r : form->rows)
            if (const std::string v = r.get(); v != r.item.value)
                changes.emplace_back(r.item, v);
        if (changes.empty()) {
            form->say("Nothing changed.");
            return;
        }
        form->say("Writing…");
        form->panel->write_qmx_menu(changes, [form](std::map<std::string, std::string> values,
                                                    std::vector<std::string> refused) {
            if (!*form->open)
                return;
            std::string bad;
            for (MenuForm::Row &r : form->rows)
                if (auto v = values.find(r.item.path); v != values.end()) {
                    r.item.value = v->second;
                    r.put(v->second);      // what the radio has now
                    if (std::find(refused.begin(), refused.end(), r.item.path) != refused.end())
                        bad += (bad.empty() ? "" : ", ") + r.item.name;
                }
            form->say(bad.empty() ? fmt("%zu setting(s) written.", values.size())
                                  : "The radio refused: " + bad + ".");
        });
    });
    gtk_window_present(GTK_WINDOW(win));
    read();
}

// ---- speaker and microphone -------------------------------------------------------------

void Panel::show_audio_settings()
{
    if (settings_win) {
        gtk_window_present(GTK_WINDOW(settings_win));
        return;
    }
    Dialog d(this, "Audio devices");
    // not the QMX's own card: see is_qmx_device()
    // ... nor the panel's own devices for other programs (set_digi_audio())
    auto not_qmx = [](std::vector<AudioDevice> v) {
        std::erase_if(v, [](const AudioDevice &a) {
            return is_qmx_device(a.name) || is_qmx_device(a.element)
                   || a.element.find("rigface_receive") != std::string::npos
                   || a.element.find("rigface_transmit") != std::string::npos;
        });
        return v;
    };
    const std::string sink = !args.audio_sink.empty() ? args.audio_sink : cfg["audio_sink"].str();
    auto out = std::make_shared<DeviceChoice>(not_qmx(audio_devices(false)),
                                              is_qmx_device(sink) ? "" : sink, "System default");
    d.add("Speaker", out->widget, "Where received audio is played.");
    const std::string src = cfg["audio_source"].str();
    auto in = std::make_shared<DeviceChoice>(not_qmx(audio_devices(true)),
                                             is_qmx_device(src) ? "" : src, "System default");
    d.add("Microphone", in->widget,
          "What is transmitted in the voice modes; for WSJT-X and the like, "
          "the device that program plays into.");
    const std::string host = cfg["rigctld_address"].str("127.0.0.1");
    const std::string where =
        (rigctld && rigctld->running()
             ? fmt("Hamlib NET rigctl on %s port %d", host.c_str(), rigctld_port())
             : rigctld_port() ? fmt("Hamlib NET rigctl: port %d is in use", rigctld_port())
                              : std::string("Hamlib NET rigctl: off (rigctld_port in the settings file)"))
        + "\n"
        + (flrig_server && flrig_server->running()
               ? fmt("flrig on %s port %d", host.c_str(), flrig_port())
               : flrig_port() ? fmt("flrig: port %d is in use (is flrig running?)", flrig_port())
                              : std::string("flrig: off (flrig_port in the settings file)"));
    GtkWidget *cat = new_label(where.c_str(), "hint", 0.0f);
    gtk_label_set_selectable(GTK_LABEL(cat), TRUE);
    d.add("Rig control", cat,
          "For WSJT-X, JS8Call, fldigi and loggers: frequency, mode, PTT and the knobs. "
          "Choose either radio type in the other program.");
    // a rig behind rigctld hands over audio, not I/Q: which devices carry it
    std::shared_ptr<DeviceChoice> rig_in, rig_out;
    if (parse_radio(cfg["radio"].str()).hamlib) {
        auto not_ours = [](std::vector<AudioDevice> v) {
            std::erase_if(v, [](const AudioDevice &a) {
                return a.element.find("rigface_receive") != std::string::npos
                       || a.element.find("rigface_transmit") != std::string::npos;
            });
            return v;
        };
        rig_in = std::make_shared<DeviceChoice>(not_ours(audio_devices(true)),
                                                cfg["hamlib_audio_in"].str(), "None");
        d.add("Rig receive audio", rig_in->widget,
              "The sound device that carries the rig's received audio (its USB codec, or the "
              "sound card it is wired to). The panel's receiver, filters and scope work on it. "
              "None: the panel controls the rig and shows its meters, silently.");
        rig_out = std::make_shared<DeviceChoice>(not_ours(audio_devices(false)),
                                                 cfg["hamlib_audio_out"].str(), "None");
        d.add("Rig transmit audio", rig_out->widget,
              "Where the microphone (or a data program) is played for the rig to transmit. "
              "Never the speaker: what is played here goes out on the air.");
    }
    GtkWidget *digi = nullptr;
    if (digi_audio_possible()) {
        digi = gtk_switch_new();
        gtk_switch_set_active(GTK_SWITCH(digi), cfg["digi_audio"].boolean());
        const std::string hint =
            "On: while the panel runs there are two more sound devices. In WSJT-X and "
            "the like choose \"Rigface receive\" (rigface_receive) as the input and "
            "\"Rigface transmit\" (rigface_transmit) as the output. DIGI then transmits "
            "that program in place of the microphone; the speaker goes on playing."
            + (digi_audio_error.empty() ? "" : "\nNot there now: " + digi_audio_error + ".");
        d.add("Devices for other programs", digi, hint.c_str());
    }
    GtkWidget *win_ = d.win;
    d.button("Cancel", false, [win_] { gtk_window_destroy(GTK_WINDOW(win_)); });
    d.button("Save", true, [this, win_, in, out, digi, rig_in, rig_out] {
        const std::string sink_ = out->get(), source = in->get();
        const bool digi_on = digi && gtk_switch_get_active(GTK_SWITCH(digi));
        const std::string rig_source = rig_in ? rig_in->get() : "", rig_sink = rig_out ? rig_out->get() : "";
        const bool rig = rig_in && rig_out;
        gtk_window_destroy(GTK_WINDOW(win_));
        apply_audio_settings(sink_, source);
        if (rig)
            apply_hamlib_audio(rig_source, rig_sink);
        if (digi)
            set_digi_audio(digi_on);
    });
    gtk_window_present(GTK_WINDOW(d.win));
}

// ---- spots: POTA and DX cluster ------------------------------------------------------------

void Panel::show_spots()
{
    const int64_t at = unix_now();
    scope->spots.clear();
    for (const spots::Spot &sp : spot_list)
        scope->spots.push_back({sp.freq, sp.call, spots::describe(sp, at), sp.pota});
    scope->queue_draw();
}

void Panel::show_spots_settings()
{
    if (settings_win) {
        gtk_window_present(GTK_WINDOW(settings_win));
        return;
    }
    Dialog d(this, "Spots");
    GtkWidget *pota = gtk_switch_new();
    gtk_switch_set_active(GTK_SWITCH(pota), cfg["spots_pota"].boolean());
    d.add("POTA activators", pota,
          "Every minute from api.pota.app: parks on the air, as green flags on the scope.");
    GtkWidget *cluster = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(cluster), cfg["spots_cluster"].str().c_str());
    gtk_entry_set_placeholder_text(GTK_ENTRY(cluster), "host:port, e.g. dxc.nc7j.com:7373");
    d.add("DX cluster", cluster, "A telnet DX cluster; empty: none. Spots show as amber flags.");
    GtkWidget *call = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(call), cfg["spots_call"].str().c_str());
    gtk_entry_set_placeholder_text(GTK_ENTRY(call),
                                   cfg["cw_call"].str().empty() ? "N0CALL" : cfg["cw_call"].str().c_str());
    d.add("Callsign", call, "To log in to the cluster; empty: the CW memories' callsign.");
    GtkWidget *age = gtk_spin_button_new_with_range(1, 240, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(age), double(cfg["spots_age"].integer(15)));
    GtkWidget *err = d.add("Forget after (min)", age,
                           "Cluster spots older than this are dropped. Click a flag to tune to it.");
    GtkWidget *win = d.win;
    d.button("Cancel", false, [win] { gtk_window_destroy(GTK_WINDOW(win)); });
    d.button("Save", true, [this, win, pota, cluster, call, age, err] {
        const std::string where = trim(gtk_editable_get_text(GTK_EDITABLE(cluster)));
        std::string host;
        int port = 0;
        if (!where.empty() && !spots::parse_host_port(where, host, port)) {
            set_label(err, "The DX cluster must be host:port (the port is a number).");
            gtk_widget_add_css_class(err, "error");
            return;
        }
        cfg["spots_pota"] = bool(gtk_switch_get_active(GTK_SWITCH(pota)));
        cfg["spots_cluster"] = where;
        cfg["spots_call"] = trim(gtk_editable_get_text(GTK_EDITABLE(call)));
        cfg["spots_age"] = int(gtk_spin_button_get_value(GTK_SPIN_BUTTON(age)));
        save_config();
        gtk_window_destroy(GTK_WINDOW(win));
        start_spots();
    });
    gtk_window_present(GTK_WINDOW(d.win));
}

// ---- transverters --------------------------------------------------------------------------

void Panel::transverters_changed()
{
    for (auto &[name, k] : xvtr_keys)
        gtk_box_remove(GTK_BOX(band_row_), k.button);
    xvtr_keys.clear();
    for (const Xvtr &x : transverters()) {
        const std::string name = x.name;
        xvtr_keys.emplace_back(name, key(name, [this, name] { select_band(name); }, nullptr, {"xvtr"}));
        gtk_box_append(GTK_BOX(band_row_), xvtr_keys.back().second.button);
    }
    scope->band_plan = band_plan();
}

void Panel::show_transverters()
{
    if (settings_win) {
        gtk_window_present(GTK_WINDOW(settings_win));
        return;
    }
    Dialog d(this, "Transverters");
    struct Line {
        GtkWidget *name, *lo, *hi, *osc, *tx;
    };
    auto lines = std::make_shared<std::vector<Line>>();
    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    for (const auto &[text, width] : std::initializer_list<std::pair<const char *, int>>{
             {"Key", 70}, {"Band from, MHz", 120}, {"to, MHz", 120}, {"LO, MHz", 120}, {"TX", 50}}) {
        GtkWidget *l = new_label(text, "setcap", 0.0f);
        gtk_widget_set_size_request(l, width, -1);
        gtk_box_append(GTK_BOX(head), l);
    }
    d.add("", head, nullptr);
    const std::vector<Xvtr> now = transverters();
    auto mhz = [](double v) {
        GtkWidget *sp = gtk_spin_button_new_with_range(0, 99999, 0.001);
        gtk_spin_button_set_digits(GTK_SPIN_BUTTON(sp), 3);
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(sp), v);
        gtk_widget_set_size_request(sp, 120, -1);
        return sp;
    };
    for (int i = 0; i < MAX_XVTRS; ++i) {
        const Xvtr x = size_t(i) < now.size() ? now[size_t(i)] : Xvtr{};
        Line l{gtk_entry_new(), mhz(x.rf_lo / 1e6), mhz(x.rf_hi / 1e6), mhz(x.lo / 1e6), gtk_switch_new()};
        gtk_editable_set_text(GTK_EDITABLE(l.name), x.name.c_str());
        gtk_editable_set_width_chars(GTK_EDITABLE(l.name), 5);
        gtk_entry_set_max_length(GTK_ENTRY(l.name), 6);
        gtk_entry_set_placeholder_text(GTK_ENTRY(l.name), i == 0 ? "2m" : "");
        gtk_widget_set_size_request(l.name, 70, -1);
        gtk_switch_set_active(GTK_SWITCH(l.tx), x.tx);
        gtk_widget_set_valign(l.tx, GTK_ALIGN_CENTER);
        GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        for (GtkWidget *w : {l.name, l.lo, l.hi, l.osc, l.tx})
            gtk_box_append(GTK_BOX(box), w);
        lines->push_back(l);
        d.add(fmt("%d", i + 1).c_str(), box, nullptr);
    }
    GtkWidget *err = new_label("A 2 m transverter with a 116 MHz LO: 144 to 148 MHz, LO 116, and the "
                               "radio tunes 28 to 32 MHz. The readout, scope, spots and rigctld show "
                               "the real frequency. Clear a key's name to remove it.",
                               "hint", 0.0f);
    gtk_label_set_wrap(GTK_LABEL(err), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(err), 60);
    gtk_box_insert_child_after(GTK_BOX(d.box), err, d.grid);
    GtkWidget *win = d.win;
    d.button("Cancel", false, [win] { gtk_window_destroy(GTK_WINDOW(win)); });
    d.button("Save", true, [this, win, lines, err] {
        std::vector<Xvtr> list;
        auto hz = [](GtkWidget *sp) {
            return int64_t(std::llround(gtk_spin_button_get_value(GTK_SPIN_BUTTON(sp)) * 1e6));
        };
        for (const Line &l : *lines) {
            Xvtr x;
            x.name = trim(gtk_editable_get_text(GTK_EDITABLE(l.name)));
            if (x.name.empty())
                continue;
            x.rf_lo = hz(l.lo);
            x.rf_hi = hz(l.hi);
            x.lo = hz(l.osc);
            x.tx = gtk_switch_get_active(GTK_SWITCH(l.tx));
            list.push_back(x);
        }
        if (const std::string why = set_transverters(list); !why.empty()) {
            set_label(err, why);
            gtk_widget_add_css_class(err, "error");
            return;
        }
        gtk_window_destroy(GTK_WINDOW(win));
    });
    gtk_window_present(GTK_WINDOW(d.win));
}

// ---- the clock --------------------------------------------------------------------------

bool Panel::tick()
{
    const bool slow = PanelCore::tick();
    sync_scope();
    gtk_widget_set_visible(swr_bar, now.swr_locked);
    // RIT: the panel's own, or the one a QMX has on at the radio
    const std::optional<int> rit = display.rit_on ? std::optional<int>(display.rit) : now.rit;
    gtk_widget_set_visible(b_rit, rit.has_value());
    if (rit)
        set_label(b_rit, fmt("RIT %+d", *rit));
    set_class(b_sql, "off", now.squelched);
    if (now.live) {
        meter->dbm = now.dbm;
        meter->po = now.po;
        meter->po_text = now.po_text;
        if (now.drive) {
            meter->drive = Meter::Drive{now.drive->drv, now.drive->drv_peak, now.drive->alc_db,
                                        now.drive->text};
        } else {
            meter->drive.reset();
            if (txscope->live) {
                txscope->live = false;
                txscope->queue_draw();
            }
        }
        meter->queue_draw();
    }
    if (slow) {
        GDateTime *utc = g_date_time_new_now_utc();
        char *text = g_date_time_format(utc, "%H:%M:%S UTC");
        gtk_label_set_label(GTK_LABEL(clock), text);
        g_free(text);
        g_date_time_unref(utc);
        set_class(b_ovf, "warn", now.ovf);
        set_class(b_ovf, "off", !now.ovf);
        show_rec();
        if (display.voice == VOICE_REC)
            show_voice();                  // how long it has run
        show_status();
    }
    return true;
}

void Panel::on_close()
{
    if (closed_)
        return;
    if (settings_win)
        gtk_window_destroy(GTK_WINDOW(settings_win));
    shutdown();                            // transmit off, radio closed, settings saved
    if (tick_id_)
        g_source_remove(tick_id_);
    tick_id_ = 0;
}

// ---- command line ----------------------------------------------------------------------

#if defined(_WIN32)
#define QMX_TTY "COM3"
#define SINK_EXAMPLE "directsoundsink"
#elif defined(__APPLE__)
#define QMX_TTY "/dev/cu.usbmodem14201"
#define SINK_EXAMPLE "osxaudiosink device=73"
#else
#define QMX_TTY "/dev/ttyACM0"
#define SINK_EXAMPLE "alsasink device=hw:1"
#endif

static void usage(FILE *to)
{
    std::fputs(
        "usage: rigface [-h] [--version] [--radio ADDR] [--demo [{hpsdr,qmx}]]\n"
        "               [--rate {48000,96000,192000,384000}] [--audio-sink GST]\n"
        "               [--rigctld-port PORT] [--flrig-port PORT]\n"
        "\n"
        "GTK front panel for the Radioberry and other HPSDR Protocol-1 radios, and the\n"
        "QRP Labs QMX\n"
        "\n"
        "options:\n"
        "  -h, --help        show this help message and exit\n"
        "  --version         show the version and exit\n"
        "  --radio ADDR      network address of an HPSDR radio, or 'qmx' /\n"
        "                    'qmx:" QMX_TTY "' for a QMX on USB, or\n"
        "                    'hamlib:HOST:PORT' for a rig behind Hamlib's rigctld\n"
        "                    (default: discover)\n"
        "  --demo [{hpsdr,qmx}]\n"
        "                    run against a built-in simulated band (optionally as a QMX);\n"
        "                    works whether or not the RADIO menu offers the demo\n"
        "  --rate RATE       sample rate / scope span\n"
        "  --audio-sink GST  GStreamer sink, e.g. '" SINK_EXAMPLE "'\n"
        "  --rigctld-port PORT\n"
        "                    serve the Hamlib rigctld protocol on this TCP port\n"
        "                    (default 4532; 0 turns it off)\n"
        "  --flrig-port PORT\n"
        "                    serve flrig's XML-RPC protocol on this TCP port\n"
        "                    (default 12345; 0 turns it off)\n",
        to);
}

int run_app(int argc, char **argv)
{
#if defined(__APPLE__) || defined(_WIN32)
    use_bundle();
#endif
    Args args;
    auto fail = [](const std::string &why) {
        std::fprintf(stderr, "rigface: %s\n", why.c_str());
        usage(stderr);
        return 2;
    };
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        std::optional<std::string> value;
        if (a.rfind("--", 0) == 0 && a.find('=') != std::string::npos) {
            value = a.substr(a.find('=') + 1);
            a.erase(a.find('='));
        }
        auto need = [&]() -> bool {
            if (!value && i + 1 < argc)
                value = argv[++i];
            return value.has_value();
        };
        if (a == "-h" || a == "--help") {
            usage(stdout);
            return 0;
        } else if (a == "--version") {
            std::printf("rigface %s\n", RIGFACE_VERSION[0] ? RIGFACE_VERSION : "(version unknown)");
            return 0;
        } else if (a == "--demo") {
            if (!value && i + 1 < argc && argv[i + 1][0] != '-')
                value = argv[++i];
            args.demo = value.value_or("hpsdr");
            if (args.demo != "hpsdr" && args.demo != "qmx")
                return fail("--demo takes 'hpsdr' or 'qmx'");
        } else if (a == "--radio") {
            if (!need())
                return fail("--radio needs an address");
            args.radio = *value;
        } else if (a == "--rate") {
            if (!need())
                return fail("--rate needs a value");
            args.rate = std::atoi(value->c_str());
            if (std::find(std::begin(hpsdr::RATES), std::end(hpsdr::RATES), args.rate)
                == std::end(hpsdr::RATES))
                return fail("--rate must be 48000, 96000, 192000 or 384000");
        } else if (a == "--audio-sink") {
            if (!need())
                return fail("--audio-sink needs a GStreamer element");
            args.audio_sink = *value;
        } else if (a == "--rigctld-port") {
            if (!need())
                return fail("--rigctld-port needs a port number");
            char *end = nullptr;
            const long port = std::strtol(value->c_str(), &end, 10);
            if (value->empty() || *end || port < 0 || port > 65535)
                return fail("--rigctld-port must be 0..65535");
            args.rigctld_port = int(port);
        } else if (a == "--flrig-port") {
            if (!need())
                return fail("--flrig-port needs a port number");
            char *end = nullptr;
            const long port = std::strtol(value->c_str(), &end, 10);
            if (value->empty() || *end || port < 0 || port > 65535)
                return fail("--flrig-port must be 0..65535");
            args.flrig_port = int(port);
        } else {
            return fail("unknown argument " + a);
        }
    }

    struct Session {
        Args args;
        std::unique_ptr<Panel> panel;
    } session{args, nullptr};
    GtkApplication *app = gtk_application_new("io.github.rigface", G_APPLICATION_NON_UNIQUE);
    g_signal_connect(app, "activate", G_CALLBACK(+[](GtkApplication *a, gpointer data) {
                         auto *s = static_cast<Session *>(data);
                         if (!s->panel)
                             s->panel = std::make_unique<Panel>(a, s->args);
                         gtk_window_present(GTK_WINDOW(s->panel->win));
                     }),
                     &session);
    // macOS: Quit in the menu, Cmd-Q, the Dock and logging out end the program
    // from inside Cocoa without g_application_run() returning, unless there is
    // a "quit" action for them to call. Without this the radio was left as it
    // was (transmitting, a QMX in IQ mode) and the settings were not saved.
    GSimpleAction *quit = g_simple_action_new("quit", nullptr);
    g_signal_connect(quit, "activate", G_CALLBACK(+[](GSimpleAction *, GVariant *, gpointer data) {
                         auto *s = static_cast<Session *>(data);
                         if (s->panel)
                             gtk_window_close(GTK_WINDOW(s->panel->win));
                     }),
                     &session);
    g_action_map_add_action(G_ACTION_MAP(app), G_ACTION(quit));
    g_object_unref(quit);
#ifndef _WIN32
    // Ctrl-C and `kill` close the window properly: transmit off, settings saved.
    for (int sig : {SIGINT, SIGTERM})
        g_unix_signal_add(sig, +[](gpointer data) -> gboolean {
            auto *s = static_cast<Session *>(data);
            if (s->panel)
                gtk_window_close(GTK_WINDOW(s->panel->win));
            return G_SOURCE_CONTINUE;
        }, &session);
#endif
    const int status = g_application_run(G_APPLICATION(app), 0, nullptr);
    session.panel.reset();
    g_object_unref(app);
    return status;
}

}  // namespace rigface
