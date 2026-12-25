#include "hamlib.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <utility>

#include "net.h"

namespace rigface {

namespace {

constexpr double TWO_PI = 6.283185307179586;
constexpr double S9_DBM = -73.0;           // what Hamlib's STRENGTH is relative to
constexpr double TONE_HZ = 1000.0;         // TUNE, into the rig's transmit audio

void sleep_s(double s)
{
    std::this_thread::sleep_for(std::chrono::duration<double>(s));
}

/// An error that says the rig (or its backend) has no such thing: asking
/// again is no use. Hamlib's EINVAL, ENIMPL, ENAVAIL and ENTARGET.
bool never(int code)
{
    return code == -1 || code == -4 || code == -11 || code == -12;
}

}  // namespace

/// The TCP connection to rigctld.
class HamlibRadio::Tcp : public hamlib::Link {
public:
    explicit Tcp(int fd) : fd_(fd) {}
    ~Tcp() override { net::close(fd_); }

    void send(const std::string &text) override
    {
        if (!net::send_all(fd_, text.data(), text.size()))
            throw IoError("rigctld closed the connection");
    }

    bool line(std::string &out, double timeout) override
    {
        const double until = monotonic() + timeout;
        for (;;) {
            if (const size_t end = buf_.find('\n'); end != std::string::npos) {
                out = buf_.substr(0, end);
                buf_.erase(0, end + 1);
                if (!out.empty() && out.back() == '\r')
                    out.pop_back();
                return true;
            }
            if (buf_.size() > 4 * hamlib::MAX_LINE)
                throw IoError("what answers is not rigctld");
            const double left = until - monotonic();
            if (left <= 0 || net::wait_readable(fd_, std::max(1, int(left * 1000))) <= 0) {
                if (monotonic() >= until)
                    return false;
                continue;
            }
            read();
        }
    }

    void drain() override
    {
        buf_.clear();
        for (int i = 0; i < 64 && net::wait_readable(fd_, 0) > 0; ++i) {
            read();
            buf_.clear();
        }
    }

private:
    void read()
    {
        char chunk[2048];
        const auto n = ::recv(fd_, chunk, sizeof chunk, 0);
        if (n <= 0)
            throw IoError("rigctld closed the connection");
        buf_.append(chunk, size_t(n));
    }

    int fd_;
    std::string buf_;
};

HamlibRadio::HamlibRadio()
{
    caps = hamlib::caps();
}

HamlibRadio::~HamlibRadio()
{
    close();
}

std::unique_ptr<HamlibRadio::Tcp> HamlibRadio::dial()
{
    std::string why;
    const int fd = net::tcp_connect(target_.host, target_.port, 1500, why);
    if (fd < 0)
        throw IoError(why + " (is rigctld running?)");
    auto link = std::make_unique<Tcp>(fd);
    if (hamlib::Client(*link).vfo_mode())
        throw IoError("rigctld was started with --vfo: start it without");
    return link;
}

void HamlibRadio::open(const std::string &target, const std::string &audio_in,
                       const std::string &audio_out)
{
    target_ = hamlib::parse_target(target);
    label_ = "rigctld at " + target_.text();
    audio_in_ = audio_in;
    audio_out_ = audio_out;
    link_ = dial();
    hamlib::Client ctl(*link_);
    if (const std::optional<hamlib::State> st = ctl.state()) {
        state_ = *st;
        caps = hamlib::caps(*st);
    } else {                               // says nothing we can read: the usual modes, and
        state_ = hamlib::State{};          // the signal strength if it answers for it
        state_.get_level = hamlib::LEVEL_STRENGTH;
        caps = hamlib::caps();
    }
    const std::string name = ctl.info();
    set_info(RadioInfo{name.empty() ? "Hamlib rig" : name.substr(0, 60), 0, ""});
    alive_ = true;
    thread_ = std::thread([this] { run(); });
}

void HamlibRadio::close()
{
    if (!alive_.exchange(false))
        return;
    mox = false;
    if (thread_.joinable())
        thread_.join();
    streaming = false;
}

void HamlibRadio::run()
{
    while (alive_) {
        try {
            if (!link_)
                link_ = dial();
            ctl_ = std::make_unique<hamlib::Client>(*link_);
            session();
        } catch (const IoError &e) {
            set_error(label_ + ": " + e.what());
        }
        streaming = false;
        stop_audio();
        if (link_ && (keyed || tx_moved_)) {   // not left transmitting, if there is a way to say so
            try {
                hamlib::Client last(*link_, 1.0);
                if (keyed)
                    last.set_ptt(false);
                if (tx_moved_)
                    last.set_freq(sent_freq);
            } catch (const IoError &) {
            }
        }
        keyed = false;
        tx_moved_ = false;
        hw_tx = false;
        smeter_dbm = NAN;
        fwd_power = NAN;
        swr = NAN;
        ctl_.reset();
        link_.reset();
        for (int i = 0; i < 10 && alive_; ++i)   // rigctld stopped? look again in a second
            sleep_s(0.1);
    }
}

void HamlibRadio::session()
{
    has_ptt_ = true;
    split_ok_ = true;
    sent_tx_ = -1;
    levels_ = state_.get_level;
    rig_pitch_ = 0;
    t_set_ = t_rx_ = t_poll_ = t_ptt_ = t_meter_ = 0.0;
    take_rig();
    rig_split_ = ctl_->split().value_or(false);
    if (const std::optional<double> p = read(hamlib::LEVEL_CWPITCH, "CWPITCH"); p && *p >= 100 && *p <= 2000)
        rig_pitch_ = int(*p);
    pitch_ = rig_pitch_ > 0 ? rig_pitch_ : cw_pitch.load();
    start_audio();
    set_error("");
    streaming = true;
    while (alive_) {
        const double now = monotonic();
        if (!radio_leads)                  // leading: where it was is still to be taken up
            push(now);
        if (const bool want = mox; want != keyed) {
            if (want)
                begin_tx();
            else
                end_tx();
        }
        watch_ptt(now);
        follow(now);
        meters(now);
        pitch_ = rig_pitch_ > 0 ? rig_pitch_ : cw_pitch.load();
        fill(now);
        tone(now);
        sleep_s(0.02);
    }
    if (keyed)
        end_tx();
}

/// Start where the rig is: its frequency and mode become the panel's before
/// anything is sent to it. A mode the panel has not (RTTY, say) is left as it
/// is until another is chosen here.
void HamlibRadio::take_rig()
{
    std::optional<int64_t> f;
    for (int i = 0; i < 3 && alive_ && !f; ++i)
        f = ctl_->freq();
    const std::optional<std::string> m = ctl_->mode();
    std::optional<Mode> name = m ? hamlib::mode_of(*m) : std::nullopt;
    if (name && !caps.has_mode(*name))
        name.reset();
    rig_mode_ = m.value_or("");
    if (f) {
        if (!split && tx_freq == rx_freq)  // simplex: transmit goes along
            tx_freq = *f;
        rx_freq = *f;
        sent_freq = *f;
    }
    if (name)
        mode_ = *name;
    if (m)
        sent_mode_ = mode_.load();
    else
        sent_mode_.reset();
    if ((f || name) && on_panel) {
        // rx_freq and the mode can be set back to the panel's before it hears
        // of this: nothing goes to the rig until it has (radio_leads)
        radio_leads = true;
        on_panel(f, name);
    }
}

/// The panel's frequency, mode and split to the rig, where they changed.
void HamlibRadio::push(double now)
{
    const int64_t f = rx_freq;
    if (!tx_moved_ && f != sent_freq && f > 0) {
        ctl_->set_freq(f);
        sent_freq = f;
        t_set_ = now;
    }
    if (const Mode m = mode_; sent_mode_ != m) {
        const char *name = hamlib::mode_name(m, state_.modes);
        if (ctl_->set_mode(name))
            rig_mode_ = name;
        sent_mode_ = m;
        t_set_ = now;
    }
    if (!split_ok_ || keyed)
        return;
    const int64_t tf = tx_freq;
    const bool want = split || tf != f;
    if (want && (!rig_split_ || tf != sent_tx_)) {
        if ((rig_split_ || ctl_->set_split(true)) && ctl_->set_split_freq(tf)) {
            rig_split_ = true;
            sent_tx_ = tf;
        } else {                           // no split there: begin_tx() moves the rig instead
            split_ok_ = false;
            ctl_->set_split(false);
            rig_split_ = false;
        }
        t_set_ = now;
    } else if (!want && rig_split_) {
        ctl_->set_split(false);
        rig_split_ = false;
        sent_tx_ = -1;
        t_set_ = now;
    }
}

void HamlibRadio::begin_tx()
{
    const int64_t tf = tx_freq;
    if (!split_ok_ && tf != sent_freq && tf > 0 && ctl_->set_freq(tf))
        tx_moved_ = true;
    fwd_power = NAN;
    swr = NAN;
    hw_tx = false;
    ctl_->set_ptt(true);
    keyed = true;                          // also if it was refused: end_tx() says RX all the same
}

void HamlibRadio::end_tx()
{
    ctl_->set_ptt(false);
    keyed = false;
    if (std::exchange(tx_moved_, false))
        ctl_->set_freq(sent_freq);
    fwd_power = NAN;
    swr = NAN;
    t_set_ = t_rx_ = monotonic();
}

/// Transmitting because of the rig's own PTT or key?
void HamlibRadio::watch_ptt(double now)
{
    if (!has_ptt_ || keyed || now - t_ptt_ < 0.1 || now - t_rx_ < 0.5)
        return;
    t_ptt_ = now;
    const hamlib::Reply r = ctl_->ask("get_ptt");
    if (never(r.code))
        has_ptt_ = false;
    const bool tx = r.num().value_or(0.0) != 0;
    if (tx && !hw_tx) {
        fwd_power = NAN;
        swr = NAN;
    }
    if (!tx && hw_tx)
        t_set_ = now;                      // its frequency may yet be the transmit one's
    hw_tx = tx;
}

/// Tuning and mode changes made at the rig itself: the panel goes along.
void HamlibRadio::follow(double now)
{
    if (now - t_poll_ < 0.25)
        return;
    t_poll_ = now;
    if (keyed || hw_tx || radio_leads || now - t_set_ < 0.6)
        return;
    const std::optional<int64_t> f = ctl_->freq();
    const std::optional<std::string> m = ctl_->mode();
    std::optional<int64_t> moved;
    std::optional<Mode> changed;
    if (f && *f != sent_freq && rx_freq == sent_freq) {
        if (!split && tx_freq == rx_freq)  // simplex: transmit follows; split: stays
            tx_freq = *f;
        rx_freq = *f;
        sent_freq = *f;
        moved = f;
    }
    if (m && *m != rig_mode_ && sent_mode_ == mode_.load()) {
        rig_mode_ = *m;
        const std::optional<Mode> name = hamlib::mode_of(*m);
        if (name && caps.has_mode(*name) && name != sent_mode_) {
            mode_ = *name;
            sent_mode_ = name;
            changed = name;
        }
    }
    if ((moved || changed) && on_panel)
        on_panel(moved, changed);
}

/// A level the rig has (`bit` of its get_level mask), if it still answers for it.
std::optional<double> HamlibRadio::read(uint64_t bit, const char *name)
{
    if (!(levels_ & bit))
        return std::nullopt;
    const hamlib::Reply r = ctl_->ask(std::string("get_level ") + name);
    if (never(r.code))
        levels_ &= ~bit;
    return r.num();
}

/// The rig's own meters: signal strength receiving, power and SWR transmitting.
void HamlibRadio::meters(double now)
{
    if (now - t_meter_ < 0.2)
        return;
    t_meter_ = now;
    if (!keyed && !hw_tx) {
        const std::optional<double> s = read(hamlib::LEVEL_STRENGTH, "STRENGTH");
        smeter_dbm = s && *s > -200 && *s < 200 ? S9_DBM + *s : NAN;
        return;
    }
    if (++meter_turn_ & 1) {
        if (const std::optional<double> w = read(hamlib::LEVEL_RFPOWER_METER_WATTS, "RFPOWER_METER_WATTS"))
            fwd_power = std::clamp(*w, 0.0, 1e5);
        else if (const std::optional<double> p = read(hamlib::LEVEL_RFPOWER_METER, "RFPOWER_METER"))
            fwd_power = std::clamp(*p, 0.0, 1.5) * caps.max_power;
    } else if (const std::optional<double> v = read(hamlib::LEVEL_SWR, "SWR"); v && *v >= 1.0) {
        swr = std::min(*v, 99.0);
    }
}

// ---- audio --------------------------------------------------------------------------------

void HamlibRadio::start_audio()
{
    t_fill_ = monotonic();
    if (!audio_in_.empty()) {
        try {
            in_ = std::make_unique<MicIn>([this](const float *s, size_t n) { on_audio(s, n); }, audio_in_);
            in_->start();
        } catch (const AudioError &e) {
            in_.reset();
            std::fprintf(stderr, "rigface: the rig's receive audio (%s): %s\n", audio_in_.c_str(), e.what());
        }
    }
    if (!audio_out_.empty()) {
        try {
            auto out = std::make_shared<AudioOut>(audio_out_);
            std::lock_guard<std::mutex> g(out_lock_);
            out_ = std::move(out);
        } catch (const AudioError &e) {
            std::fprintf(stderr, "rigface: the rig's transmit audio (%s): %s\n", audio_out_.c_str(), e.what());
        }
    }
}

void HamlibRadio::stop_audio()
{
    in_.reset();
    std::lock_guard<std::mutex> g(out_lock_);
    out_.reset();
}

/// The rig's receive audio, as I/Q for the panel's receiver.
void HamlibRadio::on_audio(const float *samples, size_t n)    // GStreamer thread
{
    last_audio_ = monotonic();
    std::lock_guard<std::mutex> g(in_lock_);
    remod_.process(samples, n, mode_, pitch_, pend_);
    size_t at = 0;
    for (; pend_.size() - at >= size_t(hamlib::BLOCK); at += hamlib::BLOCK)
        if (on_iq)
            on_iq(hamlib::RATE, std::vector<cfloat>(pend_.begin() + long(at),
                                                     pend_.begin() + long(at) + hamlib::BLOCK));
    pend_.erase(pend_.begin(), pend_.begin() + long(at));
}

/// No receive audio (none named, or its device is silent): silence at the
/// pace of the clock, so the panel runs all the same.
void HamlibRadio::fill(double now)
{
    constexpr double BLOCK_S = double(hamlib::BLOCK) / hamlib::RATE;
    if (now - last_audio_ < 0.3 || now - t_fill_ > 0.5) {
        t_fill_ = now;
        return;
    }
    std::lock_guard<std::mutex> g(in_lock_);
    for (; t_fill_ + BLOCK_S <= now; t_fill_ += BLOCK_S)
        if (on_iq)
            on_iq(hamlib::RATE, std::vector<cfloat>(hamlib::BLOCK));
}

/// TUNE: a steady tone into the rig's transmit audio, kept a little ahead.
void HamlibRadio::tone(double now)
{
    if (!keyed || !tx_carrier) {
        tone_until_ = 0.0;
        return;
    }
    std::shared_ptr<AudioOut> out;
    {
        std::lock_guard<std::mutex> g(out_lock_);
        out = out_;
    }
    if (!out)
        return;
    if (tone_until_ < now)
        tone_until_ = now;
    const size_t n = size_t(std::clamp((now + 0.1 - tone_until_) * AUDIO_RATE, 0.0, 0.2 * AUDIO_RATE));
    if (!n)
        return;
    std::vector<float> a(n);
    for (float &v : a) {
        v = float(0.5 * std::sin(tone_phase_));
        tone_phase_ = std::remainder(tone_phase_ + TWO_PI * TONE_HZ / AUDIO_RATE, TWO_PI);
    }
    out->write(a.data(), n);
    tone_until_ += double(n) / AUDIO_RATE;
}

void HamlibRadio::send_mic(const float *samples, size_t n)
{
    if (!keyed || tx_carrier)
        return;
    std::shared_ptr<AudioOut> out;
    double gain;
    {
        std::lock_guard<std::mutex> g(out_lock_);
        out = out_;
        if (!out || !n)
            return;
        // as the other transmitters: never above 0.9 of full scale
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

}  // namespace rigface
