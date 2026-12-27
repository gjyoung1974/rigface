#include "qmx.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

#ifndef _WIN32
#include <sys/select.h>
#include <unistd.h>
#endif

namespace rigface {

#ifndef _WIN32
// A descriptor's own calls, wherever a port is one (qmx_serial_win.cpp otherwise).
namespace qmx {

size_t serial_read(int fd, char *buf, size_t len, double timeout)
{
    fd_set rd;
    FD_ZERO(&rd);
    FD_SET(fd, &rd);
    timeval tv;
    tv.tv_sec = long(timeout);
    tv.tv_usec = long((timeout - double(tv.tv_sec)) * 1e6);
    const int r = select(fd + 1, &rd, nullptr, nullptr, &tv);
    if (r < 0 && errno != EINTR)
        throw IoError(std::strerror(errno));
    if (r <= 0)
        return 0;
    const ssize_t n = ::read(fd, buf, len);
    if (n == 0)
        throw IoError("serial port closed");
    if (n < 0) {
        if (errno == EAGAIN || errno == EINTR)
            return 0;
        throw IoError(std::strerror(errno));
    }
    return size_t(n);
}

void serial_write(int fd, const char *data, size_t len)
{
    if (::write(fd, data, len) < 0)
        throw IoError(std::strerror(errno));
}

void serial_close(int fd)
{
    ::close(fd);
}

}  // namespace qmx
#endif

namespace {

int md_code(Mode m)                        // 0: the QMX has no such mode
{
    switch (m) {
    case Mode::LSB: return 1;
    case Mode::USB: return 2;
    case Mode::CW: return 3;
    case Mode::AM: return 5;
    case Mode::DIGI: return 6;
    default: return 0;
    }
}

std::optional<Mode> md_mode(long long code)
{
    switch (code) {
    case 1: return Mode::LSB;
    case 2: return Mode::USB;
    case 3: return Mode::CW;
    case 5: return Mode::AM;
    case 6: return Mode::DIGI;
    case 7: return Mode::CW;
    }
    return std::nullopt;
}

std::string strip(const std::string &s)
{
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a])))
        ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
        --b;
    return s.substr(a, b - a);
}

/// A whole decimal number, as CAT replies carry them.
std::optional<long long> to_int(const std::optional<std::string> &text)
{
    if (!text)
        return std::nullopt;
    std::string s = strip(*text);
    size_t i = (!s.empty() && (s[0] == '+' || s[0] == '-')) ? 1 : 0;
    if (i == s.size() || s.size() > 18)
        return std::nullopt;
    for (size_t k = i; k < s.size(); ++k)
        if (!std::isdigit(static_cast<unsigned char>(s[k])))
            return std::nullopt;
    return std::stoll(s);
}

void sleep_s(double s)
{
    std::this_thread::sleep_for(std::chrono::duration<double>(s));
}

}  // namespace

namespace qmx {

Caps caps()
{
    Caps c;
    c.kind = "qmx";
    c.rates = {RATE};
    c.modes = {Mode::LSB, Mode::USB, Mode::CW, Mode::DIGI, Mode::AM};
    c.freq_lo = 10'000;                    // the radio refuses what its band filters don't cover
    c.freq_hi = 60'000'000;
    c.has_rf_gain = false;
    c.rf_gain_lo = c.rf_gain_hi = 0;
    c.has_drive = false;
    c.max_power = 6.0;
    c.smeter_cal = -20.0;                  // dBm at ADC full scale: nominal, not measured
    return c;
}

}  // namespace qmx

QmxRadio::QmxRadio()
{
    caps = qmx::caps();
    rate = qmx::RATE;
    rf_gain = 0;
    if_offset = qmx::IF_DEFAULT;
}

QmxRadio::~QmxRadio()
{
    close();
}

// ---- control -----------------------------------------------------------------

void QmxRadio::open(const std::string &tty_arg, const std::string &audio_in,
                    const std::string &audio_out)
{
    close();
    qmx::Port port;
    if (tty_arg.empty()) {
        std::vector<qmx::Port> found = qmx::find();
        if (found.empty())
            throw IoError("no QMX on USB");
        port = found[0];
    } else {
        port = qmx::port_at(tty_arg);
    }
    label_ = port.tty;
    audio_in_ = !audio_in.empty() ? audio_in : port.audio_in;
    audio_out_ = !audio_out.empty() ? audio_out : port.audio_out;
    open_port();
    alive_ = true;
    thread_ = std::thread(&QmxRadio::run, this);
}

void QmxRadio::close()
{
    {
        std::lock_guard<std::mutex> g(job_lock_);   // post() sees alive_ under this
        if (!alive_.exchange(false))
            return;
    }
    mox = false;
    if (thread_.joinable())
        thread_.join();
    streaming = false;
    drop_jobs();
}

void QmxRadio::send_mic(const float *samples, size_t n)
{
    std::shared_ptr<AudioOut> out;
    double gain;
    {
        std::lock_guard<std::mutex> g(out_lock_);
        out = out_;
        if (!out || !n)
            return;
        // same ALC as the HPSDR transmitter: never exceed 0.9 of full scale
        double peak = 0.0;
        for (size_t i = 0; i < n; ++i)
            peak = std::max(peak, double(std::fabs(samples[i])));
        env_ = std::max({peak, env_ * 0.97, 1e-6});
        // data modes: the program's audio level as it is, only kept below clipping
        gain = std::min(mode_ == Mode::DIGI ? 1.0 : mic_gain_.load(), 0.9 / env_);
    }
    std::vector<float> scaled(samples, samples + n);
    for (float &v : scaled)
        v = static_cast<float>(v * gain);
    out->write(scaled.data(), n);
}

bool QmxRadio::has_tx_audio()
{
    std::lock_guard<std::mutex> g(out_lock_);
    return bool(out_);
}

// ---- serial port -------------------------------------------------------------

void QmxRadio::open_port()
{
    const int fd = qmx::open_serial(label_);
    {
        std::lock_guard<std::mutex> g(write_lock_);
        fd_ = fd;
    }
    buf_.clear();
    dirty_ = false;
}

void QmxRadio::write(const std::string &text)
{
    // CAT is terminated by ';' only: a carriage return would drop the
    // port into the QMX's terminal mode.
    std::lock_guard<std::mutex> g(write_lock_);
    qmx::serial_write(fd_, text.data(), text.size());
}

/// The next ';'-terminated reply, waiting until `deadline` for it.
bool QmxRadio::token(double deadline, std::string &tok)
{
    for (;;) {
        size_t i = buf_.find(';');
        if (i != std::string::npos) {
            tok = strip(buf_.substr(0, i));
            buf_.erase(0, i + 1);
            return true;
        }
        const double left = deadline - monotonic();
        if (left <= 0)
            return false;
        char d[512];
        buf_.append(d, qmx::serial_read(fd_, d, sizeof d, left));
    }
}

/// RIGFACE_CAT_LOG=file: what is said to the radio and what it answers, for
/// finding out what a radio did. Every command that sets something; of the
/// queries (ten and more a second) only an answer that differs from the last
/// one to the same query.
void QmxRadio::trace(const std::string &cmd, const std::string *reply)
{
    static const char *const path = std::getenv("RIGFACE_CAT_LOG");
    if (!path || !*path || cmd.rfind("MM", 0) == 0 || cmd.rfind("ML", 0) == 0)   // not the menu: hundreds of lines
        return;
    static std::FILE *const log = std::fopen(path, "a");
    static const double t0 = monotonic();
    if (!log)
        return;
    if (reply) {
        std::string &last = traced_[cmd];
        if (last == *reply)
            return;
        last = *reply;
    }
    std::fprintf(log, "%9.3f  %s%s%s\n", monotonic() - t0, cmd.c_str(), reply ? "  ->  " : "",
                 reply ? reply->c_str() : "");
    std::fflush(log);
}

/// Send commands that answer nothing (or '?;', collected later).
void QmxRadio::set(const std::string &text)
{
    write(text);
    trace(text);
    dirty_ = true;
}

/// Send a get command; its reply without the two-letter code, or nothing.
/// `refused_` tells a '?;' from silence.
std::optional<std::string> QmxRadio::query(const std::string &cmd)
{
    if (dirty_ && cmd != "ID") {           // swallow errors from earlier sets
        dirty_ = false;
        query("ID");
    }
    refused_ = false;
    write(cmd + ";");
    const std::string code = cmd.substr(0, 2);   // MM0|1?; is answered MM...
    const double end = monotonic() + 0.4;
    for (;;) {
        std::string tok;
        if (!token(end, tok))
            return std::nullopt;
        if (tok.rfind(code, 0) == 0) {
            last_ok_ = monotonic();
            trace(cmd + ";", &tok);
            return tok.substr(2);
        }
        if (tok == "?" && cmd != "ID") {
            last_ok_ = monotonic();
            refused_ = true;
            trace(cmd + ";", &tok);
            return std::nullopt;
        }
    }
}

// ---- audio -------------------------------------------------------------------

namespace {

/// One second-order section of a Butterworth high-pass at `hz`.
QmxRadio::Biquad::Coef high_pass(double hz, double q)
{
    const double w = 2.0 * M_PI * hz / qmx::RATE, a = std::sin(w) / (2.0 * q), c = std::cos(w);
    const double a0 = 1.0 + a;
    return {(1.0 + c) / 2.0 / a0, -(1.0 + c) / a0, (1.0 + c) / 2.0 / a0, -2.0 * c / a0, (1.0 - a) / a0};
}

// fourth order, 500 Hz: 15 dB down at the 322 Hz line, 70 dB at 60 Hz
const QmxRadio::Biquad::Coef HP[2] = {high_pass(500.0, 0.5412), high_pass(500.0, 1.3066)};

}  // namespace

void QmxRadio::on_audio(std::vector<cfloat> &&iq)          // GStreamer thread
{
    last_iq_ = monotonic();
    // The bottom few hundred Hz of I and Q are the radio's own noise, not
    // signals: 1/f noise, mains hum and a line at 322 Hz (firmware 1_04_010,
    // on a dummy load), some 18 dB over the noise floor. On the scope that is
    // a carrier that is not there, always in the middle (on the LO, wherever it
    // is tuned), 12 kHz from the passband. A high-pass on each takes it out.
    for (cfloat &v : iq) {
        iq_peak_ = std::max({iq_peak_, std::fabs(v.real()), std::fabs(v.imag())});
        double i = v.real(), q = v.imag();
        for (size_t s = 0; s < 2; ++s) {
            i = hp_i_[s].run(HP[s], i);
            q = hp_q_[s].run(HP[s], q);
        }
        v = cfloat(float(i), float(q));
    }
    if (iq_balance) {
        // not while the radio is being tuned: its own spurs (see dsp::IqBalance)
        // are only told from signals once they have stood still for a while
        balance_.process(iq.data(), iq.size(), monotonic() - t_moved_ > 4.5);
        const double a = std::abs(balance_.coef());
        image_db = a > 0.0 ? 20.0 * std::log10(a) : NAN;
    } else {
        balance_.reset();
        image_db = NAN;
    }
    pend_.insert(pend_.end(), iq.begin(), iq.end());
    if (pend_.size() < size_t(qmx::BLOCK))
        return;
    const size_t n = pend_.size() / qmx::BLOCK * qmx::BLOCK;
    adc_overflow = std::exchange(iq_peak_, 0.0f) >= 0.999f;   // as the ADC gave it
    if (on_iq)
        for (size_t i = 0; i < n; i += qmx::BLOCK)
            on_iq(qmx::RATE, std::vector<cfloat>(pend_.begin() + i,
                                                 pend_.begin() + i + qmx::BLOCK));
    pend_.erase(pend_.begin(), pend_.begin() + n);
}

std::string QmxRadio::start_iq()
{
    if (audio_in_.empty())
        return "no sound card found for the QMX on " + label_;
    try {
        pend_.clear();
        for (size_t s = 0; s < 2; ++s)
            hp_i_[s] = hp_q_[s] = Biquad{};
        iq_peak_ = 0.0f;
        balance_.reset();
        iq_ = std::make_unique<IQIn>(audio_in_,
                                     [this](std::vector<cfloat> &&iq) { on_audio(std::move(iq)); });
    } catch (const AudioError &e) {
        return std::string("QMX audio: ") + e.what();
    }
    return "";
}

void QmxRadio::stop_iq()
{
    iq_.reset();
}

// ---- transmit ----------------------------------------------------------------

void QmxRadio::begin_tx(bool carrier)
{
    hw_tx = false;                         // ours now, whoever keyed first
    if (split_ && (!has_ft_ || !split_b_)) {   // no FT, or across bands: move VFO A for the over
        set(vfo_cmd(tx_freq));
        tx_moved_ = true;
    }
    if (carrier) {
        if (sent_mode_ != Mode::CW) {      // TUNE: borrow CW for a plain carrier
            set("MD3;");
            restore_mode_ = true;
            need_lo_ = true;               // CW moves the LO
            t_set_ = t_moved_ = monotonic();
        }
        set("KD1;");
        tx_state = TX_KEY;
    } else {
        if (!audio_out_.empty()) {
            try {
                auto out = std::make_shared<AudioOut>(audio_out_);
                std::lock_guard<std::mutex> g(out_lock_);
                env_ = 0.1;
                out_ = std::move(out);
            } catch (const AudioError &e) {
                set_error(std::string("QMX audio: ") + e.what());
            }
        }
        set("TX;");
        tx_state = TX_VOICE;
    }
}

void QmxRadio::end_tx()
{
    set(tx_state == TX_KEY ? "KD0;RX;" : "RX;");
    if (tx_moved_) {
        tx_moved_ = false;
        set(vfo_cmd(sent_freq));
        need_lo_ = true;
    }
    if (restore_mode_) {
        restore_mode_ = false;
        const int code = sent_mode_ ? md_code(*sent_mode_) : 0;
        set("MD" + std::to_string(code ? code : 2) + ";");
        need_lo_ = true;
    }
    std::shared_ptr<AudioOut> out;
    {
        std::lock_guard<std::mutex> g(out_lock_);
        out.swap(out_);
    }
    if (out)
        out->close();
    tx_state = TX_NONE;
    t_set_ = t_moved_ = monotonic();
    fwd_power = NAN;
    swr = NAN;
    t_sr_ = 0.0;                           // did that over trip the SWR protection?
}

// ---- CW key ------------------------------------------------------------------

constexpr double KEY_HANG = 0.5;           // seconds of key up before RX;

bool QmxRadio::cw_key(bool down)           // the key's thread
{
    std::lock_guard<std::mutex> g(write_lock_);
    if (down == key_down_)
        return true;
    // not over a transmission of the panel's own (TRANSMIT, TUNE)
    if (down && (fd_ < 0 || !streaming || tx_state != TX_NONE))
        return false;
    if (fd_ >= 0) {
        try {
            qmx::serial_write(fd_, down ? "KD1;" : "KD0;", 4);
        } catch (const IoError &) {
            // the radio thread finds out about a dead port for itself
        }
    }
    key_down_ = down;
    if (down)
        key_rx_ = true;
    else
        key_up_at_ = monotonic();
    return true;
}

/// Back to receive once the key has been left up for KEY_HANG.
void QmxRadio::key_hang(double now)
{
    if (!key_rx_ || key_down_ || now - key_up_at_ < KEY_HANG)
        return;
    std::lock_guard<std::mutex> g(write_lock_);
    if (key_down_)                         // keyed again meanwhile
        return;
    key_rx_ = false;
    qmx::serial_write(fd_, "RX;", 3);
}

// ---- CW text (KY) ----------------------------------------------------------------

bool QmxRadio::send_cw(const std::string &text)
{
    const std::string t = qmx::cw_text(text);
    if (t.empty())
        return false;
    {
        std::lock_guard<std::mutex> g(cw_lock_);
        if (!cw_q_.empty())
            cw_q_ += ' ';
        cw_q_ += t;
    }
    cw_stop_ = false;
    cw_sending = true;
    return true;
}

void QmxRadio::stop_cw()
{
    {
        std::lock_guard<std::mutex> g(cw_lock_);
        cw_q_.clear();
    }
    cw_stop_ = true;
}

/// Hand queued text to the radio a word at a time, the next just before
/// the radio should be done with the last. Nothing stops the radio sending
/// what it has been given (firmware 1_04_009 ignores RX;, KD0;, TQ0; and
/// "KY ;" and refuses MD while it sends), so the less it holds the sooner
/// STOP takes effect. KY; says 2 when the radio is idle, 0 while sending with
/// at least a quarter of the buffer free, 1 when it is fuller than that.
void QmxRadio::feed_cw(double now)
{
    constexpr size_t CHUNK = 12;           // characters at most
    constexpr double LEAD = 0.3;           // seconds before the radio runs out
    t_ky_ = now;
    if (cw_stop_.exchange(false))
        cw_in_radio_ = true;               // the queue is gone: wait for the radio to finish
    const std::optional<long long> state = to_int(query("KY"));
    if (!state) {
        if (refused_) {                    // a radio without KY
            std::lock_guard<std::mutex> g(cw_lock_);
            cw_q_.clear();
            cw_in_radio_ = false;
            cw_sending = false;
        }
        return;
    }
    std::string chunk;
    const int wpm = sent_wpm_ > 0 ? sent_wpm_ : 20;
    {
        std::lock_guard<std::mutex> g(cw_lock_);
        // CHUNK is well short of a quarter of the buffer, so it never
        // overflows (which would lose the whole message)
        if (*state == 2)
            ky_done_ = now;
        if (*state == 2 || (*state == 0 && now > ky_done_ - LEAD)) {
            // one word (a long one cut at CHUNK), its leading space with it
            const size_t word = cw_q_.find(' ', 1);
            chunk = qmx::cw_chunk(cw_q_, std::min(word == std::string::npos ? cw_q_.size() : word, CHUNK));
            ky_done_ = std::max(ky_done_, now) + qmx::cw_seconds(chunk, wpm);
        }
        if (!chunk.empty() || hw_tx)
            t_cw_active_ = now;
        if (!chunk.empty())
            cw_in_radio_ = true;
        else if (*state == 2 || (cw_q_.empty() && now - t_cw_active_ > 2.0))
            cw_in_radio_ = false;          // idle, or a radio that never says KY2 (TS-480 mode)
        cw_sending = !cw_q_.empty() || cw_in_radio_;
    }
    if (!chunk.empty()) {
        set("KY " + chunk + ";");
        if (on_cw)
            on_cw(chunk, wpm);
    }
}

// ---- jobs ------------------------------------------------------------------------

void QmxRadio::post(std::function<bool(Cat &)> job, std::function<void()> gone)
{
    std::lock_guard<std::mutex> g(job_lock_);
    if (!alive_) {
        if (gone)
            gone();
        return;
    }
    jobs_.emplace_back(std::move(job), std::move(gone));
}

void QmxRadio::drop_jobs()
{
    std::deque<std::pair<std::function<bool(Cat &)>, std::function<void()>>> old;
    {
        std::lock_guard<std::mutex> g(job_lock_);
        old.swap(jobs_);
    }
    for (auto &j : old)
        if (j.second)
            j.second();
}

/// The first job, for up to 50 ms; the rest of the loop runs in between.
void QmxRadio::run_jobs()
{
    std::function<bool(Cat &)> job;
    {
        std::lock_guard<std::mutex> g(job_lock_);
        if (jobs_.empty())
            return;
        job = jobs_.front().first;
    }
    Cat cat{[this](const std::string &cmd) { return query(cmd); },
            [this](const std::string &cmd) { set(cmd + ";"); }};
    const double t0 = monotonic();
    bool more;
    while ((more = job(cat)) && monotonic() - t0 < 0.05) {
    }
    if (!more) {
        std::lock_guard<std::mutex> g(job_lock_);
        jobs_.pop_front();
    }
}

// ---- thread ------------------------------------------------------------------

void QmxRadio::run()
{
    while (alive_) {
        try {
            if (fd_ < 0)
                open_port();
            session();
        } catch (const IoError &e) {
            set_error("QMX on " + label_ + ": " + e.what());
        }
        streaming = false;
        stop_iq();
        if (fd_ >= 0) {
            try {
                if (tx_state != TX_NONE)
                    end_tx();
                if (key_down_ || key_rx_)
                    write("KD0;RX;");
                if (!alive_)
                    write(simplex_cmd() + "Q90;");   // simplex, and hand the sound card back
            } catch (const IoError &) {
            }
        }
        {
            std::lock_guard<std::mutex> g(write_lock_);
            if (fd_ >= 0)
                qmx::serial_close(fd_);
            fd_ = -1;
            key_down_ = key_rx_ = false;
        }
        radio_key(false, monotonic());
        tx_state = TX_NONE;
        hw_tx = false;
        rit = 0;
        rit_on = false;
        {
            std::lock_guard<std::mutex> g(cw_lock_);
            cw_q_.clear();
            cw_in_radio_ = false;
            cw_sending = false;
        }
        drop_jobs();
        {
            std::lock_guard<std::mutex> g(out_lock_);
            out_.reset();
        }
        for (int i = 0; i < 10; ++i)       // unplugged? look again in a second
            if (alive_)
                sleep_s(0.1);
    }
}

void QmxRadio::session()
{
    std::optional<std::string> ver = query("VN");
    if (!ver && !query("FA"))
        throw IoError("no answer to CAT commands");
    std::string fw = ver.value_or("");
    for (size_t i; (i = fw.find("QMX")) != std::string::npos;)
        fw.erase(i, 3);
    std::replace(fw.begin(), fw.end(), '_', '.');
    set_info(RadioInfo{"QMX", 0, fw});
    // starting where the radio is: on its VFO B if that is the one it is on
    bool on_b = false;
    if (start_at_radio)
        if (const std::optional<std::string> r = query("IF"))
            if (const std::optional<qmx::Status> s = qmx::parse_if(*r))
                on_b = s->rx_b && !s->split;
    // receive and transmit on VFO A until VFO B or split is asked for, raw
    // I/Q on the sound card, SSB audio from USB
    set(std::string(on_b ? "" : "FR0;FT0;") + "Q91;" + (usb_tx_audio ? "SS0;" : ""));
    sent_freq = sent_other_ = -1;
    sent_mode_.reset();
    split_ = split_b_ = check_ft_ = tx_moved_ = false;
    on_b_ = on_b;
    radio_split_.reset();
    radio_b_.reset();
    t_ft_ = monotonic();
    ft_tries_ = vfo_tries_ = 0;
    need_lo_ = has_pl_ = has_ft_ = has_if_ = has_sr_ = true;
    sent_wpm_ = 0;
    radio_leads = false;
    if (start_at_radio)
        take_radio_vfo();
    double now = monotonic();
    last_iq_ = now;
    std::string audio_err = start_iq();
    double t_audio = now, t_poll = now, t_tq = now;
    t_sr_ = t_ky_ = ky_done_ = 0.0;

    while (alive_) {
        now = monotonic();
        const bool want_tx = mox;
        if (want_tx && tx_state == TX_NONE) {
            begin_tx(tx_carrier);
            t_poll = now;                  // PC; still holds the last over's power at first
        } else if (tx_state != TX_NONE && !want_tx)
            end_tx();

        // not while the radio leads (start_at_radio): these are still the panel's
        if (!radio_leads) {
            const int64_t f = rx_freq;
            const int64_t tf = tx_freq;
            const bool want = split || tf != f;
            const bool use_b = want && qmx::same_band(f, tf);
            const bool idle = tx_state == TX_NONE;
            // The panel's VFO is the radio's: A/B there switches the radio's VFO
            // mode (FT1: receive and transmit on B). Not in split: the radio's
            // split receives on VFO A and transmits on B whichever the panel is
            // on, so VFO A takes the receive frequency then. Nor on a radio that
            // does not take FT: VFO A is the panel's VFO, whichever that is.
            const bool b = vfo_b && !use_b && has_ft_;
            const bool swapped = b != on_b_ && idle;
            if (swapped)
                switch_vfo(b);
            if (f != sent_freq) {
                // another band takes the radio's other VFO along (its band memory)
                if (!qmx::same_band(f, sent_freq))
                    sent_other_ = -1;
                set(vfo_cmd(f));           // before FT: the VFO is on it when the radio gets there
                sent_freq = f;
                t_set_ = t_moved_ = now;
                need_lo_ = true;
            }
            if ((want != split_ || use_b != split_b_ || swapped) && idle) {
                // FT2: VFO mode split. FT0 goes whatever has_ft_ says: the radio
                // must not be left in split
                if ((use_b != split_b_ || swapped) && (has_ft_ || !use_b)) {
                    set(use_b ? "FT2;" : simplex_cmd());
                    t_ft_ = now;
                    ft_tries_ = vfo_tries_ = 0;
                }
                split_ = want;
                split_b_ = use_b;
                check_ft_ = (use_b || on_b_) && has_ft_;
            }
            // The other VFO. Split: VFO B holds the transmit frequency, FT2
            // transmits on it; split with both VFOs on one frequency is still split
            // at the radio. Simplex: the panel's other VFO, so A/B at the radio
            // goes where A/B here does. Only within a band: a frequency on another
            // band drags the VFO in use there too, so a split across bands moves
            // that one for each over instead (as without FT), and the radio's
            // other VFO is left where its band memory put it.
            const int64_t of = use_b ? tf : want ? 0 : other_freq.load();
            if (of > 0 && of != sent_other_ && idle && qmx::same_band(f, of)) {
                set(other_cmd(of));
                sent_other_ = of;
            }

            const Mode m = mode_;
            if (m != sent_mode_ && md_code(m) && tx_state == TX_NONE) {
                set("MD" + std::to_string(md_code(m)) + ";");
                sent_mode_ = m;
                t_set_ = t_moved_ = now;
                need_lo_ = true;
            }
        }

        const int wpm = cw_wpm;
        if (wpm > 0 && wpm != sent_wpm_ && tx_state == TX_NONE) {
            char ks[16];
            std::snprintf(ks, sizeof ks, "KS%03d;", std::clamp(wpm, 5, 60));
            set(ks);
            sent_wpm_ = wpm;
        }
        if (reset_swr_.exchange(false)) {
            set("SR0;");
            t_sr_ = 0.0;                   // and read it back at once
        }

        const bool cw_busy = cw_sending || cw_stop_;
        if (need_lo_ && !tx_moved_ && now - t_set_ > 0.15) {
            read_lo();
        } else if (cw_busy && tx_state == TX_NONE && now - t_ky_ > 0.1) {
            feed_cw(now);                  // the radio transmits it: hw_tx below
        } else if (tx_state != TX_NONE || hw_tx) {
            if (now - t_poll > 0.25) {     // also keeps the QMX's CAT timeout at bay
                t_poll = now;
                read_power();
            }
            if (hw_tx && now - t_tq > 0.1) {
                t_tq = now;
                read_status(now);
            }
        } else if (check_ft_) {            // did the radio take FT1 / FT2? (FT; reads 1, transmit
            check_ft_ = false;             // on B); if not, VFO A it is, moved for each over in split.
            // Only a plain 0 or a '?;' says so: no answer, or a firmware that
            // reads 2, must not leave the radio in a split we no longer undo
            const std::optional<long long> ft = to_int(query("FT"));
            has_ft_ = ft ? *ft != 0 : !refused_;
        } else if (now - t_tq > 0.1) {     // keyed at the radio? (PTT, key, paddle)
            t_tq = now;
            read_status(now);
        } else if (!has_if_ && now - t_poll > 0.3) {
            t_poll = now;
            follow_panel(now);
        } else if (has_sr_ && now - t_sr_ > 1.0) {
            t_sr_ = now;
            const std::optional<long long> sr = to_int(query("SR"));
            if (sr)
                swr_locked = *sr == 1;
            else if (refused_)             // firmware before 1_04_004
                has_sr_ = false;
        } else if (!cw_busy) {
            run_jobs();
        }

        // ---- health
        if (iq_) {
            std::string err = iq_->error();
            if (!err.empty()) {
                audio_err = "QMX audio: " + err;
                stop_iq();
                t_audio = now;
            }
        } else if (now - t_audio > 2.0) {
            t_audio = now;
            audio_err = start_iq();
            last_iq_ = now;
        }
        key_hang(now);
        if (now - last_ok_ > 3.0)
            throw IoError("no answer to CAT commands");
        streaming = iq_ && now - last_iq_ < 1.0;
        if (streaming)
            set_error("");
        else if (now - last_iq_ > 1.5 || !iq_)
            set_error(!audio_err.empty() ? audio_err
                                         : "no I/Q audio from the QMX on " + label_);
        pause(0.02);
    }
}

// The radio says it transmits (TQ1) a millisecond or two after its key goes
// down, some 7 ms before there is RF, and goes on saying so until it is back
// in receive, 10 ms after the key went up (measured, firmware 1_04_010: a
// 48 ms dit reads 58 ms, the space after it 39). Key down is told that much
// later, so an element is as long here as it was keyed, and the sidetone
// follows the RF; or at once (key_prompt), for the sidetone to be sooner and
// its elements that much too long.
constexpr double KEY_TAIL = 0.010;
constexpr double KEY_POLL = 0.002;         // seconds between two TQ;

/// The loop's rest. In CW, when asked (watch_key), it is spent watching for
/// the radio's own key or paddle: every element is told to on_key. Not while
/// the keying is ours (the panel's transmission, cw_key's KD, text for the
/// radio's keyer): whoever keyed has made the sidetone for it.
void QmxRadio::pause(double secs)
{
    const auto ours = [this] { return tx_state != TX_NONE || key_rx_ || cw_sending || cw_stop_; };
    const double end = monotonic() + secs;
    if (watch_key && on_key && sent_mode_ == Mode::CW && mode_ == Mode::CW && !ours()) {
        for (double now = monotonic(); now < end && alive_; now = monotonic()) {
            const std::optional<long long> tq = to_int(query("TQ"));
            // KD from cw_key() is written under the lock query() writes
            // under: an answer that already shows it finds key_rx_ set
            if (!tq || ours())
                break;
            now = monotonic();
            keyed(now, *tq == 1);
            radio_key(*tq == 1, now);
            sleep_s(KEY_POLL);
        }
    }
    if (!watch_key || mode_ != Mode::CW || ours())
        radio_key(false, monotonic());     // no longer watched: no tone left sounding
    if (const double left = end - monotonic(); left > 0.0)
        sleep_s(left);
}

void QmxRadio::radio_key(bool down, double at)
{
    if (down == radio_key_)
        return;
    radio_key_ = down;
    if (on_key)
        on_key(down, down && !key_prompt ? at + KEY_TAIL : at);
}

/// Where is the tuned frequency within the I/Q? Ask for the real LO.
void QmxRadio::read_lo()
{
    need_lo_ = false;
    if (!has_pl_)
        return;
    std::optional<std::string> r = query("PL");
    std::optional<long long> lo;
    if (r)
        lo = to_int(r->substr(0, r->find('|')));
    if (!lo || sent_freq < 0) {
        has_pl_ = r.has_value();           // '?;' = firmware before 1_03_000
        return;
    }
    const long long off = sent_freq - *lo;
    if (std::llabs(off) < qmx::RATE / 2)
        if_offset = int(off);
}

/// Start where the radio is: the VFO it is on, its other one and its mode
/// become ours before anything is sent to it. What it does not answer is set
/// from the panel as usual.
void QmxRadio::take_radio_vfo()
{
    // an answer lost here would send the radio to the panel's frequency after all
    const auto ask = [this](const char *cmd) -> std::optional<long long> {
        std::optional<long long> v;
        for (int i = 0; i < 3 && alive_ && !v; ++i)
            v = to_int(query(cmd));
        return v;
    };
    const int64_t f = std::max(0LL, ask(on_b_ ? "FB" : "FA").value_or(0));
    const std::optional<long long> md = ask("MD");
    const int64_t of = on_vfo ? std::max(0LL, ask(on_b_ ? "FA" : "FB").value_or(0)) : 0;
    const std::optional<Mode> name = md ? md_mode(*md) : std::nullopt;
    if (f) {
        if (!split && tx_freq == rx_freq)  // simplex: transmit goes along
            tx_freq = f;
        rx_freq = f;
        sent_freq = f;
        if (of)
            sent_other_ = of;
    }
    if (name) {
        mode_ = *name;
        sent_mode_ = name;
    }
    // rx_freq and the mode can be set back to the panel's before it hears of
    // this: nothing goes to the radio until it has (radio_leads)
    if (f && on_vfo) {
        radio_leads = true;
        on_vfo(on_b_, f, of ? of : -1, name);
    } else if ((f || name) && on_panel) {
        radio_leads = true;
        on_panel(f ? std::optional<int64_t>(f) : std::nullopt, name);
    }
}

/// Pick up tuning and mode changes made with the radio's own knobs
/// (firmware without IF;).
void QmxRadio::follow_panel(double now)
{
    std::optional<long long> f = to_int(query("FA"));
    std::optional<long long> md = to_int(query("MD"));
    follow(now, f, md);
}

/// The radio's own VFO A frequency and mode, as just read.
void QmxRadio::follow(double now, std::optional<long long> f, std::optional<long long> md)
{
    if (now - t_set_ < 0.6 || dirty_ || radio_leads)   // leading: what it was on is still to be taken
        return;
    std::optional<Mode> name = md ? md_mode(*md) : std::nullopt;
    if (!(f && *f && *f != sent_freq && rx_freq == sent_freq))
        f.reset();
    if (!(name && name != sent_mode_ && sent_mode_ == mode_.load()))
        name.reset();
    if (f) {
        if (!split && tx_freq == rx_freq)  // simplex: transmit follows; split: stays
            tx_freq = *f;
        if (!qmx::same_band(*f, sent_freq))
            sent_other_ = -1;              // another band: the other VFO went along
        rx_freq = *f;
        sent_freq = *f;
    }
    if (name) {
        mode_ = *name;
        sent_mode_ = name;
    }
    if (f || name) {
        need_lo_ = true;
        if (on_panel)
            on_panel(f ? std::optional<int64_t>(*f) : std::nullopt, name);
    }
}

/// What the radio is doing: IF; in one go (transmitting, RIT, VFO A and
/// mode), else TQ; with FA; and MD; read by follow_panel().
void QmxRadio::read_status(double now)
{
    if (has_if_) {
        const std::optional<std::string> r = query("IF");
        const std::optional<qmx::Status> s = r ? qmx::parse_if(*r) : std::nullopt;
        if (!s) {
            if (refused_)
                has_if_ = false;
            return;
        }
        if (s->rit_on != rit_on || (s->rit_on && s->rit != rit)) {
            rit = s->rit;                  // the receiver follows: PL; has the LO moved
            rit_on = s->rit_on;
            need_lo_ = true;
            t_set_ = t_moved_ = now;
        }
        keyed(now, s->tx);
        // the frequency is VFO B while transmitting in split: only follow on receive
        if (!s->tx && !hw_tx && tx_state == TX_NONE) {
            follow_vfo(now, s->rx_b, s->freq);   // first: the frequency is that VFO's
            follow(now, s->freq, s->mode);
            follow_split(now, s->split);
        }
        return;
    }
    if (const std::optional<long long> tq = to_int(query("TQ")))
        keyed(now, *tq == 1);
}

/// Out of split, or to the other VFO: VFO mode A or B (FT1 receives and
/// transmits on VFO B). The radio (1_04_010) takes FT0 but leaves its display
/// as it was in split, VFO B's frequency beside VFO A's, which reads as a
/// radio still in split; nor do SP0, FR0, a frequency or a mode redraw it. RIT
/// switched over and back does. (With RIT on, the display loses its RIT
/// offset until RIT is next changed.)
std::string QmxRadio::simplex_cmd() const
{
    return std::string(on_b_ ? "FT1;" : "FT0;") + (rit_on ? "RT0;RT1;" : "RT1;RT0;");
}

/// The frequency command for the VFO the radio receives on.
std::string QmxRadio::vfo_cmd(int64_t freq) const
{
    return (on_b_ ? "FB" : "FA") + std::to_string(freq) + ";";
}

/// ... and for its other one: the transmit VFO in split (B).
std::string QmxRadio::other_cmd(int64_t freq) const
{
    return (on_b_ ? "FA" : "FB") + std::to_string(freq) + ";";
}

/// From here on the radio receives on its other VFO: what each one was last
/// sent goes along.
void QmxRadio::switch_vfo(bool b)
{
    on_b_ = b;
    sent_other_ = sent_freq.exchange(sent_other_);
}

/// The radio was switched to its other VFO at the radio itself (VFO mode A or
/// B; in split it receives on A): the panel goes to that VFO, and rx_freq is
/// that VFO's from here on. As with split, only a change in what IF; says
/// counts, and not our own FT1 / FT0 showing up.
///
/// No change, and the radio is not on the VFO it was sent to: it did not take
/// FT1 / FT0, or lost it. Sent again, a few times, as for split.
void QmxRadio::follow_vfo(double now, bool b, int64_t freq)
{
    if (radio_leads)                       // the panel has yet to take the last change
        return;
    const std::optional<bool> was = std::exchange(radio_b_, b);
    if (b == on_b_) {
        vfo_tries_ = 0;
        return;
    }
    if (!was || *was == b || freq <= 0) {
        // not in split: follow_split() sees to that, and to a radio that will not leave it
        if (was && !split_b_ && has_ft_ && !check_ft_ && tx_state == TX_NONE && now - t_ft_ > 0.5
            && vfo_tries_ < 3) {
            set(simplex_cmd());
            t_ft_ = now;
            ++vfo_tries_;
        }
        return;
    }
    const int64_t left = sent_freq;        // where the VFO it was on is
    switch_vfo(b);
    vfo_tries_ = 0;
    if (!split && tx_freq == rx_freq)      // simplex: transmit goes along
        tx_freq = freq;
    rx_freq = freq;
    sent_freq = freq;
    need_lo_ = true;
    if (on_vfo) {
        // rx_freq can be set back to the panel's before it hears of this:
        // nothing goes to the radio until it has (radio_leads)
        radio_leads = true;
        on_vfo(b, freq, left, std::nullopt);
    }
}

/// Split switched at the radio itself: the panel goes along. Only a change
/// in what IF; says counts, and only one that is not our own FT2 / FT0 showing
/// up: a split across bands (VFO A moved for each over) leaves the radio in
/// simplex, and so would a firmware whose IF; does not tell.
///
/// No change, and the radio is not where it was sent: it did not take FT2 /
/// FT0, or lost it. Sent again, a few times, so that the radio is not left in
/// a split the panel does not show (or in simplex when the panel shows split).
void QmxRadio::follow_split(double now, bool on)
{
    const std::optional<bool> was = std::exchange(radio_split_, on);
    if (on == split_b_) {
        ft_tries_ = 0;
        return;
    }
    if (!was || *was == on) {
        // into split only if FT; said the radio takes FT2 (IF; may not tell)
        if (!radio_leads && tx_state == TX_NONE && now - t_ft_ > 0.5 && ft_tries_ < 3
            && (on || (has_ft_ && !check_ft_))) {
            set(split_b_ ? "FT2;" : "SP0;" + simplex_cmd());
            t_ft_ = now;
            ++ft_tries_;
        }
        return;
    }
    std::optional<int64_t> tx;
    if (on) {                              // VFO B is where it transmits
        const std::optional<long long> fb = to_int(query("FB"));
        tx = fb && *fb > 0 ? *fb : rx_freq.load();
        sent_other_ = *tx;
        tx_freq = *tx;
    } else {
        tx_freq = rx_freq.load();
    }
    split = on;
    split_ = on;                           // the radio is there already: no FT to send
    split_b_ = on;
    ft_tries_ = 0;
    if (on_split)
        on_split(on, tx);
}

/// Is the radio transmitting? Noticed here when it was keyed at the radio
/// itself; in CW hw_tx holds over short gaps (between elements, semi
/// break-in). Not in the other modes: a PTT let go is the end of the over, and
/// half a second more of TX here costs the start of the answer.
void QmxRadio::keyed(double now, bool tx)
{
    if (tx_state != TX_NONE)
        return;
    if (tx) {
        if (!hw_tx) {
            fwd_power = NAN;
            swr = NAN;
        }
        hw_tx = true;
        t_hw_ = now;
    } else if (hw_tx && now - t_hw_ > (mode_ == Mode::CW ? 0.5 : 0.0)) {
        hw_tx = false;
        fwd_power = NAN;
        swr = NAN;
        t_sr_ = 0.0;                       // did that over trip the SWR protection?
    }
}

void QmxRadio::read_power()
{
    if (auto v = to_int(query("PC")))
        fwd_power = double(*v) / 10.0;
    if (auto v = to_int(query("SW")))
        swr = double(*v) / 100.0;
}

}  // namespace rigface
