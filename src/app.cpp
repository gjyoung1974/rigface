// Rigface: the window and the operating logic.
#include "app.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <climits>
#include <mach-o/dyld.h>
#include <sys/stat.h>
#endif

#include <glib-unix.h>

#include "protocol.h"
#include "qmx.h"
#include "style_css.h"

namespace rigface {

namespace {

constexpr double TX_TIMEOUT = 180.0;       // seconds
constexpr size_t QUEUE_MAX = 40;           // I/Q blocks waiting for the DSP thread

struct Band {
    const char *name;
    double lo, hi;
    int64_t freq;                          // default frequency and mode
    Mode mode;
};
const Band BANDS[] = {
    {"160", 1.8e6, 2.0e6, 1'840'000, Mode::LSB},     {"80", 3.5e6, 4.0e6, 3'700'000, Mode::LSB},
    {"60", 5.25e6, 5.45e6, 5'357'000, Mode::USB},    {"40", 7.0e6, 7.3e6, 7'100'000, Mode::LSB},
    {"30", 10.1e6, 10.15e6, 10'120'000, Mode::CW},   {"20", 14.0e6, 14.35e6, 14'200'000, Mode::USB},
    {"17", 18.068e6, 18.168e6, 18'130'000, Mode::USB}, {"15", 21.0e6, 21.45e6, 21'250'000, Mode::USB},
    {"12", 24.89e6, 24.99e6, 24'950'000, Mode::USB}, {"10", 28.0e6, 29.7e6, 28'500'000, Mode::USB},
    {"6", 50.0e6, 54.0e6, 50'150'000, Mode::USB},
};

/// Sub-bands drawn under the scope: a simplified ARRL / IARU Region 2 plan to
/// match the band edges above. A guide only: check your own licence.
struct SubBand {
    double lo, hi;                         // kHz
    PlanSegment::Kind kind;
};
const SubBand SUB_BANDS[] = {
    {1800, 1840, PlanSegment::CW},     {1840, 1843, PlanSegment::DIGI},   {1843, 2000, PlanSegment::PHONE},
    {3500, 3570, PlanSegment::CW},     {3570, 3600, PlanSegment::DIGI},   {3600, 4000, PlanSegment::PHONE},
    {7000, 7040, PlanSegment::CW},     {7040, 7125, PlanSegment::DIGI},   {7125, 7300, PlanSegment::PHONE},
    {10100, 10130, PlanSegment::CW},   {10130, 10150, PlanSegment::DIGI},
    {14000, 14070, PlanSegment::CW},   {14070, 14150, PlanSegment::DIGI}, {14150, 14350, PlanSegment::PHONE},
    {18068, 18100, PlanSegment::CW},   {18100, 18110, PlanSegment::DIGI}, {18110, 18168, PlanSegment::PHONE},
    {21000, 21070, PlanSegment::CW},   {21070, 21150, PlanSegment::DIGI}, {21150, 21200, PlanSegment::CW},
    {21200, 21450, PlanSegment::PHONE},
    {24890, 24915, PlanSegment::CW},   {24915, 24930, PlanSegment::DIGI}, {24930, 24990, PlanSegment::PHONE},
    {28000, 28070, PlanSegment::CW},   {28070, 28300, PlanSegment::DIGI}, {28300, 29700, PlanSegment::PHONE},
    {50000, 50100, PlanSegment::CW},   {50100, 50300, PlanSegment::PHONE}, {50300, 50350, PlanSegment::DIGI},
    {50350, 54000, PlanSegment::PHONE},
};

/// The scope's band plan: every band's edges and its sub-bands.
std::vector<PlanSegment> band_plan()
{
    std::vector<PlanSegment> plan;
    for (const Band &b : BANDS)
        plan.push_back({b.lo, b.hi, PlanSegment::BAND});
    for (const SubBand &sb : SUB_BANDS)
        plan.push_back({sb.lo * 1e3, sb.hi * 1e3, sb.kind});
    return plan;
}

struct Passband {
    double lo, hi;
};
const Passband *filters(Mode m)
{
    static const Passband usb[] = {{100, 3000}, {200, 2600}, {300, 2100}};
    static const Passband lsb[] = {{-3000, -100}, {-2600, -200}, {-2100, -300}};
    static const Passband cw[] = {{-500, 500}, {-250, 250}, {-125, 125}};
    static const Passband am[] = {{-4500, 4500}, {-3000, 3000}, {-1500, 1500}};
    static const Passband fm[] = {{-7500, 7500}, {-5000, 5000}, {-3500, 3500}};
    static const Passband digi[] = {{50, 3000}, {200, 2800}, {300, 2400}};
    switch (m) {
    case Mode::DIGI: return digi;
    case Mode::LSB: return lsb;
    case Mode::CW: return cw;
    case Mode::AM: return am;
    case Mode::FM: return fm;
    case Mode::USB: break;
    }
    return usb;
}

/// How far a dragged passband may reach from the carrier, Hz.
Passband passband_limits(Mode m)
{
    switch (m) {
    case Mode::USB:
    case Mode::DIGI: return {0, 5000};
    case Mode::LSB: return {-5000, 0};
    case Mode::CW: return {-2000, 2000};
    case Mode::AM: return {-8000, 8000};
    case Mode::FM: return {-12000, 12000};
    }
    return {-5000, 5000};
}
constexpr double MIN_WIDTH = 50;           // Hz, the narrowest dragged filter

/// Scope trace smoothing: each new frame's weight, for AVG LOW, MID and HIGH.
const char *const AVG_NAMES[] = {"LOW", "MID", "HIGH"};
const double AVG_WEIGHTS[] = {0.75, 0.45, 0.2};

/// The filter a mode starts on: the widest for AM, FM and data, else the middle one.
int default_filter(Mode m)
{
    return (m == Mode::AM || m == Mode::FM || m == Mode::DIGI) ? 0 : 1;
}

const int STEPS[] = {1, 10, 100, 1000, 5000, 10000};

const char *const DEFAULTS = R"({
 "vfo": [{"freq": 7100000, "mode": "LSB"}, {"freq": 14200000, "mode": "USB"}],
 "cur": 0, "fil": {}, "bands": {}, "step": 100, "rate": 192000, "agc": "MID",
 "af": 35, "rf_gain": 20, "power": 25, "mic_gain": 4.0,
 "radio": "", "iq_swap": false, "audio_sink": "", "audio_source": "",
 "qmx_iq_swap": false, "qmx_usb_tx_audio": true, "qmx_audio_in": "", "qmx_audio_out": "",
 "qmx_port": "", "rigctld_port": 4532, "rigctld_address": "127.0.0.1",
 "split": false, "nb": 0, "nr": 0, "pb": {}, "peak": true, "avg": 1,
 "anf": false, "apf": 0, "cw_pitch": 600, "floor_auto": true,
 "keyer_port": "", "keyer_mode": "iambic_b", "keyer_wpm": 20, "keyer_swap": false,
 "cw_call": "", "band_rf": {}, "xvtr": [],
 "spots_pota": false, "spots_cluster": "", "spots_call": "", "spots_age": 15,
 "cw_mem": [["CQ", "CQ CQ DE {CALL} {CALL} K"], ["CQ POTA", "CQ POTA DE {CALL} {CALL} K"],
            ["599 TU", "TU 5NN"], ["AGN?", "AGN?"], ["CALL", "{CALL}"], ["QRZ?", "QRZ?"],
            ["RR TU", "RR TU 73"], ["73", "73 TU DE {CALL} E E"]]
})";

constexpr int CW_MEMORIES = 8;
const int CW_SPEEDS[] = {12, 15, 18, 20, 22, 25, 28, 30, 35};

std::string fmt(const char *format, ...) G_GNUC_PRINTF(1, 2);
std::string fmt(const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    char *s = g_strdup_vprintf(format, ap);
    va_end(ap);
    std::string out = s;
    g_free(s);
    return out;
}

std::string trim(const std::string &s)
{
    size_t a = s.find_first_not_of(" \t\r\n");
    size_t b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

const char *band_of(double freq)
{
    for (const Band &b : BANDS)
        if (b.lo <= freq && freq <= b.hi)
            return b.name;
    return nullptr;
}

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

struct Idle {
    std::shared_ptr<bool> alive;
    Fn fn;
};

gboolean run_idle(gpointer data)
{
    auto *i = static_cast<Idle *>(data);
    if (*i->alive)
        i->fn();
    return G_SOURCE_REMOVE;
}

void free_idle(gpointer data)
{
    delete static_cast<Idle *>(data);
}

/// Run fn on the GTK thread, unless the panel is gone by then. Any thread.
void idle(const std::shared_ptr<bool> &alive, Fn fn)
{
    g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, run_idle, new Idle{alive, std::move(fn)}, free_idle);
}

gboolean key_pressed(GtkEventControllerKey *, guint keyval, guint, GdkModifierType state,
                     gpointer data)
{
    return static_cast<Panel *>(data)->on_key(keyval, state);
}

// ---- the simulator process ---------------------------------------------------------

int free_udp_port()
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof a;
    int port = 0;
    if (s >= 0 && bind(s, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0
        && getsockname(s, reinterpret_cast<sockaddr *>(&a), &len) == 0)
        port = ntohs(a.sin_port);
    if (s >= 0)
        close(s);
    return port;
}

/// The directory this program is in, with its closing '/'; empty if unknown.
std::string exe_dir()
{
    char buf[4096];
#ifdef __APPLE__
    uint32_t size = sizeof buf;
    char real[PATH_MAX];
    ssize_t n = _NSGetExecutablePath(buf, &size) == 0 && realpath(buf, real) ? ssize_t(strlen(real)) : 0;
    if (n > 0)
        memcpy(buf, real, size_t(n));
#else
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
#endif
    if (n <= 0)
        return "";
    std::string dir(buf, size_t(n));
    dir.erase(dir.rfind('/') + 1);
    return dir;
}

/// `rigface-sim`, which is installed next to this program.
std::string sim_path()
{
    const std::string dir = exe_dir();
    if (!dir.empty() && access((dir + "rigface-sim").c_str(), X_OK) == 0)
        return dir + "rigface-sim";
    return "rigface-sim";                  // look on PATH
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

/// Start the simulator. With out_fd its standard output comes back on a pipe,
/// otherwise it is discarded. Returns 0 if it could not be started.
pid_t spawn_sim(std::vector<std::string> args, int *out_fd)
{
    const std::string path = sim_path();
    args.insert(args.begin(), path);
    args.push_back("--parent");
    args.push_back(std::to_string(getpid()));
    std::vector<char *> argv;
    for (std::string &a : args)
        argv.push_back(a.data());
    argv.push_back(nullptr);

    int fds[2] = {-1, -1};
    if (out_fd && pipe(fds) != 0)
        return 0;
    pid_t pid = fork();
    if (pid == 0) {
        int out = out_fd ? fds[1] : open("/dev/null", O_WRONLY);
        if (out >= 0)
            dup2(out, STDOUT_FILENO);
        if (out_fd)
            close(fds[0]);
        execvp(path.c_str(), argv.data());
        _exit(127);
    }
    if (out_fd) {
        close(fds[1]);
        if (pid > 0)
            *out_fd = fds[0];
        else
            close(fds[0]);
    }
    return pid > 0 ? pid : 0;
}

/// The first line a process prints, or "" if none arrives in time.
std::string read_line(int fd, double timeout)
{
    std::string line;
    const double end = monotonic() + timeout;
    for (;;) {
        pollfd p{fd, POLLIN, 0};
        int ms = int((end - monotonic()) * 1000);
        if (ms <= 0 || poll(&p, 1, ms) <= 0)
            return "";
        char c;
        if (read(fd, &c, 1) != 1)
            return "";
        if (c == '\n')
            return trim(line);
        line += c;
    }
}

}  // namespace

// ---- settings ----------------------------------------------------------------------

static std::string config_file(const char *program)
{
    char *p = g_build_filename(g_get_user_config_dir(), program, "config.json", nullptr);
    std::string out = p;
    g_free(p);
    return out;
}

std::string config_path()
{
    return config_file("rigface");
}

Json load_config()
{
    Json cfg = *Json::parse(DEFAULTS);
    cfg["qmx_smeter_cal"] = qmx::caps().smeter_cal;
    const Json defaults = cfg;
    // settings from before the program was renamed are read once if there are no new ones
    for (const std::string &path : {config_path(), config_file("radioberry-gui")}) {
        char *text = nullptr;
        if (!g_file_get_contents(path.c_str(), &text, nullptr, nullptr))
            continue;
        std::optional<Json> saved = Json::parse(text);
        g_free(text);
        if (!saved || !saved->is_object())
            continue;
        for (const auto &[key, value] : saved->object())
            cfg[key] = value;
        break;
    }
    // A hand-edited file must not be able to crash the panel.
    const Json &v = cfg.get("vfo");
    bool ok = v.is_array() && v.size() == 2;
    for (size_t i = 0; ok && i < 2; ++i)
        ok = v.at(i).is_object() && v.at(i).get("freq").is_number();
    if (!ok)
        cfg["vfo"] = defaults.get("vfo");
    cfg["cur"] = int(cfg["cur"].integer() == 1);
    for (const char *key : {"fil", "bands", "pb", "band_rf"})
        if (!cfg[key].is_object())
            cfg[key] = Json(Json::Object());
    if (cfg["step"].integer() < 1)
        cfg["step"] = 100;
    if (!cfg["xvtr"].is_array())
        cfg["xvtr"] = Json(Json::Array());
    return cfg;
}

std::string fmt_freq(int64_t hz)
{
    // dots between groups of three digits: 7.100.000, 144.200.000
    const std::string d = std::to_string(std::max<int64_t>(0, hz));
    std::string s;
    for (size_t i = 0; i < d.size(); ++i) {
        if (i && (d.size() - i) % 3 == 0)
            s += '.';
        s += d[i];
    }
    return s;
}

std::string fmt_step(int hz)
{
    return hz >= 1000 ? fmt("%g kHz", hz / 1000.0) : fmt("%d Hz", hz);
}

std::string fmt_width(double lo, double hi)
{
    const double w = hi - lo;
    return w >= 1000 ? fmt("%gk", w / 1000.0) : fmt("%d", int(w));
}

// ---- what rigctld clients operate ------------------------------------------------------

/// The panel as rigctld clients see it: the same controls as the front panel's.
struct PanelRig : rigctl::Rig {
    Panel &p;
    explicit PanelRig(Panel &panel) : p(panel) {}

    int64_t freq() override { return p.vfo()["freq"].integer(); }
    void set_freq(int64_t hz) override { p.set_freq(double(hz)); }
    Mode mode() override { return p.vfo_mode(); }
    int passband() override
    {
        const auto [lo, hi] = p.passband();
        return int(hi - lo);
    }
    bool set_mode(Mode m, int width) override
    {
        if (!p.caps().has_mode(m))
            return false;
        if (width > 0) {                   // the filter nearest that width
            auto off = [&](int i) {
                const auto [lo, hi] = p.filter_passband(m, i);
                return std::abs(hi - lo - width);
            };
            int best = 0;
            for (int i = 1; i < 3; ++i)
                if (off(i) < off(best))
                    best = i;
            p.cfg["fil"][mode_name(m)] = best;
        } else if (width == 0) {
            p.cfg["fil"][mode_name(m)] = default_filter(m);
        }
        p.set_mode(m);
        return true;
    }
    bool ptt() override { return p.tx_on || p.ext_tx; }
    bool set_ptt(bool on) override
    {
        p.set_tx(on);
        return p.tx_on == on;
    }
    int vfo() override { return int(p.cfg["cur"].integer()); }
    void set_vfo(int v) override
    {
        if (v != vfo())
            p.swap_vfo();
    }
    bool split() override { return p.split(); }
    void set_split(bool on) override
    {
        if (on != p.split())
            p.toggle_split();
    }
    int64_t tx_freq() override { return p.other_vfo()["freq"].integer(); }
    void set_tx_freq(int64_t hz) override { p.set_other_freq(double(hz)); }
    double strength() override { return p.meter->dbm + 73.0; }    // S9 is -73 dBm
    Caps caps() override
    {
        // transverter bands are tunable too (at their real frequencies)
        Caps c = p.caps();
        for (const Xvtr &x : p.transverters())
            c.freq_hi = std::max(c.freq_hi, x.rf_hi);
        return c;
    }
};

std::string Panel::start_rigctld()
{
    rigctld->stop();
    const int port = args.rigctld_port ? *args.rigctld_port : int(cfg["rigctld_port"].integer(4532));
    if (port <= 0 || port > 65535)
        return "";
    const std::string addr = cfg["rigctld_address"].str("127.0.0.1");
    try {
        rigctld->start(addr, port);
    } catch (const std::exception &e) {
        return fmt("rigctld on %s port %d: %s", addr.c_str(), port, e.what());
    }
    return "";
}

// ---- construction -------------------------------------------------------------------

Panel::Panel(GtkApplication *app_, const Args &args_) : app(app_), args(args_), cfg(load_config())
{
    if (args.rate)
        cfg["rate"] = args.rate;
    open_audio();
    dsp_thread_ = std::thread(&Panel::dsp_loop, this);

    build();
    apply_transverters();
    apply_caps();
    tick_id_ = g_timeout_add(
        33, +[](gpointer p) -> gboolean { return static_cast<Panel *>(p)->tick(); }, this);
    rig_link_ = std::make_unique<PanelRig>(*this);
    rigctld = std::make_unique<rigctl::Server>(*rig_link_);
    if (const std::string err = start_rigctld(); !err.empty())
        std::fprintf(stderr, "%s\n", err.c_str());
    if (paddle_error = start_paddle(); !paddle_error.empty())
        std::fprintf(stderr, "%s\n", paddle_error.c_str());
    pota_feed = std::make_unique<SpotFeed>(
        [this](std::vector<spots::Spot> got, bool replace) { on_spots(std::move(got), replace); },
        [this](const std::string &err) { pota_error = err; });
    cluster_feed = std::make_unique<SpotFeed>(
        [this](std::vector<spots::Spot> got, bool replace) { on_spots(std::move(got), replace); },
        [this](const std::string &err) { cluster_error = err; });
    start_spots();

    const std::string saved = cfg["radio"].str();
    if (!args.demo.empty())
        start_demo(args.demo);
    else if (!args.radio.empty() || !saved.empty())
        connect(!args.radio.empty() ? args.radio : saved);
    else
        search();
}

Panel::~Panel()
{
    on_close();
    {
        std::lock_guard<std::mutex> g(q_lock_);
        q_stop_ = true;
    }
    q_cond_.notify_all();
    if (dsp_thread_.joinable())
        dsp_thread_.join();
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

    g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", TRUE, nullptr);

    win = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(win), "Rigface");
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
    b_xvtr = badge("XVTR", "warn");
    gtk_widget_set_visible(b_xvtr, FALSE);
    for (GtkWidget *b : {b_trx, b_mode, b_xvtr, b_fil, b_agc, b_gain, b_split, b_rit, b_nb, b_nr, b_anf, b_apf, b_ovf})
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
    scope->on_passband = [this](double lo, double hi, bool shift) { set_passband(lo, hi, shift); };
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
    for (const Band &b : BANDS) {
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
    for (const Key *k : {&k_ab, &k_aeqb, &k_split})
        gtk_box_append(GTK_BOX(r), k->button);

    r = row(left, "FUNC");
    k_fil = key("", [this] { cycle_filter(); }, "FILTER");
    k_agc = key("", [this] { cycle_agc(); }, "AGC");
    k_nb = key("", [this] { cycle_nb(); }, "NB");
    k_nr = key("", [this] { cycle_nr(); }, "NR");
    k_anf = key("", [this] { toggle_anf(); }, "ANF");
    k_apf = key("", [this] { cycle_apf(); }, "APF");
    k_step = key("", [this] { cycle_step(); }, "STEP");
    k_span = key("", [this] { cycle_span(); }, "SPAN");
    for (const Key *k : {&k_fil, &k_agc, &k_nb, &k_nr, &k_anf, &k_apf, &k_step, &k_span})
        gtk_box_append(GTK_BOX(r), k->button);

    r = row(left, "SCOPE");
    k_peak = key("", [this] { toggle_peak(); }, "PEAK");
    k_avg = key("", [this] { cycle_avg(); }, "AVG");
    k_floor = key("", [this] { toggle_floor(); }, "FLOOR");
    for (const Key *k : {&k_peak, &k_avg, &k_floor})
        gtk_box_append(GTK_BOX(r), k->button);
    gap = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_size_request(gap, 10, -1);
    gtk_box_append(GTK_BOX(r), gap);
    gtk_box_append(GTK_BOX(r), new_label("CW", "rowcap", 0.0f));
    k_pitch = key("", [this] { cycle_pitch(); }, "PITCH");
    k_spot = key("ZERO-BEAT", [this] { zero_beat(); }, "SPOT");
    for (const Key *k : {&k_pitch, &k_spot})
        gtk_box_append(GTK_BOX(r), k->button);
    // scroll over PITCH: 10 Hz a click
    GtkEventController *ps = gtk_event_controller_scroll_new(GtkEventControllerScrollFlags(
        GTK_EVENT_CONTROLLER_SCROLL_VERTICAL | GTK_EVENT_CONTROLLER_SCROLL_DISCRETE));
    g_signal_connect(ps, "scroll",
                     G_CALLBACK(+[](GtkEventControllerScroll *, double, double dy, gpointer p) -> gboolean {
                         auto *self = static_cast<Panel *>(p);
                         self->set_cw_pitch(int(self->cfg["cw_pitch"].integer(600)) + (dy < 0 ? 10 : -10));
                         return TRUE;
                     }),
                     this);
    gtk_widget_add_controller(k_pitch.button, ps);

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
    };
    const Knob knobs[] = {
        {"AF", "af", 0, 100, +[](int v) { return fmt("%d", v); }},
        {"RF", "rf_gain", -12, 48, +[](int v) { return fmt("%+d dB", v); }},
        {"PWR", "power", 0, 100, +[](int v) { return fmt("%d %%", v); }},
    };
    int line = 0;
    for (const Knob &k : knobs) {
        GtkWidget *sc = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, k.lo, k.hi, 1);
        gtk_scale_set_draw_value(GTK_SCALE(sc), FALSE);
        gtk_widget_set_focusable(sc, FALSE);
        gtk_widget_set_hexpand(sc, TRUE);
        gtk_widget_set_size_request(sc, 190, -1);
        const int start = int(std::clamp<int64_t>(cfg[k.key].integer(), k.lo, k.hi));
        cfg[k.key] = start;
        gtk_range_set_value(GTK_RANGE(sc), start);
        GtkWidget *val = new_label(k.text(start).c_str(), "knobval", 1.0f);
        sliders[k.key] = sc;
        const std::string name = k.key;
        auto text = k.text;
        on_signal(sc, "value-changed", [this, sc, val, name, text] {
            const int v = int(gtk_range_get_value(GTK_RANGE(sc)));
            cfg[name] = v;
            set_label(val, text(v));
            if (name == "rf_gain") {
                if (syncing_gain_)         // following the band: apply_all() is under way
                    return;
                // the gain is remembered for the band it was set on
                if (const std::string band = band_name(vfo()["freq"].integer()); !band.empty())
                    cfg["band_rf"][band] = v;
            }
            apply_all();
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
    gtk_entry_set_placeholder_text(GTK_ENTRY(addr_entry), "192.168.1.50, or qmx");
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
    const std::pair<const char *, Fn> items[] = {
        {"Connect", typed},
        {"Search network and USB", [this] { search(); }},
        {"Demo (simulated band)", [this] { start_demo(); }},
        {"Demo (simulated QMX)", [this] { start_demo("qmx"); }},
        {"Disconnect", [this] { disconnect(); }},
        {"Audio devices…", [this] { show_audio_settings(); }},
        {"QMX settings…", [this] { show_qmx_settings(); }},
        {"QMX menu…", [this] { show_qmx_menu(); }},
        {"CW memories…", [this] { show_cw_memories(); }},
        {"Spots (POTA, DX cluster)…", [this] { show_spots_settings(); }},
        {"Transverters…", [this] { show_transverters(); }},
    };
    for (const auto &[label, fn] : items) {
        GtkWidget *b = gtk_button_new_with_label(label);
        on_signal(b, "clicked", go(fn));
        gtk_box_append(GTK_BOX(box), b);
    }
    gtk_popover_set_child(GTK_POPOVER(pop), box);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(mb), pop);
    return mb;
}

// ---- state -> radio / display -------------------------------------------------------

Caps Panel::caps() const
{
    return radio ? radio->caps : hpsdr::caps();
}

int Panel::rate() const
{
    const std::vector<int> rates = caps().rates;
    const int want = int(cfg.get("rate").integer());
    return std::find(rates.begin(), rates.end(), want) != rates.end() ? want : rates.back();
}

Mode Panel::vfo_mode()
{
    return mode_from(vfo()["mode"].str()).value_or(Mode::USB);
}

/// Fit the panel to the connected radio, then refresh everything.
void Panel::apply_caps()
{
    const Caps c = caps();
    for (auto &[m, k] : mode_keys)         // a mode the radio lacks (FM on a QMX) is not offered
        gtk_widget_set_visible(k.button, c.has_mode(m));
    for (const Band &b : BANDS)
        gtk_widget_set_sensitive(band_key(b.name).button,
                                 double(c.freq_lo) <= b.lo && b.hi <= double(c.freq_hi));
    for (auto &[name, k] : xvtr_keys)      // a transverter's IF must be in the radio's range
        for (const Xvtr &x : transverters())
            if (x.name == name)
                gtk_widget_set_sensitive(k.button, c.freq_lo <= x.rf_lo - x.lo && x.rf_hi - x.lo <= c.freq_hi);
    // the TX meter's DRV / ALC bars and the TX monitor: transmit made here (HPSDR)
    gtk_widget_set_visible(txscope->widget, std::strcmp(c.kind, "hpsdr") == 0);
    // knobs the radio has no use for (RF and PWR on a QMX) are hidden, caption and all
    for (GtkWidget *w : knob_rows["rf_gain"])
        gtk_widget_set_visible(w, c.has_rf_gain);
    for (GtkWidget *w : knob_rows["power"])
        gtk_widget_set_visible(w, c.has_drive);
    gtk_widget_set_sensitive(k_span.button, c.rates.size() > 1);
    gtk_widget_set_visible(b_gain, c.has_rf_gain);
    meter->po_max = c.max_power;
    const bool is_qmx = std::strcmp(c.kind, "qmx") == 0;
    rx.iq_swap = cfg[is_qmx ? "qmx_iq_swap" : "iq_swap"].boolean();
    for (size_t i = 0; i < 2; ++i) {
        Json &v = cfg["vfo"][i];
        const std::optional<Mode> m = mode_from(v["mode"].str());
        if (!m || !c.has_mode(*m))
            v["mode"] = "USB";
        v["freq"] = clamp_freq(v["freq"].integer(), v["freq"].integer());
    }
    apply_all();
}

int Panel::filter_index(Mode mode)
{
    const Json &saved = cfg["fil"].get(mode_name(mode));
    return int(((saved.integer(default_filter(mode)) % 3) + 3) % 3);
}

std::pair<double, double> Panel::filter_passband(Mode mode, int index)
{
    const Json &saved = cfg["pb"].get(mode_name(mode)).at(size_t(index));
    if (saved.is_array() && saved.size() == 2 && saved.at(0).is_number() && saved.at(1).is_number()) {
        const Passband lim = passband_limits(mode);
        const double lo = std::clamp(saved.at(0).num(), lim.lo, lim.hi - MIN_WIDTH);
        const double hi = std::clamp(saved.at(1).num(), lo + MIN_WIDTH, lim.hi);
        return {lo, hi};
    }
    const Passband &p = filters(mode)[index];
    return {p.lo, p.hi};
}

std::pair<double, double> Panel::passband()
{
    const Mode mode = vfo_mode();
    return filter_passband(mode, filter_index(mode));
}

bool Panel::passband_edited(Mode mode, int index)
{
    return cfg["pb"].get(mode_name(mode)).at(size_t(index)).is_array();
}

void Panel::apply_radio()
{
    if (!radio)
        return;
    // through a transverter the radio tunes the IF
    const int64_t f = radio_freq(vfo()["freq"].integer());
    if (radio->rx_freq != f)
        levels_.clear();                   // another signal: S-meter calibration starts over
    radio->rx_freq = f;
    radio->tx_freq = radio_freq(tx_freq());
    radio->set_mode(vfo_mode());
    radio->rf_gain = int(cfg["rf_gain"].integer());
    radio->drive = int(std::lround(cfg["power"].num() * 2.55));
    radio->set_mic_gain(cfg["mic_gain"].num(4.0));
    radio->set_rate(rate());
    if (const std::shared_ptr<QmxRadio> q = qmx_radio())
        q->cw_wpm = int(std::clamp<int64_t>(cfg["keyer_wpm"].integer(20), 5, 60));
}

/// Push the whole state to DSP, radio and every readout.
void Panel::apply_all()
{
    follow_band_gain();
    const Mode mode = vfo_mode();
    const auto [lo, hi] = passband();
    const std::tuple<Mode, double, double> dsp_key{mode, lo, hi};
    if (dsp_key_ != dsp_key) {
        dsp_key_ = dsp_key;
        rx.set_mode(mode, lo, hi);
        levels_.clear();
    }
    const std::string agc = cfg["agc"].str("MID");
    rx.agc = dsp::agc_from(agc).value_or(dsp::Agc::MID);
    const double af = cfg["af"].num() / 100.0;
    rx.volume = float(af * af * 3.0);
    const int nb = int(std::clamp<int64_t>(cfg["nb"].integer(), 0, 3));
    const int nr = int(std::clamp<int64_t>(cfg["nr"].integer(), 0, 3));
    rx.nb = nb;
    rx.nr = nr;
    const bool cw = mode == Mode::CW;
    const bool anf = cfg["anf"].boolean(), anf_live = anf && !cw && mode != Mode::FM;
    const int apf = int(std::clamp<int64_t>(cfg["apf"].integer(), 0, 3)), apf_live = cw ? apf : 0;
    const int pitch = int(std::clamp<int64_t>(cfg["cw_pitch"].integer(600), dsp::CW_PITCH_MIN,
                                              dsp::CW_PITCH_MAX));
    rx.anf = anf;
    rx.apf = apf;
    rx.cw_pitch = pitch;
    apply_radio();

    // A radio with an IF (the QMX) is not tuned to the centre of its I/Q.
    const int off = offset_ = radio ? radio->if_offset.load() : 0;
    const int64_t f = vfo()["freq"].integer();
    rx.offset = off;
    scope->pass_lo = lo;
    scope->pass_hi = hi;
    scope->mark = off;
    scope->cw_pitch = cw ? std::optional<int>(pitch) : std::nullopt;
    if (scope->rate != rate()) {
        scope->rate = rate();
        scope->clear();
    }
    // the other VFO on the scope: in split it carries this VFO's mode, as transmit does
    const size_t cur = size_t(cfg["cur"].integer());
    const bool sp = split();
    Json &other = other_vfo();
    const int64_t of = other["freq"].integer();
    const Mode om = sp ? mode : mode_from(other["mode"].str()).value_or(Mode::USB);
    const auto [olo, ohi] = filter_passband(om, filter_index(om));
    scope->other_mark = int(std::clamp<int64_t>(of - f + off, -10'000'000, 10'000'000));
    scope->other_lo = olo;
    scope->other_hi = ohi;
    scope->split = sp;
    scope->other_label = std::string(sp ? "TX " : "") + (cur ? "A" : "B");
    scope->retune(f - off);
    scope->queue_draw();
    // the readout shows where the signal goes while transmitting in split
    freq->freq = sp && (tx_on || ext_tx) ? of : f;
    freq->queue_draw();

    set_label(vfo_label, std::string(cur ? "VFO B" : "VFO A") + (sp ? "  RX" : ""));
    set_label(sub_label, fmt("%s%s  %s  %s", sp ? "TX " : "", cur ? "A" : "B",
                             fmt_freq(of).c_str(), sp ? mode_name(mode) : other["mode"].str().c_str()));
    set_class(sub_label, "split", sp);
    gtk_widget_set_visible(b_split, sp);
    set_class(k_split.button, "on", sp);
    gtk_widget_set_visible(b_nb, nb > 0);
    gtk_widget_set_visible(b_nr, nr > 0);
    set_label(b_nb, fmt("NB%d", nb));
    set_label(b_nr, fmt("NR%d", nr));
    set_label(k_nb.value, nb ? fmt("%d", nb) : "OFF");
    set_label(k_nr.value, nr ? fmt("%d", nr) : "OFF");
    set_class(k_nb.button, "on", nb > 0);
    set_class(k_nr.button, "on", nr > 0);
    // ANF is for voice and AM (it would notch a CW signal); APF, PITCH and SPOT for CW
    gtk_widget_set_visible(b_anf, anf_live);
    gtk_widget_set_visible(b_apf, apf_live > 0);
    set_label(b_apf, fmt("APF %d Hz", int(std::lround(pitch / dsp::apf_q(apf)))));
    set_label(k_anf.value, anf ? "ON" : "OFF");
    set_class(k_anf.button, "on", anf_live);
    set_label(k_apf.value, apf ? fmt("%d Hz", int(std::lround(pitch / dsp::apf_q(apf)))) : "OFF");
    set_class(k_apf.button, "on", apf_live > 0);
    gtk_widget_set_sensitive(k_anf.button, !cw && mode != Mode::FM);
    gtk_widget_set_sensitive(k_apf.button, cw);
    gtk_widget_set_sensitive(k_pitch.button, cw);
    gtk_widget_set_sensitive(k_spot.button, cw);
    // the CW memories: the QMX's own keyer, in CW mode only
    gtk_widget_set_visible(cw_row, cw && std::strcmp(caps().kind, "qmx") == 0);
    set_label(k_pitch.value, fmt("%d Hz", pitch));
    set_label(b_mode, mode_name(mode));
    const int fi = filter_index(mode);
    const char *edited = passband_edited(mode, fi) ? "*" : "";
    set_label(b_fil, fmt("FIL%d%s %s", fi + 1, edited, fmt_width(lo, hi).c_str()));
    set_label(b_agc, agc == "OFF" ? "AGC OFF" : "AGC-" + agc.substr(0, 1));
    const int rf = int(cfg["rf_gain"].integer());
    set_label(b_gain, rf < 0 ? fmt("ATT %d dB", -rf) : fmt("RF %+d dB", rf));
    const std::optional<Xvtr> xv = xvtr_at(f);
    gtk_widget_set_visible(b_xvtr, xv.has_value());
    if (xv)
        set_label(b_xvtr, fmt("XVTR %s  IF %s", xv->name.c_str(), fmt_freq(f - xv->lo).c_str()));
    set_label(k_fil.value, fmt("FIL%d%s  %s", fi + 1, edited, fmt_width(lo, hi).c_str()));
    const bool pk = cfg["peak"].boolean(true);
    const int avg = int(std::clamp<int64_t>(cfg["avg"].integer(1), 0, 2));
    scope->peak_hold = pk;
    scope->avg = AVG_WEIGHTS[avg];
    const bool fl = cfg["floor_auto"].boolean(true);
    scope->auto_floor = fl;
    set_label(k_floor.value, fl ? "AUTO" : "HOLD");
    set_class(k_floor.button, "on", fl);
    set_label(k_peak.value, pk ? "ON" : "OFF");
    set_class(k_peak.button, "on", pk);
    set_label(k_avg.value, AVG_NAMES[avg]);
    set_label(k_agc.value, agc);
    set_label(k_step.value, fmt_step(step()));
    set_label(k_span.value, fmt("%d kHz", rate() / 1000));
    for (auto &[m, k] : mode_keys)
        set_class(k.button, "on", m == mode);
    const std::string band = band_name(f);
    for (auto &[name, k] : band_keys)
        set_class(k.button, "on", name == band);
    for (auto &[name, k] : xvtr_keys)
        set_class(k.button, "on", name == band);
}

// ---- operating controls ----------------------------------------------------------------

void Panel::set_freq(double hz)
{
    vfo()["freq"] = clamp_freq(std::llround(hz), vfo()["freq"].integer());
    apply_all();
}

void Panel::tune(double delta)
{
    const double s = step();
    set_freq(std::round((double(vfo()["freq"].integer()) + delta) / s) * s);
}

void Panel::on_digit_tune(std::optional<int64_t> delta, int steps)
{
    if (!delta)
        tune(double(steps) * step());
    else
        set_freq(double(vfo()["freq"].integer() + *delta));
}

void Panel::on_scope_tune(double f, bool snap)
{
    // a click in CW lands on the signal clicked: zero-beat within a few pixels
    if (snap && vfo_mode() == Mode::CW && zero_beat(f, std::max(100.0, 4 * scope->hz_per_px())))
        return;
    const double grid = snap ? std::max(step(), 100) : 10;
    set_freq(std::round(f / grid) * grid);
}

void Panel::select_band(const std::string &name)
{
    const std::string cur = band_name(vfo()["freq"].integer());
    if (!cur.empty()) {
        const Json now = vfo();
        cfg["bands"][cur] = now;
    }
    const Json saved = cfg["bands"].get(name);
    if (saved.is_object() && saved.get("freq").is_number() && name != cur) {
        vfo()["freq"] = saved.get("freq").integer();
        vfo()["mode"] = saved.get("mode").str("USB");
    } else {
        for (const Band &b : BANDS)
            if (name == b.name) {
                vfo()["freq"] = b.freq;
                vfo()["mode"] = mode_name(b.mode);
            }
        for (const Xvtr &x : transverters())   // 200 kHz up, the usual SSB calling spot
            if (name == x.name) {
                vfo()["freq"] = x.rf_lo + std::min<int64_t>(200'000, (x.rf_hi - x.rf_lo) / 2);
                vfo()["mode"] = "USB";
            }
    }
    apply_caps();                          // a saved entry may not suit this radio
}

void Panel::set_mode(Mode mode)
{
    vfo()["mode"] = mode_name(mode);
    apply_all();
}

void Panel::cycle_filter()
{
    const Mode mode = vfo_mode();
    cfg["fil"][mode_name(mode)] = (filter_index(mode) + 1) % 3;
    apply_all();
}

void Panel::set_passband(double lo, double hi, bool shift)
{
    const Mode mode = vfo_mode();
    const Passband lim = passband_limits(mode);
    // what moved snaps to 10 Hz; an edge left alone keeps its preset value
    const auto [cur_lo, cur_hi] = passband();
    auto snap = [](double v) { return std::round(v / 10) * 10; };
    if (shift) {
        const double d = snap(lo - cur_lo);
        lo = cur_lo + d;
        hi = cur_hi + d;
    } else {
        lo = lo == cur_lo ? lo : snap(lo);
        hi = hi == cur_hi ? hi : snap(hi);
    }
    if (shift) {                           // keep the width, stop at the limits
        const double w = std::min(hi - lo, lim.hi - lim.lo);
        const double d = std::max(lim.lo - lo, 0.0) - std::max(hi - lim.hi, 0.0);
        lo += d;
        hi = lo + w;
    } else {
        // the edge being dragged stops short of the other one and the limits
        const bool lo_moved = lo != cur_lo;
        lo = std::clamp(lo, lim.lo, lim.hi - MIN_WIDTH);
        hi = std::clamp(hi, lim.lo + MIN_WIDTH, lim.hi);
        if (hi - lo < MIN_WIDTH) {
            if (lo_moved)
                lo = hi - MIN_WIDTH;
            else
                hi = lo + MIN_WIDTH;
        }
    }
    Json pb(Json::Array{Json(lo), Json(hi)});
    cfg["pb"][mode_name(mode)][size_t(filter_index(mode))] = pb;
    apply_all();
}

void Panel::reset_passband()
{
    const Mode mode = vfo_mode();
    Json &saved = cfg["pb"][mode_name(mode)];
    const size_t i = size_t(filter_index(mode));
    if (saved.is_array() && i < saved.size())
        saved[i] = Json();
    apply_all();
}

void Panel::toggle_peak()
{
    cfg["peak"] = !cfg["peak"].boolean(true);
    apply_all();
}

void Panel::cycle_avg()
{
    cfg["avg"] = int((std::clamp<int64_t>(cfg["avg"].integer(1), 0, 2) + 1) % 3);
    apply_all();
}

void Panel::toggle_floor()
{
    const bool on = !cfg["floor_auto"].boolean(true);
    cfg["floor_auto"] = on;
    if (on)
        scope->snap_floor();               // straight onto the noise as it is now
    apply_all();
}

void Panel::toggle_anf()
{
    cfg["anf"] = !cfg["anf"].boolean();
    apply_all();
}

void Panel::cycle_apf()
{
    cfg["apf"] = (std::clamp<int64_t>(cfg["apf"].integer(), 0, 3) + 1) % 4;
    apply_all();
}

void Panel::set_cw_pitch(int hz)
{
    cfg["cw_pitch"] = std::clamp(hz, dsp::CW_PITCH_MIN, dsp::CW_PITCH_MAX);
    apply_all();
}

void Panel::cycle_pitch(int dir)
{
    // 50 Hz steps from 400 to 900, wrapping; off the grid goes to the next mark
    const int now = int(cfg["cw_pitch"].integer(600));
    int next = dir > 0 ? (now / 50 + 1) * 50 : ((now + 49) / 50 - 1) * 50;
    if (next > 900)
        next = 400;
    if (next < 400)
        next = 900;
    set_cw_pitch(next);
}

std::optional<double> Panel::zero_beat(std::optional<double> hz, double tol)
{
    if (vfo_mode() != Mode::CW || !scope->live || spot_.empty() || spot_frames_ < 6
        || spot_rate_ != rate()) {
        if (!hz)
            set_label(k_spot.value, "WAIT");
        return std::nullopt;
    }
    const int64_t f = vfo()["freq"].integer();
    double lo, hi;                         // where to look, Hz from the I/Q centre
    if (hz) {
        lo = *hz - double(spot_center_) - tol;
        hi = *hz - double(spot_center_) + tol;
    } else {                               // the passband and a quarter of its width either side
        const auto [plo, phi] = passband();
        const double margin = 0.25 * (phi - plo);
        const double dial = double(f - spot_center_);
        lo = dial + plo - margin;
        hi = dial + phi + margin;
    }
    const std::optional<double> at = dsp::find_peak(spot_, spot_rate_, lo, hi);
    if (!at) {
        if (!hz)
            set_label(k_spot.value, "NO SIGNAL");
        return std::nullopt;
    }
    const double target = std::round(double(spot_center_) + *at);
    const double moved = target - double(f);
    set_freq(target);
    set_label(k_spot.value, fmt("%+d Hz", int(std::lround(moved))));
    return moved;
}

void Panel::cycle_agc()
{
    const dsp::Agc now = dsp::agc_from(cfg["agc"].str()).value_or(dsp::Agc::MID);
    const size_t n = std::size(dsp::AGCS);
    const size_t i = size_t(std::find(std::begin(dsp::AGCS), std::end(dsp::AGCS), now)
                            - std::begin(dsp::AGCS));
    cfg["agc"] = dsp::agc_name(dsp::AGCS[(i + 1) % n]);
    apply_all();
}

void Panel::cycle_step()
{
    const int *at = std::find(std::begin(STEPS), std::end(STEPS), step());
    const size_t i = at == std::end(STEPS) ? 1 : size_t(at - std::begin(STEPS));
    cfg["step"] = STEPS[(i + 1) % std::size(STEPS)];
    apply_all();
}

void Panel::cycle_span()
{
    const std::vector<int> rates = caps().rates;
    const size_t i = size_t(std::find(rates.begin(), rates.end(), rate()) - rates.begin());
    cfg["rate"] = rates[(i + 1) % rates.size()];
    apply_all();
}

void Panel::swap_vfo()
{
    cfg["cur"] = int(1 - cfg["cur"].integer());
    apply_all();
}

void Panel::copy_vfo()
{
    const Json now = vfo();
    other_vfo() = now;
    apply_all();
}

int64_t Panel::tx_freq()
{
    return (split() ? other_vfo() : vfo())["freq"].integer();
}

void Panel::toggle_split()
{
    if (tx_on)                             // not in the middle of an over
        return;
    cfg["split"] = !split();
    apply_all();
}

void Panel::set_other_freq(double hz)
{
    other_vfo()["freq"] = clamp_freq(std::llround(hz), other_vfo()["freq"].integer());
    apply_all();
}

void Panel::cycle_nb()
{
    cfg["nb"] = (std::clamp<int64_t>(cfg["nb"].integer(), 0, 3) + 1) % 4;
    apply_all();
}

void Panel::cycle_nr()
{
    cfg["nr"] = (std::clamp<int64_t>(cfg["nr"].integer(), 0, 3) + 1) % 4;
    apply_all();
}

/// The radio was tuned with its own knob (called on the GTK thread).
void Panel::on_panel(const std::shared_ptr<Radio> &r, std::optional<int64_t> f,
                     std::optional<Mode> mode)
{
    if (r != radio || tx_on || ext_tx)
        return;
    if (f && r->rx_freq == *f)             // the radio's frequency is the IF through a transverter
        vfo()["freq"] = *f + (vfo()["freq"].integer() - radio_freq(vfo()["freq"].integer()));
    if (mode && r->caps.has_mode(*mode) && r->mode() == *mode)
        vfo()["mode"] = mode_name(*mode);
    apply_all();
}

void Panel::set_tx(bool on, bool tune)
{
    const std::shared_ptr<Radio> r = radio;
    if (on && !(r && r->streaming))
        return;
    if (on == tx_on)
        return;
    if (on) {
        if (const std::optional<Xvtr> x = xvtr_at(tx_freq()); x && !x->tx) {
            notice = "The " + x->name + " transverter is set to receive only";
            notice_until = monotonic() + 4.0;
            set_label(status_label, notice);
            return;
        }
    }
    tx_on = on;
    if (on) {
        tx_since = monotonic();
        muted = true;
        const bool carrier = tune || vfo_mode() == Mode::CW;
        r->tx_clear();
        r->tx_carrier = carrier;
        r->mox = true;
        if (!carrier) {
            try {
                mic->start();
            } catch (const AudioError &e) {
                std::fprintf(stderr, "microphone unavailable: %s\n", e.what());
            }
        }
        gtk_widget_add_css_class((tune ? k_tune : k_tx).button, "on");
    } else {
        mic->stop();
        if (r) {
            r->mox = false;
            r->tx_carrier = false;
            r->tx_clear();
        }
        gtk_widget_remove_css_class(k_tx.button, "on");
        gtk_widget_remove_css_class(k_tune.button, "on");
    }
    show_tx();
}

/// TX or RX on the indicators, whichever keyed it: this panel, or the radio's
/// own PTT, key or paddle. Receive audio is muted while either transmits.
void Panel::show_tx()
{
    const bool on = tx_on || ext_tx;
    muted = on;
    set_label(b_trx, on ? (tx_on ? "TX" : "TX (RADIO)") : "RX");
    set_class(b_trx, "rx", !on);
    set_class(b_trx, "tx", on);
    freq->tx = meter->tx = on;
    apply_all();                           // the readout moves to the TX VFO in split
    meter->queue_draw();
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
    const std::string name = raw ? raw : "";
    std::string ch = name.rfind("KP_", 0) == 0 ? name.substr(3) : name;
    if (ch == "period" || ch == "Decimal" || ch == "comma")
        ch = ".";
    if (ch.size() == 1 && (g_ascii_isdigit(ch[0]) || ch[0] == '.')) {
        entry = entry.value_or("") + ch;
    } else if (name == "BackSpace" && entry) {
        entry->pop_back();
        if (entry->empty())
            entry.reset();
    } else if (name == "Escape") {
        if (!entry) {
            set_tx(false);
            stop_cw();
        }
        entry.reset();
    } else if (name.size() == 2 && name[0] == 'F' && name[1] >= '1' && name[1] < '1' + CW_MEMORIES) {
        send_cw_memory(name[1] - '1');
    } else if ((name == "Return" || name == "KP_Enter") && entry) {
        char *end = nullptr;
        const double v = g_ascii_strtod(entry->c_str(), &end);
        if (end != entry->c_str() && *end == '\0') {
            const bool mhz = entry->find('.') != std::string::npos || v < 100;
            set_freq(v * (mhz ? 1e6 : 1e3));
        }
        entry.reset();
    } else if (name == "Right" || name == "Left") {
        tune(step() * (name == "Right" ? 1.0 : -1.0));
    } else if (name == "Up" || name == "Down") {
        tune(step() * (name == "Up" ? 10.0 : -10.0));
    } else {
        return false;
    }
    freq->entry = entry;
    freq->queue_draw();
    return true;
}

// ---- connection ------------------------------------------------------------------------

void Panel::stop_sim()
{
    if (sim > 0) {
        kill(sim, SIGTERM);
        waitpid(sim, nullptr, 0);
    }
    sim = 0;
    if (sim_fd_ >= 0)
        close(sim_fd_);
    sim_fd_ = -1;
}

void Panel::disconnect()
{
    set_tx(false);
    std::shared_ptr<Radio> old;
    {
        std::lock_guard<std::mutex> g(radio_lock_);
        old.swap(radio);
    }
    if (old)
        old->close();
    stop_sim();
    info.reset();
    status = "Not connected";
    scope->message = "NOT CONNECTED";
    apply_caps();
}

void Panel::connect(const std::string &addr, int port, const std::optional<RadioInfo> &info_,
                    bool keep_sim, const std::string &audio_in, const std::string &audio_out)
{
    if (addr.empty())
        return;
    const std::optional<RadioInfo> known = info_;      // may refer to this->info
    const pid_t keep = keep_sim ? sim : 0;
    const int keep_fd = keep_sim ? sim_fd_ : -1;
    if (keep_sim) {
        sim = 0;
        sim_fd_ = -1;
    }
    disconnect();
    sim = keep;
    sim_fd_ = keep_fd;
    if (!sim) {
        cfg["radio"] = addr;
        gtk_editable_set_text(GTK_EDITABLE(addr_entry), addr.c_str());
    }
    info = known;
    conn_t_ = monotonic();
    const RadioAddr where = parse_radio(addr);
    const std::string what = where.qmx ? "QMX" : addr;
    status = "Connecting to " + what + "…";
    scope->message = "WAITING FOR " + what;

    std::shared_ptr<Radio> r;
    Fn open;
    if (where.qmx) {
        auto q = std::make_shared<QmxRadio>();
        q->usb_tx_audio = cfg["qmx_usb_tx_audio"].boolean(true);
        q->caps.smeter_cal = cfg["qmx_smeter_cal"].num(q->caps.smeter_cal);
        std::weak_ptr<Radio> weak = q;
        q->on_panel = [this, alive = alive_, weak](std::optional<int64_t> f, std::optional<Mode> m) {
            idle(alive, [this, weak, f, m] {
                if (auto same = weak.lock())
                    on_panel(same, f, m);
            });
        };
        const std::string in = !audio_in.empty() ? audio_in : cfg["qmx_audio_in"].str();
        const std::string out = !audio_out.empty() ? audio_out : cfg["qmx_audio_out"].str();
        // plain "qmx" means the port chosen in the QMX settings (or the first one found)
        const std::string target = !where.target.empty() || sim ? where.target : cfg["qmx_port"].str();
        open = [q, target, in, out] { q->open(target, in, out); };
        r = q;
    } else {
        auto h = std::make_shared<HpsdrRadio>();
        h->rate = rate();
        open = [h, addr, port] { h->open(addr, port); };
        r = h;
    }
    r->on_iq = [this](int rate_, std::vector<cfloat> &&iq) { on_iq(rate_, std::move(iq)); };
    {
        std::lock_guard<std::mutex> g(radio_lock_);
        radio = r;
    }
    apply_radio();
    try {
        open();
    } catch (const IoError &e) {
        {
            std::lock_guard<std::mutex> g(radio_lock_);
            radio.reset();
        }
        status = "Cannot reach " + what + ": " + e.what();
        scope->message = "NOT CONNECTED";
        apply_caps();
        return;
    }
    apply_caps();
    if (!known && !where.qmx) {            // ask the radio what it is, off the GTK thread
        std::thread([this, alive = alive_, addr, port, r] {
            std::vector<hpsdr::Found> found = hpsdr::discover({addr}, port, 0.5);
            if (found.empty())
                return;
            RadioInfo i{found[0].name, found[0].version, ""};
            idle(alive, [this, r, i] {
                if (radio == r)
                    info = i;
            });
        }).detach();
    }
}

void Panel::search()
{
    disconnect();
    status = "Searching for a radio…";
    scope->message = "SEARCHING";
    std::thread([this, alive = alive_] {
        std::vector<hpsdr::Found> found = hpsdr::discover();
        std::vector<qmx::Port> usb = qmx::find();
        idle(alive, [this, found, usb] {
            if (radio)
                return;
            // with both kinds present, go back to the kind used last time
            if (!usb.empty() && (found.empty() || parse_radio(cfg["radio"].str()).qmx)) {
                connect("qmx:" + usb[0].tty);
            } else if (!found.empty()) {
                connect(found[0].addr, found[0].port,
                        RadioInfo{found[0].name, found[0].version, ""});
            } else {
                status = "No radio found — use RADIO to enter an address or start the demo";
                scope->message = "NO RADIO FOUND";
            }
        });
    }).detach();
}

void Panel::start_demo(const std::string &kind)
{
    disconnect();
    const int port = free_udp_port();
    const char *failed = "Could not start the simulator (rigface-sim)";
    if (kind == "qmx") {                   // CAT on a pty, the "sound card" over UDP
        sim = spawn_sim({"--qmx", "--iq-port", std::to_string(port)}, &sim_fd_);
        const std::string tty = sim ? read_line(sim_fd_, 3.0) : "";
        if (tty.empty()) {
            stop_sim();
            status = failed;
            return;
        }
        connect("qmx:" + tty, hpsdr::PORT, std::nullopt, true,
                "udpsrc address=127.0.0.1 port=" + std::to_string(port)
                    + " caps=audio/x-raw,format=F32LE,rate=48000,channels=2,layout=interleaved",
                "fakesink");
        return;
    }
    sim = spawn_sim({"--host", "127.0.0.1", "--port", std::to_string(port)}, nullptr);
    if (!sim) {
        status = failed;
        return;
    }
    connect("127.0.0.1", port, RadioInfo{"Demo radio", 0, ""}, true);
}

// ---- QMX settings ----------------------------------------------------------------------

QmxSettings Panel::qmx_settings()
{
    QmxSettings s;
    s.port = cfg["qmx_port"].str();
    s.usb_tx_audio = cfg["qmx_usb_tx_audio"].boolean(true);
    s.iq_swap = cfg["qmx_iq_swap"].boolean();
    s.smeter_cal = cfg["qmx_smeter_cal"].num(qmx::caps().smeter_cal);
    s.mic_gain = cfg["mic_gain"].num(4.0);
    s.audio_in = cfg["qmx_audio_in"].str();
    s.audio_out = cfg["qmx_audio_out"].str();
    s.keyer_port = cfg["keyer_port"].str();
    s.keyer_mode = keyer::mode_from(cfg["keyer_mode"].str()).value_or(keyer::Mode::IAMBIC_B);
    s.keyer_wpm = cfg["keyer_wpm"].num(20.0);
    s.keyer_swap = cfg["keyer_swap"].boolean();
    return s;
}

void Panel::apply_qmx_settings(const QmxSettings &s, bool connect_now)
{
    const QmxSettings old = qmx_settings();
    const bool rewire = s.port != old.port || s.usb_tx_audio != old.usb_tx_audio
                        || s.audio_in != old.audio_in || s.audio_out != old.audio_out;
    cfg["qmx_port"] = s.port;
    cfg["qmx_usb_tx_audio"] = s.usb_tx_audio;
    cfg["qmx_iq_swap"] = s.iq_swap;
    cfg["qmx_smeter_cal"] = s.smeter_cal;
    cfg["mic_gain"] = s.mic_gain;
    cfg["qmx_audio_in"] = s.audio_in;
    cfg["qmx_audio_out"] = s.audio_out;
    cfg["keyer_port"] = s.keyer_port;
    cfg["keyer_mode"] = keyer::mode_name(s.keyer_mode);
    cfg["keyer_wpm"] = s.keyer_wpm;
    cfg["keyer_swap"] = s.keyer_swap;
    save_config();
    show_cw_keys();
    if (s.keyer_port != old.keyer_port || s.keyer_mode != old.keyer_mode
        || s.keyer_wpm != old.keyer_wpm || s.keyer_swap != old.keyer_swap || !paddle_error.empty()) {
        paddle_error = start_paddle();
        if (!paddle_error.empty())
            std::fprintf(stderr, "%s\n", paddle_error.c_str());
    }

    const bool on_qmx = radio && std::strcmp(radio->caps.kind, "qmx") == 0;
    if (connect_now || (on_qmx && rewire && !sim)) {
        connect("qmx");
    } else if (on_qmx) {                   // the rest takes effect at once
        radio->caps.smeter_cal = s.smeter_cal;
        apply_caps();                      // ... the keyer speed (KS) too
    } else {
        apply_all();                       // the microphone gain is shared with other radios
    }
}

std::optional<double> Panel::calibrate_smeter(double ref_dbm)
{
    const std::shared_ptr<Radio> r = radio;
    if (!r || !r->streaming || std::strcmp(r->caps.kind, "qmx") != 0 || tx_on || ext_tx
        || r->adc_overflow || levels_.size() < 10)
        return std::nullopt;
    // the median of the last second, not one reading: the level follows peaks at once
    std::vector<double> lv(levels_.begin(), levels_.end());
    std::nth_element(lv.begin(), lv.begin() + lv.size() / 2, lv.end());
    const double level = lv[lv.size() / 2];
    // the meter shows level_dbfs - gain + smeter_cal (see tick())
    const double gain = r->caps.has_rf_gain ? cfg["rf_gain"].num() : 0.0;
    const double cal = std::round((ref_dbm - (level - gain)) * 10.0) / 10.0;
    cfg["qmx_smeter_cal"] = cal;
    r->caps.smeter_cal = cal;
    save_config();
    return cal;
}

// ---- CW key ------------------------------------------------------------------------------

std::string Panel::start_paddle()
{
    paddle.reset();
    const std::string port = cfg["keyer_port"].str();
    if (port.empty())
        return "";
    // the QMX keys or PTTs from DTR if it is set to: never hold its own port's lines up
    std::vector<std::string> qmx_ports = {cfg["qmx_port"].str()};
    for (const qmx::Port &p : qmx::find())
        qmx_ports.push_back(p.tty);
    if (std::find(qmx_ports.begin(), qmx_ports.end(), port) != qmx_ports.end())
        return "CW key: " + port + " is the QMX's own port, not a separate adapter";
    try {
        paddle = std::make_unique<keyer::Paddle>(
            port, keyer::mode_from(cfg["keyer_mode"].str()).value_or(keyer::Mode::IAMBIC_B),
            cfg["keyer_wpm"].num(20.0), cfg["keyer_swap"].boolean(),
            [this](bool down) { on_paddle(down); });
    } catch (const std::exception &e) {
        return std::string("CW key: ") + e.what();
    }
    return "";
}

void Panel::on_paddle(bool down)           // the paddle's thread
{
    std::shared_ptr<Radio> r;
    {
        std::lock_guard<std::mutex> g(radio_lock_);
        r = radio;
    }
    // only in CW, and not over the panel's own transmission; key up always goes through
    if (r && (!down || (!tx_on && r->mode() == Mode::CW)))
        r->cw_key(down);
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
    GtkWidget *win, *port, *usb_tx, *iq_swap, *cal, *mic;
    GtkWidget *kport, *kmode, *kwpm, *kswap;
    std::vector<std::string> ports;        // what each line of the port list stands for
    std::vector<std::string> kports;       // ... and of the CW key's
    std::optional<DeviceChoice> audio_in, audio_out;

    QmxSettings read() const
    {
        QmxSettings s;
        const guint at = gtk_drop_down_get_selected(GTK_DROP_DOWN(port));
        s.port = at < ports.size() ? ports[at] : "";
        s.usb_tx_audio = gtk_switch_get_active(GTK_SWITCH(usb_tx));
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

std::shared_ptr<QmxRadio> Panel::qmx_radio() const
{
    return std::dynamic_pointer_cast<QmxRadio>(radio);
}

std::string Panel::cw_memory_label(int n)
{
    const Json &m = cfg.get("cw_mem").at(size_t(n));
    const std::string label = trim(m.at(0).str());
    return !label.empty() ? label : trim(m.at(1).str()).substr(0, 8);
}

std::string Panel::cw_memory_text(int n)
{
    std::string text = cfg.get("cw_mem").at(size_t(n)).at(1).str();
    const std::string call = trim(cfg["cw_call"].str());
    for (size_t at; (at = text.find("{CALL}")) != std::string::npos;)
        text.replace(at, 6, call);
    return qmx::cw_text(text);
}

bool Panel::send_cw_memory(int n)
{
    const std::shared_ptr<QmxRadio> q = qmx_radio();
    if (n < 0 || n >= CW_MEMORIES || !q || !q->streaming || vfo_mode() != Mode::CW || tx_on)
        return false;
    if (cfg.get("cw_mem").at(size_t(n)).at(1).str().find("{CALL}") != std::string::npos
        && trim(cfg["cw_call"].str()).empty()) {
        cw_error = "CW memories: set your callsign (RADIO → CW memories…)";
        return false;
    }
    cw_error.clear();
    if (!q->send_cw(cw_memory_text(n)))
        return false;
    cw_mem_on_ = n;
    show_cw_keys();
    return true;
}

void Panel::stop_cw()
{
    if (const std::shared_ptr<QmxRadio> q = qmx_radio(); q && q->cw_sending)
        q->stop_cw();
}

void Panel::set_cw_wpm(int wpm)
{
    wpm = std::clamp(wpm, 5, 60);
    if (wpm == cfg["keyer_wpm"].integer(20))
        return;
    cfg["keyer_wpm"] = wpm;
    if (const std::shared_ptr<QmxRadio> q = qmx_radio())
        q->cw_wpm = wpm;
    if (paddle)                            // the paddle's keyer goes the same speed
        if (paddle_error = start_paddle(); !paddle_error.empty())
            std::fprintf(stderr, "%s\n", paddle_error.c_str());
    show_cw_keys();
}

void Panel::cycle_wpm()
{
    const int now = int(cfg["keyer_wpm"].integer(20));
    for (int w : CW_SPEEDS)
        if (w > now) {
            set_cw_wpm(w);
            return;
        }
    set_cw_wpm(CW_SPEEDS[0]);
}

void Panel::show_cw_keys()
{
    for (int i = 0; i < CW_MEMORIES && size_t(i) < cw_keys.size(); ++i) {
        set_label(cw_keys[size_t(i)].value, cw_memory_label(i));
        set_class(cw_keys[size_t(i)].button, "on", i == cw_mem_on_);
    }
    set_label(k_wpm.value, fmt("%d", int(cfg["keyer_wpm"].integer(20))));
    set_class(k_cwstop.button, "on", cw_mem_on_ >= 0);
}

void Panel::reset_swr()
{
    if (const std::shared_ptr<QmxRadio> q = qmx_radio())
        q->reset_swr();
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
    d.button("Save", true, [this, win, call, lines] {
        cfg["cw_call"] = trim(gtk_editable_get_text(GTK_EDITABLE(call)));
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

void Panel::read_qmx_menu(std::function<void(bool ok)> done)
{
    const std::shared_ptr<QmxRadio> q = qmx_radio();
    if (!q || !q->streaming) {
        done(false);
        return;
    }
    auto reader = std::make_shared<qmx::MenuReader>();
    q->post(
        [this, alive = alive_, reader, done](QmxRadio::Cat &cat) {
            if (reader->step(cat.query))
                return true;
            idle(alive, [this, reader, done] {
                qmx_menu = reader->items;
                done(true);
            });
            return false;
        },
        [alive = alive_, done] { idle(alive, [done] { done(false); }); });
}

void Panel::write_qmx_menu(const std::vector<std::pair<qmx::MenuItem, std::string>> &changes,
                           std::function<void(std::map<std::string, std::string>,
                                              std::vector<std::string>)> done)
{
    const std::shared_ptr<QmxRadio> q = qmx_radio();
    if (!q) {
        std::vector<std::string> all;
        for (const auto &c : changes)
            all.push_back(c.first.path);
        done({}, all);
        return;
    }
    q->post(
        [this, alive = alive_, changes, done](QmxRadio::Cat &cat) {
            std::map<std::string, std::string> values;
            std::vector<std::string> refused;
            for (const auto &[item, value] : changes) {
                bool ok = false;
                std::string now = item.value;
                for (const std::string &cmd : qmx::menu_set_commands(item, value)) {
                    cat.set(cmd);
                    now = cat.query("MM" + item.path).value_or(now);
                    if ((ok = g_ascii_strcasecmp(now.c_str(), value.c_str()) == 0))
                        break;
                }
                values[item.path] = now;
                if (!ok)
                    refused.push_back(item.path);
            }
            if (refused.size() < changes.size())
                cat.set("MU");             // into effect now, whatever "MM Effect" says
            idle(alive, [this, values, refused, done] {
                for (qmx::MenuItem &m : qmx_menu)
                    if (auto v = values.find(m.path); v != values.end())
                        m.value = v->second;
                done(values, refused);
            });
            return false;
        },
        [alive = alive_, changes, done] {
            std::vector<std::string> all;
            for (const auto &c : changes)
                all.push_back(c.first.path);
            idle(alive, [done, all] { done({}, all); });
        });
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

void Panel::open_audio()
{
    std::unique_ptr<AudioOut> out;
    try {
        out = std::make_unique<AudioOut>(!args.audio_sink.empty() ? args.audio_sink
                                                                  : cfg["audio_sink"].str());
    } catch (const AudioError &e) {
        std::fprintf(stderr, "audio output unavailable: %s\n", e.what());
    }
    {
        std::lock_guard<std::mutex> g(audio_lock_);
        audio.swap(out);
    }
    out.reset();                           // the old one, outside the lock
    if (mic)
        mic->stop();
    mic = std::make_unique<MicIn>([this](const float *s, size_t n) { on_mic(s, n); },
                                  cfg["audio_source"].str());
}

void Panel::apply_audio_settings(const std::string &sink, const std::string &source)
{
    if (sink == cfg["audio_sink"].str() && source == cfg["audio_source"].str()
        && args.audio_sink.empty())
        return;
    cfg["audio_sink"] = sink;
    cfg["audio_source"] = source;
    args.audio_sink.clear();               // chosen here: the command line no longer applies
    save_config();
    set_tx(false);                         // the microphone is about to be replaced
    open_audio();
}

void Panel::show_audio_settings()
{
    if (settings_win) {
        gtk_window_present(GTK_WINDOW(settings_win));
        return;
    }
    Dialog d(this, "Audio devices");
    const std::string sink = !args.audio_sink.empty() ? args.audio_sink : cfg["audio_sink"].str();
    auto out = std::make_shared<DeviceChoice>(audio_devices(false), sink, "System default");
    d.add("Speaker", out->widget, "Where received audio is played.");
    auto in = std::make_shared<DeviceChoice>(audio_devices(true), cfg["audio_source"].str(),
                                             "System default");
    d.add("Microphone", in->widget,
          "What is transmitted in the voice modes; for WSJT-X and the like, "
          "the device that program plays into.");
    const std::string where = rigctld && rigctld->running()
                                  ? fmt("Hamlib NET rigctl on %s port %d",
                                        cfg["rigctld_address"].str("127.0.0.1").c_str(),
                                        args.rigctld_port ? *args.rigctld_port
                                                          : int(cfg["rigctld_port"].integer(4532)))
                                  : std::string("off (rigctld_port in the settings file)");
    GtkWidget *cat = new_label(where.c_str(), "hint", 0.0f);
    gtk_label_set_selectable(GTK_LABEL(cat), TRUE);
    d.add("Rig control", cat,
          "For WSJT-X, JS8Call, fldigi and loggers: frequency, mode and PTT.");
    GtkWidget *win_ = d.win;
    d.button("Cancel", false, [win_] { gtk_window_destroy(GTK_WINDOW(win_)); });
    d.button("Save", true, [this, win_, in, out] {
        const std::string sink_ = out->get(), source = in->get();
        gtk_window_destroy(GTK_WINDOW(win_));
        apply_audio_settings(sink_, source);
    });
    gtk_window_present(GTK_WINDOW(d.win));
}

// ---- TX meter: drive and ALC, and the transmitted spectrum ---------------------------------

void Panel::show_tx_meter(const std::shared_ptr<Radio> &r)
{
    const bool visible = gtk_widget_get_visible(txscope->widget);
    const std::optional<TxMonitor> m = tx_on ? r->tx_monitor(visible) : std::nullopt;
    if (!m) {
        meter->drive.reset();
        drv_peak_ = alc_hold_ = 0.0;
        if (txscope->live) {
            txscope->live = false;
            txscope->queue_draw();
        }
        return;
    }
    // DRV: the RF envelope out of the radio, of what full drive and a
    // full-scale DAC would give; held peaks fall back at 0.5/s and 10 dB/s
    const double drv = std::clamp(m->peak * m->drive, 0.0, 1.0);
    drv_peak_ = std::max(drv, drv_peak_ - 0.5 * 0.033);
    alc_hold_ = std::max(m->alc_db, alc_hold_ - 10.0 * 0.033);
    Meter::Drive d{drv, drv_peak_, alc_hold_, std::nullopt};
    if (!std::isnan(m->fwd_sensor))        // the radio's own sensors, if it has them
        d.text = fmt("FWD %d%%  REF %d%%", int(std::lround(m->fwd_sensor * 100)),
                     int(std::lround(m->rev_sensor * 100)));
    meter->drive = d;
    if (visible) {
        txscope->live = true;
        txscope->push(m->spectrum, m->rate);
    }
}

// ---- spots: POTA and DX cluster ------------------------------------------------------------

void Panel::start_spots()
{
    pota_feed->stop();
    cluster_feed->stop();
    pota_error.clear();
    cluster_error.clear();
    if (cfg["spots_pota"].boolean())
        pota_feed->start_pota();
    const std::string where = trim(cfg["spots_cluster"].str());
    if (!where.empty()) {
        std::string host;
        int port = 0;
        std::string call = trim(cfg["spots_call"].str());
        if (call.empty())
            call = trim(cfg["cw_call"].str());
        if (!spots::parse_host_port(where, host, port))
            cluster_error = "DX cluster: " + where + " is not host:port";
        else if (call.empty())
            cluster_error = "DX cluster: set your callsign (Spots…) to log in";
        else
            cluster_feed->start_cluster(host, port, call);
    }
    // what an earlier source left behind goes with it
    spot_list.erase(std::remove_if(spot_list.begin(), spot_list.end(),
                                   [this](const spots::Spot &sp) {
                                       return sp.pota ? !pota_feed->running() : !cluster_feed->running();
                                   }),
                    spot_list.end());
    show_spots();
}

void Panel::on_spots(std::vector<spots::Spot> fresh, bool replace)
{
    const int64_t now = g_get_real_time() / 1000000;
    if (replace)                           // the POTA feed is the whole list of activations
        spot_list.erase(std::remove_if(spot_list.begin(), spot_list.end(),
                                       [](const spots::Spot &sp) { return sp.pota; }),
                        spot_list.end());
    const int64_t age = std::clamp<int64_t>(cfg["spots_age"].integer(15), 1, 240) * 60;
    spots::merge(spot_list, fresh, now, age);
    show_spots();
}

void Panel::show_spots()
{
    const int64_t now = g_get_real_time() / 1000000;
    const int64_t age = std::clamp<int64_t>(cfg["spots_age"].integer(15), 1, 240) * 60;
    spots::merge(spot_list, {}, now, age);         // expire old cluster spots
    scope->spots.clear();
    for (const spots::Spot &sp : spot_list)
        scope->spots.push_back({sp.freq, sp.call, spots::describe(sp, now), sp.pota});
    scope->queue_draw();
}

void Panel::tune_spot(size_t n)
{
    if (n >= spot_list.size())
        return;
    const spots::Spot sp = spot_list[n];
    if (sp.mode && caps().has_mode(*sp.mode))
        vfo()["mode"] = mode_name(*sp.mode);
    set_freq(sp.freq);
    notice = sp.call + (sp.ref.empty() ? "" : "  " + sp.ref) + (sp.text.empty() ? "" : "  " + sp.text);
    notice_until = monotonic() + 6.0;
    set_label(status_label, notice);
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

// ---- transverters and per-band RF gain ----------------------------------------------------

std::vector<Xvtr> Panel::transverters()
{
    std::vector<Xvtr> out;
    const Json &list = cfg.get("xvtr");
    for (size_t i = 0; i < list.size() && out.size() < size_t(MAX_XVTRS); ++i) {
        const Json &e = list.at(i);
        Xvtr x;
        x.name = trim(e.get("name").str());
        x.rf_lo = e.get("rf_lo").integer();
        x.rf_hi = e.get("rf_hi").integer();
        x.lo = e.get("lo").integer();
        x.tx = e.get("tx").boolean(true);
        if (!x.name.empty() && x.rf_hi > x.rf_lo && x.lo > 0 && x.lo < x.rf_lo)
            out.push_back(x);
    }
    return out;
}

std::optional<Xvtr> Panel::xvtr_at(int64_t f)
{
    for (const Xvtr &x : transverters())
        if (x.has(f))
            return x;
    return std::nullopt;
}

int64_t Panel::clamp_freq(int64_t f, std::optional<int64_t> from)
{
    if (xvtr_at(f))
        return f;
    const Caps c = caps();
    if (c.freq_lo <= f && f <= c.freq_hi)
        return f;
    if (from)                              // tuning off the end of a transverter's band
        if (const std::optional<Xvtr> x = xvtr_at(*from))
            return std::clamp(f, x->rf_lo, x->rf_hi);
    return std::clamp<int64_t>(f, c.freq_lo, c.freq_hi);
}

std::string Panel::band_name(int64_t f)
{
    if (const std::optional<Xvtr> x = xvtr_at(f))
        return x->name;
    const char *b = band_of(double(f));
    return b ? b : "";
}

std::string Panel::set_transverters(const std::vector<Xvtr> &list)
{
    const Caps c = caps();
    std::vector<std::string> names;
    for (const Xvtr &x : list) {
        const std::string n = x.name.empty() ? "a transverter" : x.name;
        if (x.name.empty())
            return "Every transverter needs a name (its band key).";
        for (const Band &b : BANDS)
            if (x.name == b.name)
                return x.name + " is already an HF band key; call it e.g. " + x.name + "m.";
        if (std::find(names.begin(), names.end(), x.name) != names.end())
            return "Two transverters are called " + x.name + ".";
        names.push_back(x.name);
        if (x.rf_hi <= x.rf_lo)
            return n + ": the band's top must be above its bottom.";
        if (x.lo <= 0 || x.lo >= x.rf_lo)
            return n + ": the LO must be below the band (RF = IF + LO).";
        if (x.rf_lo - x.lo < c.freq_lo || x.rf_hi - x.lo > c.freq_hi)
            return n + fmt(": its IF, %s to %s, is outside what the radio tunes (%s to %s).",
                           fmt_freq(x.rf_lo - x.lo).c_str(), fmt_freq(x.rf_hi - x.lo).c_str(),
                           fmt_freq(c.freq_lo).c_str(), fmt_freq(c.freq_hi).c_str());
        if (x.rf_lo <= c.freq_hi)
            return n + ": the band overlaps what the radio tunes directly.";
        for (const Xvtr &o : list)
            if (&o != &x && o.rf_lo <= x.rf_hi && x.rf_lo <= o.rf_hi)
                return x.name + " and " + o.name + " overlap.";
    }
    Json::Array arr;
    for (const Xvtr &x : list) {
        Json e{Json::Object()};
        e["name"] = x.name;
        e["rf_lo"] = x.rf_lo;
        e["rf_hi"] = x.rf_hi;
        e["lo"] = x.lo;
        e["tx"] = x.tx;
        arr.push_back(e);
    }
    cfg["xvtr"] = Json(arr);
    save_config();
    apply_transverters();
    apply_caps();
    return "";
}

void Panel::apply_transverters()
{
    for (auto &[name, k] : xvtr_keys)
        gtk_box_remove(GTK_BOX(band_row_), k.button);
    xvtr_keys.clear();
    std::vector<PlanSegment> plan = band_plan();
    for (const Xvtr &x : transverters()) {
        const std::string name = x.name;
        xvtr_keys.emplace_back(name, key(name, [this, name] { select_band(name); }, nullptr, {"xvtr"}));
        gtk_box_append(GTK_BOX(band_row_), xvtr_keys.back().second.button);
        plan.push_back({double(x.rf_lo), double(x.rf_hi), PlanSegment::BAND});
    }
    scope->band_plan = plan;
}

/// Each band keeps its own RF gain (preamp / attenuation): moving to another
/// band stores the gain of the one left and brings back the new one's.
void Panel::follow_band_gain()
{
    const std::string band = band_name(vfo()["freq"].integer());
    if (band == gain_band_)
        return;
    if (!gain_band_.empty())
        cfg["band_rf"][gain_band_] = int(cfg["rf_gain"].integer());
    gain_band_ = band;
    const Json &saved = cfg["band_rf"].get(band);
    if (band.empty() || !saved.is_number())
        return;
    const int g = int(std::clamp<int64_t>(saved.integer(), -12, 48));
    cfg["rf_gain"] = g;
    syncing_gain_ = true;
    gtk_range_set_value(GTK_RANGE(sliders["rf_gain"]), g);
    syncing_gain_ = false;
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

// ---- streaming -------------------------------------------------------------------------

void Panel::on_iq(int rate_, std::vector<cfloat> &&iq)      // radio's thread
{
    {
        std::lock_guard<std::mutex> g(q_lock_);
        if (q_.size() >= QUEUE_MAX)
            return;                        // the DSP thread is behind: drop the block
        q_.emplace_back(rate_, std::move(iq));
    }
    q_cond_.notify_one();
}

void Panel::dsp_loop()
{
    for (;;) {
        std::pair<int, std::vector<cfloat>> item;
        {
            std::unique_lock<std::mutex> g(q_lock_);
            q_cond_.wait(g, [this] { return q_stop_ || !q_.empty(); });
            if (q_stop_)
                return;
            item = std::move(q_.front());
            q_.pop_front();
        }
        const std::vector<float> out = rx.process(item.first, std::move(item.second));
        std::lock_guard<std::mutex> g(audio_lock_);
        if (audio && !muted && !out.empty())
            audio->write(out.data(), out.size());
    }
}

void Panel::on_mic(const float *samples, size_t n)          // GStreamer thread
{
    std::shared_ptr<Radio> r;
    {
        std::lock_guard<std::mutex> g(radio_lock_);
        r = radio;
    }
    if (r && tx_on)
        r->send_mic(samples, n);
}

bool Panel::tick()
{
    ++ticks_;
    const std::shared_ptr<Radio> r = radio;
    const bool live = r && r->streaming;
    if (live != scope->live) {
        scope->live = live;
        scope->queue_draw();
    }
    if (r && r->if_offset != offset_)      // the radio moved its LO (QMX in CW)
        apply_all();
    if (const bool ext = live && r->hw_tx && !tx_on; ext != ext_tx) {
        ext_tx = ext;                      // keyed (or released) at the radio itself
        show_tx();
    }
    const std::shared_ptr<QmxRadio> q = qmx_radio();
    gtk_widget_set_visible(swr_bar, live && q && q->swr_locked);
    const bool rit = live && q && q->rit_on;
    gtk_widget_set_visible(b_rit, rit);
    if (rit)
        set_label(b_rit, fmt("RIT %+d", q->rit.load()));
    if (cw_mem_on_ >= 0 && !(q && q->cw_sending)) {
        cw_mem_on_ = -1;
        show_cw_keys();
    }
    if (live) {
        if (rx.rate == scope->rate) {
            std::vector<float> power = rx.spectrum();
            scope->push(power);
            // zero-beat's spectrum: start over when the I/Q centre or the span moves
            const int64_t centre = vfo()["freq"].integer() - offset_;
            if (centre != spot_center_ || rx.rate != spot_rate_ || spot_.size() != power.size()) {
                spot_ = std::move(power);
                spot_center_ = centre;
                spot_rate_ = rx.rate;
                spot_frames_ = 0;
            } else {
                for (size_t i = 0; i < spot_.size(); ++i)
                    spot_[i] = std::max(power[i], spot_[i] * 0.9f);
                ++spot_frames_;
            }
        }
        const double gain = r->caps.has_rf_gain ? cfg["rf_gain"].num() : 0.0;
        meter->dbm = rx.level_dbfs - gain + r->caps.smeter_cal;
        levels_.push_back(rx.level_dbfs);
        if (levels_.size() > 30)
            levels_.pop_front();
        show_tx_meter(r);
        if (r->caps.max_power > 0) {       // the radio measures its own output
            const double fwd = r->fwd_power, swr = r->swr;
            const double w = std::isnan(fwd) ? 0.0 : fwd;
            meter->po = w / r->caps.max_power;
            meter->po_text = fmt("%.1f W", w)
                             + (std::isnan(swr) || swr == 0 ? "" : fmt("   SWR %.2f", swr));
        } else {
            meter->po = cfg["power"].num() / 100.0;
            meter->po_text.reset();
        }
        meter->queue_draw();
    } else {
        levels_.clear();
        if (tx_on)
            set_tx(false);
    }
    if (tx_on && monotonic() - tx_since > TX_TIMEOUT)
        set_tx(false);
    if (ticks_ % 300 == 0 && !spot_list.empty())
        show_spots();                      // ages move on; old cluster spots go
    if (ticks_ % 8 == 0) {
        GDateTime *now = g_date_time_new_now_utc();
        char *text = g_date_time_format(now, "%H:%M:%S UTC");
        gtk_label_set_label(GTK_LABEL(clock), text);
        g_free(text);
        g_date_time_unref(now);
        const bool ovf = live && r->adc_overflow;
        set_class(b_ovf, "warn", ovf);
        set_class(b_ovf, "off", !ovf);
        if (live) {
            const RadioInfo i = info ? *info : r->info().value_or(RadioInfo{"Radio", 0, ""});
            const std::string fw =
                !i.fw.empty() ? i.fw : i.version ? fmt("%d.%d", i.version / 10, i.version % 10) : "";
            status = (i.name.empty() ? "Radio" : i.name) + "  ·  "
                     + (sim ? "simulated band" : r->label()) + (fw.empty() ? "" : "  ·  fw " + fw)
                     + (paddle_error.empty() ? "" : "  ·  " + paddle_error)
                     + (cw_error.empty() ? "" : "  ·  " + cw_error)
                     + (pota_error.empty() ? "" : "  ·  " + pota_error)
                     + (cluster_error.empty() ? "" : "  ·  " + cluster_error);
        } else if (r && monotonic() - conn_t_ > 2.0) {
            const std::string err = r->error();
            status = !err.empty() ? err : "No response from " + r->label() + " — retrying";
        }
        if (paddle && !paddle->running()) {   // unplugged
            paddle_error = "CW key: " + paddle->error();
            std::fprintf(stderr, "%s\n", paddle_error.c_str());
            paddle.reset();
        }
        set_label(status_label, monotonic() < notice_until ? notice : status);
    }
    return true;
}

void Panel::on_close()
{
    if (closed_)
        return;
    closed_ = true;
    rigctld->stop();
    pota_feed->stop();
    cluster_feed->stop();
    paddle.reset();                        // its thread calls on_paddle()
    if (settings_win)
        gtk_window_destroy(GTK_WINDOW(settings_win));
    disconnect();
    *alive_ = false;
    if (tick_id_)
        g_source_remove(tick_id_);
    tick_id_ = 0;
    mic->stop();
    {
        std::lock_guard<std::mutex> g(audio_lock_);
        if (audio)
            audio->close();
    }
    save_config();
}

void Panel::save_config()
{
    const std::string path = config_path();
    char *dir = g_path_get_dirname(path.c_str());
    GError *err = nullptr;
    if (g_mkdir_with_parents(dir, 0755) != 0)
        std::fprintf(stderr, "could not save settings: %s\n", std::strerror(errno));
    else if (!g_file_set_contents(path.c_str(), cfg.dump().c_str(), -1, &err)) {
        std::fprintf(stderr, "could not save settings: %s\n", err->message);
        g_error_free(err);
    }
    g_free(dir);
}

// ---- command line ----------------------------------------------------------------------

#ifdef __APPLE__
#define QMX_TTY "/dev/cu.usbmodem14201"
#define SINK_EXAMPLE "osxaudiosink device=73"
#else
#define QMX_TTY "/dev/ttyACM0"
#define SINK_EXAMPLE "alsasink device=hw:1"
#endif

static void usage(FILE *to)
{
    std::fputs(
        "usage: rigface [-h] [--radio ADDR] [--demo [{hpsdr,qmx}]]\n"
        "               [--rate {48000,96000,192000,384000}] [--audio-sink GST]\n"
        "               [--rigctld-port PORT]\n"
        "\n"
        "GTK front panel for the Radioberry and other HPSDR Protocol-1 radios, and the\n"
        "QRP Labs QMX\n"
        "\n"
        "options:\n"
        "  -h, --help        show this help message and exit\n"
        "  --radio ADDR      network address of an HPSDR radio, or 'qmx' /\n"
        "                    'qmx:" QMX_TTY "' for a QMX on USB (default: discover)\n"
        "  --demo [{hpsdr,qmx}]\n"
        "                    run against a built-in simulated band (optionally as a QMX)\n"
        "  --rate RATE       sample rate / scope span\n"
        "  --audio-sink GST  GStreamer sink, e.g. '" SINK_EXAMPLE "'\n"
        "  --rigctld-port PORT\n"
        "                    serve the Hamlib rigctld protocol on this TCP port\n"
        "                    (default 4532; 0 turns it off)\n",
        to);
}

int run_app(int argc, char **argv)
{
#ifdef __APPLE__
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
    // Ctrl-C and `kill` close the window properly: transmit off, settings saved.
    for (int sig : {SIGINT, SIGTERM})
        g_unix_signal_add(sig, +[](gpointer data) -> gboolean {
            auto *s = static_cast<Session *>(data);
            if (s->panel)
                gtk_window_close(GTK_WINDOW(s->panel->win));
            return G_SOURCE_CONTINUE;
        }, &session);
    const int status = g_application_run(G_APPLICATION(app), 0, nullptr);
    session.panel.reset();
    g_object_unref(app);
    return status;
}

}  // namespace rigface
