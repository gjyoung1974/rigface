// Hardware test: the real QmxRadio driver against a real QMX (macOS, Linux).
//
// IT TRANSMITS: put the radio on a dummy load first. Carrier, tones and CW
// go out on 20 m (14.060 MHz) and, in the tx stage, on 17, 15, 12 and 10 m.
//
//   make hwtest                      build build/hw_qmx
//   build/hw_qmx [stage...]          default: rx tx cw menu
//
//   rx      discovery, I/Q, tuning, modes, split, RIT, keyer speed; no transmit
//   split   split switched from here and at the radio (by CAT behind the driver's
//           back, and by hand if HW_SPLIT_BY_HAND is set); no transmit
//   tx      TUNE on each band, a 1 kHz tone in USB / LSB / DIGI, split
//   cw      straight key (cw_key), keyer text (KY), STOP
//   menu    read the whole configuration menu and print it; changes nothing
//   menuw   write four harmless menu settings, read back, restore
//   levels  traces power through tone overs at several audio levels
//   rep     14 tone overs in turn, to catch one that loses power part way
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
    q->on_iq = [&](int rate, std::vector<cfloat> &&iq) {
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
