#include "keyer.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <stdexcept>

#ifdef _WIN32
#include <chrono>
#include <windows.h>
#include <mmsystem.h>
#else
#include <fcntl.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#endif

#include "radio.h"

namespace fs = std::filesystem;

namespace rigface::keyer {

const char *mode_name(Mode m)
{
    switch (m) {
    case Mode::STRAIGHT: return "straight";
    case Mode::IAMBIC_A: return "iambic_a";
    case Mode::IAMBIC_B: return "iambic_b";
    }
    return "iambic_b";
}

std::optional<Mode> mode_from(const std::string &name)
{
    for (Mode m : MODES)
        if (name == mode_name(m))
            return m;
    return std::nullopt;
}

// ---- timing ------------------------------------------------------------------

bool Keyer::step(double now, bool dit, bool dah)
{
    if (mode == Mode::STRAIGHT) {
        const bool in = dit || dah;
        if (in != raw_) {
            raw_ = in;
            since_ = now;
        }
        if (now - since_ >= DEBOUNCE)
            out_ = raw_;
        return out_;
    }

    const double unit = 1.2 / std::clamp(wpm, 5.0, 60.0);     // one dit, seconds
    // remember the other paddle: pressed during this element (both modes), or
    // held at all during it (mode B, so a squeeze released ends one element later)
    if (state_ != IDLE) {
        const bool b = mode == Mode::IAMBIC_B;
        if (dit_el_ && ((dah && !prev_dah_) || (b && dah)))
            dah_mem_ = true;
        if (!dit_el_ && ((dit && !prev_dit_) || (b && dit)))
            dit_mem_ = true;
    }
    prev_dit_ = dit;
    prev_dah_ = dah;

    for (;;) {
        if (state_ == MARK) {
            if (now < until_)
                return true;
            state_ = SPACE;
            until_ += unit;
            continue;
        }
        double start = now;
        bool next_dit, next_dah;
        if (state_ == SPACE) {
            if (now < until_)
                return false;
            // elements follow on exactly, unless this thread was held up
            if (now - until_ < unit)
                start = until_;
            if (dit_el_) {                 // the other element first, then this one again
                next_dah = dah || dah_mem_;
                next_dit = !next_dah && dit;
            } else {
                next_dit = dit || dit_mem_;
                next_dah = !next_dit && dah;
            }
        } else {                           // from rest; a squeeze starts with a dit
            next_dit = dit;
            next_dah = !dit && dah;
        }
        dit_mem_ = dah_mem_ = false;
        if (!next_dit && !next_dah) {
            state_ = IDLE;
            return false;
        }
        dit_el_ = next_dit;
        state_ = MARK;
        until_ = start + (next_dit ? 1.0 : 3.0) * unit;
    }
}

// ---- serial port -------------------------------------------------------------

#ifdef _WIN32
// A COM port's modem control lines. DTR and RTS are driven as on the other
// systems; CTS and DSR are read every millisecond, for which Windows has to
// be asked to tick that often (it wakes sleepers every 15.6 ms otherwise).

namespace {

std::string error_text(DWORD code)
{
    char text[256] = "";
    FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, text,
                   sizeof text, nullptr);
    std::string out = text;
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' '
                            || out.back() == '.'))
        out.pop_back();
    return out.empty() ? "error " + std::to_string(code) : out;
}

}  // namespace

std::vector<std::string> ports()
{
    // every serial port the system has, by the names it gives them (COM3 ...)
    std::vector<std::string> out;
    HKEY key;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "HARDWARE\\DEVICEMAP\\SERIALCOMM", 0, KEY_READ, &key)
        != ERROR_SUCCESS)
        return out;
    for (DWORD i = 0;; ++i) {
        char name[256], value[256];
        DWORD name_len = sizeof name, value_len = sizeof value - 1, type = 0;
        if (RegEnumValueA(key, i, name, &name_len, nullptr, &type, reinterpret_cast<BYTE *>(value),
                          &value_len) != ERROR_SUCCESS)
            break;
        value[value_len] = '\0';
        if (type == REG_SZ && value[0])
            out.emplace_back(value);
    }
    RegCloseKey(key);
    std::sort(out.begin(), out.end(), [](const std::string &a, const std::string &b) {
        return a.size() != b.size() ? a.size() < b.size() : a < b;      // COM9 before COM10
    });
    return out;
}

Paddle::Paddle(const std::string &port_, Mode mode, double wpm, bool swap,
               std::function<void(bool)> on_key)
    : port(port_), swap_(swap), on_key_(std::move(on_key))
{
    keyer_.mode = mode;
    keyer_.wpm = wpm;
    const std::string path = port.rfind("\\\\", 0) == 0 ? port : "\\\\.\\" + port;
    const HANDLE h = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                 OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        throw std::runtime_error(port + ": " + error_text(GetLastError()));
    DWORD lines = 0;
    if (!GetCommModemStatus(h, &lines)) {
        CloseHandle(h);
        throw std::runtime_error(port + " has no modem control lines");
    }
    EscapeCommFunction(h, SETDTR);         // the supply for the key's contacts
    EscapeCommFunction(h, SETRTS);
    fd_ = reinterpret_cast<intptr_t>(h);
    timeBeginPeriod(1);
    thread_ = std::thread(&Paddle::run, this);
}

Paddle::~Paddle()
{
    alive_ = false;
    if (thread_.joinable())
        thread_.join();
    timeEndPeriod(1);
    CloseHandle(reinterpret_cast<HANDLE>(fd_));
}

std::string Paddle::error() const
{
    std::lock_guard<std::mutex> g(err_lock_);
    return error_;
}

void Paddle::run()
{
    const HANDLE h = reinterpret_cast<HANDLE>(fd_);
    bool down = false, stuck = false;
    double down_at = 0.0;
    while (alive_) {
        DWORD lines = 0;
        if (!GetCommModemStatus(h, &lines)) {
            std::lock_guard<std::mutex> g(err_lock_);
            error_ = port + ": " + error_text(GetLastError());
            break;
        }
        bool dit = lines & MS_CTS_ON, dah = lines & MS_DSR_ON;
        if (swap_)
            std::swap(dit, dah);
        const double now = monotonic();
        bool key = keyer_.step(now, dit, dah);
        if (stuck)                         // held up until the contacts open again
            stuck = dit || dah;
        if (key && down && now - down_at > MAX_KEY_DOWN)
            stuck = true;
        if (stuck)
            key = false;
        if (key != down) {
            down = key;
            down_at = now;
            on_key_(down);
        }
        Sleep(1);
    }
    alive_ = false;
    if (down)
        on_key_(false);
}
#else
std::vector<std::string> ports()
{
    std::vector<std::string> out;
    std::error_code ec;
#ifdef __APPLE__
    // the call-out nodes: /dev/tty.* would wait for a carrier that never comes
    const char *const kinds[] = {"cu.usbserial", "cu.usbmodem", "cu.wchusbserial", "cu.SLAB_USBtoUART"};
#else
    const char *const kinds[] = {"ttyUSB", "ttyACM"};
#endif
    for (const fs::directory_entry &e : fs::directory_iterator("/dev", ec)) {
        const std::string name = e.path().filename().string();
        for (const char *kind : kinds)
            if (name.rfind(kind, 0) == 0)
                out.push_back(e.path().string());
    }
    std::sort(out.begin(), out.end());
    return out;
}

Paddle::Paddle(const std::string &port_, Mode mode, double wpm, bool swap,
               std::function<void(bool)> on_key)
    : port(port_), swap_(swap), on_key_(std::move(on_key))
{
    keyer_.mode = mode;
    keyer_.wpm = wpm;
    fd_ = ::open(port.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd_ < 0)
        throw std::runtime_error(port + ": " + std::strerror(errno));
    int lines = 0;
    if (ioctl(fd_, TIOCMGET, &lines) < 0) {
        ::close(fd_);
        throw std::runtime_error(port + " has no modem control lines");
    }
    lines = TIOCM_DTR | TIOCM_RTS;         // the supply for the key's contacts
    ioctl(fd_, TIOCMBIS, &lines);
    thread_ = std::thread(&Paddle::run, this);
}

Paddle::~Paddle()
{
    alive_ = false;
    if (thread_.joinable())
        thread_.join();
    if (fd_ >= 0)
        ::close(fd_);
}

std::string Paddle::error() const
{
    std::lock_guard<std::mutex> g(err_lock_);
    return error_;
}

void Paddle::run()
{
    bool down = false, stuck = false;
    double down_at = 0.0;
    const timespec ms = {0, 1'000'000};
    while (alive_) {
        int lines = 0;
        if (ioctl(fd_, TIOCMGET, &lines) < 0) {
            std::lock_guard<std::mutex> g(err_lock_);
            error_ = port + ": " + std::strerror(errno);
            break;
        }
        bool dit = lines & TIOCM_CTS, dah = lines & TIOCM_DSR;
        if (swap_)
            std::swap(dit, dah);
        const double now = monotonic();
        bool key = keyer_.step(now, dit, dah);
        if (stuck)                         // held up until the contacts open again
            stuck = dit || dah;
        if (key && down && now - down_at > MAX_KEY_DOWN)
            stuck = true;
        if (stuck)
            key = false;
        if (key != down) {
            down = key;
            down_at = now;
            on_key_(down);
        }
        nanosleep(&ms, nullptr);
    }
    alive_ = false;
    if (down)
        on_key_(false);
}

#endif

}  // namespace rigface::keyer
