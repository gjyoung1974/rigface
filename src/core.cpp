// Rigface: the operating logic (see core.h). No toolkit in here.
#include "core.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "net.h"
#include <strings.h>
#ifdef _WIN32
#include <windows.h>
#include <io.h>
#else
#include <pwd.h>
#include <sys/wait.h>
#endif
#ifdef __APPLE__
#include <climits>
#include <mach-o/dyld.h>
#endif

#if defined(__linux__) && !defined(__ANDROID__)
#include <sys/prctl.h>
#define RIGFACE_LOOPBACK 1                 // digi_audio: devices made with pw-loopback
#endif

#include "flrig.h"
#include "hamlib.h"
#include "protocol.h"
#ifdef RIGFACE_SIM_THREAD
#include "sim.h"
#endif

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

/// Waterfall sensitivity: the dB its colours span, for WF LOW, MID, HIGH and MAX.
const char *const WF_SENS_NAMES[] = {"LOW", "MID", "HIGH", "MAX"};
const double WF_RANGES[] = {80, 60, 40, 25};

const int ZOOMS[] = {1, 2, 4, 8};

const int STEPS[] = {1, 10, 100, 1000, 5000, 10000};

const char *const DEFAULTS = R"({
 "vfo": [{"freq": 7100000, "mode": "LSB"}, {"freq": 14200000, "mode": "USB"}],
 "cur": 0, "fil": {}, "bands": {}, "step": 100, "rate": 192000, "agc": "MID",
 "af": 35, "rf_gain": 20, "power": 25, "mic_gain": 4.0,
 "radio": "", "hpsdr_iq_swap": false, "audio_sink": "", "audio_source": "", "digi_audio": false,
 "qmx_iq_swap": false, "qmx_key_prompt": false, "qmx_usb_tx_audio": true, "qmx_start_at_radio": false, "qmx_audio_in": "", "qmx_audio_out": "", "hamlib_audio_in": "", "hamlib_audio_out": "",
 "qmx_port": "", "rigctld_port": 4532, "rigctld_address": "127.0.0.1", "flrig_port": 12345,
 "split": false, "nb": 0, "nr": 0, "pb": {}, "peak": true, "avg": 1,
 "anf": false, "apf": 0, "cw_pitch": 600, "floor_auto": true, "zoom": 1, "wf_sens": 1,
 "rec_dir": "", "squelch": 0, "sub_rx": false, "rit": 0, "rit_on": false, "xit_on": false,
 "comp": 0, "tx_bw": 1, "voice_repeat": 0,
 "keyer_port": "", "keyer_mode": "iambic_b", "keyer_wpm": 20, "keyer_swap": false,
 "cw_call": "", "cw_mem_radio": false, "band_rf": {}, "xvtr": [],
 "spots_pota": false, "spots_cluster": "", "spots_call": "", "spots_age": 15,
 "cw_mem": [["CQ", "CQ CQ DE {CALL} {CALL} K"], ["CQ POTA", "CQ POTA DE {CALL} {CALL} K"],
            ["599 TU", "TU 5NN"], ["AGN?", "AGN?"], ["CALL", "{CALL}"], ["QRZ?", "QRZ?"],
            ["RR TU", "RR TU 73"], ["73", "73 TU DE {CALL} E E"]]
})";

const int CW_SPEEDS[] = {12, 15, 18, 20, 22, 25, 28, 30, 35};

/// Squelch levels 1..3: dB over the band's noise in the passband.
const double SQUELCH_DB[] = {0, 5, 10, 16};
/// Seconds of listening before the voice message is sent again; 0: once.
const int VOICE_REPEATS[] = {0, 3, 5, 8, 12, 20, 30};

// The CW sidetone is written TONE_LEAD ahead of the clock, TONE_BLOCK at a
// time, so a key's change is heard that much later (and what the sound system
// adds), each one by the same amount. The lead has to cover what the sound
// system takes at a time (10 ms where it can be asked, see AudioOut): with
// less it runs dry and makes up the difference itself, with a gap in the
// tone. The phone and tablet's own output waits for 40 ms to queue up before
// it plays.
#if defined(__ANDROID__) || defined(RIGFACE_SIM_THREAD)
constexpr double TONE_LEAD = 0.060;
constexpr int SIDETONE_DEFAULT = 0;        // no key for it there yet
#else
constexpr double TONE_LEAD = 0.020;
constexpr int SIDETONE_DEFAULT = 40;
#endif
constexpr size_t TONE_BLOCK = AUDIO_RATE / 500;        // 2 ms
constexpr double TONE_HANG = 1.0;          // seconds of silence written after the last element
constexpr double TONE_REST_EVERY = 10.0;   // seconds between letting the stream run dry ...
constexpr double TONE_REST = 0.25;         // ... for this long

const char *band_of(double freq)
{
    for (const Band &b : BANDS)
        if (b.lo <= freq && freq <= b.hi)
            return b.name;
    return nullptr;
}

// ---- the simulator process ---------------------------------------------------------

int free_udp_port()
{
    net::init();
    int s = int(socket(AF_INET, SOCK_DGRAM, 0));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof a;
    int port = 0;
    if (s >= 0 && bind(s, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0
        && getsockname(s, reinterpret_cast<sockaddr *>(&a), &len) == 0)
        port = ntohs(a.sin_port);
    if (s >= 0)
        net::close(s);
    return port;
}

#ifdef _WIN32
/// `rigface-sim.exe`, which is installed next to this program.
std::string sim_path()
{
    const std::string path = exe_dir() + "rigface-sim.exe";
    return GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES ? path : "rigface-sim.exe";
}

/// One argument as CreateProcess's command line carries it (the rules are
/// those of CommandLineToArgvW: backslashes count only before a quote).
std::string quoted(const std::string &arg)
{
    if (!arg.empty() && arg.find_first_of(" \t\"") == std::string::npos)
        return arg;
    std::string out = "\"";
    size_t slashes = 0;
    for (const char c : arg) {
        if (c == '\\') {
            ++slashes;
        } else {
            if (c == '"')
                out.append(slashes + 1, '\\');
            slashes = 0;
        }
        out += c;
    }
    out.append(slashes, '\\');
    return out + "\"";
}

/// Start the simulator. With out_fd its standard output comes back on a pipe,
/// otherwise it is discarded. Returns 0 if it could not be started, else the
/// process's handle (in the type the other systems keep a process id in).
pid_t spawn_sim(std::vector<std::string> args, int *out_fd)
{
    args.insert(args.begin(), sim_path());
    args.push_back("--parent");
    args.push_back(std::to_string(GetCurrentProcessId()));
    std::string line;
    for (const std::string &a : args)
        line += (line.empty() ? "" : " ") + quoted(a);

    SECURITY_ATTRIBUTES inherit = {sizeof inherit, nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (out_fd) {
        if (!CreatePipe(&rd, &wr, &inherit, 0))
            return 0;
        SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    } else {
        wr = CreateFileA("NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                         OPEN_EXISTING, 0, nullptr);
    }
    STARTUPINFOA si = {};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi = {};
    // no console window of its own: it is a console program, the panel is not
    const bool ok = CreateProcessA(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                   nullptr, nullptr, &si, &pi);
    if (wr && wr != INVALID_HANDLE_VALUE)
        CloseHandle(wr);
    if (!ok) {
        if (rd)
            CloseHandle(rd);
        return 0;
    }
    CloseHandle(pi.hThread);
    if (out_fd)
        *out_fd = _open_osfhandle(intptr_t(rd), 0);
    return pid_t(intptr_t(pi.hProcess));
}

/// End a process spawn_sim() started, and wait until it has.
void end_process(pid_t pid)
{
    const HANDLE process = HANDLE(intptr_t(pid));
    TerminateProcess(process, 0);
    WaitForSingleObject(process, 5000);
    CloseHandle(process);
}

/// The first line a process prints, or "" if none arrives in time.
std::string read_line(int fd, double timeout)
{
    std::string line;
    const HANDLE pipe = HANDLE(_get_osfhandle(fd));
    const double end = monotonic() + timeout;
    for (;;) {
        DWORD there = 0;
        if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &there, nullptr))
            return "";                     // it ended without one
        if (!there) {
            if (monotonic() >= end)
                return "";
            Sleep(5);
            continue;
        }
        char c;
        if (_read(fd, &c, 1) != 1)
            return "";
        if (c == '\n')
            return trim(line);
        line += c;
    }
}
#else
/// `rigface-sim`, which is installed next to this program.
std::string sim_path()
{
    const std::string dir = exe_dir();
    if (!dir.empty() && access((dir + "rigface-sim").c_str(), X_OK) == 0)
        return dir + "rigface-sim";
    return "rigface-sim";                  // look on PATH
}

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

/// End a process spawn_sim() started, and wait until it has.
void end_process(pid_t pid)
{
    kill(pid, SIGTERM);
    waitpid(pid, nullptr, 0);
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
#endif

}  // namespace

std::string fmt(const char *format, ...)
{
    va_list ap, again;
    va_start(ap, format);
    va_copy(again, ap);
    const int n = std::vsnprintf(nullptr, 0, format, ap);
    va_end(ap);
    std::string out(n > 0 ? size_t(n) : 0, '\0');
    if (n > 0)
        std::vsnprintf(out.data(), size_t(n) + 1, format, again);
    va_end(again);
    return out;
}

std::string trim(const std::string &s)
{
    size_t a = s.find_first_not_of(" \t\r\n");
    size_t b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

const std::vector<BandKey> &hf_bands()
{
    static const std::vector<BandKey> list = [] {
        std::vector<BandKey> v;
        for (const Band &b : BANDS)
            v.push_back({b.name, b.lo, b.hi});
        return v;
    }();
    return list;
}

const char *avg_name(int avg)
{
    return AVG_NAMES[std::clamp(avg, 0, 2)];
}

const char *wf_sens_name(int sens)
{
    return WF_SENS_NAMES[std::clamp(sens, 0, 3)];
}

int64_t unix_now()
{
    return int64_t(std::time(nullptr));
}

/// The directory this program is in, with its closing '/'; empty if unknown.
std::string exe_dir()
{
    char buf[4096];
#ifdef _WIN32
    const DWORD n = GetModuleFileNameA(nullptr, buf, sizeof buf);
    if (n == 0 || n >= sizeof buf)
        return "";
    std::string exe(buf, n);
    exe.erase(exe.find_last_of("\\/") + 1);
    return exe;
#else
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
#endif
}


// ---- settings ----------------------------------------------------------------------

static std::string config_dir_;            // set_config_dir(); empty: the XDG one

void set_config_dir(const std::string &dir)
{
    config_dir_ = dir;
}

static std::string config_file(const char *program)
{
    std::string base = config_dir_;
#ifdef _WIN32
    if (base.empty()) {                    // C:\Users\<name>\AppData\Roaming
        const char *appdata = std::getenv("APPDATA");
        base = appdata ? appdata : ".";
    }
    while (base.size() > 1 && (base.back() == '/' || base.back() == '\\'))
        base.pop_back();
    return base + "\\" + program + "\\config.json";
#else
    if (base.empty()) {
        const char *xdg = std::getenv("XDG_CONFIG_HOME");
        if (xdg && xdg[0] == '/') {
            base = xdg;
        } else {
            const char *home = std::getenv("HOME");
            if (!home || !*home)
                if (const passwd *pw = getpwuid(getuid()))
                    home = pw->pw_dir;
            base = std::string(home ? home : "") + "/.config";
        }
    }
    while (base.size() > 1 && base.back() == '/')
        base.pop_back();
    return base + "/" + program + "/config.json";
#endif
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
        std::ifstream in(path, std::ios::binary);
        if (!in)
            continue;
        std::ostringstream text;
        text << in.rdbuf();
        std::optional<Json> saved = Json::parse(text.str());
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
    PanelCore &p;
    explicit PanelRig(PanelCore &panel) : p(panel) {}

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
    double strength() override { return p.now.dbm + 73.0; }    // S9 is -73 dBm

    Mode other_mode() override { return mode_from(p.other_vfo()["mode"].str()).value_or(Mode::USB); }
    int other_passband() override { return int(p.display.other_hi - p.display.other_lo); }
    bool set_other_mode(Mode m) override
    {
        if (!p.caps().has_mode(m))
            return false;
        p.other_vfo()["mode"] = mode_name(m);
        p.apply_all();
        return true;
    }
    std::vector<int> filters(Mode m) override
    {
        std::vector<int> widths;
        for (int i = 0; i < 3; ++i) {
            const auto [lo, hi] = p.filter_passband(m, i);
            widths.push_back(int(hi - lo));
        }
        return widths;
    }

    /// NB and NR have levels 1..3 behind one key each: 0 is off.
    static double stage(const Json &v) { return double(std::clamp<int64_t>(v.integer(), 0, 3)) / 3.0; }
    std::optional<double> level(const std::string &name) override
    {
        const Caps c = p.caps();
        const std::shared_ptr<Radio> r = p.radio;
        if (name == "AF")
            return p.cfg["af"].num() / 100.0;
        if (name == "RF" && c.has_rf_gain && c.rf_gain_hi > c.rf_gain_lo)
            return std::clamp((p.cfg["rf_gain"].num() - c.rf_gain_lo) / (c.rf_gain_hi - c.rf_gain_lo),
                              0.0, 1.0);
        if (name == "RFPOWER" && c.has_drive)
            return p.cfg["power"].num() / 100.0;
        if (name == "NR")
            return stage(p.cfg["nr"]);
        if (name == "NB")
            return stage(p.cfg["nb"]);
        if (name == "SQL" && p.has_iq())
            return stage(p.cfg["squelch"]);
        if (name == "COMP" && c.tx_dsp)
            return stage(p.cfg["comp"]);
        if (name == "CWPITCH")
            return double(p.display.pitch);
        if (name == "KEYSPD")
            return double(p.cfg["keyer_wpm"].integer(20));
        if (name == "AGC")
            switch (dsp::agc_from(p.cfg["agc"].str()).value_or(dsp::Agc::MID)) {
            case dsp::Agc::FAST: return double(rigctl::AGC_FAST);
            case dsp::Agc::MID: return double(rigctl::AGC_MEDIUM);
            case dsp::Agc::SLOW: return double(rigctl::AGC_SLOW);
            case dsp::Agc::OFF: return double(rigctl::AGC_OFF);
            }
        if (c.max_power > 0) {             // the radio measures its own output: while it sends
            const bool tx = r && p.display.tx;
            const double w = tx && !std::isnan(r->fwd_power.load()) ? r->fwd_power.load() : 0.0;
            const double swr = tx ? r->swr.load() : NAN;
            if (name == "RFPOWER_METER")
                return std::clamp(w / c.max_power, 0.0, 1.0);
            if (name == "RFPOWER_METER_WATTS")
                return w;
            if (name == "SWR")
                return std::isnan(swr) || swr < 1.0 ? 1.0 : swr;
        }
        return std::nullopt;
    }
    bool set_level(const std::string &name, double v) override
    {
        const Caps c = p.caps();
        if (name == "AF") {
            p.set_knob("af", int(std::lround(v * 100)));
        } else if (name == "RF" && c.has_rf_gain) {
            p.set_knob("rf_gain", c.rf_gain_lo + int(std::lround(v * (c.rf_gain_hi - c.rf_gain_lo))));
        } else if (name == "RFPOWER" && c.has_drive) {
            p.set_knob("power", int(std::lround(v * 100)));
        } else if (name == "NR" || name == "NB") {
            p.cfg[name == "NR" ? "nr" : "nb"] = int(std::lround(v * 3));
            p.apply_all();
        } else if (name == "SQL" && p.has_iq()) {
            p.set_squelch(int(std::lround(v * 3)));
        } else if (name == "COMP" && c.tx_dsp) {
            p.set_comp(int(std::lround(v * 3)));
        } else if (name == "CWPITCH") {
            if (v < dsp::CW_PITCH_MIN || v > dsp::CW_PITCH_MAX)
                return false;
            p.set_cw_pitch(int(std::lround(v)));
        } else if (name == "KEYSPD") {
            if (v < 5 || v > 60)
                return false;
            p.set_cw_wpm(int(std::lround(v)));
        } else if (name == "AGC") {
            dsp::Agc a;
            switch (int(std::lround(v))) {
            case rigctl::AGC_OFF: a = dsp::Agc::OFF; break;
            case rigctl::AGC_SUPERFAST:
            case rigctl::AGC_FAST: a = dsp::Agc::FAST; break;
            case rigctl::AGC_MEDIUM:
            case rigctl::AGC_AUTO:
            case rigctl::AGC_ON: a = dsp::Agc::MID; break;
            case rigctl::AGC_SLOW:
            case rigctl::AGC_LONG: a = dsp::Agc::SLOW; break;
            default: return false;
            }
            p.cfg["agc"] = dsp::agc_name(a);
            p.apply_all();
        } else {
            return false;
        }
        return true;
    }
    std::optional<bool> func(const std::string &name) override
    {
        if (name == "NB" || name == "NR" || name == "APF")
            return p.cfg[name == "NB" ? "nb" : name == "NR" ? "nr" : "apf"].integer() > 0;
        if (name == "ANF")
            return p.cfg["anf"].boolean();
        if (name == "COMP" && p.caps().tx_dsp)
            return p.cfg["comp"].integer() > 0;
        if (name == "RIT" && p.has_iq())
            return p.cfg["rit_on"].boolean();
        if (name == "XIT" && p.caps().tx_dsp)
            return p.cfg["xit_on"].boolean();
        return std::nullopt;
    }
    bool set_func(const std::string &name, bool on) override
    {
        const std::optional<bool> was = func(name);
        if (!was)
            return false;
        if (*was == on)                    // on already: at the level it has
            return true;
        if (name == "RIT") {
            p.set_rit_on(on);
            return true;
        }
        if (name == "XIT") {
            p.set_xit_on(on);
            return true;
        }
        if (name == "ANF")
            p.cfg["anf"] = on;
        else
            p.cfg[name == "NB" ? "nb" : name == "NR" ? "nr" : name == "COMP" ? "comp" : "apf"] = on ? 1 : 0;
        p.apply_all();
        return true;
    }

    std::vector<std::string> vfo_ops() override
    {
        return {"CPY", "XCHG", "TOGGLE", "UP", "DOWN", "BAND_UP", "BAND_DOWN"};
    }
    bool vfo_op(const std::string &op) override
    {
        if (op == "CPY") {
            p.copy_vfo();
        } else if (op == "XCHG" || op == "TOGGLE") {
            p.swap_vfo();
        } else if (op == "UP" || op == "DOWN") {
            p.tune(op == "UP" ? p.step() : -p.step());
        } else if (op == "BAND_UP" || op == "BAND_DOWN") {
            // the band keys this radio has, by frequency; from between two
            // bands, the nearest one that way
            std::vector<std::pair<double, std::string>> bands;
            for (const BandKey &b : hf_bands())
                if (p.band_usable(b.name))
                    bands.push_back({b.lo, b.name});
            for (const Xvtr &x : p.transverters())
                if (p.band_usable(x.name))
                    bands.push_back({double(x.rf_lo), x.name});
            std::sort(bands.begin(), bands.end());
            const double f = double(freq());
            const std::string cur = p.band_name(freq());
            const std::pair<double, std::string> *to = nullptr;
            for (const auto &b : bands) {
                if (b.second == cur)
                    continue;
                if (op == "BAND_UP" ? (b.first > f && !to) : b.first < f)
                    to = &b;
            }
            if (!to)
                return false;
            p.select_band(to->second);
        } else {
            return false;
        }
        return true;
    }
    int step() override { return p.step(); }
    bool set_step(int hz) override
    {
        if (std::find(std::begin(STEPS), std::end(STEPS), hz) == std::end(STEPS))
            return false;
        p.cfg["step"] = hz;
        p.apply_all();
        return true;
    }
    /// The panel's RIT, or the one a QMX has on at the radio.
    int rit() override { return p.display.rit_on ? p.display.rit : p.now.rit.value_or(0); }
    int xit() override { return p.display.xit_on ? p.display.rit : 0; }
    int max_rit() override { return p.has_iq() ? RIT_MAX : 0; }
    int max_xit() override { return p.caps().tx_dsp ? RIT_MAX : 0; }
    /// One offset for both, as on the panel: 0 switches the one named off.
    bool set_rit(int hz) override
    {
        if (!max_rit())
            return false;
        if (hz)
            p.cfg["rit"] = hz;
        p.set_rit_on(hz != 0);
        return true;
    }
    bool set_xit(int hz) override
    {
        if (!max_xit())
            return false;
        if (hz)
            p.cfg["rit"] = hz;
        p.set_xit_on(hz != 0);
        return true;
    }

    /// CW text goes to a QMX's own keyer, as the CW memories do.
    bool send_morse(const std::string &text) override
    {
        const std::shared_ptr<QmxRadio> q = p.qmx_radio();
        return q && q->streaming && p.vfo_mode() == Mode::CW && !p.tx_on && q->send_cw(text);
    }
    bool stop_morse() override
    {
        const std::shared_ptr<QmxRadio> q = p.qmx_radio();
        if (q)
            p.stop_cw();
        return q != nullptr;
    }
    bool morse_busy() override
    {
        const std::shared_ptr<QmxRadio> q = p.qmx_radio();
        return q && q->cw_sending;
    }
    std::string name() override { return p.info && !p.info->name.empty() ? p.info->name : "Rigface"; }
    Caps caps() override
    {
        // transverter bands are tunable too (at their real frequencies)
        Caps c = p.caps();
        for (const Xvtr &x : p.transverters())
            c.freq_hi = std::max(c.freq_hi, x.rf_hi);
        return c;
    }
};

int PanelCore::rigctld_port() const
{
    const int64_t port = args.rigctld_port ? *args.rigctld_port : cfg.get("rigctld_port").integer(4532);
    return port > 0 && port <= 65535 ? int(port) : 0;
}

int PanelCore::flrig_port() const
{
    const int64_t port = args.flrig_port ? *args.flrig_port : cfg.get("flrig_port").integer(12345);
    return port > 0 && port <= 65535 ? int(port) : 0;
}

std::string PanelCore::start_rigctld()
{
    rigctld->stop();
    const int port = rigctld_port();
    if (!port)
        return "";
    const std::string addr = cfg["rigctld_address"].str("127.0.0.1");
    try {
        rigctld->start(addr, port);
    } catch (const std::exception &e) {
        return fmt("rigctld on %s port %d: %s", addr.c_str(), port, e.what());
    }
    return "";
}

std::string PanelCore::start_flrig()
{
    flrig_server->stop();
    const int port = flrig_port();
    if (!port)
        return "";
    const std::string addr = cfg["rigctld_address"].str("127.0.0.1");
    try {
        flrig_server->start(addr, port);
    } catch (const std::exception &e) {    // flrig itself is running, most likely
        return fmt("flrig protocol on %s port %d: %s", addr.c_str(), port, e.what());
    }
    return "";
}

// ---- construction -------------------------------------------------------------------

PanelCore::PanelCore(const Args &args_, Post post) : args(args_), cfg(load_config())
{
    idle_ = [alive = alive_, post = std::move(post)](Fn fn) {
        post([alive, fn = std::move(fn)] {
            if (*alive)
                fn();
        });
    };
    if (args.rate)
        cfg["rate"] = args.rate;
    open_audio();
    start_digi_audio();
    dsp_thread_ = std::thread(&PanelCore::dsp_loop, this);
    tone_thread_ = std::thread(&PanelCore::tone_loop, this);
}

void PanelCore::start()
{
    transverters_changed();
    apply_caps();
    rig_link_ = std::make_unique<PanelRig>(*this);
    rigctld = std::make_unique<rigctl::Server>(
        [this] { return std::make_unique<rigctl::Session>(*rig_link_); });
    if (const std::string err = start_rigctld(); !err.empty())
        std::fprintf(stderr, "%s\n", err.c_str());
    flrig_server = std::make_unique<rigctl::Server>(
        [this] { return std::make_unique<flrig::Session>(*rig_link_); });
    if (const std::string err = start_flrig(); !err.empty())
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
    voice_load();

    const std::string saved = cfg["radio"].str();
    if (!args.demo.empty())
        start_demo(args.demo);
    else if (!args.radio.empty() || !saved.empty())
        connect(!args.radio.empty() ? args.radio : saved);
    else
        search();
}

PanelCore::~PanelCore()
{
    shutdown();
    {
        std::lock_guard<std::mutex> g(q_lock_);
        q_stop_ = true;
    }
    q_cond_.notify_all();
    if (dsp_thread_.joinable())
        dsp_thread_.join();
    {
        std::lock_guard<std::mutex> g(tone_lock_);
        tone_stop_ = true;
    }
    tone_cond_.notify_all();
    if (tone_thread_.joinable())
        tone_thread_.join();
    voice_stop_ = true;
    if (voice_thread_.joinable())
        voice_thread_.join();
}

// ---- state -> radio / display -------------------------------------------------------

Caps PanelCore::caps() const
{
    return radio ? radio->caps : hpsdr::caps();
}

int PanelCore::rate() const
{
    const std::vector<int> rates = caps().rates;
    const int want = int(cfg.get("rate").integer());
    return std::find(rates.begin(), rates.end(), want) != rates.end() ? want : rates.back();
}

Mode PanelCore::vfo_mode()
{
    return mode_from(vfo()["mode"].str()).value_or(Mode::USB);
}

/// A rig behind Hamlib sends its audio, not I/Q: nothing here to move the
/// receiver about in, or to measure the band's noise from.
bool PanelCore::has_iq() const
{
    return std::strcmp(caps().kind, "hamlib") != 0;
}

/// Fit the panel to the connected radio, then refresh everything.
void PanelCore::apply_caps()
{
    show_caps();
    const Caps c = caps();
    const bool is_qmx = std::strcmp(c.kind, "qmx") == 0;
    rx.iq_swap = cfg[is_qmx ? "qmx_iq_swap" : "hpsdr_iq_swap"].boolean();
    sub_rx.iq_swap = rx.iq_swap.load();
    rx.centre_fill = is_qmx ? qmx::IQ_HOLE : 0;
    for (size_t i = 0; i < 2; ++i) {
        Json &v = cfg["vfo"][i];
        const std::optional<Mode> m = mode_from(v["mode"].str());
        if (!m || !c.has_mode(*m))         // a mode the radio lacks (FM on a QMX)
            v["mode"] = "USB";
        v["freq"] = clamp_freq(v["freq"].integer(), v["freq"].integer());
    }
    apply_all();
}

int PanelCore::filter_index(Mode mode)
{
    const Json &saved = cfg["fil"].get(mode_name(mode));
    return int(((saved.integer(default_filter(mode)) % 3) + 3) % 3);
}

std::pair<double, double> PanelCore::filter_passband(Mode mode, int index)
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

std::pair<double, double> PanelCore::passband()
{
    const Mode mode = vfo_mode();
    return filter_passband(mode, filter_index(mode));
}

bool PanelCore::passband_edited(Mode mode, int index)
{
    return cfg["pb"].get(mode_name(mode)).at(size_t(index)).is_array();
}

void PanelCore::apply_radio()
{
    if (!radio)
        return;
    // through a transverter the radio tunes the IF
    const int64_t f = radio_freq(vfo()["freq"].integer());
    if (radio->rx_freq != f)
        levels_.clear();                   // another signal: S-meter calibration starts over
    radio->rx_freq = f;
    // XIT: the transmitter off the dial (RIT is done here, in the receiver)
    const bool xit = cfg["xit_on"].boolean() && radio->caps.tx_dsp;
    radio->tx_freq = radio_freq(tx_freq())
                     + (xit ? std::clamp<int64_t>(cfg["rit"].integer(), -RIT_MAX, RIT_MAX) : 0);
    radio->set_tx_audio(int(std::clamp<int64_t>(cfg["comp"].integer(), 0, 3)),
                        int(std::clamp<int64_t>(cfg["tx_bw"].integer(dsp::Transmitter::TX_BAND_DEFAULT), 0, 2)));
    radio->split = split();
    // a radio with two VFOs of its own is on the one the panel is on
    radio->vfo_b = cfg["cur"].integer() == 1;
    radio->other_freq = radio_freq(other_vfo()["freq"].integer());
    radio->set_mode(vfo_mode());
    radio->rf_gain = int(cfg["rf_gain"].integer());
    radio->drive = int(std::lround(cfg["power"].num() * 2.55));
    radio->set_mic_gain(cfg["mic_gain"].num(4.0));
    radio->set_rate(rate());
    if (const std::shared_ptr<QmxRadio> q = qmx_radio())
        q->cw_wpm = int(std::clamp<int64_t>(cfg["keyer_wpm"].integer(20), 5, 60));
    if (const auto h = std::dynamic_pointer_cast<HamlibRadio>(radio))   // if the rig does not tell its own
        h->cw_pitch = int(std::clamp<int64_t>(cfg["cw_pitch"].integer(600), dsp::CW_PITCH_MIN,
                                              dsp::CW_PITCH_MAX));
}

/// Push the whole state to DSP and radio, work out `display`, and show it.
void PanelCore::apply_all()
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
    // ANF is for voice and AM (it would notch a CW signal); APF, PITCH and SPOT for CW
    const bool cw = mode == Mode::CW;
    const bool anf = cfg["anf"].boolean(), anf_live = anf && !cw && mode != Mode::FM;
    const int apf = int(std::clamp<int64_t>(cfg["apf"].integer(), 0, 3)), apf_live = cw ? apf : 0;
    const int pitch = int(std::clamp<int64_t>(cfg["cw_pitch"].integer(600), dsp::CW_PITCH_MIN,
                                              dsp::CW_PITCH_MAX));
    rx.anf = anf;
    rx.apf = apf;
    rx.cw_pitch = pitch;
    // the sidetone is the pitch too: a station zero-beaten by ear is on the dial
    const int sidetone = this->sidetone();
    tone.pitch = pitch;
    tone.level = float(sidetone * sidetone / 20000.0);   // 100: half of full scale
    // in CW the stream is kept going, so the first dit is as prompt as the rest
    if (const bool armed = cw && radio && tone_on_; armed != tone_armed_) {
        {
            std::lock_guard<std::mutex> g(tone_lock_);
            tone_armed_ = armed;
        }
        tone_cond_.notify_one();
    }
    if (const std::shared_ptr<QmxRadio> q = qmx_radio())
        q->watch_key = cw && tone_on_;     // its own key and paddle sound here too
    apply_radio();

    Display &d = display;
    // A radio with an IF (the QMX) is not tuned to the centre of its I/Q.
    d.offset = radio ? radio->if_offset.load() : 0;
    // RIT: the receiver that far off the dial, as far as the I/Q reaches
    const bool iq = has_iq();
    const int span = rate();
    const int reach = span / 2 - 1000 - int(std::max(std::fabs(lo), std::fabs(hi)));
    d.can_rit = iq;
    d.rit = int(std::clamp<int64_t>(cfg["rit"].integer(), -RIT_MAX, RIT_MAX));
    d.rit_on = cfg["rit_on"].boolean() && iq;
    d.tx_dsp = caps().tx_dsp;
    d.xit_on = cfg["xit_on"].boolean() && d.tx_dsp;
    d.rx_shift = d.rit_on ? std::clamp(d.rit, std::min(0, -reach - d.offset), std::max(0, reach - d.offset)) : 0;
    rx.offset = d.offset + d.rx_shift;
    // squelch: not for data modes (a decoder wants the noise too); tick() sets the level
    d.squelch = int(std::clamp<int64_t>(cfg["squelch"].integer(), 0, 3));
    d.squelch_live = d.squelch > 0 && mode != Mode::DIGI && iq;
    d.comp = int(std::clamp<int64_t>(cfg["comp"].integer(), 0, 3));
    d.comp_live = d.comp > 0 && d.tx_dsp && (mode == Mode::LSB || mode == Mode::USB);
    d.tx_band = int(std::clamp<int64_t>(cfg["tx_bw"].integer(dsp::Transmitter::TX_BAND_DEFAULT), 0, 2));
    d.voice = voice_state_;
    d.voice_repeat = int(std::clamp<int64_t>(cfg["voice_repeat"].integer(), 0, 600));
    d.mode = mode;
    d.lo = lo;
    d.hi = hi;
    d.filter = filter_index(mode);
    d.filter_edited = passband_edited(mode, d.filter);
    d.agc = agc;
    d.nb = nb;
    d.nr = nr;
    d.anf = anf;
    d.anf_live = anf_live;
    d.apf = apf;
    d.apf_live = apf_live;
    d.pitch = pitch;
    d.sidetone = sidetone;
    d.freq = vfo()["freq"].integer();
    d.cur = int(cfg["cur"].integer());
    d.split = split();
    // the other VFO: in split it carries this VFO's mode, as transmit does
    Json &other = other_vfo();
    d.other_freq = other["freq"].integer();
    d.other_mode = d.split ? mode : mode_from(other["mode"].str()).value_or(Mode::USB);
    const auto [olo, ohi] = filter_passband(d.other_mode, filter_index(d.other_mode));
    d.other_lo = olo;
    d.other_hi = ohi;
    d.tx = tx_on || ext_tx;
    d.tx_here = tx_on;
    d.tx_key = tx_on ? (tune_key_ ? 2 : 1) : 0;
    // the readout shows where the signal goes while transmitting in split
    d.readout = (d.split && d.tx ? d.other_freq : d.freq) + (d.tx && d.xit_on ? d.rit : 0);
    d.rf_gain = int(cfg["rf_gain"].integer());
    d.xvtr = xvtr_at(d.freq);
    d.peak = cfg["peak"].boolean(true);
    d.avg = int(std::clamp<int64_t>(cfg["avg"].integer(1), 0, 2));
    d.avg_weight = AVG_WEIGHTS[d.avg];
    d.floor_auto = cfg["floor_auto"].boolean(true);
    d.step = step();
    d.rate = rate();
    // zoomed in, the scope shows what is around the dial: as near the middle
    // as the I/Q reaches (a QMX's dial is 12 kHz off its centre)
    d.zoom = *std::min_element(std::begin(ZOOMS), std::end(ZOOMS), [this](int a, int b) {
        const int64_t z = cfg["zoom"].integer(1);
        return std::llabs(a - z) < std::llabs(b - z);
    });
    d.span = d.rate / d.zoom;
    d.focus = std::clamp(d.offset, -(d.rate - d.span) / 2, (d.rate - d.span) / 2);
    d.wf_sens = int(std::clamp<int64_t>(cfg["wf_sens"].integer(1), 0, 3));
    d.wf_range = WF_RANGES[d.wf_sens];
    d.band = band_name(d.freq);
    // the CW memories: the QMX's own keyer, in CW mode only
    d.cw_memories = cw && std::strcmp(caps().kind, "qmx") == 0;

    // The second receiver: the other VFO, out of the same I/Q, while it is in
    // there (and reached the same way: not across a transverter's edge).
    const int64_t apart = radio_freq(d.other_freq) - radio_freq(d.freq);
    const bool same_path = d.other_freq - d.freq == apart;
    const int64_t sub_off = d.offset + apart;
    const int sub_reach = span / 2 - 1000 - int(std::max(std::fabs(olo), std::fabs(ohi)));
    d.sub = cfg["sub_rx"].boolean();
    d.sub_live = d.sub && radio && iq && same_path && std::llabs(sub_off) <= sub_reach;
    if (d.sub_live) {
        const std::tuple<Mode, double, double> sub_key{d.other_mode, olo, ohi};
        if (sub_key_ != sub_key) {
            sub_key_ = sub_key;
            sub_rx.set_mode(d.other_mode, olo, ohi);
        }
        sub_rx.agc = rx.agc.load();
        sub_rx.volume = rx.volume.load();
        sub_rx.nb = nb;
        sub_rx.nr = nr;
        sub_rx.anf = anf;
        sub_rx.apf = apf;
        sub_rx.cw_pitch = pitch;
        sub_rx.offset = double(sub_off);
    }
    sub_on_ = d.sub_live;
    show();
}

// ---- operating controls ----------------------------------------------------------------

void PanelCore::set_knob(const std::string &key, int value)
{
    cfg[key] = value;
    if (key == "rf_gain")                  // the gain is remembered for the band it was set on
        if (const std::string band = band_name(vfo()["freq"].integer()); !band.empty())
            cfg["band_rf"][band] = value;
    apply_all();
}

void PanelCore::set_freq(double hz)
{
    vfo()["freq"] = clamp_freq(std::llround(hz), vfo()["freq"].integer());
    apply_all();
}

void PanelCore::tune(double delta)
{
    const double s = step();
    set_freq(std::round((double(vfo()["freq"].integer()) + delta) / s) * s);
}

void PanelCore::on_digit_tune(std::optional<int64_t> delta, int steps)
{
    if (!delta)
        tune(double(steps) * step());
    else
        set_freq(double(vfo()["freq"].integer() + *delta));
}

void PanelCore::on_scope_tune(double f, bool snap, double hz_per_px)
{
    // a click in CW lands on the signal clicked: zero-beat within a few pixels
    if (snap && vfo_mode() == Mode::CW && zero_beat(f, std::max(100.0, 4 * hz_per_px)))
        return;
    const double grid = snap ? std::max(step(), 100) : 10;
    set_freq(std::round(f / grid) * grid);
}

void PanelCore::select_band(const std::string &name)
{
    const std::string cur = band_name(vfo()["freq"].integer());
    if (!cur.empty()) {
        const Json now = vfo();
        cfg["bands"][cur] = now;
    }
    band_try_.clear();
    if (radio && name != cur) {            // see on_panel()
        band_try_ = name;
        band_try_vfo_ = vfo();
        band_try_until_ = monotonic() + 3.0;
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
    if (split() && name != cur)            // in split the transmit VFO comes along
        other_vfo() = vfo();
    apply_caps();                          // a saved entry may not suit this radio
}

void PanelCore::set_mode(Mode mode)
{
    vfo()["mode"] = mode_name(mode);
    apply_all();
}

void PanelCore::cycle_filter()
{
    const Mode mode = vfo_mode();
    cfg["fil"][mode_name(mode)] = (filter_index(mode) + 1) % 3;
    apply_all();
}

void PanelCore::set_passband(double lo, double hi, bool shift)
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

void PanelCore::reset_passband()
{
    const Mode mode = vfo_mode();
    Json &saved = cfg["pb"][mode_name(mode)];
    const size_t i = size_t(filter_index(mode));
    if (saved.is_array() && i < saved.size())
        saved[i] = Json();
    apply_all();
}

void PanelCore::toggle_peak()
{
    cfg["peak"] = !cfg["peak"].boolean(true);
    apply_all();
}

void PanelCore::cycle_avg()
{
    cfg["avg"] = int((std::clamp<int64_t>(cfg["avg"].integer(1), 0, 2) + 1) % 3);
    apply_all();
}

void PanelCore::toggle_floor()
{
    const bool on = !cfg["floor_auto"].boolean(true);
    cfg["floor_auto"] = on;
    if (on)
        snap_floor();                      // straight onto the noise as it is now
    apply_all();
}

void PanelCore::cycle_squelch()
{
    set_squelch(int((std::clamp<int64_t>(cfg["squelch"].integer(), 0, 3) + 1) % 4));
}

void PanelCore::set_squelch(int level)
{
    cfg["squelch"] = std::clamp(level, 0, 3);
    apply_all();
}

void PanelCore::toggle_sub()
{
    if (tx_on)                             // the speaker is opened again: not in the middle of an over
        return;
    cfg["sub_rx"] = !cfg["sub_rx"].boolean();
    open_speaker(speaker_);
    apply_all();
}

void PanelCore::toggle_rit()
{
    set_rit_on(!cfg["rit_on"].boolean());
}

void PanelCore::toggle_xit()
{
    set_xit_on(!cfg["xit_on"].boolean());
}

void PanelCore::set_rit_on(bool on)
{
    cfg["rit_on"] = on;
    apply_all();
}

void PanelCore::set_xit_on(bool on)
{
    cfg["xit_on"] = on;
    apply_all();
}

void PanelCore::set_rit(int hz)
{
    cfg["rit"] = std::clamp(hz, -RIT_MAX, RIT_MAX);
    apply_all();
}

void PanelCore::cycle_comp()
{
    set_comp(int((std::clamp<int64_t>(cfg["comp"].integer(), 0, 3) + 1) % 4));
}

void PanelCore::set_comp(int level)
{
    cfg["comp"] = std::clamp(level, 0, 3);
    apply_all();
}

void PanelCore::cycle_tx_band()
{
    cfg["tx_bw"] = int((std::clamp<int64_t>(cfg["tx_bw"].integer(dsp::Transmitter::TX_BAND_DEFAULT), 0, 2) + 1) % 3);
    apply_all();
}

void PanelCore::toggle_anf()
{
    cfg["anf"] = !cfg["anf"].boolean();
    apply_all();
}

void PanelCore::cycle_apf()
{
    cfg["apf"] = (std::clamp<int64_t>(cfg["apf"].integer(), 0, 3) + 1) % 4;
    apply_all();
}

void PanelCore::set_cw_pitch(int hz)
{
    cfg["cw_pitch"] = std::clamp(hz, dsp::CW_PITCH_MIN, dsp::CW_PITCH_MAX);
    apply_all();
}

void PanelCore::cycle_pitch(int dir)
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

void PanelCore::set_sidetone(int level)
{
    cfg["sidetone"] = std::clamp(level, 0, 100);
    open_tone();
    apply_all();
}

int PanelCore::sidetone()
{
    return int(std::clamp<int64_t>(cfg["sidetone"].integer(SIDETONE_DEFAULT), 0, 100));
}

std::optional<double> PanelCore::zero_beat(std::optional<double> hz, double tol)
{
    if (vfo_mode() != Mode::CW || !now.live || spot_.empty() || spot_frames_ < 6
        || spot_rate_ != rate()) {
        if (!hz) {
            display.spot = "WAIT";
            show();
        }
        return std::nullopt;
    }
    const int64_t f = vfo()["freq"].integer();
    double lo, hi;                         // where to look, Hz from the I/Q centre
    const int shift = display.rx_shift;    // RIT: the receiver is that far off the dial
    if (hz) {
        lo = *hz - double(spot_center_) - tol;
        hi = *hz - double(spot_center_) + tol;
    } else {                               // the passband and a quarter of its width either side
        const auto [plo, phi] = passband();
        const double margin = 0.25 * (phi - plo);
        const double dial = double(f - spot_center_) + shift;
        lo = dial + plo - margin;
        hi = dial + phi + margin;
    }
    const std::optional<double> at = dsp::find_peak(spot_, spot_rate_, lo, hi);
    if (!at) {
        if (!hz) {
            display.spot = "NO SIGNAL";
            show();
        }
        return std::nullopt;
    }
    const double target = std::round(double(spot_center_) + *at) - shift;
    const double moved = target - double(f);
    display.spot = fmt("%+d Hz", int(std::lround(moved)));   // the SPOT key says how far
    set_freq(target);
    return moved;
}

void PanelCore::cycle_agc()
{
    const dsp::Agc now = dsp::agc_from(cfg["agc"].str()).value_or(dsp::Agc::MID);
    const size_t n = std::size(dsp::AGCS);
    const size_t i = size_t(std::find(std::begin(dsp::AGCS), std::end(dsp::AGCS), now)
                            - std::begin(dsp::AGCS));
    cfg["agc"] = dsp::agc_name(dsp::AGCS[(i + 1) % n]);
    apply_all();
}

void PanelCore::cycle_step()
{
    const int *at = std::find(std::begin(STEPS), std::end(STEPS), step());
    const size_t i = at == std::end(STEPS) ? 1 : size_t(at - std::begin(STEPS));
    cfg["step"] = STEPS[(i + 1) % std::size(STEPS)];
    apply_all();
}

void PanelCore::cycle_span()
{
    const std::vector<int> rates = caps().rates;
    const size_t i = size_t(std::find(rates.begin(), rates.end(), rate()) - rates.begin());
    cfg["rate"] = rates[(i + 1) % rates.size()];
    apply_all();
}

void PanelCore::cycle_zoom()
{
    const int *at = std::find(std::begin(ZOOMS), std::end(ZOOMS), display.zoom);
    const size_t i = at == std::end(ZOOMS) ? 0 : size_t(at - std::begin(ZOOMS));
    cfg["zoom"] = ZOOMS[(i + 1) % std::size(ZOOMS)];
    apply_all();
}

void PanelCore::set_zoom(int zoom)
{
    cfg["zoom"] = std::clamp(zoom, ZOOMS[0], ZOOMS[std::size(ZOOMS) - 1]);
    apply_all();                           // which takes the nearest there is
    cfg["zoom"] = display.zoom;
}

void PanelCore::cycle_wf_sens()
{
    cfg["wf_sens"] = int((std::clamp<int64_t>(cfg["wf_sens"].integer(1), 0, 3) + 1) % 4);
    apply_all();
}

void PanelCore::set_wf_sens(int sens)
{
    cfg["wf_sens"] = std::clamp(sens, 0, 3);
    apply_all();
}

void PanelCore::swap_vfo()
{
    cfg["cur"] = int(1 - cfg["cur"].integer());
    apply_all();
}

void PanelCore::copy_vfo()
{
    const Json now = vfo();
    other_vfo() = now;
    apply_all();
}

int64_t PanelCore::tx_freq()
{
    return (split() ? other_vfo() : vfo())["freq"].integer();
}

void PanelCore::toggle_split()
{
    if (tx_on)                             // not in the middle of an over
        return;
    cfg["split"] = !split();
    // the transmit VFO starts here when it is on another band (VFO B's default,
    // 14.200, from anywhere but 20 m): few rigs split across bands, and a QMX
    // would follow VFO B to its band
    if (split() && band_name(other_vfo()["freq"].integer()) != band_name(vfo()["freq"].integer()))
        other_vfo() = vfo();
    apply_all();
}

void PanelCore::set_other_freq(double hz)
{
    other_vfo()["freq"] = clamp_freq(std::llround(hz), other_vfo()["freq"].integer());
    apply_all();
}

void PanelCore::cycle_nb()
{
    cfg["nb"] = (std::clamp<int64_t>(cfg["nb"].integer(), 0, 3) + 1) % 4;
    apply_all();
}

void PanelCore::cycle_nr()
{
    cfg["nr"] = (std::clamp<int64_t>(cfg["nr"].integer(), 0, 3) + 1) % 4;
    apply_all();
}

/// Split was switched at the radio itself (called on the GTK thread).
void PanelCore::on_split(const std::shared_ptr<Radio> &r, bool on, std::optional<int64_t> tx)
{
    if (r != radio || tx_on || ext_tx || on == split())
        return;
    if (on && tx) {                        // the transmit VFO is where the radio's is
        const int64_t here = vfo()["freq"].integer();
        const int64_t rf = *tx + (here - radio_freq(here));   // as on_panel(): through a transverter
        other_vfo()["freq"] = radio_freq(rf) == *tx ? rf : *tx;
    }
    cfg["split"] = on;
    apply_all();
}

/// The radio was switched to its other VFO at the radio itself (called on the
/// GTK thread): that VFO is the panel's now, on the radio's frequency, and the
/// other one is where the radio's other VFO was left, whichever of the
/// panel's had been tuning it. The mode stays: the radio did not change it
/// (a session starting where the radio is tells the radio's, `mode`).
void PanelCore::on_vfo(const std::shared_ptr<Radio> &r, bool b, int64_t freq, int64_t left,
                       std::optional<Mode> to)
{
    if (r != radio)
        return;
    const Json mode = to && r->caps.has_mode(*to) ? Json(mode_name(*to)) : vfo()["mode"];
    const int64_t here = vfo()["freq"].integer();
    const int64_t shift = here - radio_freq(here);         // as on_panel(): through a transverter
    cfg["cur"] = b ? 1 : 0;
    vfo()["mode"] = mode;
    vfo()["freq"] = radio_freq(freq + shift) == freq ? freq + shift : freq;
    if (left > 0)
        other_vfo()["freq"] = radio_freq(left + shift) == left ? left + shift : left;
    apply_all();
    r->radio_leads = false;                // from here on the panel's are the radio's
}

/// The radio was tuned with its own knob (called on the GTK thread).
void PanelCore::on_panel(const std::shared_ptr<Radio> &r, std::optional<int64_t> f,
                     std::optional<Mode> mode)
{
    if (r != radio)
        return;
    // A session starting on the radio's frequency (start_at_radio): the radio
    // is sent nothing until this has taken its frequency and mode, whatever
    // was stored in it meanwhile (tick() can come before this does)
    const bool start = r->radio_leads;
    if (!start && (tx_on || ext_tx))
        return;
    if (f && (start || r->rx_freq == *f)) {   // the radio's frequency is the IF through a transverter
        const int64_t rf = *f + (vfo()["freq"].integer() - radio_freq(vfo()["freq"].integer()));
        vfo()["freq"] = radio_freq(rf) == *f ? rf : *f;   // ... unless it left that band's IF
    }
    if (mode && r->caps.has_mode(*mode) && (start || r->mode() == *mode))
        vfo()["mode"] = mode_name(*mode);
    // Straight after a band key, and not on that band: the radio would not go
    // there. It took the band's mode all the same, and may have moved (a QMX
    // goes to a band of its own choosing), so back to where the key was pressed.
    bool refused = false;
    if (f && !band_try_.empty()) {
        const std::string asked = std::exchange(band_try_, "");
        if (monotonic() < band_try_until_ && band_name(vfo()["freq"].integer()) != asked) {
            refused = true;
            vfo() = band_try_vfo_;
            refused_bands_.push_back(asked);
            const bool metres = !asked.empty() && asked.find_first_not_of("0123456789") == std::string::npos;
            notice = "The radio does not cover " + (metres ? asked + " m" : asked);
            notice_until = monotonic() + 4.0;
        }
    }
    apply_all();
    if (start)
        r->radio_leads = false;            // from here on the panel's are the radio's
    if (refused) {
        show_caps();                       // the key goes off
        show_status();
    }
}

void PanelCore::set_tx(bool on, bool tune)
{
    const std::shared_ptr<Radio> r = radio;
    if (on && !(r && r->streaming))
        return;
    if (on == tx_on)
        return;
    // the voice message: TRANSMIT ends its recording, takes over from its
    // repeats, and stops it being sent
    if (on && voice_state_ == VOICE_REC)
        voice_end_record();
    if (on && voice_state_ == VOICE_WAIT)
        voice_state_ = VOICE_IDLE;
    if (!on && voice_state_ == VOICE_PLAY)
        voice_halt();
    if (on) {
        if (const std::optional<Xvtr> x = xvtr_at(tx_freq()); x && !x->tx) {
            notice = "The " + x->name + " transverter is set to receive only";
            notice_until = monotonic() + 4.0;
            show_status();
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
        if (!carrier && voice_state_ != VOICE_PLAY) {   // the voice message is sent in the microphone's place
            // DIGI transmits what a program plays into "Rigface transmit"
            MicIn *in = digi_mic_ && vfo_mode() == Mode::DIGI ? digi_mic_.get() : mic.get();
            try {
                in->start();
            } catch (const AudioError &e) {
                std::fprintf(stderr, "microphone unavailable: %s\n", e.what());
            }
        }
        tune_key_ = tune;
        if (!tune && vfo_mode() == Mode::CW)
            tone_key(true);                // TUNE is a carrier to adjust things by, not sending
    } else {
        tone_key(false);
        mic->stop();
        if (digi_mic_)
            digi_mic_->stop();
        if (r) {
            r->mox = false;
            r->tx_carrier = false;
            r->tx_clear();
        }
    }
    update_tx();
}

/// TX or RX on the indicators, whichever keyed it: this panel, or the radio's
/// own PTT, key or paddle. Receive audio is muted while either transmits.
///
/// The AGC is held with it (Receiver::hold), and both a moment longer after a
/// QMX's over: its receiver comes back with a click (firmware 1_04_010: some
/// 40 ms after RX;, 40 ms long in the passband) that would otherwise turn the
/// AGC down some 20 dB, for a second or two of the station answering.
void PanelCore::update_tx()
{
    constexpr double QMX_SETTLE = 0.15;    // seconds from the end of the over
    if (tx_on || ext_tx) {
        muted = true;
        rx.hold = true;
        rx_at_ = 0.0;
    } else if (muted) {
        const bool qmx = radio && std::strcmp(radio->caps.kind, "qmx") == 0;
        rx_at_ = monotonic() + (qmx ? QMX_SETTLE : 0.0);
        rx_resume();
    }
    apply_all();                           // the readout moves to the TX VFO in split
}

/// Receive audio and the AGC back on, once the radio has settled (tick()).
void PanelCore::rx_resume()
{
    if (tx_on || ext_tx || !muted || monotonic() < rx_at_)
        return;
    muted = false;
    rx.hold = false;
}

// ---- keyboard --------------------------------------------------------------------------

/// Digits with at most one '.' among them, as typed into `entry`.
static std::optional<double> typed_number(const std::string &s)
{
    double mantissa = 0, scale = 1;
    bool dot = false, digits = false;
    for (char c : s) {
        if (c == '.') {
            if (dot)
                return std::nullopt;
            dot = true;
        } else if (c >= '0' && c <= '9') {
            digits = true;
            mantissa = mantissa * 10 + (c - '0');
            if (dot)
                scale *= 10;
        } else {
            return std::nullopt;
        }
    }
    return digits ? std::optional<double>(mantissa / scale) : std::nullopt;
}

bool PanelCore::press(const std::string &name)
{
    if (name.size() == 1 && ((name[0] >= '0' && name[0] <= '9') || name[0] == '.')) {
        entry = entry.value_or("") + name;
    } else if (name == "BackSpace" && entry) {
        entry->pop_back();
        if (entry->empty())
            entry.reset();
    } else if (name == "Escape") {
        if (!entry) {
            set_tx(false);
            stop_cw();
            voice_stop();
        }
        entry.reset();
    } else if (name.size() == 2 && name[0] == 'F' && name[1] >= '1' && name[1] < '1' + CW_MEMORIES) {
        send_cw_memory(name[1] - '1');
    } else if (name == "Return" && entry) {
        if (const std::optional<double> v = typed_number(*entry)) {
            const bool mhz = entry->find('.') != std::string::npos || *v < 100;
            set_freq(*v * (mhz ? 1e6 : 1e3));
        }
        entry.reset();
    } else if (name == "Right" || name == "Left") {
        tune(step() * (name == "Right" ? 1.0 : -1.0));
    } else if (name == "Up" || name == "Down") {
        tune(step() * (name == "Up" ? 10.0 : -10.0));
    } else {
        return false;
    }
    return true;
}

// ---- connection ------------------------------------------------------------------------

void PanelCore::stop_sim()
{
#ifdef RIGFACE_SIM_THREAD
    if (sim > 0 && sim_thread_.joinable()) {
        sim_stop_ = true;
        sim_thread_.join();
    }
    sim = 0;
    return;
#endif
    if (sim > 0)
        end_process(sim);
    sim = 0;
    if (sim_fd_ >= 0)
        close(sim_fd_);
    sim_fd_ = -1;
}

void PanelCore::disconnect()
{
    set_tx(false);
    if (voice_state_ == VOICE_WAIT)        // no more of them without a radio
        voice_state_ = VOICE_IDLE;
    noise_hz_ = NAN;
    std::shared_ptr<Radio> old;
    {
        std::lock_guard<std::mutex> g(radio_lock_);
        old.swap(radio);
    }
    if (old)
        old->close();
    {
        std::lock_guard<std::mutex> g(tone_lock_);
        tone.clear();                      // whatever was still to be sent went with the radio
        text_end_ = 0.0;
    }
    radio_mem_.clear();                    // another radio has its own messages
    radio_mem_state_ = MEM_UNREAD;
    stop_sim();
    info.reset();
    status = "Not connected";
    scope_message = "NOT CONNECTED";
    apply_caps();
}

void PanelCore::connect(const std::string &addr, int port, const std::optional<RadioInfo> &info_,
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
    if (!sim)
        cfg["radio"] = addr;
    info = known;
    conn_t_ = monotonic();
    const RadioAddr where = parse_radio(addr);
    const hamlib::Target rigctld_at = hamlib::parse_target(where.target);
    const std::string what = where.qmx ? "QMX" : where.hamlib ? "rigctld at " + rigctld_at.text() : addr;
    status = "Connecting to " + what + "…";
    scope_message = "WAITING FOR " + what;

    std::shared_ptr<Radio> r;
    Fn open;
    if (where.qmx) {
        auto q = std::make_shared<QmxRadio>();
        q->usb_tx_audio = cfg["qmx_usb_tx_audio"].boolean(true);
        q->start_at_radio = cfg["qmx_start_at_radio"].boolean();
        q->iq_balance = cfg["qmx_iq_balance"].boolean(true);
        q->key_prompt = cfg["qmx_key_prompt"].boolean();
        q->caps.smeter_cal = cfg["qmx_smeter_cal"].num(q->caps.smeter_cal);
        std::weak_ptr<Radio> weak = q;
        q->on_panel = [this, idle = idle_, weak](std::optional<int64_t> f, std::optional<Mode> m) {
            idle([this, weak, f, m] {
                if (auto same = weak.lock())
                    on_panel(same, f, m);
            });
        };
        q->on_split = [this, idle = idle_, weak](bool on, std::optional<int64_t> tx) {
            idle([this, weak, on, tx] {
                if (auto same = weak.lock())
                    on_split(same, on, tx);
            });
        };
        q->on_vfo = [this, idle = idle_, weak](bool b, int64_t freq, int64_t left, std::optional<Mode> m) {
            idle([this, weak, b, freq, left, m] {
                if (auto same = weak.lock())
                    on_vfo(same, b, freq, left, m);
            });
        };
        q->on_cw = [this](const std::string &text, int wpm) { tone_text(text, wpm); };
        // a key or paddle plugged into the radio: the sidetone follows its keying
        q->on_key = [this](bool down, double at) { tone_key(down, at); };
        const std::string in = !audio_in.empty() ? audio_in : cfg["qmx_audio_in"].str();
        const std::string out = !audio_out.empty() ? audio_out : cfg["qmx_audio_out"].str();
        // plain "qmx" means the port chosen in the QMX settings (or the first one found)
        const std::string target = !where.target.empty() || sim ? where.target : cfg["qmx_port"].str();
        open = [q, target, in, out] { q->open(target, in, out); };
        r = q;
    } else if (where.hamlib) {
        // rigctld's usual port is the one served here for other programs: a
        // panel that is its own radio would chase its own tail
        if (rigctld_at.local() && rigctld && rigctld->running() && rigctld_at.port == rigctld_port()) {
            status = fmt("Port %d on this machine is RigFace's own rig control: start rigctld on "
                         "another (rigctld -t 4534) and use hamlib:localhost:4534",
                         rigctld_at.port);
            scope_message = "NOT CONNECTED";
            apply_caps();
            return;
        }
        auto h = std::make_shared<HamlibRadio>();
        std::weak_ptr<Radio> weak = h;
        h->on_panel = [this, idle = idle_, weak](std::optional<int64_t> f, std::optional<Mode> m) {
            idle([this, weak, f, m] {
                if (auto same = weak.lock())
                    on_panel(same, f, m);
            });
        };
        const std::string in = !audio_in.empty() ? audio_in : cfg["hamlib_audio_in"].str();
        const std::string out = !audio_out.empty() ? audio_out : cfg["hamlib_audio_out"].str();
        open = [h, target = where.target, in, out] { h->open(target, in, out); };
        r = h;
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
    refused_bands_.clear();                // another radio may cover them
    band_try_.clear();
    apply_radio();
    try {
        open();
    } catch (const IoError &e) {
        {
            std::lock_guard<std::mutex> g(radio_lock_);
            radio.reset();
        }
        status = "Cannot reach " + what + ": " + e.what();
        scope_message = "NOT CONNECTED";
        apply_caps();
        return;
    }
    apply_caps();
    if (where.hamlib)
        info = r->info();                  // the rig's name, as rigctld has it
    if (!known && !where.qmx && !where.hamlib) {   // ask the radio what it is, off the GTK thread
        std::thread([this, idle = idle_, addr, port, r] {
            std::vector<hpsdr::Found> found = hpsdr::discover({addr}, port, 0.5);
            if (found.empty())
                return;
            RadioInfo i{found[0].name, found[0].version, ""};
            idle([this, r, i] {
                if (radio == r)
                    info = i;
            });
        }).detach();
    }
}

void PanelCore::search()
{
    disconnect();
    status = "Searching for a radio…";
    scope_message = "SEARCHING";
    std::thread([this, idle = idle_] {
        std::vector<hpsdr::Found> found = hpsdr::discover();
        std::vector<qmx::Port> usb = qmx::find();
        idle([this, found, usb] {
            if (radio)
                return;
            // with both kinds present, go back to the kind used last time
            if (!usb.empty() && (found.empty() || parse_radio(cfg["radio"].str()).qmx)) {
                connect("qmx:" + usb[0].tty);
            } else if (!found.empty()) {
                connect(found[0].addr, found[0].port,
                        RadioInfo{found[0].name, found[0].version, ""});
            } else {
                status = demo_features()
                             ? "No radio found — use RADIO to enter an address or start the demo"
                             : "No radio found — use RADIO to enter an address";
                scope_message = "NO RADIO FOUND";
            }
        });
    }).detach();
}

void PanelCore::set_demo_features(bool on)
{
    if (on == demo_features())
        return;
    cfg["demo_features"] = on;
    save_config();
}

void PanelCore::start_demo(const std::string &kind)
{
    disconnect();
    const int port = free_udp_port();
#ifdef RIGFACE_SIM_THREAD
    // no processes to start here: the simulated band runs as a thread
    if (kind == "qmx") {
        status = "The simulated QMX is not available on this system";
        return;
    }
    sim_stop_ = false;
    sim_thread_ = std::thread([port, stop = &sim_stop_] { sim::serve(port, "127.0.0.1", false, 0, stop); });
    sim = 1;
    connect("127.0.0.1", port, RadioInfo{"Demo radio", 0, ""}, true);
    return;
#endif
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

QmxSettings PanelCore::qmx_settings()
{
    QmxSettings s;
    s.port = cfg["qmx_port"].str();
    s.usb_tx_audio = cfg["qmx_usb_tx_audio"].boolean(true);
    s.start_at_radio = cfg["qmx_start_at_radio"].boolean();
    s.iq_swap = cfg["qmx_iq_swap"].boolean();
    s.key_prompt = cfg["qmx_key_prompt"].boolean();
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

void PanelCore::apply_qmx_settings(const QmxSettings &s, bool connect_now)
{
    const QmxSettings old = qmx_settings();
    const bool rewire = s.port != old.port || s.usb_tx_audio != old.usb_tx_audio
                        || s.audio_in != old.audio_in || s.audio_out != old.audio_out;
    cfg["qmx_port"] = s.port;
    cfg["qmx_usb_tx_audio"] = s.usb_tx_audio;
    cfg["qmx_start_at_radio"] = s.start_at_radio;
    cfg["qmx_iq_swap"] = s.iq_swap;
    cfg["qmx_key_prompt"] = s.key_prompt;
    if (const std::shared_ptr<QmxRadio> q = qmx_radio())
        q->key_prompt = s.key_prompt;      // from the next element on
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

std::optional<double> PanelCore::calibrate_smeter(double ref_dbm)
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

std::string PanelCore::start_paddle()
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

void PanelCore::on_paddle(bool down)           // the paddle's thread
{
    std::shared_ptr<Radio> r;
    {
        std::lock_guard<std::mutex> g(radio_lock_);
        r = radio;
    }
    // only in CW, and not over the panel's own transmission; key up always goes through
    if (r && (!down || (!tx_on && r->mode() == Mode::CW))) {
        if (r->cw_key(down) || !down)      // a key the radio refused makes no tone either
            tone_key(down);
    } else if (!down) {
        tone_key(false);
    }
}

// ---- CW sidetone ------------------------------------------------------------------------

/// The sidetone's own stream to the speaker, so that it mixes with whatever
/// else is playing and nothing queues in front of it. Open while the sidetone
/// is on, whatever the mode: opening it takes longer than a dit.
void PanelCore::open_tone()
{
    std::unique_ptr<AudioOut> out;
    if (sidetone() > 0 && !closed_) {
        if (tone_on_)
            return;
        try {
            out = std::make_unique<AudioOut>(speaker_, true);
        } catch (const AudioError &e) {
            std::fprintf(stderr, "no CW sidetone: %s\n", e.what());
        }
    }
    {
        std::lock_guard<std::mutex> g(tone_lock_);
        tone_out_.swap(out);
        tone_on_ = tone_out_ != nullptr;
        if (!tone_on_) {
            tone.clear();
            text_end_ = 0.0;
        }
    }
    if (out)
        out->close();
}

/// The key, now; or at time `at`, not before now (the radio's own key, see
/// QmxRadio::on_key).
void PanelCore::tone_key(bool down, double at)     // any thread
{
    if (down && !tone_on_)
        return;
    // a block more than the lead: later than anything already written
    tone.key(down, std::max(at, monotonic()) + TONE_LEAD + double(TONE_BLOCK) / AUDIO_RATE);
    {
        std::lock_guard<std::mutex> g(tone_lock_);
    }
    tone_cond_.notify_one();
}

/// Text the QMX's keyer was just given (a CW memory): the same Morse here, at
/// the same speed and after what was given before, as the radio sends it. The
/// radio does not say when each element starts, so the two are not in step
/// to the millisecond, and nobody hears both.
void PanelCore::tone_text(const std::string &text, int wpm)    // the radio's thread
{
    if (!tone_on_)
        return;
    {
        std::lock_guard<std::mutex> g(tone_lock_);
        const double start = std::max(text_end_, monotonic() + TONE_LEAD + double(TONE_BLOCK) / AUDIO_RATE);
        tone.keys(start, qmx::cw_edges(text, wpm));
        text_end_ = start + qmx::cw_seconds(text, wpm);
    }
    tone_cond_.notify_one();
}

/// Writes the sidetone, TONE_BLOCK at a time and TONE_LEAD ahead of the
/// clock: while there is any and for TONE_HANG after it, and in CW mode all
/// the time, as silence. A stream that has stopped takes a moment to start,
/// which would make the first dit of an over late and short.
///
/// The sound card's clock is not this one: what waits in the sound system
/// slowly grows or shrinks. So every so often, when nothing has been keyed for
/// a while, the stream is left to run dry and starts again from nothing.
void PanelCore::tone_loop()
{
    std::vector<float> block(TONE_BLOCK);
    double at = 0.0;                       // the time of the next sample to be written
    double busy = 0.0;                     // when there was last a tone, or one to come
    double rested = 0.0;                   // when the stream was last left to run dry
    bool running = false;
    std::unique_lock<std::mutex> g(tone_lock_);
    for (;;) {
        if (running)
            tone_cond_.wait_for(g, std::chrono::milliseconds(2), [this] { return tone_stop_; });
        else
            tone_cond_.wait(g, [this] { return tone_stop_ || tone_armed_ || !tone.idle(); });
        if (tone_stop_)
            return;
        const double now = monotonic();
        const bool idle = tone.idle();
        if (!idle)
            busy = now;
        if (!running)                      // starting from nothing
            at = rested = now;
        running = tone_armed_ || now - busy < TONE_HANG;
        if (idle && now - busy > 0.5 && now - rested > TONE_REST_EVERY) {
            rested = now;
            at = now + TONE_REST;          // nothing is written until then
        } else if ((!idle && now - rested < TONE_REST && at > now + TONE_LEAD + 0.05)
                   || now - at > 0.25) {
            at = now;                      // keyed while resting; or held up: no burst to catch up
        }
        for (; running && at < now + TONE_LEAD; at += double(TONE_BLOCK) / AUDIO_RATE) {
            tone.render(at, block.data(), TONE_BLOCK);
            if (tone_out_)
                tone_out_->write(block.data(), TONE_BLOCK);
        }
    }
}

// ---- the QMX's own features ------------------------------------------------------------

std::shared_ptr<QmxRadio> PanelCore::qmx_radio() const
{
    return std::dynamic_pointer_cast<QmxRadio>(radio);
}

bool PanelCore::radio_mem_in_use() const
{
    return cw_radio_memories() && qmx_radio() != nullptr;
}

void PanelCore::set_cw_radio_memories(bool on)
{
    if (on == cw_radio_memories())
        return;
    cfg["cw_mem_radio"] = on;
    cw_error.clear();
    if (on)
        radio_mem_state_ = MEM_UNREAD;     // tick() reads them
    show_cw_keys();
}

void PanelCore::read_radio_memories()
{
    const std::shared_ptr<QmxRadio> q = qmx_radio();
    if (!q || !q->streaming || radio_mem_state_ == MEM_READING)
        return;
    radio_mem_state_ = MEM_READING;
    auto reader = std::make_shared<qmx::MessageReader>();
    std::weak_ptr<Radio> weak = q;
    // whichever way it ends, for the radio that was asked and no other
    const auto done = [this, weak, reader](bool ok) {
        if (weak.lock() != radio)
            return;
        radio_mem_.clear();
        for (const std::string &m : reader->messages)
            if (const std::string text = qmx::cw_text(m); !text.empty())
                radio_mem_.push_back(text);
        radio_mem_state_ = MEM_READ;       // not asked again until something changes
        if (!cw_radio_memories())
            return;
        cw_error = !ok ? "CW memories: the radio's messages could not be read"
                   : radio_mem_.empty() ? "CW memories: the radio has no messages stored" : "";
        if (cw_error.empty()) {
            const size_t n = radio_mem_.size();
            notice = fmt("CW memories: %zu message%s from the radio", n, n == 1 ? "" : "s");
            if (n > CW_MEMORIES)
                notice += fmt(", the first %d on the keys", CW_MEMORIES);
            notice_until = monotonic() + 4.0;
        }
        show_cw_keys();
        show_status();
    };
    q->post(
        [idle = idle_, reader, done](QmxRadio::Cat &cat) {
            if (reader->step(cat.query))
                return true;
            idle([done] { done(true); });
            return false;
        },
        [idle = idle_, done] { idle([done] { done(false); }); });
}

std::string PanelCore::cw_memory_label(int n)
{
    if (radio_mem_in_use())
        return size_t(n) < radio_mem_.size() ? radio_mem_[size_t(n)].substr(0, 8) : "";
    const Json &m = cfg.get("cw_mem").at(size_t(n));
    const std::string label = trim(m.at(0).str());
    return !label.empty() ? label : trim(m.at(1).str()).substr(0, 8);
}

std::string PanelCore::cw_memory_text(int n)
{
    if (radio_mem_in_use())
        return size_t(n) < radio_mem_.size() ? radio_mem_[size_t(n)] : "";
    std::string text = cfg.get("cw_mem").at(size_t(n)).at(1).str();
    const std::string call = trim(cfg["cw_call"].str());
    for (size_t at; (at = text.find("{CALL}")) != std::string::npos;)
        text.replace(at, 6, call);
    return qmx::cw_text(text);
}

bool PanelCore::send_cw_memory(int n)
{
    const std::shared_ptr<QmxRadio> q = qmx_radio();
    if (n < 0 || n >= CW_MEMORIES || !q || !q->streaming || vfo_mode() != Mode::CW || tx_on)
        return false;
    if (!radio_mem_in_use()
        && cfg.get("cw_mem").at(size_t(n)).at(1).str().find("{CALL}") != std::string::npos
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

void PanelCore::stop_cw()
{
    if (const std::shared_ptr<QmxRadio> q = qmx_radio(); q && q->cw_sending)
        q->stop_cw();
}

void PanelCore::set_cw_wpm(int wpm)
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

void PanelCore::cycle_wpm()
{
    const int now = int(cfg["keyer_wpm"].integer(20));
    for (int w : CW_SPEEDS)
        if (w > now) {
            set_cw_wpm(w);
            return;
        }
    set_cw_wpm(CW_SPEEDS[0]);
}

void PanelCore::reset_swr()
{
    if (const std::shared_ptr<QmxRadio> q = qmx_radio())
        q->reset_swr();
}

void PanelCore::read_qmx_menu(std::function<void(bool ok)> done)
{
    const std::shared_ptr<QmxRadio> q = qmx_radio();
    if (!q || !q->streaming) {
        done(false);
        return;
    }
    auto reader = std::make_shared<qmx::MenuReader>();
    q->post(
        [this, idle = idle_, reader, done](QmxRadio::Cat &cat) {
            if (reader->step(cat.query))
                return true;
            idle([this, reader, done] {
                qmx_menu = reader->items;
                done(true);
            });
            return false;
        },
        [idle = idle_, done] { idle([done] { done(false); }); });
}

void PanelCore::write_qmx_menu(const std::vector<std::pair<qmx::MenuItem, std::string>> &changes,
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
        [this, idle = idle_, changes, done](QmxRadio::Cat &cat) {
            std::map<std::string, std::string> values;
            std::vector<std::string> refused;
            for (const auto &[item, value] : changes) {
                bool ok = false;
                std::string now = item.value;
                for (const std::string &cmd : qmx::menu_set_commands(item, value)) {
                    cat.set(cmd);
                    now = cat.query("MM" + item.path).value_or(now);
                    if ((ok = strcasecmp(now.c_str(), value.c_str()) == 0))
                        break;
                }
                values[item.path] = now;
                if (!ok)
                    refused.push_back(item.path);
            }
            if (refused.size() < changes.size())
                cat.set("MU");             // into effect now, whatever "MM Effect" says
            idle([this, values, refused, done] {
                for (qmx::MenuItem &m : qmx_menu)
                    if (auto v = values.find(m.path); v != values.end())
                        m.value = v->second;
                if (radio_mem_state_ == MEM_READ)
                    radio_mem_state_ = MEM_UNREAD;     // a message may be among them
                done(values, refused);
            });
            return false;
        },
        [idle = idle_, changes, done] {
            std::vector<std::string> all;
            for (const auto &c : changes)
                all.push_back(c.first.path);
            idle([done, all] { done({}, all); });
        });
}

// ---- speaker and microphone -------------------------------------------------------------

void PanelCore::open_audio()
{
    // a QMX's card as speaker or microphone (an older version offered it): a
    // feedback loop through the transmitter, so the system default instead
    std::string sink = !args.audio_sink.empty() ? args.audio_sink : cfg["audio_sink"].str();
    std::string source = cfg["audio_source"].str();
    for (std::string *e : {&sink, &source})
        if (is_qmx_device(*e)) {
            std::fprintf(stderr, "not using the QMX's sound card as %s: %s\n",
                         e == &sink ? "speaker" : "microphone", e->c_str());
            e->clear();
            notice = "The QMX's sound card cannot be the speaker or microphone: using the default";
            notice_until = monotonic() + 6.0;
        }
    // ... nor by way of the system default, which a newly plugged QMX can become
    for (std::string *e : {&sink, &source})
        if (e->empty()) {
            const std::vector<AudioDevice> devs = audio_devices(e == &source);
            auto is_default = [](const AudioDevice &d) {
                return d.name.find("(default)") != std::string::npos;
            };
            auto def = std::find_if(devs.begin(), devs.end(), is_default);
            if (def != devs.end() && (is_qmx_device(def->name) || is_qmx_device(def->element))) {
                auto other = std::find_if(devs.begin(), devs.end(), [](const AudioDevice &d) {
                    return !is_qmx_device(d.name) && !is_qmx_device(d.element);
                });
                if (other != devs.end())
                    *e = other->element;
                std::fprintf(stderr, "the system's default %s is the QMX: using %s\n",
                             e == &sink ? "output" : "input",
                             other != devs.end() ? other->name.c_str() : "none");
                if (other == devs.end() && e == &sink)
                    *e = "fakesink";       // nowhere rather than into the transmitter
            }
        }
    voice_end_record();                    // the microphone is about to be replaced
    open_speaker(sink);
    std::unique_ptr<AudioOut> out;
    if (speaker_ != sink || !tone_on_) {   // the sidetone goes where the speaker is
        speaker_ = sink;
        {
            std::lock_guard<std::mutex> g(tone_lock_);
            tone_out_.swap(out);
            tone_on_ = false;
        }
        out.reset();
        open_tone();
    }
    if (mic)
        mic->stop();
    mic = std::make_unique<MicIn>([this](const float *s, size_t n) { on_mic(s, n); }, source);
}

/// The speaker: one stream, or with the second receiver on, one for each ear.
void PanelCore::open_speaker(const std::string &sink)
{
    const bool two = cfg["sub_rx"].boolean();
    std::unique_ptr<AudioOut> out, sub;
    try {
        out = std::make_unique<AudioOut>(two ? ear_sink(sink, -1) : sink);
        if (two)
            sub = std::make_unique<AudioOut>(ear_sink(sink, 1));
    } catch (const AudioError &e) {
        std::fprintf(stderr, "audio output unavailable: %s\n", e.what());
    }
    {
        std::lock_guard<std::mutex> g(audio_lock_);
        audio.swap(out);
        sub_out_.swap(sub);
    }
    // the old ones go here, outside the lock
}

void PanelCore::apply_audio_settings(const std::string &sink, const std::string &source)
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

/// The devices carrying the audio of a rig behind rigctld (HamlibRadio).
void PanelCore::apply_hamlib_audio(const std::string &in, const std::string &out)
{
    if (in == cfg["hamlib_audio_in"].str() && out == cfg["hamlib_audio_out"].str())
        return;
    cfg["hamlib_audio_in"] = in;
    cfg["hamlib_audio_out"] = out;
    save_config();
    if (radio && std::strcmp(radio->caps.kind, "hamlib") == 0) {   // they are opened with the rig
        set_tx(false);
        connect(cfg["radio"].str());
    }
}

// ---- sound devices for other programs (digi_audio) ------------------------------------------

namespace {

// Each pw-loopback is a sink and a source: what is played into one comes out of
// the other.
constexpr const char *DIGI_RX_IN = "rigface_receive_in";     // the panel plays here ...
[[maybe_unused]] constexpr const char *DIGI_RX = "rigface_receive";      // ... a program records this
[[maybe_unused]] constexpr const char *DIGI_TX = "rigface_transmit";     // a program plays here ...
constexpr const char *DIGI_TX_OUT = "rigface_transmit_out";  // ... and the panel records this

/// The element that opens the device whose node is `node`, if it is there.
[[maybe_unused]] std::optional<std::string> device_element(const std::vector<AudioDevice> &devices,
                                                           const std::string &node)
{
    for (const AudioDevice &d : devices) {
        const size_t at = d.element.find(node);
        if (at == std::string::npos || at == 0)
            continue;
        const char before = d.element[at - 1];
        const size_t end = at + node.size();
        const char after = end < d.element.size() ? d.element[end] : ' ';
        if ((before == '=' || before == '"') && (after == ' ' || after == '"'))
            return d.element;
    }
    return std::nullopt;
}

#ifdef RIGFACE_LOOPBACK
int spawn_loopback(const char *sink, const char *sink_text, const char *source,
                   const char *source_text)
{
    auto props = [](const char *cls, const char *node, const char *text) {
        return std::string("media.class=") + cls + " node.name=" + node + " node.description=\""
               + text + "\"";
    };
    const std::string capture = props("Audio/Sink", sink, sink_text);
    const std::string playback = props("Audio/Source", source, source_text);
    const pid_t parent = getpid();
    const pid_t pid = fork();
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);  // gone with the panel, however it ends
        if (getppid() != parent)
            _exit(0);
        const int null = open("/dev/null", O_WRONLY);
        if (null >= 0) {
            dup2(null, STDOUT_FILENO);
            dup2(null, STDERR_FILENO);
        }
        execlp("pw-loopback", "pw-loopback", "--name", sink, "--capture-props", capture.c_str(),
               "--playback-props", playback.c_str(), static_cast<char *>(nullptr));
        _exit(127);
    }
    return pid > 0 ? int(pid) : 0;
}
#endif

}  // namespace

bool PanelCore::digi_audio_possible()
{
#ifdef RIGFACE_LOOPBACK
    return true;
#else
    return false;
#endif
}

void PanelCore::stop_digi_audio()
{
    rx.line_out = recording();
    if (digi_mic_)
        digi_mic_->stop();
    digi_mic_.reset();
    std::unique_ptr<AudioOut> out;
    {
        std::lock_guard<std::mutex> g(audio_lock_);
        digi_out_.swap(out);
    }
    out.reset();
#ifdef RIGFACE_LOOPBACK
    for (int &pid : loopbacks_) {
        if (pid > 0) {
            kill(pid, SIGTERM);
            waitpid(pid, nullptr, 0);
        }
        pid = 0;
    }
#endif
}

void PanelCore::start_digi_audio()
{
    stop_digi_audio();
    digi_audio_error.clear();
    if (!cfg["digi_audio"].boolean())
        return;
#ifdef RIGFACE_LOOPBACK
    // Only the ends the panel itself uses are looked for: devices of these names
    // that are there already (made to last, in the PipeWire configuration) do.
    std::optional<std::string> sink = device_element(audio_devices(false), DIGI_RX_IN);
    std::optional<std::string> source = device_element(audio_devices(true), DIGI_TX_OUT);
    if (!sink)
        loopbacks_[0] = spawn_loopback(DIGI_RX_IN, "Rigface receive (the panel's end)", DIGI_RX,
                                       "Rigface receive");
    if (!source)
        loopbacks_[1] = spawn_loopback(DIGI_TX, "Rigface transmit", DIGI_TX_OUT,
                                       "Rigface transmit (the panel's end)");
    // they take a moment to appear; opened before that, the default devices
    // would be: the speaker a second time, and the microphone
    const double give_up = monotonic() + 3.0;
    while ((!sink || !source) && monotonic() < give_up) {
        bool lost = false;
        for (int i = 0; i < 2; ++i)
            if (!(i ? source : sink) && (loopbacks_[i] <= 0
                                         || waitpid(loopbacks_[i], nullptr, WNOHANG) != 0)) {
                loopbacks_[i] = 0;
                lost = true;               // could not be run, or ended at once
            }
        if (lost)
            break;
        usleep(100'000);
        if (!sink)
            sink = device_element(audio_devices(false), DIGI_RX_IN);
        if (!source)
            source = device_element(audio_devices(true), DIGI_TX_OUT);
    }
    if (sink && source) {
        try {
            auto out = std::make_unique<AudioOut>(*sink);
            {
                std::lock_guard<std::mutex> g(audio_lock_);
                digi_out_.swap(out);
            }
            digi_mic_ = std::make_unique<MicIn>([this](const float *s, size_t n) { on_mic(s, n); },
                                                *source);
            rx.line_out = true;
            return;
        } catch (const AudioError &e) {
            digi_audio_error = e.what();
        }
    } else {
        digi_audio_error = "pw-loopback (PipeWire) is needed to make them";
    }
#else
    digi_audio_error = "only on Linux with PipeWire";
#endif
    stop_digi_audio();
    std::fprintf(stderr, "no sound devices for other programs: %s\n", digi_audio_error.c_str());
    notice = "The sound devices for other programs could not be made: " + digi_audio_error;
    notice_until = monotonic() + 6.0;
}

void PanelCore::set_digi_audio(bool on)
{
    if (on == cfg["digi_audio"].boolean() && (!on || digi_out_))
        return;
    cfg["digi_audio"] = on;
    save_config();
    set_tx(false);                         // what is transmitted may be about to change
    start_digi_audio();
}

// ---- TX meter: drive and ALC, and the transmitted spectrum ---------------------------------

void PanelCore::read_tx_meter(const std::shared_ptr<Radio> &r)
{
    // the TX monitor is for a transmit signal made here (HPSDR)
    const bool spectrum = std::strcmp(r->caps.kind, "hpsdr") == 0;
    const std::optional<TxMonitor> m = tx_on ? r->tx_monitor(spectrum) : std::nullopt;
    if (!m) {
        now.drive.reset();
        drv_peak_ = alc_hold_ = 0.0;
        return;
    }
    // DRV: the RF envelope out of the radio, of what full drive and a
    // full-scale DAC would give; held peaks fall back at 0.5/s and 10 dB/s
    const double drv = std::clamp(m->peak * m->drive, 0.0, 1.0);
    drv_peak_ = std::max(drv, drv_peak_ - 0.5 * 0.033);
    alc_hold_ = std::max(m->alc_db, alc_hold_ - 10.0 * 0.033);
    DriveReading d{drv, drv_peak_, alc_hold_, std::nullopt};
    if (!std::isnan(m->fwd_sensor))        // the radio's own sensors, if it has them
        d.text = fmt("FWD %d%%  REF %d%%", int(std::lround(m->fwd_sensor * 100)),
                     int(std::lround(m->rev_sensor * 100)));
    now.drive = d;
    if (spectrum)
        on_tx_spectrum(m->spectrum, m->rate);
}

// ---- spots: POTA and DX cluster ------------------------------------------------------------

void PanelCore::start_spots()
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
    refresh_spots();
}

void PanelCore::on_spots(std::vector<spots::Spot> fresh, bool replace)
{
    const int64_t now = unix_now();
    if (replace)                           // the POTA feed is the whole list of activations
        spot_list.erase(std::remove_if(spot_list.begin(), spot_list.end(),
                                       [](const spots::Spot &sp) { return sp.pota; }),
                        spot_list.end());
    const int64_t age = std::clamp<int64_t>(cfg["spots_age"].integer(15), 1, 240) * 60;
    spots::merge(spot_list, fresh, now, age);
    refresh_spots();
}

void PanelCore::refresh_spots()
{
    const int64_t age = std::clamp<int64_t>(cfg["spots_age"].integer(15), 1, 240) * 60;
    spots::merge(spot_list, {}, unix_now(), age);   // expire old cluster spots
    show_spots();
}

void PanelCore::tune_spot(size_t n)
{
    if (n >= spot_list.size())
        return;
    const spots::Spot sp = spot_list[n];
    if (sp.mode && caps().has_mode(*sp.mode))
        vfo()["mode"] = mode_name(*sp.mode);
    set_freq(sp.freq);
    notice = sp.call + (sp.ref.empty() ? "" : "  " + sp.ref) + (sp.text.empty() ? "" : "  " + sp.text);
    notice_until = monotonic() + 6.0;
    show_status();
}

// ---- transverters and per-band RF gain ----------------------------------------------------

std::vector<Xvtr> PanelCore::transverters()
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

std::optional<Xvtr> PanelCore::xvtr_at(int64_t f)
{
    for (const Xvtr &x : transverters())
        if (x.has(f))
            return x;
    return std::nullopt;
}

int64_t PanelCore::clamp_freq(int64_t f, std::optional<int64_t> from)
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

std::string PanelCore::band_name(int64_t f)
{
    if (const std::optional<Xvtr> x = xvtr_at(f))
        return x->name;
    const char *b = band_of(double(f));
    return b ? b : "";
}

std::string PanelCore::set_transverters(const std::vector<Xvtr> &list)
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
    transverters_changed();
    apply_caps();
    return "";
}

bool PanelCore::band_usable(const std::string &name)
{
    if (std::find(refused_bands_.begin(), refused_bands_.end(), name) != refused_bands_.end())
        return false;
    const Caps c = caps();
    for (const Band &b : BANDS)
        if (name == b.name)
            return double(c.freq_lo) <= b.lo && b.hi <= double(c.freq_hi);
    for (const Xvtr &x : transverters())   // a transverter's IF must be in the radio's range
        if (name == x.name)
            return c.freq_lo <= x.rf_lo - x.lo && x.rf_hi - x.lo <= c.freq_hi;
    return false;
}

std::vector<PlanSegment> PanelCore::band_plan()
{
    std::vector<PlanSegment> plan;
    for (const Band &b : BANDS)
        plan.push_back({b.lo, b.hi, PlanSegment::BAND});
    for (const SubBand &sb : SUB_BANDS)
        plan.push_back({sb.lo * 1e3, sb.hi * 1e3, sb.kind});
    for (const Xvtr &x : transverters())
        plan.push_back({double(x.rf_lo), double(x.rf_hi), PlanSegment::BAND});
    return plan;
}

std::string PanelCore::status_line() const
{
    return monotonic() < notice_until ? notice : status;
}

/// Each band keeps its own RF gain (preamp / attenuation): moving to another
/// band stores the gain of the one left and brings back the new one's.
void PanelCore::follow_band_gain()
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
}

// ---- the voice message --------------------------------------------------------------------

std::string PanelCore::voice_path() const
{
    return (std::filesystem::path(config_path()).parent_path() / "voice.wav").string();
}

double PanelCore::voice_seconds() const
{
    return double(voice_state_ == VOICE_REC ? voice_rec_n_.load() : voice_len_.load()) / AUDIO_RATE;
}

/// The message kept from an earlier session, or a WAV file put in its place.
void PanelCore::voice_load()
{
    std::vector<float> a;
    int rate_ = 0;
    if (!read_wav(voice_path(), a, rate_, VOICE_MAX))
        return;
    if (rate_ != AUDIO_RATE) {             // another rate: straight lines between its samples
        std::vector<float> b(size_t(double(a.size()) * AUDIO_RATE / rate_));
        for (size_t i = 0; i < b.size(); ++i) {
            const double at = double(i) * rate_ / AUDIO_RATE;
            const size_t k = std::min(size_t(at), a.size() - 1), k1 = std::min(k + 1, a.size() - 1);
            b[i] = float(a[k] + (a[k1] - a[k]) * (at - double(k)));
        }
        a.swap(b);
    }
    std::lock_guard<std::mutex> g(voice_lock_);
    voice_len_ = a.size();
    voice_ = std::make_shared<const std::vector<float>>(std::move(a));
}

void PanelCore::voice_record()
{
    if (voice_state_ == VOICE_REC) {
        voice_end_record();
        return;
    }
    if (tx_on || ext_tx) {
        notice = "The voice message cannot be recorded while transmitting";
        notice_until = monotonic() + 4.0;
        show_status();
        return;
    }
    voice_stop();
    {
        std::lock_guard<std::mutex> g(voice_lock_);
        voice_rec_.clear();
        voice_rec_n_ = 0;
    }
    voice_state_ = VOICE_REC;
    try {
        mic->start();
        notice = "Recording the voice message from the microphone (not on the air): MSG REC again to finish";
    } catch (const AudioError &e) {
        voice_state_ = VOICE_IDLE;
        notice = std::string("The microphone could not be opened: ") + e.what();
    }
    notice_until = monotonic() + 6.0;
    show_status();
    apply_all();
}

void PanelCore::voice_end_record()
{
    if (voice_state_ != VOICE_REC)
        return;
    voice_state_ = VOICE_IDLE;
    if (mic)
        mic->stop();
    std::vector<float> a;
    {
        std::lock_guard<std::mutex> g(voice_lock_);
        a.swap(voice_rec_);
    }
    const std::string path = voice_path();
    if (a.size() < size_t(AUDIO_RATE) / 4) {
        notice = "Nothing came from the microphone: the voice message is as it was";
    } else {
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
        std::filesystem::remove(path, ec);
        bool saved = false;
        try {
            WavWriter file(path, AUDIO_RATE);
            file.write(a.data(), a.size());
            saved = !file.failed();
        } catch (const std::runtime_error &) {
        }
        notice = fmt("Voice message recorded, %.1f s%s", double(a.size()) / AUDIO_RATE,
                     saved ? "" : " (it could not be saved for next time)");
        std::lock_guard<std::mutex> g(voice_lock_);
        voice_len_ = a.size();
        voice_ = std::make_shared<const std::vector<float>>(std::move(a));
    }
    notice_until = monotonic() + 5.0;
    if (!closed_) {
        show_status();
        apply_all();
    }
}

void PanelCore::voice_play()
{
    if (voice_state_ == VOICE_IDLE)
        voice_begin();
    else
        voice_stop();
}

void PanelCore::voice_stop()
{
    if (voice_state_ == VOICE_REC) {
        voice_end_record();
        return;
    }
    if (voice_state_ == VOICE_PLAY) {
        set_tx(false);                     // which stops it
        return;
    }
    if (voice_state_ == VOICE_WAIT) {
        voice_state_ = VOICE_IDLE;
        if (!closed_)
            apply_all();
    }
}

void PanelCore::cycle_voice_repeat()
{
    const int *at = std::find(std::begin(VOICE_REPEATS), std::end(VOICE_REPEATS),
                              int(cfg["voice_repeat"].integer()));
    const size_t i = at == std::end(VOICE_REPEATS) ? 0 : size_t(at - std::begin(VOICE_REPEATS));
    cfg["voice_repeat"] = VOICE_REPEATS[(i + 1) % std::size(VOICE_REPEATS)];
    if (voice_state_ == VOICE_WAIT)        // the wait under way goes by the new setting
        voice_state_ = cfg["voice_repeat"].integer() > 0 ? int(VOICE_WAIT) : int(VOICE_IDLE);
    apply_all();
}

bool PanelCore::voice_begin()
{
    std::shared_ptr<const std::vector<float>> msg;
    {
        std::lock_guard<std::mutex> g(voice_lock_);
        msg = voice_;
    }
    const std::shared_ptr<Radio> r = radio;
    const Mode mode = vfo_mode();
    std::string why;
    if (!msg || msg->empty())
        why = "There is no voice message yet: record one with MSG REC";
    else if (!(r && r->streaming))
        why = "No radio to send the voice message with";
    else if (mode == Mode::CW || mode == Mode::DIGI)
        why = "The voice message is for the voice modes";
    else if (tx_on || ext_tx)
        why = "The voice message cannot start while transmitting";
    if (!why.empty()) {
        notice = why;
        notice_until = monotonic() + 4.0;
        show_status();
        return false;
    }
    if (voice_thread_.joinable())
        voice_thread_.join();
    voice_stop_ = false;
    voice_state_ = VOICE_PLAY;
    const int gen = ++voice_gen_;
    set_tx(true);
    if (!tx_on) {                          // refused (a receive-only transverter)
        voice_state_ = VOICE_IDLE;
        return false;
    }
    voice_thread_ = std::thread(&PanelCore::voice_loop, this, r, msg, gen);
    return true;
}

void PanelCore::voice_halt()
{
    voice_stop_ = true;
    if (voice_thread_.joinable())
        voice_thread_.join();
    ++voice_gen_;                          // a voice_done() still on its way is for nothing now
    voice_state_ = VOICE_IDLE;
}

/// The message has been sent (main thread): back to receive, and with
/// voice_repeat, again after that long.
void PanelCore::voice_done(int gen)
{
    if (gen != voice_gen_ || voice_state_ != VOICE_PLAY)
        return;
    const int again = int(std::clamp<int64_t>(cfg["voice_repeat"].integer(), 0, 600));
    set_tx(false);
    if (again > 0) {
        voice_state_ = VOICE_WAIT;
        voice_next_ = monotonic() + again;
    }
    apply_all();
}

/// Feeds the message to the transmitter as a microphone would, a little
/// ahead of the clock, then a moment of silence for what the filters and the
/// radio still hold of it.
void PanelCore::voice_loop(std::shared_ptr<Radio> r, std::shared_ptr<const std::vector<float>> msg,
                           int gen)
{
    constexpr double LEAD = 0.06;
    constexpr size_t BLOCK = AUDIO_RATE / 100;
    const size_t total = msg->size() + size_t(0.15 * AUDIO_RATE);
    const std::vector<float> quiet(BLOCK, 0.0f);
    const double t0 = monotonic();
    const auto nap = [] { std::this_thread::sleep_for(std::chrono::milliseconds(5)); };
    for (size_t pos = 0; pos < total && !voice_stop_; nap()) {
        const size_t due = std::min(total, size_t((monotonic() - t0 + LEAD) * AUDIO_RATE));
        while (pos < due) {
            const bool sound = pos < msg->size();
            const size_t n = std::min({BLOCK, due - pos, sound ? msg->size() - pos : BLOCK});
            r->send_mic(sound ? msg->data() + pos : quiet.data(), n);
            pos += n;
        }
    }
    while (!voice_stop_ && monotonic() < t0 + double(total) / AUDIO_RATE)
        nap();
    if (!voice_stop_)
        idle_([this, gen] { voice_done(gen); });
}

// ---- recording -------------------------------------------------------------------------

bool PanelCore::start_recording(const std::string &dir)
{
    stop_recording();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    char when[32] = "";
    const std::time_t t = std::time(nullptr);
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &t);
#else
    gmtime_r(&t, &utc);
#endif
    std::strftime(when, sizeof when, "%Y%m%d-%H%M%SZ", &utc);
    const int64_t f = vfo()["freq"].integer();
    const std::string path = fmt("%s/rigface-%s-%lld.%03dkHz-%s.wav", dir.c_str(), when,
                                 static_cast<long long>(f / 1000), int(f % 1000),
                                 mode_name(vfo_mode()));
    std::unique_ptr<WavWriter> file;
    try {
        file = std::make_unique<WavWriter>(path, AUDIO_RATE);
    } catch (const std::runtime_error &) {
        notice = "Cannot record to " + path + ": " + std::strerror(errno);
        notice_until = monotonic() + 6.0;
        show_status();
        return false;
    }
    recording_path = path;
    rx.line_out = true;
    {
        std::lock_guard<std::mutex> g(audio_lock_);
        rec_.swap(file);
    }
    notice = "Recording to " + path;
    notice_until = monotonic() + 5.0;
    show_status();
    show();
    return true;
}

void PanelCore::stop_recording()
{
    if (!rec_)
        return;
    std::unique_ptr<WavWriter> file;
    {
        std::lock_guard<std::mutex> g(audio_lock_);
        rec_.swap(file);
    }
    rx.line_out = digi_out_ != nullptr;
    const int s = int(file->seconds());
    const bool failed = file->failed();
    file.reset();                          // the header's sizes, and closed
    notice = fmt("%s %s (%d:%02d)", failed ? "Recording stopped (disk full?):" : "Recorded",
                 recording_path.c_str(), s / 60, s % 60);
    notice_until = monotonic() + 6.0;
    if (!closed_) {
        show_status();
        show();
    }
}

// ---- streaming -------------------------------------------------------------------------

void PanelCore::on_iq(int rate_, std::vector<cfloat> &&iq)      // radio's thread
{
    {
        std::lock_guard<std::mutex> g(q_lock_);
        if (q_.size() >= QUEUE_MAX)
            return;                        // the DSP thread is behind: drop the block
        q_.emplace_back(rate_, std::move(iq));
    }
    q_cond_.notify_one();
}

void PanelCore::dsp_loop()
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
        std::vector<float> sub;
        const bool two = sub_on_;
        if (two)
            sub = sub_rx.process(item.first, item.second);
        const std::vector<float> out = rx.process(item.first, std::move(item.second));
        std::lock_guard<std::mutex> g(audio_lock_);
        if (audio && !muted && !out.empty())
            audio->write(out.data(), out.size());
        // the other ear: the second receiver, or while its VFO is out of
        // reach, this one again
        if (sub_out_ && !muted) {
            const std::vector<float> &right = two ? sub : out;
            if (!right.empty())
                sub_out_->write(right.data(), right.size());
        }
        if (digi_out_ && !muted && !rx.line.empty())
            digi_out_->write(rx.line.data(), rx.line.size());
        if (rec_) {                        // silence while transmitting: the times stay true
            if (muted)
                rec_->silence(out.size());
            else if (rx.line.size() == out.size())
                rec_->write(rx.line.data(), rx.line.size());
        }
    }
}

void PanelCore::on_mic(const float *samples, size_t n)          // GStreamer thread
{
    std::shared_ptr<Radio> r;
    {
        std::lock_guard<std::mutex> g(radio_lock_);
        r = radio;
    }
    if (voice_state_ == VOICE_REC) {       // the voice message, being recorded
        std::lock_guard<std::mutex> g(voice_lock_);
        const size_t room = size_t(VOICE_MAX * AUDIO_RATE) - std::min(voice_rec_.size(), size_t(VOICE_MAX * AUDIO_RATE));
        voice_rec_.insert(voice_rec_.end(), samples, samples + std::min(n, room));
        voice_rec_n_ = voice_rec_.size();
        return;
    }
    if (r && tx_on && voice_state_ != VOICE_PLAY)
        r->send_mic(samples, n);
}

bool PanelCore::tick()
{
    ++ticks_;
    const std::shared_ptr<Radio> r = radio;
    const bool live = r && r->streaming;
    now.live = live;
    if (r && r->if_offset != display.offset)   // the radio moved its LO (QMX in CW)
        apply_all();
    if (const bool ext = live && r->hw_tx && !tx_on; ext != ext_tx) {
        ext_tx = ext;                      // keyed (or released) at the radio itself
        update_tx();
    }
    rx_resume();
    if (rec_ && rec_->failed())
        stop_recording();
    const std::shared_ptr<QmxRadio> q = qmx_radio();
    now.swr_locked = live && q && q->swr_locked;
    now.rit = live && q && q->rit_on ? std::optional<int>(q->rit.load()) : std::nullopt;
    if (cw_mem_on_ >= 0 && !(q && q->cw_sending)) {
        cw_mem_on_ = -1;
        show_cw_keys();
    }
    if (live && q && cw_radio_memories() && radio_mem_state_ == MEM_UNREAD)
        read_radio_memories();
    if (live) {
        if (rx.rate == display.rate) {
            std::vector<float> power = rx.spectrum();
            on_spectrum(power);
            // the band's noise, for the squelch: not from what the transmitter leaves there
            if (!display.tx && !muted) {
                const double hz = dsp::Receiver::noise_dbfs(power, rx.rate, 1.0);
                noise_hz_ = std::isnan(noise_hz_) ? hz : noise_hz_ + 0.1 * (hz - noise_hz_);
            }
            // zero-beat's spectrum: start over when the I/Q centre or the span moves
            const int64_t centre = vfo()["freq"].integer() - display.offset;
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
        const double own = r->smeter_dbm;  // a rig with an S-meter of its own (Hamlib)
        now.dbm = std::isnan(own) ? rx.level_dbfs - gain + r->caps.smeter_cal : own;
        levels_.push_back(rx.level_dbfs);
        if (levels_.size() > 30)
            levels_.pop_front();
        read_tx_meter(r);
        if (r->caps.max_power > 0) {       // the radio measures its own output
            const double fwd = r->fwd_power, swr = r->swr;
            const double w = std::isnan(fwd) ? 0.0 : fwd;
            now.po = w / r->caps.max_power;
            now.po_text = fmt("%.1f W", w)
                          + (std::isnan(swr) || swr == 0 ? "" : fmt("   SWR %.2f", swr));
        } else {
            now.po = cfg["power"].num() / 100.0;
            now.po_text.reset();
        }
    } else {
        levels_.clear();
        noise_hz_ = NAN;
        if (tx_on)
            set_tx(false);
    }
    {
        // squelch: so far over the noise that a passband of this width holds
        const bool sq = live && display.squelch_live && !std::isnan(noise_hz_);
        const auto level = [this](double lo, double hi) {
            return noise_hz_ + 10.0 * std::log10(std::max(hi - lo, 1.0)) + SQUELCH_DB[display.squelch];
        };
        rx.squelch = sq ? level(display.lo, display.hi) : dsp::Receiver::SQUELCH_OFF;
        sub_rx.squelch = sq ? level(display.other_lo, display.other_hi) : dsp::Receiver::SQUELCH_OFF;
        now.squelched = sq && rx.squelched;
    }
    if (tx_on && monotonic() - tx_since > TX_TIMEOUT)
        set_tx(false);
    // the voice message: a recording at its limit ends; a repeat falls due
    if (voice_state_ == VOICE_REC && voice_rec_n_ >= size_t(VOICE_MAX * AUDIO_RATE))
        voice_end_record();
    if (voice_state_ == VOICE_WAIT && monotonic() >= voice_next_ && !ext_tx) {
        voice_state_ = VOICE_IDLE;
        if (!voice_begin())
            apply_all();                   // it could not be sent: the key goes off
    }
    if (ticks_ % 300 == 0 && !spot_list.empty())
        refresh_spots();                   // ages move on; old cluster spots go
    const bool slow = ticks_ % 8 == 0;
    if (slow) {
        now.ovf = live && r->adc_overflow;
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
    }
    return slow;
}

void PanelCore::shutdown()
{
    if (closed_)
        return;
    voice_stop();
    closed_ = true;
    if (rigctld)
        rigctld->stop();
    if (flrig_server)
        flrig_server->stop();
    if (pota_feed)
        pota_feed->stop();
    if (cluster_feed)
        cluster_feed->stop();
    paddle.reset();                        // its thread calls on_paddle()
    stop_recording();
    disconnect();
    *alive_ = false;
    if (mic)
        mic->stop();
    stop_digi_audio();
    {
        std::lock_guard<std::mutex> g(audio_lock_);
        if (audio)
            audio->close();
        if (sub_out_)
            sub_out_->close();
    }
    open_tone();                           // closed_: shuts it
    save_config();
}

void PanelCore::save_config()
{
    const std::string path = config_path();
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    if (ec) {
        std::fprintf(stderr, "could not save settings: %s\n", ec.message().c_str());
        return;
    }
    // written beside the file, then moved over it: never a half-written file
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << cfg.dump();
        out.flush();
        if (!out) {
            std::fprintf(stderr, "could not save settings: %s\n", std::strerror(errno));
            std::remove(tmp.c_str());
            return;
        }
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        std::fprintf(stderr, "could not save settings: %s\n", std::strerror(errno));
        std::remove(tmp.c_str());
    }
}

}  // namespace rigface
