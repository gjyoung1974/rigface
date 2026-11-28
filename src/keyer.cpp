#include "keyer.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <stdexcept>

#include <fcntl.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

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

}  // namespace rigface::keyer
