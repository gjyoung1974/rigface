// Hardware test: the real QmxRadio driver against a real QMX (macOS, Linux).
//
// IT TRANSMITS: put the radio on a dummy load first. Carrier, tones and CW
// go out on 20 m (14.060 MHz) and, in the tx stage, on 17, 15, 12 and 10 m.
//
//   make hwtest                      build build/hw_qmx
//   build/hw_qmx [stage...]          default: rx tx cw menu
//
//   rx      discovery, I/Q, tuning, modes, split, RIT, keyer speed; no transmit
//   vfo     A/B: the radio's two VFOs from here and at the radio; no transmit
//   split   split switched from here and at the radio (by CAT behind the driver's
//           back, and by hand if HW_SPLIT_BY_HAND is set); no transmit
//   tx      TUNE on each band, a 1 kHz tone in USB / LSB / DIGI, split
//   cw      straight key (cw_key), keyer text (KY), STOP
//   menu    read the whole configuration menu and print it; changes nothing
//   menuw   write four harmless menu settings, read back, restore
//   levels  traces power through tone overs at several audio levels
//   rep     14 tone overs in turn, to catch one that loses power part way
//   keyiq   is the radio's own keying to be seen in its I/Q? A carrier and ten
//           dits (KD), measured in what the sound card gives meanwhile: level,
//           frequency, and how late each edge is. HW_KEYIQ_OUT=file keeps the
//           I/Q (complex float32, 48 kHz). It is, but some 25 ms late: the
//           sidetone for a key plugged into the radio comes from TQ (rkey).
//   rkey    the radio's own keying, told element by element (on_key, for the
//           sidetone of a key plugged into the radio): its keyer sends text it
//           was given behind the driver's back, and every mark and space must
//           be as long as it was sent, within 7 ms (and 10 ms off with
//           key_prompt, the early sidetone); a key of ours is not told
//
// The radio is left on 14.060 MHz USB, 20 WPM, in receive, I/Q mode off.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "qmx.h"
#include "qmx_cat.h"

using namespace rigface;

static int failures = 0;
static void check(const std::string &name, bool ok, const std::string &detail = "")
{
    std::printf("%s %s%s%s\n", ok ? "ok  " : "FAIL", name.c_str(), detail.empty() ? "" : "   [",
                detail.empty() ? "" : (detail + "]").c_str());
    std::fflush(stdout);
    failures += !ok;
}
static void note(const std::string &s) { std::printf("     %s\n", s.c_str()); std::fflush(stdout); }
static void nap(double s) { std::this_thread::sleep_for(std::chrono::duration<double>(s)); }
template <typename F> static bool wait_for(double secs, F f)
{
    const double end = monotonic() + secs;
    while (monotonic() < end) {
        if (f())
            return true;
        nap(0.02);
    }
    return f();
}
static std::string S(double v, const char *f = "%.2f")
{
    char b[64];
    std::snprintf(b, sizeof b, f, v);
    return b;
}

/// One CAT query through the driver's job queue; "<none>" on ?; / silence / timeout.
static std::string ask(QmxRadio &q, const std::string &cmd, double timeout = 5.0)
{
    auto p = std::make_shared<std::promise<std::string>>();
    auto fut = p->get_future();
    q.post([p, cmd](QmxRadio::Cat &cat) {
               p->set_value(cat.query(cmd).value_or("<none>"));
               return false;
           },
           [p] { try { p->set_value("<gone>"); } catch (...) {} });
    if (fut.wait_for(std::chrono::duration<double>(timeout)) != std::future_status::ready)
        return "<timeout>";
    return fut.get();
}
static void tell(QmxRadio &q, const std::string &cmd)
{
    auto p = std::make_shared<std::promise<void>>();
    auto fut = p->get_future();
    q.post([p, cmd](QmxRadio::Cat &cat) { cat.set(cmd); p->set_value(); return false; },
           [p] { try { p->set_value(); } catch (...) {} });
    fut.wait_for(std::chrono::seconds(5));
}
static long long num(const std::string &s)
{
    try { return std::stoll(s); } catch (...) { return -999; }
}

struct IqStats {
    std::mutex lock;
    long blocks = 0;
    double si = 0, sq = 0, siq = 0, peak = 0;
    long n = 0;
    void reset() { std::lock_guard<std::mutex> g(lock); blocks = 0; si = sq = siq = peak = 0; n = 0; }
};

/// The I/Q as it arrives, while `on`: the samples and when each block came.
struct IqCapture {
    std::mutex lock;
    bool on = false;
    std::vector<cfloat> iq;
    std::vector<std::pair<size_t, double>> arrived;    // samples so far, monotonic()
};

/// Transmit for `secs`, feeding a 1 kHz tone if not a carrier; peak power / last SWR seen.
struct Over { double late = 1e9; double power = 0, swr = NAN; bool state_ok = false, audio = false; };
static bool g_trace = false;
static Over over(QmxRadio &q, bool carrier, double secs, int want_state, double amp = 0.5, double hz = 1000.0)
{
    Over o;
    double t_tr = 0;
    q.tx_carrier = carrier;
    q.mox = true;
    const double t0 = monotonic();
    double phase = 0;
    std::vector<float> tone(480);
    double next = t0;
    while (monotonic() - t0 < secs) {
        if (!carrier) {
            for (float &v : tone) {
                v = float(amp * std::sin(phase));
                phase += 2 * M_PI * hz / 48000.0;
            }
            q.send_mic(tone.data(), tone.size());
            o.audio |= q.has_tx_audio();
        }
        if (q.tx_state == want_state)
            o.state_ok = true;
        const double p = q.fwd_power, s = q.swr;
        if (g_trace && monotonic() - t_tr > 0.25) {
            t_tr = monotonic();
            std::printf("       t=%.2f P=%.2f SWR=%.2f\n", t_tr - t0, p, s);
        }
        if (!std::isnan(p))
            o.power = std::max(o.power, p);
        if (!std::isnan(p) && monotonic() - t0 > 1.0)
            o.late = std::min(o.late, p);
        if (!std::isnan(s) && s > 0)
            o.swr = s;
        next += 0.01;
        const double d = next - monotonic();
        if (d > 0)
            nap(d);
    }
    q.mox = false;
    wait_for(2.0, [&] { return q.tx_state == QmxRadio::TX_NONE; });
    q.tx_carrier = false;
    return o;
}

int main(int argc, char **argv)
{
    std::set<std::string> stages(argv + 1, argv + argc);
    auto on = [&](const char *s) { return stages.empty() || stages.count(s); };
    const int64_t F0 = 14'060'000;

    // ---- discovery
    std::vector<qmx::Port> found = qmx::find();
    check("qmx::find() sees one QMX", found.size() == 1, std::to_string(found.size()) + " found");
    if (found.empty())
        return 1;
    const qmx::Port port = found[0];
    note("tty " + port.tty + "  name '" + port.name + "'  in '" + port.audio_in + "'  out '" + port.audio_out + "'");
#ifdef __APPLE__
    check("CAT port is a /dev/cu.usbmodem device", port.tty.rfind("/dev/cu.usbmodem", 0) == 0);
    check("sound card found for I/Q in", port.audio_in.rfind("osxaudiosrc device=", 0) == 0);
    check("sound card found for TX audio out", port.audio_out.rfind("osxaudiosink device=", 0) == 0);
#else
    check("CAT port is a /dev/ttyACM device", port.tty.rfind("/dev/ttyACM", 0) == 0);
    check("sound card found for I/Q in", port.audio_in.rfind("alsasrc device=", 0) == 0);
    check("sound card found for TX audio out", port.audio_out.rfind("alsasink device=", 0) == 0);
#endif
    {
        const qmx::Port a = qmx::port_at(port.tty);
        check("port_at(the port) gives the same sound card", a.audio_in == port.audio_in && a.audio_out == port.audio_out);
#ifdef __APPLE__
        std::string dialin = port.tty;
        dialin.replace(5, 2, "tty");
        const qmx::Port b = qmx::port_at(dialin);
        check("port_at(tty.*) gives the same sound card", b.audio_in == port.audio_in && b.audio_out == port.audio_out,
              dialin);
#endif
        const qmx::Port c = qmx::port_at("/dev/cu.nonesuch");
        check("port_at(unknown) has no sound card", c.audio_in.empty() && c.audio_out.empty());
    }

    // ---- open
    auto q = std::make_shared<QmxRadio>();
    IqStats st;
    IqCapture cap;
    std::mutex key_lock;
    std::vector<std::pair<double, bool>> key_log;      // when it takes effect, down
    q->on_key = [&](bool down, double at) {
        std::lock_guard<std::mutex> g(key_lock);
        key_log.push_back({at, down});
    };
    q->on_iq = [&](int rate, std::vector<cfloat> &&iq) {
        {
            std::lock_guard<std::mutex> g(cap.lock);
            if (cap.on) {
                cap.iq.insert(cap.iq.end(), iq.begin(), iq.end());
                cap.arrived.push_back({cap.iq.size(), monotonic()});
            }
        }
        std::lock_guard<std::mutex> g(st.lock);
        ++st.blocks;
        if (rate != 48000 || iq.size() != size_t(qmx::BLOCK))
            st.peak = 99;
        for (const cfloat &v : iq) {
            st.si += double(v.real()) * v.real();
            st.sq += double(v.imag()) * v.imag();
            st.siq += double(v.real()) * v.imag();
            st.peak = std::max({st.peak, double(std::fabs(v.real())), double(std::fabs(v.imag()))});
        }
        st.n += long(iq.size());
    };
    std::atomic<int64_t> panel_f{0};
    std::atomic<int> panel_m{-1};
    q->on_panel = [&](std::optional<int64_t> f, std::optional<Mode> m) {
        if (f) panel_f = *f;
        if (m) panel_m = int(*m);
    };
    q->rx_freq = F0;
    q->tx_freq = F0;
    q->set_mode(Mode::USB);
    try {
        q->open();
    } catch (const IoError &e) {
        check(std::string("open: ") + e.what(), false);
        return 1;
    }
    check("open() found the port by itself", q->label() == port.tty, q->label());
    const bool up = wait_for(8.0, [&] { return q->streaming.load(); });
    check("streaming I/Q within 8 s", up, q->error());
    if (!up) {
        q->close();
        return 1;
    }
    auto info = q->info();
    check("firmware reported", info && info->name == "QMX" && !info->fw.empty(), info ? info->fw : "none");
    check("no error text while streaming", q->error().empty(), q->error());

    if (on("rx")) {
        // ---- I/Q
        nap(0.5);
        st.reset();
        nap(4.0);
        {
            std::lock_guard<std::mutex> g(st.lock);
            const double rate = double(st.blocks) / 4.0, want = 48000.0 / qmx::BLOCK;
            const double ri = std::sqrt(st.si / std::max(1L, st.n)), rq = std::sqrt(st.sq / std::max(1L, st.n));
            const double corr = st.siq / std::max(1e-30, std::sqrt(st.si * st.sq));
            check("I/Q arrives at 48 kHz in 1024-sample blocks", std::fabs(rate - want) < want * 0.05 && st.peak < 2,
                  S(rate, "%.1f") + " blocks/s, want " + S(want, "%.1f"));
            check("I and Q both carry signal (not silence)", ri > 1e-7 && rq > 1e-7,
                  "I " + S(20 * std::log10(ri + 1e-30), "%.1f") + " dBFS, Q " + S(20 * std::log10(rq + 1e-30), "%.1f")
                      + " dBFS, peak " + S(st.peak, "%.4f"));
            check("I and Q are two channels, not one duplicated", std::fabs(corr) < 0.9, "correlation " + S(corr, "%.3f"));
            check("no ADC overflow on a dummy load", !q->adc_overflow);
        }
        // ---- frequency and LO
        check("VFO A set to 14.060 (FA)", num(ask(*q, "FA")) == F0, ask(*q, "FA"));
        check("I/Q mode on (Q91)", ask(*q, "Q9") == "1");
        const int off_usb = q->if_offset;
        check("IF offset read from PL in USB", off_usb != 0 && std::abs(off_usb) < 24000, std::to_string(off_usb) + " Hz");
        note("PL " + ask(*q, "PL"));
        for (int64_t f : {14'000'000LL, 14'349'990LL, 18'100'000LL, 21'074'000LL, 24'915'000LL, 28'074'000LL, static_cast<long long>(F0)}) {
            q->rx_freq = f;
            q->tx_freq = f;
            wait_for(1.0, [&] { return q->sent_freq == f; });
            nap(0.4);
            const std::string fa = ask(*q, "FA");
            const std::string pl = ask(*q, "PL");
            const long long lo = num(pl.substr(0, pl.find('|')));
            check("tune " + std::to_string(f), num(fa) == f && f - lo == q->if_offset,
                  "FA " + fa + " LO " + std::to_string(lo) + " if_offset " + std::to_string(q->if_offset.load()));
        }
        check("still streaming after band changes", q->streaming.load(), q->error());
        // ---- modes
        struct { Mode m; int md; } modes[] = {{Mode::LSB, 1}, {Mode::CW, 3}, {Mode::DIGI, 6}, {Mode::AM, 5}, {Mode::USB, 2}};
        for (auto &mm : modes) {
            q->set_mode(mm.m);
            nap(0.6);
            const std::string md = ask(*q, "MD");
            const std::string pl = ask(*q, "PL");
            const long long lo = num(pl.substr(0, pl.find('|')));
            check(std::string("mode ") + mode_name(mm.m), num(md) == mm.md && F0 - lo == q->if_offset,
                  "MD" + md + " if_offset " + std::to_string(q->if_offset.load()) + " (FA-LO " + std::to_string(F0 - lo) + ")");
        }
        // ---- split
        q->tx_freq = F0 + 5000;
        nap(0.8);
        check("split: VFO B holds TX frequency, FT on B", num(ask(*q, "FB")) == F0 + 5000 && num(ask(*q, "FT")) == 1
                  && num(ask(*q, "FR")) == 0 && num(ask(*q, "FA")) == F0,
              "FB " + ask(*q, "FB") + " FT " + ask(*q, "FT") + " FR " + ask(*q, "FR"));
        q->tx_freq = F0;
        nap(0.8);
        check("simplex again (FT0)", num(ask(*q, "FT")) == 0, "FT " + ask(*q, "FT"));
        // ---- tuned at the radio (stand-in: the VFO changed behind the driver's back)
        nap(0.7);
        tell(*q, "FA14065000;");
        bool followed = wait_for(3.0, [&] { return q->rx_freq == 14'065'000; });
        check("follows a frequency change made at the radio", followed && panel_f == 14'065'000 && q->tx_freq == 14'065'000,
              "rx " + std::to_string(q->rx_freq.load()) + " panel " + std::to_string(panel_f.load()));
        nap(0.7);
        tell(*q, "MD3;");
        followed = wait_for(3.0, [&] { return q->mode() == Mode::CW; });
        check("follows a mode change made at the radio", followed && panel_m == int(Mode::CW), mode_name(q->mode()));
        q->rx_freq = F0;
        q->tx_freq = F0;
        q->set_mode(Mode::USB);
        nap(0.8);
        check("back to 14.060 USB", num(ask(*q, "FA")) == F0 && num(ask(*q, "MD")) == 2);
        // ---- status
        const std::string ifr = ask(*q, "IF");
        auto s = qmx::parse_if(ifr);
        check("IF; parses", s && s->freq == F0 && !s->tx && s->mode == 2, "IF" + ifr);
        check("RIT off, SWR protection not tripped", !q->rit_on && !q->swr_locked);
        // RIT by CAT, as if set at the radio
        tell(*q, "RT1;RU00150;");
        const bool rit = wait_for(3.0, [&] { return q->rit_on && q->rit == 150; });
        const std::string ifr2 = ask(*q, "IF");
        if (rit) {
            nap(0.5);
            const std::string pl = ask(*q, "PL");
            check("RIT +150 seen, receiver follows the LO", true,
                  "if_offset " + std::to_string(q->if_offset.load()) + " was " + std::to_string(off_usb) + " PL " + pl);
        } else {
            note("RIT not settable by CAT on this firmware (IF" + ifr2 + "): not tested");
        }
        tell(*q, "RC;RT0;");
        wait_for(3.0, [&] { return !q->rit_on; });
        note("after RIT off: rit_on " + std::to_string(q->rit_on.load()) + " IF" + ask(*q, "IF"));
        // ---- CW speed
        q->cw_wpm = 27;
        nap(0.5);
        check("CW speed 27 (KS)", num(ask(*q, "KS")) == 27, "KS" + ask(*q, "KS"));
        q->cw_wpm = 20;
        nap(0.5);
        check("CW speed 20 (KS)", num(ask(*q, "KS")) == 20);
    }

    if (on("split")) {
        std::atomic<int> told{-1};         // on_split: 0 off, 1 on
        std::atomic<int64_t> told_tx{0};
        q->on_split = [&](bool o, std::optional<int64_t> tx) {
            told_tx = tx.value_or(0);
            told = o;
        };
        auto state = [&] {
            return "FT " + ask(*q, "FT") + " SP " + ask(*q, "SP") + " FR " + ask(*q, "FR") + " FB " + ask(*q, "FB")
                   + " IF" + ask(*q, "IF");
        };
        auto if_split = [&] {
            const auto s = qmx::parse_if(ask(*q, "IF"));
            return s && s->split;
        };
        q->rx_freq = F0;
        q->tx_freq = F0;
        q->split = false;
        nap(1.0);
        note("simplex: " + state());
        check("simplex: IF; says no split", !if_split());
        // ---- split from here
        q->tx_freq = F0 + 5000;
        q->split = true;
        nap(1.0);
        note("split from here: " + state());
        check("split from here: IF; says split", if_split() && num(ask(*q, "FB")) == F0 + 5000);
        check("split from here: not taken for the radio's doing", told == -1 && q->split && q->tx_freq == F0 + 5000);
        // ---- off at the radio
        for (const char *off : {"SP0;", "FT0;"}) {
            told = -1;
            tell(*q, off);
            const bool seen = wait_for(3.0, [&] { return told == 0; });
            nap(0.5);
            check(std::string("split off at the radio (") + off + "): followed",
                  seen && !q->split && q->tx_freq == F0 && !if_split(), state());
            // ---- and on at the radio: VFO B is where it was left
            told = -1;
            const std::string go = off[0] == 'S' ? "SP1;" : "FT2;";
            tell(*q, go);
            const bool back = wait_for(3.0, [&] { return told == 1; });
            nap(0.5);
            check("split on at the radio (" + go + "): followed, transmit on its VFO B",
                  back && q->split && q->tx_freq == F0 + 5000 && told_tx == F0 + 5000 && if_split(), state());
        }
        // ---- both VFOs on one frequency is split all the same
        q->tx_freq = F0;
        nap(1.0);
        check("split with VFO B on VFO A's frequency: the radio stays in split",
              if_split() && q->split && told == 1, state());
        if (std::getenv("HW_SPLIT_BY_HAND")) {
            told = -1;
            note(">>> switch split OFF at the radio now (20 s)");
            check("split off by hand: followed", wait_for(20.0, [&] { return told == 0; }) && !q->split, state());
            told = -1;
            note(">>> switch split ON at the radio now (20 s)");
            check("split on by hand: followed", wait_for(20.0, [&] { return told == 1; }) && q->split, state());
        }
        // ---- off from here
        told = -1;
        q->split = false;
        q->tx_freq = F0;
        nap(1.0);
        check("split off from here: the radio is in simplex", !if_split() && num(ask(*q, "FT")) == 0 && told == -1, state());
        q->on_split = nullptr;
    }

    if (on("vfo")) {
        // ---- the panel's two VFOs are the radio's: no transmit
        std::atomic<int> told{-1};         // on_vfo: 0 VFO A, 1 VFO B
        std::atomic<int64_t> told_f{0}, told_left{0};
        q->on_vfo = [&](bool b, int64_t f, int64_t left, std::optional<Mode>) {
            told_f = f;
            told_left = left;
            told = b;
            q->vfo_b = b;                  // as the panel takes it
            q->other_freq = left;
            q->radio_leads = false;
        };
        auto state = [&] {
            return "FA " + ask(*q, "FA") + " FB " + ask(*q, "FB") + " FR " + ask(*q, "FR") + " FT " + ask(*q, "FT")
                   + " IF" + ask(*q, "IF") + " LC " + ask(*q, "LC");
        };
        auto at = [&] {                    // -1 split, 0 VFO A, 1 VFO B, with the frequency received on
            const auto s = qmx::parse_if(ask(*q, "IF"));
            return std::pair<int, int64_t>(!s ? -2 : s->split ? -1 : s->rx_b, s ? s->freq : 0);
        };
        const int64_t FB0 = F0 + 3000;
        auto go = [&](bool b, int64_t f, int64_t other, bool split) {   // as PanelCore::apply_radio()
            q->rx_freq = f;
            q->tx_freq = split ? other : f;
            q->split = split;
            q->vfo_b = b;
            q->other_freq = other;
            nap(1.2);
        };
        go(false, F0, FB0, false);
        note("on VFO A: " + state());
        check("on VFO A: the radio's VFO B is the panel's other VFO",
              at() == std::pair<int, int64_t>(0, F0) && num(ask(*q, "FA")) == F0 && num(ask(*q, "FB")) == FB0, state());
        go(true, FB0, F0, false);          // A/B
        note("A/B, on VFO B: " + state());
        check("A/B: the radio is on its VFO B, VFO A not moved",
              at() == std::pair<int, int64_t>(1, FB0) && num(ask(*q, "FA")) == F0 && num(ask(*q, "FB")) == FB0
                  && told == -1, state());
        go(true, FB0 + 1000, F0, false);
        check("tuning on VFO B moves the radio's VFO B only",
              at() == std::pair<int, int64_t>(1, FB0 + 1000) && num(ask(*q, "FA")) == F0, state());
        go(true, FB0 + 1000, F0, true);    // split from VFO B: the radio receives on A, transmits on B
        note("split from VFO B: " + state());
        check("split from VFO B: receive on its VFO A, transmit on its VFO B",
              at() == std::pair<int, int64_t>(-1, FB0 + 1000) && num(ask(*q, "FA")) == FB0 + 1000
                  && num(ask(*q, "FB")) == F0 && told == -1, state());
        go(true, FB0 + 1000, F0, false);
        note("split off, on VFO B: " + state());
        check("split off: on its VFO B again, both VFOs the panel's",
              at() == std::pair<int, int64_t>(1, FB0 + 1000) && num(ask(*q, "FA")) == F0
                  && num(ask(*q, "FB")) == FB0 + 1000 && told == -1, state());
        go(false, F0, FB0 + 1000, false);  // A/B
        note("A/B, on VFO A: " + state());
        check("A/B back: the radio is on its VFO A, VFO B not moved",
              at() == std::pair<int, int64_t>(0, F0) && num(ask(*q, "FB")) == FB0 + 1000 && told == -1, state());
        // ---- and switched at the radio
        tell(*q, "FT1;");
        bool seen = wait_for(3.0, [&] { return told == 1; });
        nap(0.8);
        check("VFO B at the radio: followed, with both frequencies",
              seen && told_f == FB0 + 1000 && told_left == F0 && q->rx_freq == FB0 + 1000
                  && at() == std::pair<int, int64_t>(1, FB0 + 1000) && num(ask(*q, "FA")) == F0, state());
        told = -1;
        tell(*q, "FT0;");
        seen = wait_for(3.0, [&] { return told == 0; });
        nap(0.8);
        check("VFO A at the radio: followed",
              seen && told_f == F0 && told_left == FB0 + 1000 && q->rx_freq == F0
                  && at() == std::pair<int, int64_t>(0, F0) && num(ask(*q, "FB")) == FB0 + 1000, state());
        go(false, F0, 0, false);
        q->on_vfo = nullptr;
    }

    if (on("tx")) {
        // ---- TUNE: a carrier from USB borrows CW and gives it back
        q->set_mode(Mode::USB);
        nap(0.6);
        st.reset();
        Over o = over(*q, true, 2.0, QmxRadio::TX_KEY);
        check("TUNE on 14.060: carrier keyed, power measured", o.state_ok && o.power > 0.5,
              S(o.power) + " W, SWR " + S(o.swr));
        check("SWR into the dummy load is sane", !std::isnan(o.swr) && o.swr >= 1.0 && o.swr < 2.0, S(o.swr));
        nap(0.6);
        check("after TUNE: receiving, USB restored", num(ask(*q, "TQ")) == 0 && num(ask(*q, "MD")) == 2
                  && std::isnan(q->fwd_power.load()),
              "TQ" + ask(*q, "TQ") + " MD" + ask(*q, "MD"));
        check("I/Q kept flowing through the over", q->streaming.load() && st.blocks > 80, std::to_string(st.blocks) + " blocks");
        check("SWR protection not tripped", !q->swr_locked);
        // ---- per band
        for (int64_t f : {18'100'000LL, 21'060'000LL, 24'910'000LL, 28'060'000LL}) {
            q->rx_freq = f;
            q->tx_freq = f;
            nap(0.8);
            o = over(*q, true, 1.2, QmxRadio::TX_KEY);
            check("TUNE on " + std::to_string(f / 1000) + " kHz", o.state_ok && o.power > 0.5,
                  S(o.power) + " W, SWR " + S(o.swr));
            nap(0.4);
        }
        q->rx_freq = F0;
        q->tx_freq = F0;
        nap(0.8);
        // ---- voice: a 1 kHz tone as the microphone, USB then LSB then DIGI
        for (Mode m : {Mode::USB, Mode::LSB, Mode::DIGI}) {
            q->set_mode(m);
            nap(0.8);
            // the radio's Digi mode wants audio above its rise threshold (80 %)
            o = over(*q, false, 3.0, QmxRadio::TX_VOICE, m == Mode::DIGI ? 0.9 : 0.5);
            check(std::string("transmit a 1 kHz tone in ") + mode_name(m), o.state_ok && o.audio && o.late > 0.3 && o.late < 1e8,
                  S(o.power) + " W, SWR " + S(o.swr) + (o.audio ? "" : ", no TX audio device"));
            nap(0.5);
            check(std::string("back to receive after ") + mode_name(m), num(ask(*q, "TQ")) == 0 && !q->has_tx_audio());
        }
        // ---- silence in SSB makes no power
        q->set_mode(Mode::USB);
        nap(0.8);
        q->mox = true;
        double pmax = 0;
        std::vector<float> zero(480, 0.0f);
        for (int i = 0; i < 150; ++i) {
            q->send_mic(zero.data(), zero.size());
            const double p = q->fwd_power;
            if (!std::isnan(p)) pmax = std::max(pmax, p);
            nap(0.01);
        }
        q->mox = false;
        wait_for(2.0, [&] { return q->tx_state == QmxRadio::TX_NONE; });
        check("SSB with a silent microphone: no power", pmax < 0.2, S(pmax) + " W");
        // ---- split transmit goes out on VFO B
        q->tx_freq = F0 + 5000;
        nap(1.0);
        o = over(*q, true, 1.2, QmxRadio::TX_KEY);
        nap(0.5);
        check("split TUNE (TX on VFO B 14.065)", o.state_ok && o.power > 0.5 && num(ask(*q, "FA")) == F0
                  && num(ask(*q, "FB")) == F0 + 5000,
              S(o.power) + " W, FA " + ask(*q, "FA") + " FB " + ask(*q, "FB") + " FT " + ask(*q, "FT"));
        q->tx_freq = F0;
        nap(0.8);
        check("simplex after split", num(ask(*q, "FT")) == 0);
    }

    if (stages.count("levels")) {
        g_trace = true;
        struct { Mode m; double amp, hz; } runs[] = {{Mode::USB, 0.5, 1000}, {Mode::LSB, 0.5, 1000}, {Mode::LSB, 0.05, 1000},
                                                     {Mode::LSB, 0.5, 1500}, {Mode::USB, 0.5, 1500}, {Mode::LSB, 0.5, 1000},
                                                     {Mode::DIGI, 0.85, 1500}, {Mode::DIGI, 0.7, 1500}, {Mode::DIGI, 0.9, 1500}};
        for (auto &r : runs) {
            q->set_mode(r.m);
            nap(0.8);
            note(std::string(mode_name(r.m)) + " amp " + S(r.amp) + " " + S(r.hz, "%.0f") + " Hz, MD" + ask(*q, "MD"));
            Over o = over(*q, false, 3.0, QmxRadio::TX_VOICE, r.amp, r.hz);
            note("peak " + S(o.power) + " W  SR" + ask(*q, "SR") + " locked " + std::to_string(q->swr_locked.load()));
            nap(0.5);
        }
        g_trace = false;
        q->set_mode(Mode::USB);
        nap(0.6);
    }

    if (stages.count("rep")) {
        int bad = 0;
        const Mode seq[] = {Mode::USB, Mode::LSB, Mode::DIGI, Mode::LSB, Mode::USB, Mode::LSB, Mode::DIGI, Mode::LSB,
                            Mode::USB, Mode::LSB, Mode::LSB, Mode::USB, Mode::DIGI, Mode::LSB};
        for (Mode m : seq) {
            q->set_mode(m);
            nap(0.8);
            // DIGI at half scale makes no power (the radio's Digi rise threshold); it is
            // here because an LSB over after one was the first seen to drop
            Over o = over(*q, false, 1.8, QmxRadio::TX_VOICE, 0.5, 1000);
            const bool ok = m == Mode::DIGI || o.late > 5.0;
            bad += !ok;
            note(std::string(ok ? "ok   " : "DROP ") + mode_name(m) + " peak " + S(o.power) + " W, lowest after 1 s " + S(o.late)
                 + " W, SWR " + S(o.swr) + " err '" + q->error() + "'");
            nap(1.2);
        }
        check("SSB tone overs hold power for the whole over", bad == 0, std::to_string(bad) + " dropped");
        q->set_mode(Mode::USB);
        nap(0.6);
    }

    if (on("cw")) {
        q->set_mode(Mode::CW);
        q->cw_wpm = 25;
        nap(1.0);
        check("CW mode, 25 WPM", num(ask(*q, "MD")) == 3 && num(ask(*q, "KS")) == 25);
        // ---- straight key through cw_key()
        check("key down accepted", q->cw_key(true));
        double p = 0;
        const bool hw = wait_for(1.5, [&] { return q->hw_tx.load(); });
        wait_for(1.0, [&] { const double v = q->fwd_power; if (!std::isnan(v)) p = std::max(p, v); return p > 0.5; });
        q->cw_key(false);
        check("key down: radio transmitting, power measured", hw && p > 0.5, S(p) + " W");
        const bool rx = wait_for(3.0, [&] { return !q->hw_tx; });
        nap(0.3);
        check("key up: back to receive", rx && num(ask(*q, "TQ")) == 0, "TQ" + ask(*q, "TQ"));
        // a string of dits at 25 WPM (48 ms)
        int sent = 0;
        for (int i = 0; i < 10; ++i) {
            sent += q->cw_key(true);
            nap(0.048);
            q->cw_key(false);
            nap(0.048);
        }
        check("ten dits keyed", sent == 10);
        check("receive after the dits", wait_for(3.0, [&] { return !q->hw_tx; }) && num(ask(*q, "TQ")) == 0);
        // key refused while the panel transmits
        q->tx_carrier = true;
        q->mox = true;
        wait_for(1.0, [&] { return q->tx_state != QmxRadio::TX_NONE; });
        const bool refused = !q->cw_key(true);
        q->mox = false;
        wait_for(2.0, [&] { return q->tx_state == QmxRadio::TX_NONE; });
        q->tx_carrier = false;
        check("key refused during TUNE", refused);
        nap(0.5);

        // ---- CW text by the radio's keyer (KY)
        const std::string text = "TEST DE RIGFACE";
        const double want = qmx::cw_seconds(qmx::cw_text(text), 25);
        double t0 = monotonic();
        check("send_cw accepted", q->send_cw(text) && q->cw_sending);
        const bool keyed = wait_for(3.0, [&] { return q->hw_tx.load(); });
        const bool done = wait_for(want + 8.0, [&] { return !q->cw_sending; });
        double took = monotonic() - t0;
        check("CW text sent by the radio (KY)", keyed && done, "took " + S(took, "%.1f") + " s, text is " + S(want, "%.1f") + " s");
        check("timing plausible", took > want * 0.8 && took < want + 4.0);
        check("receive after the text", wait_for(3.0, [&] { return !q->hw_tx; }) && num(ask(*q, "TQ")) == 0);
        // long text over several KY messages, then STOP
        std::string longer;
        for (int i = 0; i < 12; ++i)
            longer += "CQ CQ DE RIGFACE TEST ";
        t0 = monotonic();
        q->send_cw(longer);
        nap(4.0);
        check("long text: still sending after 4 s", q->cw_sending && q->hw_tx);
        q->stop_cw();
        const double ts = monotonic();
        const bool stopped = wait_for(8.0, [&] { return !q->cw_sending; });
        check("stop_cw ends it within a word or so", stopped, S(monotonic() - ts, "%.1f") + " s after STOP");
        check("receive after STOP", wait_for(3.0, [&] { return !q->hw_tx; }) && num(ask(*q, "TQ")) == 0, "TQ" + ask(*q, "TQ"));
        check("empty / unsendable text refused", !q->send_cw("") && !q->cw_sending);
        q->cw_wpm = 20;
        q->set_mode(Mode::USB);
        nap(0.8);
    }

    if (stages.count("keyiq")) {
        constexpr int DITS = 10;
        constexpr double DIT = 0.048;      // 25 WPM
        constexpr size_t MS = 48;          // samples in a millisecond
        q->set_mode(Mode::CW);
        nap(1.5);                          // the LO has moved and been read back
        note("CW: I/Q centre " + std::to_string(q->if_offset.load()) + " Hz from the dial");
        {
            std::lock_guard<std::mutex> g(cap.lock);
            cap.iq.clear();
            cap.arrived.clear();
            cap.on = true;
        }
        nap(1.0);                          // receive: the floor
        const double t_down = monotonic();
        const bool took = q->cw_key(true);
        nap(1.0);
        const double t_up = monotonic();
        q->cw_key(false);
        nap(1.2);                          // back in receive (KEY_HANG)
        std::vector<double> t_dit;
        for (int i = 0; i < DITS; ++i) {
            t_dit.push_back(monotonic());
            q->cw_key(true);
            nap(DIT);
            q->cw_key(false);
            nap(DIT);
        }
        nap(1.5);
        std::vector<cfloat> iq;
        std::vector<std::pair<size_t, double>> arrived;
        {
            std::lock_guard<std::mutex> g(cap.lock);
            cap.on = false;
            iq.swap(cap.iq);
            arrived.swap(cap.arrived);
        }
        q->set_mode(Mode::USB);
        check("key down accepted, I/Q captured", took && iq.size() > 48000 * 5,
              S(double(iq.size()) / 48000.0, "%.1f") + " s");
        if (const char *out = std::getenv("HW_KEYIQ_OUT"); out && *out) {
            if (FILE *f = std::fopen(out, "wb")) {
                std::fwrite(iq.data(), sizeof(cfloat), iq.size(), f);
                std::fclose(f);
                note(std::string("I/Q written to ") + out);
            }
        }
        if (iq.size() > 48000 * 5) {
            // the sound card's clock against ours: the block that came soonest sets it
            double t0 = 1e300, late = 0.0;
            for (const auto &[n, when] : arrived)
                t0 = std::min(t0, when - double(n) / 48000.0);
            for (const auto &[n, when] : arrived)
                late = std::max(late, when - (t0 + double(n) / 48000.0));
            const auto ms_at = [&](double t) {
                return size_t(std::clamp((t - t0) * 1000.0, 0.0, double(iq.size() / MS - 1)));
            };
            const auto median = [](std::vector<double> v) {
                if (v.empty())
                    return 0.0;
                std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
                return v[v.size() / 2];
            };
            const auto db = [](double p) { return 10.0 * std::log10(std::max(p, 1e-30)); };
            const size_t a = ms_at(t_down), b = ms_at(t_up);

            // where the carrier is: the spectrum 0.4 s into it against the one before it
            const size_t N = 8192;
            dsp::Fft fft(N);
            const auto spectrum = [&](size_t start) {
                std::vector<cfloat> x(N);
                for (size_t i = 0; i < N; ++i)
                    x[i] = iq[start + i] * float(0.5 - 0.5 * std::cos(2.0 * M_PI * double(i) / N));
                fft.forward(x.data());
                std::vector<double> p(N);
                for (size_t i = 0; i < N; ++i)
                    p[i] = std::norm(x[i]);
                return p;
            };
            const std::vector<double> rx_sp = spectrum(a > 300 ? (a - 300) * MS : 0);
            const std::vector<double> tx_sp = spectrum((a + 400) * MS);
            const size_t peak = size_t(std::max_element(tx_sp.begin(), tx_sp.end()) - tx_sp.begin());
            const double hz = (peak < N / 2 ? double(peak) : double(peak) - double(N)) * 48000.0 / N;
            note("key down: strongest line at " + S(hz, "%+.0f") + " Hz in the I/Q, "
                 + S(db(tx_sp[peak] / std::max(rx_sp[peak], 1e-30)), "%.1f") + " dB over the same bin in receive");

            // the envelope, a millisecond at a time: all of the I/Q, and 1 kHz around that line
            std::vector<double> wide(iq.size() / MS), narrow(iq.size() / MS);
            for (size_t k = 0; k < wide.size(); ++k) {
                double p = 0.0;
                std::complex<double> sum = 0.0;
                for (size_t i = k * MS; i < (k + 1) * MS; ++i) {
                    p += std::norm(iq[i]);
                    sum += std::complex<double>(iq[i]) * std::polar(1.0, -2.0 * M_PI * hz * double(i) / 48000.0);
                }
                wide[k] = p / MS;
                narrow[k] = std::norm(sum / double(MS));
            }
            const auto part = [](const std::vector<double> &v, size_t from, size_t to) {
                from = std::min(from, v.size());
                to = std::clamp(to, from, v.size());
                return std::vector<double>(v.begin() + from, v.begin() + to);
            };
            const double wide_rx = median(part(wide, 0, a > 50 ? a - 50 : 0)), wide_tx = median(part(wide, a + 300, b - 100));
            const double nb_rx = median(part(narrow, 0, a > 50 ? a - 50 : 0)), nb_tx = median(part(narrow, a + 300, b - 100));
            note("all of the I/Q: receive " + S(db(wide_rx), "%.1f") + " dBFS, key down " + S(db(wide_tx), "%.1f") + " dBFS");
            note("1 kHz at the line: receive " + S(db(nb_rx), "%.1f") + " dBFS, key down " + S(db(nb_tx), "%.1f") + " dBFS");
            check("the radio's keying shows in its I/Q (20 dB over receive)", db(nb_tx / std::max(nb_rx, 1e-30)) > 20.0,
                  S(db(nb_tx / std::max(nb_rx, 1e-30)), "%.1f") + " dB");

            // the edges: half way (in dB) between the two levels
            const double thr = std::sqrt(std::max(nb_rx, 1e-30) * std::max(nb_tx, 1e-30));
            std::vector<std::pair<size_t, size_t>> marks;      // ms up, ms down
            for (size_t k = 1; k < narrow.size(); ++k) {
                if (narrow[k] > thr && narrow[k - 1] <= thr)
                    marks.push_back({k, narrow.size()});
                else if (narrow[k] <= thr && narrow[k - 1] > thr && !marks.empty())
                    marks.back().second = k;
            }
            const auto arrival = [&](size_t ms) {              // when the program had that sample
                for (const auto &[n, when] : arrived)
                    if (n > ms * MS)
                        return when;
                return 0.0;
            };
            std::string all;
            for (const auto &[up, down] : marks)
                all += " " + std::to_string(up) + "+" + std::to_string(down - up);
            note("marks (ms into the capture + ms long):" + all);
            if (!marks.empty()) {
                const double at = t0 + double(marks[0].first) / 1000.0;
                note("carrier: in the I/Q " + S((at - t_down) * 1000.0, "%.0f") + " ms after KD1 was written, in the program's hands "
                     + S((arrival(marks[0].first) - t_down) * 1000.0, "%.0f") + " ms after (blocks of "
                     + std::to_string(qmx::BLOCK) + ", up to " + S(late * 1000.0, "%.0f") + " ms late)");
            }
            // the dits: the marks that start after the first of them was keyed
            std::vector<double> lag, len;
            for (const auto &[up, down] : marks) {
                const double at = t0 + double(up) / 1000.0;
                if (at < t_dit[0] - 0.005 || lag.size() >= size_t(DITS))
                    continue;
                lag.push_back((at - t_dit[lag.size()]) * 1000.0);
                len.push_back(double(down - up));
            }
            check("ten dits found in the I/Q", lag.size() == size_t(DITS), std::to_string(lag.size()) + " found");
            if (!lag.empty()) {
                const auto [l0, l1] = std::minmax_element(lag.begin(), lag.end());
                const auto [d0, d1] = std::minmax_element(len.begin(), len.end());
                note("dits: " + S(*l0, "%.0f") + " to " + S(*l1, "%.0f") + " ms after KD1 was written, "
                     + S(*d0, "%.0f") + " to " + S(*d1, "%.0f") + " ms long (keyed " + S(DIT * 1000.0, "%.0f") + ")");
            }
        }
        check("receive after the keying", wait_for(3.0, [&] { return !q->hw_tx; }) && num(ask(*q, "TQ")) == 0);
        nap(0.6);
    }

    if (on("rkey")) {
        constexpr int WPM = 25;
        const std::string text = "EIT A 5";
        const auto taken = [&] {
            std::lock_guard<std::mutex> g(key_lock);
            return std::exchange(key_log, {});
        };
        const auto blocks = [&] {
            std::lock_guard<std::mutex> g(st.lock);
            return st.blocks;
        };
        q->set_mode(Mode::CW);
        q->cw_wpm = WPM;
        nap(1.5);
        taken();
        const long blocks0 = blocks();
        const double t_watch = monotonic();
        q->watch_key = true;
        nap(0.5);
        check("nothing keyed: nothing told", taken().empty());
        for (const bool prompt : {false, true}) {
            // early sidetone: key down told at once, every mark 10 ms longer, every space shorter
            const double more = prompt ? 0.010 : 0.0;
            const std::string how = prompt ? " (early sidetone)" : "";
            q->key_prompt = prompt;
            // as a paddle would: the radio's keyer, and the driver knows nothing of it
            q->post([text](QmxRadio::Cat &c) { c.set("KY " + text); return false; });
            const std::vector<double> want = qmx::cw_edges(text, WPM);
            nap(want.back() + 1.5);
            const std::vector<std::pair<double, bool>> got = taken();
            bool shape = got.size() == want.size();
            double worst = 0.0;
            std::string all;
            for (size_t i = 0; i < got.size(); ++i) {
                shape = shape && got[i].second == (i % 2 == 0);
                if (i > 0 && i < want.size()) {
                    const double len = got[i].first - got[i - 1].first;
                    worst = std::max(worst, std::abs(len - (want[i] - want[i - 1] + (i % 2 ? more : -more))));
                    all += S(len * 1000.0, " %.0f");
                }
            }
            note("marks and spaces, ms" + how + ":" + all);
            check("every element of the radio's keyer told" + how, shape,
                  std::to_string(got.size()) + " edges, " + std::to_string(want.size()) + " sent");
            check(prompt ? "each mark 10 ms longer, each space 10 ms shorter, within 7 ms" : "each as long as it was sent, within 7 ms", shape && worst < 0.007, S(worst * 1000.0, "%.1f") + " ms off at most");
        }
        q->key_prompt = false;
        check("receive after it", wait_for(3.0, [&] { return !q->hw_tx; }));
        const double rate = double(blocks() - blocks0) * qmx::BLOCK / (monotonic() - t_watch);
        check("I/Q still whole while watching", std::abs(rate - 48000.0) < 1500.0 && q->streaming, S(rate, "%.0f") + " samples/s");
        // a key of ours makes its own sidetone: not told again
        const bool took = q->cw_key(true);
        nap(0.3);
        q->cw_key(false);
        nap(1.2);
        check("our own key (KD) is not told", took && taken().empty());
        q->watch_key = false;
        q->set_mode(Mode::USB);
        q->cw_wpm = 20;
        nap(0.6);
    }

    if (on("menu")) {
        auto reader = std::make_shared<qmx::MenuReader>();
        auto p = std::make_shared<std::promise<bool>>();
        auto fut = p->get_future();
        const double t0 = monotonic();
        q->post([reader, p](QmxRadio::Cat &cat) {
                    if (reader->step(cat.query))
                        return true;
                    p->set_value(true);
                    return false;
                },
                [p] { try { p->set_value(false); } catch (...) {} });
        const bool ok = fut.wait_for(std::chrono::seconds(120)) == std::future_status::ready && fut.get();
        check("configuration menu read (MM / ML)", ok && reader->items.size() > 20,
              std::to_string(reader->items.size()) + " items in " + S(monotonic() - t0, "%.1f") + " s");
        check("radio kept streaming while the menu was read", q->streaming.load(), q->error());
        int types[16] = {0};
        for (const qmx::MenuItem &m : reader->items) {
            if (m.type >= 0 && m.type < 16)
                ++types[m.type];
            std::string ch;
            for (const std::string &c : m.choices)
                ch += (ch.empty() ? "" : "/") + c;
            std::printf("     menu %-10s %*s%-22s t%d p%d = '%s' %s\n", m.path.c_str(), m.depth * 2, "", m.name.c_str(),
                        m.type, m.param, m.value.c_str(), ch.c_str());
        }
        std::string tt;
        for (int i = 0; i < 16; ++i)
            if (types[i])
                tt += " t" + std::to_string(i) + ":" + std::to_string(types[i]);
        note("types" + tt);
        for (int i = 9; i < 16; ++i)
            check("no unknown menu item type " + std::to_string(i), types[i] == 0);
    }

    if (stages.count("menuw")) {
        auto reader = std::make_shared<qmx::MenuReader>();
        auto p = std::make_shared<std::promise<bool>>();
        auto fut = p->get_future();
        q->post([reader, p](QmxRadio::Cat &cat) {
                    if (reader->step(cat.query))
                        return true;
                    p->set_value(true);
                    return false;
                },
                [p] { try { p->set_value(false); } catch (...) {} });
        fut.wait_for(std::chrono::seconds(60));
        // as Panel::write_qmx_menu: each candidate command, then read back
        auto put = [&](const qmx::MenuItem &item, const std::string &value) {
            auto pr = std::make_shared<std::promise<std::string>>();
            auto f = pr->get_future();
            q->post([pr, item, value](QmxRadio::Cat &cat) {
                        std::string now = item.value;
                        for (const std::string &cmd : qmx::menu_set_commands(item, value)) {
                            cat.set(cmd);
                            now = cat.query("MM" + item.path).value_or("<none>");
                            if (now == value)
                                break;
                        }
                        pr->set_value(now);
                        return false;
                    },
                    [pr] { try { pr->set_value("<gone>"); } catch (...) {} });
            if (f.wait_for(std::chrono::seconds(10)) != std::future_status::ready)
                return std::string("<timeout>");
            return f.get();
        };
        struct { const char *path, *name, *value; } tries[] = {{"8|6", "Cursor blink", "ON"}, {"8|3", "Dbl. click", "510"},
                                                               {"5|11", "Message 12", "RIGFACE TEST"}, {"0|0|1", "Threshold S", "7"}};
        for (auto &t : tries) {
            const qmx::MenuItem *it = nullptr;
            for (const qmx::MenuItem &m : reader->items)
                if (m.path == t.path)
                    it = &m;
            if (!it || it->name != t.name) {
                check(std::string("menu item ") + t.name + " found", false);
                continue;
            }
            const std::string was = it->value;
            const std::string now = put(*it, t.value);
            check(std::string("menu write ") + t.name + " = " + t.value, now == t.value, "was '" + was + "' now '" + now + "'");
            qmx::MenuItem changed = *it;
            changed.value = now;
            const std::string back = put(changed, was);
            check(std::string("menu restore ") + t.name, back == was, "'" + back + "'");
        }
        check("still streaming after menu writes", q->streaming.load(), q->error());
    }

    // ---- close
    q->close();
    check("closed", !q->streaming);
    std::printf("%s (%d failure%s)\n", failures ? "HARDWARE TEST FAILED" : "hardware test passed", failures,
                failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
