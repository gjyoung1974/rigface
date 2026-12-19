// CW from a paddle or straight key on a USB serial adapter.
//
// The key's contacts go to the adapter's modem status inputs: dit (or the
// straight key) to CTS, dah to DSR, the common to RTS or DTR, which are both
// held asserted to supply the voltage. Iambic timing is made here and the
// result goes to the radio as key down / key up (on a QMX, `KD1;` / `KD0;`).
//
// Keyer is the timing alone, driven by the caller's clock so it can be tested;
// Paddle is the serial port and the thread that polls it.
#pragma once

#include <cstdint>
#include <atomic>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace rigface::keyer {

enum class Mode { STRAIGHT, IAMBIC_A, IAMBIC_B };
inline constexpr Mode MODES[] = {Mode::STRAIGHT, Mode::IAMBIC_A, Mode::IAMBIC_B};

/// "straight", "iambic_a", "iambic_b": the names in the settings file.
const char *mode_name(Mode m);
std::optional<Mode> mode_from(const std::string &name);

constexpr double DEBOUNCE = 0.003;         // seconds a straight key must settle
constexpr double MAX_KEY_DOWN = 15.0;      // longer than this is a stuck key or a short

/// Paddle contacts in, key down / up out.
///
/// Iambic: holding a paddle repeats its element; squeezing both alternates.
/// A paddle pressed while the other's element is being sent is remembered and
/// sent next. Mode B also sends one more alternate element if both are
/// released during a squeeze; mode A stops with the element being sent.
class Keyer {
public:
    Mode mode = Mode::IAMBIC_B;
    double wpm = 20.0;

    /// The contacts at time `now` (seconds, never decreasing): is the key down?
    bool step(double now, bool dit, bool dah);

private:
    enum State { IDLE, MARK, SPACE };
    State state_ = IDLE;
    bool dit_el_ = false;                  // the element being sent is a dit
    bool dit_mem_ = false, dah_mem_ = false;
    bool prev_dit_ = false, prev_dah_ = false;
    double until_ = 0.0;                   // end of the current mark or space
    bool raw_ = false, out_ = false;       // straight key: contact, debounced
    double since_ = 0.0;
};

/// Serial ports that could hold a key: /dev/ttyUSB* and /dev/ttyACM*
/// (macOS: /dev/cu.usbserial*, /dev/cu.usbmodem* and the like).
std::vector<std::string> ports();

/// One key on one serial port, polled every millisecond in its own thread.
class Paddle {
public:
    /// Opens the port now (throws std::runtime_error with a reason).
    /// on_key is called from the paddle's thread on every key down and up.
    Paddle(const std::string &port, Mode mode, double wpm, bool swap,
           std::function<void(bool down)> on_key);
    ~Paddle();
    Paddle(const Paddle &) = delete;

    const std::string port;
    /// Why the paddle stopped (unplugged...); empty while it works.
    std::string error() const;
    bool running() const { return alive_; }

private:
    void run();

    intptr_t fd_ = -1;                     // the port's descriptor; on Windows its handle
    bool swap_;
    Keyer keyer_;
    std::function<void(bool)> on_key_;
    std::atomic<bool> alive_{true};
    std::thread thread_;
    mutable std::mutex err_lock_;
    std::string error_;
};

}  // namespace rigface::keyer
