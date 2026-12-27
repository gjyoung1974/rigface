// Drive the real C++ window against the simulator and check it responds.
//
//   make check        (needs a display; plays no sound)
#include <algorithm>
#include <atomic>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include "app.h"
#include "rigctl.h"

using namespace rigface;

namespace {

int failures = 0;

void check(const std::string &name, bool ok)
{
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", name.c_str());
    std::fflush(stdout);
    failures += !ok;
}

void key(Panel &p, const char *name)
{
    p.on_key(gdk_keyval_from_name(name), GdkModifierType(0));
}

int64_t vfo_freq(Panel &p) { return p.vfo()["freq"].integer(); }

/// Keep the main loop in timer work for a while, as a slow or loaded machine
/// would be: what the radio's thread posts to it (an idle callback) waits,
/// while the panel goes on pushing its state to the radio, as tick() does
/// when a real QMX moves its LO.
gint64 busy_until = 0;

void busy_loop(Panel &p, double secs)
{
    busy_until = g_get_monotonic_time() + gint64(secs * 1e6);
    g_timeout_add(
        1, +[](gpointer panel) -> gboolean {
            auto *p = static_cast<Panel *>(panel);
            p->set_knob("af", int(p->cfg["af"].integer()));   // any control pushes the lot
            const gint64 end = g_get_monotonic_time() + 5000;
            while (g_get_monotonic_time() < end) {
            }
            return g_get_monotonic_time() < busy_until ? G_SOURCE_CONTINUE : G_SOURCE_REMOVE;
        }, &p);
}

/// The scope bin holding the strongest signal.
size_t peak_bin(Panel &p)
{
    const std::vector<double> &db = *p.scope->db;
    size_t at = 0;
    for (size_t i = 0; i < db.size(); ++i)
        if (db[i] > db[at])
            at = i;
    std::printf("     strongest signal %.1f dBFS at bin %zu\n", db[at], at);
    return at;
}

int if_offset(Panel &p) { return p.radio->if_offset.load(); }

std::string label(GtkWidget *w) { return gtk_label_get_label(GTK_LABEL(w)); }

int free_tcp_port()
{
    int s = socket(AF_INET, SOCK_STREAM, 0);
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

int rigctld_port = 0, flrig_port = 0;

/// A rigctld client in its own thread (the server runs in the GTK main loop):
/// send everything, then collect replies until the server closes the connection.
struct RigClient {
    std::string reply;
    std::thread thread;

    void run(const std::string &send, int port = rigctld_port)
    {
        reply.clear();
        thread = std::thread([this, send, port] {
            int s = socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_port = htons(uint16_t(port));
            a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            if (::connect(s, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0
                && write(s, send.data(), send.size()) == ssize_t(send.size())) {
                char buf[4096];
                pollfd p{s, POLLIN, 0};
                ssize_t n;
                while (poll(&p, 1, 2000) > 0 && (n = read(s, buf, sizeof buf)) > 0)
                    reply.append(buf, size_t(n));
            }
            close(s);
        });
    }
} rig_client, flrig_client;

/// A rig behind "rigctld", for the Hamlib backend: this program's own rigctld
/// protocol in front of a pretend rig, serving one connection in a thread of
/// its own (the panel asks from the GTK thread when it connects, and waits).
struct RigBehindRigctld : rigctl::Rig {
    std::atomic<int64_t> f{7'030'000}, tf{7'030'000};
    std::atomic<Mode> m{Mode::CW};
    std::atomic<bool> tx{false}, sp{false};
    std::atomic<double> db{-12.0};
    int port = 0, listener = -1;
    std::thread thread;

    int64_t freq() override { return f; }
    void set_freq(int64_t hz) override { f = hz; }
    Mode mode() override { return m; }
    int passband() override { return 2400; }
    bool set_mode(Mode x, int) override
    {
        m = x;
        return true;
    }
    bool ptt() override { return tx; }
    bool set_ptt(bool on) override
    {
        tx = on;
        return true;
    }
    int vfo() override { return 0; }
    void set_vfo(int) override {}
    bool split() override { return sp; }
    void set_split(bool on) override { sp = on; }
    int64_t tx_freq() override { return tf; }
    void set_tx_freq(int64_t hz) override { tf = hz; }
    double strength() override { return db; }
    Caps caps() override
    {
        return Caps{"fake", {48000}, {Mode::LSB, Mode::USB, Mode::CW, Mode::DIGI}, 100'000, 54'000'000,
                    false, 0, 0, false, 0.0, -20.0};
    }

    bool start()
    {
        listener = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t len = sizeof a;
        if (listener < 0 || bind(listener, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0
            || getsockname(listener, reinterpret_cast<sockaddr *>(&a), &len) != 0 || listen(listener, 1) != 0)
            return false;
        port = ntohs(a.sin_port);
        thread = std::thread([this] {
            pollfd waiting{listener, POLLIN, 0};
            const int s = poll(&waiting, 1, 5000) > 0 ? accept(listener, nullptr, nullptr) : -1;
            close(listener);
            if (s < 0)
                return;
            rigctl::Session session(*this);
            char buf[1024];
            ssize_t n;
            while (!session.quit() && (n = read(s, buf, sizeof buf)) > 0) {
                const std::string reply = session.feed(std::string(buf, size_t(n)));
                if (write(s, reply.data(), reply.size()) != ssize_t(reply.size()))
                    break;
            }
            close(s);
        });
        return true;
    }
} far_rig;

/// One call of flrig's XML-RPC, as Hamlib posts it; `close` on the last one,
/// so that the server ends the connection.
std::string flrig_call(const std::string &method, const std::string &value = "", bool close = false)
{
    const std::string body = "<?xml version=\"1.0\"?>\r\n<methodCall><methodName>" + method + "</methodName>\r\n"
                             + (value.empty() ? "" : "<params><param><value>" + value + "</value></param></params>")
                             + "</methodCall>\r\n";
    return "POST /RPC2 HTTP/1.1\r\nUser-Agent: XMLRPC++ 0.8\r\nHost: 127.0.0.1:12345\r\n"
           "Content-type: text/xml\r\n" + std::string(close ? "Connection: close\r\n" : "")
           + "Content-length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}

// What the simulated QMX answers to a CAT query, a moment later (-1: nothing).
std::atomic<int> qmx_said{-1};
void ask_qmx(rigface::PanelCore &p, const std::string &cmd)
{
    qmx_said = -1;
    p.qmx_radio()->post([cmd](rigface::QmxRadio::Cat &cat) {
        const std::optional<std::string> r = cat.query(cmd);
        qmx_said = r && !r->empty() ? std::atoi(r->c_str()) : -1;
        return false;
    });
}

std::vector<double> meter_readings;
double held_floor = 0.0;
int base_offset = 0;
std::string ks_reply;
bool menu_read = false, menu_written = false;
std::map<std::string, std::string> menu_values;
std::vector<std::string> menu_refused;

/// CAT commands into the simulated QMX as if typed at the radio: the
/// pseudo-terminal takes a second writer; set commands answer nothing.
void at_radio(Panel &p, const char *cmds)
{
    const int fd = open(p.radio->label().c_str(), O_WRONLY | O_NOCTTY);
    if (fd < 0 || write(fd, cmds, std::strlen(cmds)) < 0)
        check(std::string("write to the simulated QMX: ") + cmds, false);
    if (fd >= 0)
        close(fd);
}

const qmx::MenuItem *menu_item(Panel &p, const std::string &name)
{
    for (const qmx::MenuItem &m : p.qmx_menu)
        if (m.name == name)
            return &m;
    return nullptr;
}

struct Step {
    int wait_ms;                           // before running this step
    std::function<void(Panel &)> run;
};

const std::vector<Step> STEPS = {
    {2500, [](Panel &p) {
         check("streaming from simulator", p.radio && p.radio->streaming && p.scope->live);
         check("HPSDR: no CW memory keys", !gtk_widget_get_visible(p.cw_row));
         check("HPSDR: RF and PWR knobs and the FM key shown",
               gtk_widget_get_visible(p.sliders["rf_gain"]) && gtk_widget_get_visible(p.sliders["power"])
                   && gtk_widget_get_visible(p.mode_key(Mode::FM).button));
         check("spectrum arriving", p.scope->db.has_value());

         const std::string title = gtk_window_get_title(GTK_WINDOW(p.win));
         check("the window's title has the version", title.rfind("Rigface ", 0) == 0 && title.size() > 8);
         check("the panel shows the version beside the name",
               gtk_widget_get_visible(p.version_label) && "Rigface " + label(p.version_label).substr(1) == title);
         auto demo_shown = [&p] {
             return p.demo_items.size() == 2 && gtk_widget_get_visible(p.demo_items[0])
                    && gtk_widget_get_visible(p.demo_items[1]);
         };
         check("demo features: off to begin with, the RADIO menu without them",
               !p.demo_features() && p.demo_items.size() == 2 && !gtk_widget_get_visible(p.demo_items[0])
                   && !gtk_widget_get_visible(p.demo_items[1]));
         gtk_check_button_set_active(GTK_CHECK_BUTTON(p.demo_switch), TRUE);
         check("demo features: turned on, stored and offered",
               p.demo_features() && p.cfg["demo_features"].boolean() && demo_shown());
         gtk_check_button_set_active(GTK_CHECK_BUTTON(p.demo_switch), FALSE);
         check("demo features: turned off again", !p.demo_features() && !demo_shown());
         check("audio path running", p.rx.rate == 192000 && p.rx.level_dbfs > -130);

         p.select_band("20");
         check("band 20 m", vfo_freq(p) == 14'200'000 && p.vfo_mode() == Mode::USB);
         p.set_mode(Mode::CW);
         p.cycle_filter();
         p.cycle_agc();
         p.cycle_step();
         check("mode/filter/agc/step",
               p.rx.mode() == Mode::CW && p.cfg["agc"].str() == "SLOW" && p.step() == 1000
                   && p.scope->pass_lo == -125 && p.scope->pass_hi == 125);
         p.scope->on_passband(-403, 125, false);         // drag the low edge
         check("passband edge drag", p.scope->pass_lo == -400 && p.scope->pass_hi == 125);
         p.scope->on_passband(-300, 225, true);          // drag the shift strip
         check("passband shift", p.scope->pass_lo == -300 && p.scope->pass_hi == 225);
         p.scope->on_passband(400, 225, false);          // past the other edge
         check("passband minimum width", p.scope->pass_lo == 175 && p.scope->pass_hi == 225);
         p.scope->on_passband(1960, 2010, true);         // past the mode's limit
         check("passband shift limit", p.scope->pass_lo == 1950 && p.scope->pass_hi == 2000);
         p.cycle_filter();
         p.cycle_filter();
         p.cycle_filter();
         check("passband kept with its filter", p.scope->pass_lo == 1950);
         p.scope->on_passband_reset();
         check("passband reset", p.scope->pass_lo == -125 && p.scope->pass_hi == 125
                                     && !p.passband_edited(Mode::CW, 2));
         check("band plan on scope", p.scope->band_plan.size() > 20);
         p.toggle_peak();
         p.cycle_avg();
         check("PEAK and AVG keys", !p.scope->peak_hold && p.scope->avg == 0.2);
         p.toggle_peak();
         p.cycle_avg();
         p.cycle_avg();
         for (const char *k : {"1", "4", "period", "0", "7", "4"})
             key(p, k);
         check("entry shown", p.freq->entry == std::optional<std::string>("14.074"));
         key(p, "Return");
         check("direct entry", vfo_freq(p) == 14'074'000 && !p.freq->entry);
         key(p, "Right");
         key(p, "Up");
         check("arrow tuning", vfo_freq(p) == 14'085'000);
         p.on_digit_tune(-10'000, 0);
         p.on_scope_tune(14'075'000 + 2'340, true);
         check("digit and click tuning", vfo_freq(p) == 14'077'000);

         p.cycle_zoom();
         check("ZOOM key", p.scope->zoom == 2 && p.scope->rate == 96000 && label(p.k_zoom.value) == "x2");
         p.set_zoom(8);
         p.set_zoom(16);                   // no further in than there is
         check("zoomed in 8 times, about the dial", p.scope->zoom == 8 && p.scope->rate == 24000
                                                        && p.scope->center == 14'077'000 && p.scope->mark == 0
                                                        && p.cfg["zoom"].integer() == 8);
         p.cycle_wf_sens();
         check("WF SENS key", p.scope->wf_range == 40 && label(p.k_wf.value) == "HIGH");
         p.cfg["rec_dir"] = std::string(g_getenv("XDG_CONFIG_HOME")) + "/rec";
         p.toggle_record();
         check("REC key", p.recording() && label(p.k_rec.value) == "0:00");
     }},
    {1500, [](Panel &p) {
         // zoomed, a click still tunes to what is under it, and the trace is as fine as the FFT
         const int w = gtk_widget_get_width(p.scope->widget);
         check("zoomed scope: Hz per pixel", std::fabs(p.scope->hz_per_px() * w - 24000) < 1);
         check("zoomed scope: trace and waterfall", p.scope->db && [&] {
             const std::vector<double> &db = *p.scope->db;
             int distinct = 0;             // 4096 / 8 bins over 1024 columns: two columns each
             for (size_t i = 1; i < db.size(); ++i)
                 distinct += db[i] != db[i - 1];
             // the newest waterfall row has the band in it: not one pixel of it, which is
             // noise a few dB under the floor, and black while the floor settles after the zoom
             int lit = 0;
             for (int i = 0; i < BINS; ++i)
                 lit += (p.scope->waterfall()[size_t(i)] & 0xffffff) != 0;
             std::printf("     zoomed trace: %d steps along %zu columns, %d of the waterfall's %d lit\n", distinct,
                         db.size(), lit, BINS);
             return distinct > 400 && distinct < 520 && lit > BINS / 4;
         }());
         const double secs = p.recording_seconds();
         p.toggle_record();
         gsize len = 0;
         char *wav = nullptr;
         const bool read = g_file_get_contents(p.recording_path.c_str(), &wav, &len, nullptr);
         std::printf("     recorded %.2f s, %zu bytes: %s\n", secs, size_t(len), p.recording_path.c_str());
         check("recording: a WAV file of the received audio", [&] {
             if (!read || len < 44 + 48000 || std::memcmp(wav, "RIFF", 4) || std::memcmp(wav + 8, "WAVEfmt ", 8))
                 return false;
             uint32_t data = 0, rate = 0;
             std::memcpy(&data, wav + 40, 4);
             std::memcpy(&rate, wav + 24, 4);
             int loud = 0;                 // it is not silence
             for (gsize i = 44; i + 1 < len; i += 2) {
                 int16_t v;
                 std::memcpy(&v, wav + i, 2);
                 loud += std::abs(v) > 100;
             }
             return rate == 48000 && data == len - 44 && std::fabs(double(data) / 96000 - secs) < 0.2
                    && loud > 1000;
         }());
         g_free(wav);
         check("REC key off again", !p.recording() && label(p.k_rec.value) == "OFF"
                                        && p.recording_path.find("14077.000kHz-CW.wav") != std::string::npos);
         p.cycle_zoom();                   // from 8 times, round to the whole span
         p.set_wf_sens(1);
         check("zoom out", p.scope->zoom == 1 && p.scope->rate == 192000 && label(p.k_zoom.value) == "x1"
                               && p.scope->wf_range == 60);
     }},
    {300, [](Panel &p) {
         check("peak hold above trace", [&] {
             if (!p.scope->peak_hold || !p.scope->peak || !p.scope->db)
                 return false;
             for (int i = 0; i < BINS; ++i)
                 if ((*p.scope->peak)[i] < (*p.scope->db)[i])
                     return false;
             return true;
         }());
         check("radio follows VFO", p.radio->rx_freq == 14'077'000 && p.radio->tx_freq == 14'077'000);
         p.select_band("40");
         p.select_band("20");
         check("band stack recall", vfo_freq(p) == 14'077'000 && p.vfo_mode() == Mode::CW);
         p.copy_vfo();
         p.swap_vfo();
         p.set_mode(Mode::USB);
         p.set_freq(14'200'000);
         check("VFO B", p.cfg["cur"].integer() == 1 && p.cfg["vfo"][size_t(0)]["freq"].integer() == 14'077'000);
         p.select_band("6");
         check("band outside the radio's range is clamped", vfo_freq(p) == 38'400'000);
         p.set_freq(14'200'000);
         p.cycle_span();
     }},
    {1500, [](Panel &p) {
         check("span change", p.radio->rate == 384000 && p.rx.rate == 384000 && p.scope->live);
         p.set_tx(true, true);
     }},
    {800, [](Panel &p) {
         const std::vector<double> &db = *p.scope->db;
         size_t at = 0;
         for (size_t i = 0; i < db.size(); ++i)
             if (db[i] > db[at])
                 at = i;
         std::printf("     carrier %.1f dBFS at bin %zu\n", db[at], at);
         check("TUNE carrier on scope", p.radio->mox && at >= 511 && at <= 513 && db[at] > -26 && db[at] < -17);
         check("TX indication",
               std::string(gtk_label_get_label(GTK_LABEL(p.b_trx))) == "TX" && p.muted);
         // PWR 25 %: drive 64 / 255 of a carrier at 0.9 of full scale
         const std::optional<Meter::Drive> d = p.meter->drive;
         if (d)
             std::printf("     DRV %.3f (held %.3f), ALC %.1f dB, %s\n", d->drv, d->drv_peak, d->alc_db,
                         d->text.value_or("no sensors").c_str());
         check("TX meter: DRV and ALC bars for a carrier",
               d && std::fabs(d->drv - 0.9 * 64 / 255) < 0.01 && d->alc_db == 0.0);
         check("TX meter: the radio's power sensors read", d && d->text && d->text->rfind("FWD 5%", 0) == 0);
         check("TX monitor: the carrier in the middle", [&] {
             if (!p.txscope->live || !p.txscope->db || !gtk_widget_get_visible(p.txscope->widget))
                 return false;
             const std::vector<double> &t = *p.txscope->db;
             const size_t mid = TxScope::COLS / 2;
             const double centre = std::max(t[mid - 1], t[mid]);
             std::printf("     TX monitor: %.1f dBFS at the carrier, %.1f dBFS 3 kHz off\n", centre, t[mid + 60]);
             return centre > -3 && t[mid + 60] < centre - 40;
         }());
         key(p, "Escape");
     }},
    {500, [](Panel &p) {
         check("back to receive", !p.radio->mox && !p.tx_on && !p.muted);
         check("TX meter: S-meter again", !p.meter->drive && !p.txscope->live);
         // split: listen on 14.200, transmit 20 kHz up on the other VFO
         p.set_other_freq(14'220'000);
         p.toggle_split();
         check("split: radio receives on this VFO and transmits on the other",
               p.radio->rx_freq == 14'200'000 && p.radio->tx_freq == 14'220'000);
         check("split shown", p.scope->split && p.scope->other_mark == 20'000
                                  && gtk_widget_get_visible(p.b_split)
                                  && label(p.sub_label).rfind("TX A", 0) == 0);
         p.set_tx(true, true);
     }},
    {800, [](Panel &p) {
         // 20 kHz in 384 kHz over 1024 bins: 53 bins right of the centre
         const size_t at = peak_bin(p);
         check("split TUNE carrier on the transmit frequency", at >= 563 && at <= 567);
         check("readout shows the transmit frequency", p.freq->freq == 14'220'000);
         key(p, "Escape");
     }},
    {500, [](Panel &p) {
         check("readout back on receive", !p.tx_on && p.freq->freq == 14'200'000);
         p.toggle_split();
         check("split off", !p.split() && p.radio->tx_freq == 14'200'000 && !p.scope->split);
         p.cycle_nb();
         p.cycle_nr();
         p.cycle_nr();
         check("NB and NR keys", p.rx.nb == 1 && p.rx.nr == 2 && gtk_widget_get_visible(p.b_nr)
                                     && label(p.k_nr.value) == "2");
         p.set_mode(Mode::DIGI);
         check("DIGI mode: widest data filter", p.rx.mode() == Mode::DIGI && p.scope->pass_lo == 50
                                                    && p.scope->pass_hi == 3000);
     }},
    {800, [](Panel &p) {
         check("audio still flowing with NB and NR", p.rx.level_dbfs > -130 && p.radio->streaming);
         p.cycle_nb();
         p.cycle_nb();
         p.cycle_nb();
         p.cycle_nr();
         p.cycle_nr();
         check("NB and NR off again", p.rx.nb == 0 && p.rx.nr == 0 && !gtk_widget_get_visible(p.b_nb));
         p.set_mode(Mode::USB);
         p.toggle_anf();
         check("ANF key", p.rx.anf && gtk_widget_get_visible(p.b_anf)
                              && !gtk_widget_get_sensitive(p.k_apf.button));
         check("no TONE knob outside CW", !gtk_widget_get_visible(p.sliders["sidetone"])
                                              && !gtk_widget_get_visible(p.knob_rows["sidetone"][0])
                                              && !gtk_widget_get_visible(p.knob_rows["sidetone"][2]));
         check("no PITCH knob outside CW", !gtk_widget_get_visible(p.sliders["cw_pitch"])
                                               && !gtk_widget_get_visible(p.knob_rows["cw_pitch"][0])
                                               && !gtk_widget_get_visible(p.knob_rows["cw_pitch"][2]));
         p.set_mode(Mode::CW);
         check("ANF stands aside in CW", !gtk_widget_get_visible(p.b_anf)
                                             && !gtk_widget_get_sensitive(p.k_anf.button)
                                             && gtk_widget_get_sensitive(p.k_spot.button)
                                             && p.scope->cw_pitch == 600);
         p.toggle_anf();
         p.cycle_apf();
         p.cycle_apf();
         check("APF key", p.rx.apf == 2 && gtk_widget_get_visible(p.b_apf)
                              && label(p.k_apf.value) == "30 Hz");
         {
             GtkRange *pk = GTK_RANGE(p.sliders["cw_pitch"]);
             GtkWidget *val = p.knob_rows["cw_pitch"][2];
             check("PITCH knob there in CW, at 600 Hz",
                   gtk_range_get_value(pk) == 600 && label(val) == "600 Hz"
                       && gtk_widget_get_visible(GTK_WIDGET(pk))
                       && gtk_widget_get_visible(p.knob_rows["cw_pitch"][0]));
             gtk_range_set_value(pk, 650);
             check("PITCH knob sets the pitch and the sidetone's frequency",
                   p.rx.cw_pitch == 650 && p.tone.pitch == 650 && p.scope->cw_pitch == 650
                       && label(val) == "650 Hz" && p.cfg["cw_pitch"].integer() == 650);
             gtk_range_set_value(pk, 713);
             check("PITCH knob lands on 10 Hz steps", p.rx.cw_pitch == 710 && label(val) == "710 Hz"
                                                          && gtk_range_get_value(pk) == 710);
             gtk_range_set_value(pk, 5000);
             check("PITCH knob stops at 1000 Hz", p.rx.cw_pitch == 1000 && p.tone.pitch == 1000);
             gtk_range_set_value(pk, 0);
             check("PITCH knob stops at 300 Hz", p.rx.cw_pitch == 300 && p.tone.pitch == 300);
             p.set_cw_pitch(600);
             check("PITCH knob follows the pitch", gtk_range_get_value(pk) == 600 && label(val) == "600 Hz");
         }
         {
             GtkRange *st = GTK_RANGE(p.sliders["sidetone"]);
             GtkWidget *val = p.knob_rows["sidetone"][2];
             check("TONE knob there in CW, at the sidetone's level and pitch",
                   p.display.sidetone == 40 && p.tone.pitch == 600 && gtk_range_get_value(st) == 40
                       && label(val) == "40" && gtk_widget_get_visible(GTK_WIDGET(st))
                       && gtk_widget_get_visible(p.knob_rows["sidetone"][0]));
             gtk_range_set_value(st, 50);
             check("TONE knob sets the sidetone", p.display.sidetone == 50 && label(val) == "50"
                                                      && p.cfg["sidetone"].integer() == 50);
             gtk_range_set_value(st, 0);
             check("TONE knob to OFF", p.tone.level == 0.0f && label(val) == "OFF");
             p.set_sidetone(25);
             check("TONE knob follows the level", gtk_range_get_value(st) == 25 && label(val) == "25"
                                                      && p.tone.level > 0.0f);
             p.set_sidetone(40);
         }
         p.toggle_floor();
         check("FLOOR HOLD", !p.scope->auto_floor && label(p.k_floor.value) == "HOLD");
         held_floor = p.scope->floor;
         p.set_freq(14'030'000);
     }},
    {1500, [](Panel &p) {
         check("floor held across a retune", p.scope->floor == held_floor);
         p.toggle_floor();
         check("FLOOR AUTO", p.scope->auto_floor && label(p.k_floor.value) == "AUTO");
         // the simulated band has CW stations on a 500 Hz grid, each up to 100 Hz off it
         const std::optional<double> moved = p.zero_beat(14'030'000.0, 1500);
         std::printf("     zero-beat onto a station: %+.0f Hz to %lld\n", moved.value_or(0.0),
                     static_cast<long long>(vfo_freq(p)));
         check("zero-beat finds a CW station", moved.has_value() && vfo_freq(p) != 14'030'000);
     }},
    {1500, [](Panel &p) {
         const std::optional<double> again = p.zero_beat();
         std::printf("     zero-beat again: %+.0f Hz\n", again.value_or(1e9));
         check("zero-beat lands on the signal (a second SPOT moves < 5 Hz)",
               again && std::fabs(*again) < 5 && p.scope->floor > -200);
         p.cycle_apf();
         p.cycle_apf();
         check("APF off", p.rx.apf == 0 && !gtk_widget_get_visible(p.b_apf));
         p.set_mode(Mode::USB);

         // each band keeps its own RF gain
         GtkRange *rf = GTK_RANGE(p.sliders["rf_gain"]);
         p.select_band("20");
         gtk_range_set_value(rf, 10);
         p.select_band("40");
         gtk_range_set_value(rf, -6);
         check("per-band RF gain: 40 m set on its own",
               p.cfg["rf_gain"].integer() == -6 && p.radio->rf_gain == -6 && label(p.b_gain) == "ATT 6 dB");
         p.select_band("20");
         check("per-band RF gain: 20 m's comes back", p.cfg["rf_gain"].integer() == 10 && p.radio->rf_gain == 10
                                                          && gtk_range_get_value(rf) == 10);
         p.set_freq(7'150'000);
         check("per-band RF gain: any way onto the band", p.radio->rf_gain == -6);
         p.select_band("20");

         // transverters: the radio tunes the IF, everything else shows RF
         check("transverter with its IF out of reach refused",
               !p.set_transverters({Xvtr{"2m", 144'000'000, 148'000'000, 100'000'000, true}}).empty());
         check("transverter named like an HF band refused",
               !p.set_transverters({Xvtr{"6", 50'000'000, 54'000'000, 22'000'000, true}}).empty());
         check("transverters stored",
               p.set_transverters({Xvtr{"2m", 144'000'000, 148'000'000, 116'000'000, true},
                                   Xvtr{"70cm", 432'000'000, 434'000'000, 404'000'000, false}})
                   .empty() && p.xvtr_keys.size() == 2);
         p.select_band("2m");
         check("2 m through the transverter: radio on the IF",
               vfo_freq(p) == 144'200'000 && p.radio->rx_freq == 28'200'000 && p.radio->tx_freq == 28'200'000);
         check("2 m: readout, scope and badge show RF",
               p.freq->freq == 144'200'000 && p.scope->center == 144'200'000 - p.scope->mark
                   && gtk_widget_get_visible(p.b_xvtr) && fmt_freq(144'200'000) == "144.200.000"
                   && gtk_widget_has_css_class(p.xvtr_keys[0].second.button, "on"));
         p.set_freq(150'000'000);
         check("tuning stops at the transverter's band edge", vfo_freq(p) == 148'000'000);
         p.select_band("70cm");
         p.set_tx(true, true);
         check("a receive-only transverter does not transmit", !p.tx_on && !p.radio->mox
                                                                     && p.radio->rx_freq == 28'200'000);
         p.select_band("20");
         check("back on HF: no transverter", vfo_freq(p) < 30'000'000 && p.radio->rx_freq == vfo_freq(p)
                                                 && !gtk_widget_get_visible(p.b_xvtr));

         // spots: flags on the scope; a click tunes, in the spot's mode
         spots::Spot cw;
         cw.call = "JA1ABC";
         cw.freq = 14'030'000;
         cw.mode = Mode::CW;
         cw.time = g_get_real_time() / 1000000;
         spots::Spot park = cw;
         park.call = "K4SWL";
         park.freq = 14'074'000;
         park.mode = Mode::DIGI;
         park.ref = "US-1234";
         park.pota = true;
         p.on_spots({park}, true);
         p.on_spots({cw}, false);
         check("spots on the scope", p.scope->spots.size() == 2 && p.spot_list.size() == 2);
         const size_t ja = p.spot_list[0].call == "JA1ABC" ? 0 : 1;
         p.scope->on_spot(ja);
         check("a spot clicked tunes to it, in its mode", vfo_freq(p) == 14'030'000 && p.vfo_mode() == Mode::CW);
     }},
    // ---- squelch, RIT / XIT, the second receiver, the compressor and the voice message
    {300, [](Panel &p) {
         p.set_zoom(1);
         p.set_mode(Mode::USB);
         p.set_freq(14'600'000);            // between the 20 m band and the 19 m broadcasters: noise
         p.set_squelch(2);
         check("SQL key and badge", p.display.squelch_live && label(p.k_sql.value) == "2"
                                        && gtk_widget_get_visible(p.b_sql) && label(p.b_sql) == "SQL2");
     }},
    {1500, [](Panel &p) {
         std::printf("     squelch at %.1f dBFS, the passband at %.1f\n", p.rx.squelch.load(),
                     p.rx.level_dbfs.load());
         check("squelch: shut on an empty frequency", p.now.squelched && p.rx.squelched
                                                          && gtk_widget_has_css_class(p.b_sql, "off"));
         p.set_mode(Mode::DIGI);
         check("squelch: not in DIGI", !p.display.squelch_live && !gtk_widget_get_visible(p.b_sql));
         p.set_mode(Mode::AM);
         p.set_freq(15'400'000);            // broadcasters every 5 kHz
     }},
    {1200, [](Panel &p) {
         const size_t at = peak_bin(p);
         const double hz = double(p.scope->center) + (double(at) + 0.5 - 512) * p.scope->rate / 1024.0;
         p.set_freq(std::round(hz / 5000) * 5000);
     }},
    {1200, [](Panel &p) {
         std::printf("     on a broadcaster at %lld: squelch at %.1f dBFS, the passband at %.1f\n",
                     static_cast<long long>(vfo_freq(p)), p.rx.squelch.load(), p.rx.level_dbfs.load());
         check("squelch: open on a station", !p.now.squelched && !p.rx.squelched
                                                 && !gtk_widget_has_css_class(p.b_sql, "off"));
         p.set_squelch(0);
         check("squelch off", p.rx.squelch.load() < -500 || !p.display.squelch_live);

         // the second receiver: the other VFO on the broadcaster, this one 20 kHz down in USB
         const int64_t station = vfo_freq(p);
         p.copy_vfo();                      // the other VFO: the station, in AM
         p.set_mode(Mode::USB);
         p.set_freq(double(station - 22'300));
         check("SUB RX: off to begin with", !p.display.sub && !p.sub_out_ && !gtk_widget_get_visible(p.b_sub));
         p.toggle_sub();
         check("SUB RX: on, the other VFO in reach, an ear each",
               p.display.sub && p.display.sub_live && p.sub_out_ && p.audio && gtk_widget_get_visible(p.b_sub)
                   && !gtk_widget_has_css_class(p.b_sub, "off") && gtk_widget_has_css_class(p.k_sub.button, "on")
                   && p.sub_rx.mode() == Mode::AM && p.sub_rx.offset.load() == 22'300);
     }},
    {1000, [](Panel &p) {
         std::printf("     this receiver %.1f dBFS, the second one %.1f\n", p.rx.level_dbfs.load(),
                     p.sub_rx.level_dbfs.load());
         check("SUB RX: it hears the station this receiver is not on",
               p.sub_rx.rate == p.rx.rate && p.sub_rx.level_dbfs > p.rx.level_dbfs + 10);
         p.set_other_freq(7'100'000);
         check("SUB RX: the other VFO out of the span, it waits", p.display.sub && !p.display.sub_live
                                                                    && gtk_widget_has_css_class(p.b_sub, "off"));
         p.toggle_sub();
         check("SUB RX: off again", !p.display.sub && !p.sub_out_ && p.audio);

         // RIT: the receiver off the dial, the radio where it was
         p.set_freq(14'600'000);
         p.set_rit(350);
         check("RIT: an offset alone moves nothing", p.rx.offset.load() == 0 && p.scope->pass_lo == 200
                                                       && !gtk_widget_get_visible(p.b_rit));
         p.toggle_rit();
         check("RIT: the receiver and its passband move, the radio and the dial do not",
               p.rx.offset.load() == 350 && p.scope->pass_lo == 550 && p.scope->pass_hi == 2950
                   && p.radio->rx_freq == 14'600'000 && p.radio->tx_freq == 14'600'000
                   && vfo_freq(p) == 14'600'000 && label(p.k_rit.value) == "+350 Hz");
         p.scope->on_passband(550, 2850, false);        // dragged where it is drawn
         check("RIT: the passband dragged where it is drawn", p.display.lo == 200 && p.display.hi == 2500);
         p.scope->on_passband_reset();
         p.toggle_xit();
         check("XIT: the transmitter moves too", p.radio->tx_freq == 14'600'350 && label(p.k_xit.value) == "+350 Hz"
                                                     && gtk_widget_get_visible(p.b_xit));
         p.toggle_rit();
         p.set_rit(3000);
         check("XIT alone: the receiver back on the dial", p.rx.offset.load() == 0 && p.scope->pass_lo == 200
                                                             && p.radio->tx_freq == 14'603'000);
         rig_client.run("j\nz\nJ 120\nj\nu RIT\nZ 0\nz\nl SQL\nL COMP 0.67\nl COMP\nu COMP\nJ 20000\nq\n");
     }},
    {600, [](Panel &p) {
         rig_client.thread.join();
         const std::string want = "0\n3000\nRPRT 0\n120\n1\nRPRT 0\n0\n0.000000\nRPRT 0\n0.666667\n1\nRPRT -1\nRPRT 0\n";
         check("rigctld: RIT, XIT, SQL and COMP", rig_client.reply == want);
         if (rig_client.reply != want)
             std::printf("     got: \"%s\"\n", rig_client.reply.c_str());
         check("rigctld set the panel's RIT and compressor",
               p.display.rit_on && p.display.rit == 120 && !p.display.xit_on && p.display.comp == 2
                   && p.display.comp_live && gtk_widget_get_visible(p.b_comp) && label(p.k_comp.value) == "2");
         p.toggle_rit();
         p.set_rit(0);
         p.set_comp(0);
         p.set_xit_on(true);
         p.set_rit(3000);
         p.set_tx(true, true);
     }},
    {800, [](Panel &p) {
         // 3 kHz in 384 kHz over 1024 bins: 8 bins right of the centre
         const size_t at = peak_bin(p);
         check("XIT: the carrier 3 kHz up, the readout with it", at >= 519 && at <= 521 && p.freq->freq == 14'603'000);
         key(p, "Escape");
         p.set_xit_on(false);
         p.set_rit(0);

         // the voice message: recorded from the "microphone" (a 1 kHz tone), then sent
         check("voice: none yet", p.voice_seconds() == 0 && label(p.k_vrec.value) == "NONE");
         p.voice_play();
         check("voice: nothing to send", !p.tx_on && p.display.voice == VOICE_IDLE);
         p.apply_audio_settings("fakesink", "audiotestsrc is-live=true freq=1000");
         p.voice_record();
         check("voice: recording, not transmitting",
               p.display.voice == VOICE_REC && !p.tx_on && !p.radio->mox
                   && gtk_widget_has_css_class(p.k_vrec.button, "on"));
     }},
    {1300, [](Panel &p) {
         p.voice_record();
         std::printf("     recorded %.2f s\n", p.voice_seconds());
         check("voice: recorded and kept", p.display.voice == VOICE_IDLE && p.voice_seconds() > 0.8
                                               && p.voice_seconds() < 1.8
                                               && g_file_test(p.voice_path().c_str(), G_FILE_TEST_EXISTS));
         p.cycle_comp();
         p.cycle_tx_band();
         check("COMP and TX BW keys", label(p.k_comp.value) == "1" && label(p.k_txbw.value) == "WIDE");
         p.cycle_voice_repeat();
         check("REPEAT key", p.display.voice_repeat == 3 && label(p.k_vrpt.value) == "3 s");
         p.voice_play();
         check("voice: sending", p.tx_on && p.radio->mox && p.display.voice == VOICE_PLAY
                                     && label(p.k_vplay.value) == "SENDING");
     }},
    {600, [](Panel &p) {
         // the tone 1 kHz up on the upper sideband: 2.7 bins right of the centre
         const size_t at = peak_bin(p);
         check("voice: the message on the air", p.tx_on && at >= 514 && at <= 516 && (*p.scope->db)[at] > -40);
     }},
    {1500, [](Panel &p) {
         check("voice: sent, receiving, and waiting to send it again",
               !p.tx_on && !p.radio->mox && !p.muted && p.display.voice == VOICE_WAIT
                   && label(p.k_vplay.value) == "WAITING");
     }},
    {3000, [](Panel &p) {
         check("voice: sent again after the wait", p.tx_on && p.display.voice == VOICE_PLAY);
         key(p, "Escape");
         check("voice: Escape stops it and its repeats", !p.tx_on && !p.radio->mox
                                                           && p.display.voice == VOICE_IDLE);
         while (p.display.voice_repeat)
             p.cycle_voice_repeat();
         p.set_mode(Mode::CW);
         p.voice_play();
         check("voice: not in CW", !p.tx_on && p.display.voice == VOICE_IDLE
                                       && !gtk_widget_get_sensitive(p.k_vplay.button));
         p.set_comp(0);
         p.cycle_tx_band();
         p.cycle_tx_band();
         p.apply_audio_settings("fakesink", "");
         p.set_freq(14'030'000);
     }},
    {300, [](Panel &p) {
         const int w = gtk_widget_get_width(p.scope->widget);
         const double x = (14'030'000.0 - double(p.scope->center)) / p.scope->rate * w + w / 2.0;
         const std::optional<size_t> hit = p.scope->spot_at(x + 4, Scope::HANDLE_H + 8);
         check("the spot's flag is where it is drawn", hit && p.spot_list[*hit].call == "JA1ABC");
         p.on_spots({}, true);              // the POTA feed no longer lists the park
         check("POTA spots go with the feed's list", p.spot_list.size() == 1 && p.spot_list[0].call == "JA1ABC");
         p.on_spots({}, true);
         p.spot_list.clear();
         p.set_mode(Mode::USB);
         p.cfg["qmx_start_at_radio"] = true;   // the simulated QMX is on 7.100 USB
         check("panel is elsewhere before the QMX", vfo_freq(p) != 7'100'000);
         p.start_demo("qmx");
         // the radio's frequency reaches the panel late: until it has, the
         // radio must not be sent to the panel's
         busy_loop(p, 2.0);
     }},
    {4000, [](Panel &p) {
         check("QMX: started on the radio's frequency",
               vfo_freq(p) == 7'100'000 && p.radio->rx_freq == 7'100'000 && p.vfo_mode() == Mode::USB);
         p.cfg["qmx_start_at_radio"] = false;
         check("simulated QMX streaming", p.radio && p.radio->streaming
                                              && std::string(p.radio->caps.kind) == "qmx");
         check("QMX scope is 48 kHz with the IF offset", p.scope->rate == 48000 && p.scope->mark != 0);
         {
             // the sound card's offset and hum would stand 40 dB out of the noise at the centre
             const std::vector<double> &db = *p.scope->db;
             std::vector<double> near(db.begin() + 480, db.begin() + 545);
             std::nth_element(near.begin(), near.begin() + near.size() / 2, near.end());
             const double floor = near[near.size() / 2];
             const double mid = std::max({db[511], db[512], db[513]});
             std::printf("     centre of the QMX scope %.1f dBFS, noise around it %.1f dBFS\n", mid, floor);
             check("QMX: no carrier in the middle of the scope (I/Q high-passed)", mid < floor + 10.0);
             const double low = std::min({db[511], db[512], db[513]});
             check("QMX: and no hole there either (filled with the noise beside it)", low > floor - 10.0);
         }
         check("QMX: no RF or PWR knob, no FM key",
               !gtk_widget_get_visible(p.sliders["rf_gain"]) && !gtk_widget_get_visible(p.sliders["power"])
                   && !gtk_widget_get_visible(p.knob_rows["power"][0])
                   && !gtk_widget_get_visible(p.mode_key(Mode::FM).button)
                   && gtk_widget_get_visible(p.mode_key(Mode::AM).button)
                   && gtk_widget_get_visible(p.sliders["af"]));
         // zoomed, the scope is about the dial: a QMX's is 12 kHz from the middle of its I/Q
         p.set_zoom(2);
         check("QMX zoom: the dial in the middle", p.scope->rate == 24000 && p.scope->mark == 0
                                                       && p.scope->focus == if_offset(p)
                                                       && p.scope->center == vfo_freq(p));
         p.set_zoom(1);
         p.set_freq(7'030'000);
     }},
    {700, [](Panel &p) {
         p.set_mode(Mode::DIGI);
         p.set_other_freq(7'040'000);
         p.toggle_split();
     }},
    {1200, [](Panel &p) {
         // the panel would follow the radio back to USB had it refused MD6
         check("QMX in DIGI mode", p.vfo_mode() == Mode::DIGI && p.radio->mode() == Mode::DIGI);
         check("QMX split", p.radio->rx_freq == 7'030'000 && p.radio->tx_freq == 7'040'000
                                && p.scope->other_mark == 10'000 + p.scope->mark);
         p.set_tx(true, true);
     }},
    {900, [](Panel &p) {
         // VFO B 22.7 kHz above the CW LO: bin 512 + 22700 / 48000 * 1024; on VFO A it would be 783
         const size_t at = peak_bin(p);
         check("QMX split TUNE goes out on VFO B (FT2)", at >= 990 && at <= 1002);
         key(p, "Escape");
     }},
    {600, [](Panel &p) {
         check("QMX back to receive", !p.tx_on && !p.radio->mox);
         // RIT is the receiver's here, on a QMX as well; XIT is not offered
         const int64_t qmx_rx = p.radio->rx_freq, qmx_tx = p.radio->tx_freq;
         p.set_rit(200);
         p.set_rit_on(true);
         check("QMX: RIT in the receiver, no XIT key",
               p.rx.offset.load() == if_offset(p) + 200 && p.radio->rx_freq == qmx_rx && p.radio->tx_freq == qmx_tx
                   && p.display.rit_on && p.display.rx_shift == 200 && !gtk_widget_get_visible(p.k_xit.button)
                   && !gtk_widget_get_visible(p.k_comp.button));
         p.set_xit_on(true);
         check("QMX: XIT asked for does nothing", !p.display.xit_on && p.radio->tx_freq == qmx_tx);
         p.set_xit_on(false);
         p.set_rit_on(false);
         p.set_rit(0);
         kill(p.sim, SIGUSR2);             // split off at the radio itself
     }},
    {600, [](Panel &p) {
         check("split off at the radio: off on the panel", !p.split() && !p.radio->split
                                                               && p.radio->tx_freq == 7'030'000 && !p.scope->split);
         kill(p.sim, SIGUSR2);             // and on again: VFO B is still on 7.040
     }},
    {600, [](Panel &p) {
         check("split on at the radio: on on the panel", p.split() && p.radio->split
                                                             && p.radio->tx_freq == 7'040'000 && p.scope->split);
         p.set_other_freq(7'030'000);      // both VFOs on one frequency: split all the same
     }},
    {600, [](Panel &p) {
         ask_qmx(p, "SP");
     }},
    {300, [](Panel &p) {
         check("split with VFO B on VFO A's frequency: the radio is in split", qmx_said == 1);
         p.toggle_split();
     }},
    {600, [](Panel &p) {
         check("split off on the panel", !p.split() && !p.radio->split);
         ask_qmx(p, "SP");
     }},
    {300, [](Panel &p) {
         check("split off on the panel: off at the radio", qmx_said == 0);
         at_radio(p, "FB7045000;FT1;");    // VFO B chosen at the radio itself
     }},
    {700, [](Panel &p) {
         check("VFO B at the radio: the panel is on VFO B, VFO A as it was",
               p.cfg["cur"].integer() == 1 && vfo_freq(p) == 7'045'000 && p.other_vfo()["freq"].integer() == 7'030'000
                   && p.radio->rx_freq == 7'045'000 && p.radio->tx_freq == 7'045'000 && !p.radio->radio_leads);
         check("VFO B at the radio: the mode stays", p.vfo_mode() == Mode::DIGI && p.radio->mode() == Mode::DIGI);
         p.set_freq(7'046'000);            // tuned from the panel: the radio's VFO B moves
     }},
    {600, [](Panel &p) {
         ask_qmx(p, "FB");
     }},
    {300, [](Panel &p) {
         check("on VFO B: tuning from the panel moves the radio's VFO B", qmx_said == 7'046'000);
         ask_qmx(p, "FA");
     }},
    {300, [](Panel &p) {
         check("on VFO B: the radio's VFO A is left alone", qmx_said == 7'030'000);
         at_radio(p, "FT0;");              // and back to VFO A at the radio
     }},
    {700, [](Panel &p) {
         check("VFO A at the radio: the panel is on VFO A, VFO B as it was",
               p.cfg["cur"].integer() == 0 && vfo_freq(p) == 7'030'000 && p.other_vfo()["freq"].integer() == 7'046'000
                   && p.radio->rx_freq == 7'030'000);
         at_radio(p, "FT1;");
     }},
    {700, [](Panel &p) {
         p.toggle_split();                 // split from the panel with the radio on VFO B
     }},
    {700, [](Panel &p) {
         check("split from VFO B: panel receives on B, transmits on A",
               p.split() && p.cfg["cur"].integer() == 1 && p.radio->rx_freq == 7'046'000
                   && p.radio->tx_freq == 7'030'000);
         ask_qmx(p, "FA");
     }},
    {300, [](Panel &p) {
         check("split from VFO B: the radio receives on its VFO A", qmx_said == 7'046'000);
         ask_qmx(p, "FB");
     }},
    {300, [](Panel &p) {
         check("split from VFO B: the radio transmits on its VFO B", qmx_said == 7'030'000);
         ask_qmx(p, "SP");
     }},
    {300, [](Panel &p) {
         check("split from VFO B: the radio is in split, the panel still on B",
               qmx_said == 1 && p.split() && p.cfg["cur"].integer() == 1);
         at_radio(p, "ZZFT1;");            // the radio loses the next FT: split off does not arrive
         p.toggle_split();
     }},
    {1500, [](Panel &p) {
         check("split off on the panel", !p.split() && !p.radio->split);
         ask_qmx(p, "SP");
     }},
    {300, [](Panel &p) {
         check("split off lost by the radio: sent again, the radio is in simplex", qmx_said == 0);
         ask_qmx(p, "FR");
     }},
    {300, [](Panel &p) {
         check("split off from VFO B: the radio is on its VFO B again", qmx_said == 1);
         ask_qmx(p, "FB");
     }},
    {300, [](Panel &p) {
         check("split off from VFO B: its VFO B is the panel's", qmx_said == 7'046'000);
         ask_qmx(p, "FA");
     }},
    {300, [](Panel &p) {
         check("split off from VFO B: its VFO A is the panel's", qmx_said == 7'030'000);
         at_radio(p, "FB7050000;");        // tuned at the radio, on its VFO B
     }},
    {700, [](Panel &p) {
         check("tuned at the radio on VFO B: the panel's VFO B follows, VFO A as it was",
               p.cfg["cur"].integer() == 1 && vfo_freq(p) == 7'050'000 && p.other_vfo()["freq"].integer() == 7'030'000);
         // ---- A/B on the panel is A/B at the radio
         p.swap_vfo();
     }},
    {600, [](Panel &p) {
         check("A/B on the panel: on VFO A", p.cfg["cur"].integer() == 0 && vfo_freq(p) == 7'030'000
                                                 && p.radio->rx_freq == 7'030'000 && p.radio->tx_freq == 7'030'000);
         ask_qmx(p, "FR");
     }},
    {300, [](Panel &p) {
         check("A/B on the panel: the radio is on its VFO A", qmx_said == 0);
         ask_qmx(p, "IF");
     }},
    {300, [](Panel &p) {
         check("A/B on the panel: the radio receives where its VFO A was, not moved", qmx_said == 7'030'000);
         ask_qmx(p, "FB");
     }},
    {300, [](Panel &p) {
         check("A/B on the panel: the radio's VFO B is left where it was", qmx_said == 7'050'000);
         p.set_other_freq(7'052'000);      // the other VFO tuned from the panel
     }},
    {600, [](Panel &p) {
         ask_qmx(p, "FB");
     }},
    {300, [](Panel &p) {
         check("the other VFO tuned on the panel: the radio's VFO B goes there", qmx_said == 7'052'000);
         p.swap_vfo();
     }},
    {600, [](Panel &p) {
         check("A/B again: on VFO B", p.cfg["cur"].integer() == 1 && vfo_freq(p) == 7'052'000
                                          && p.radio->rx_freq == 7'052'000 && !p.split());
         ask_qmx(p, "FR");
     }},
    {300, [](Panel &p) {
         check("A/B again: the radio is on its VFO B", qmx_said == 1);
         ask_qmx(p, "IF");
     }},
    {300, [](Panel &p) {
         check("A/B again: the radio receives on 7.052", qmx_said == 7'052'000);
         ask_qmx(p, "FA");
     }},
    {300, [](Panel &p) {
         check("A/B again: the radio's VFO A is left where it was", qmx_said == 7'030'000);
         at_radio(p, "ZZFT1;");            // the radio loses the next FT: A/B does not arrive
         p.swap_vfo();
     }},
    {1500, [](Panel &p) {
         ask_qmx(p, "FR");
     }},
    {300, [](Panel &p) {
         check("A/B lost by the radio: sent again, the radio is on its VFO A",
               qmx_said == 0 && p.cfg["cur"].integer() == 0 && vfo_freq(p) == 7'030'000);
         p.copy_vfo();                     // A=B
     }},
    {600, [](Panel &p) {
         ask_qmx(p, "FB");
     }},
    {300, [](Panel &p) {
         check("A=B on the panel: the radio's VFO B is on VFO A's frequency", qmx_said == 7'030'000);
         p.set_other_freq(7'050'000);
         at_radio(p, "FT1;");              // and the radio is switched to its VFO B
     }},
    {700, [](Panel &p) {
         check("VFO B at the radio again: both VFOs as the radio has them",
               p.cfg["cur"].integer() == 1 && vfo_freq(p) == 7'050'000 && p.other_vfo()["freq"].integer() == 7'030'000);
         at_radio(p, "FT0;");
     }},
    {700, [](Panel &p) {
         check("and back on VFO A", p.cfg["cur"].integer() == 0 && vfo_freq(p) == 7'030'000
                                        && p.other_vfo()["freq"].integer() == 7'050'000);
         p.set_other_freq(7'030'000);      // as it was: on VFO A, both on 7.030
         p.set_freq(7'030'000);
     }},
    {600, [](Panel &p) {
         p.set_mode(Mode::USB);
         kill(p.sim, SIGUSR1);             // key the QMX with its own PTT
     }},
    {900, [](Panel &p) {
         check("keyed at the radio: panel shows TX", p.ext_tx && label(p.b_trx) == "TX (RADIO)"
                                                         && p.meter->tx && !p.tx_on);
         check("keyed at the radio: receive audio muted", p.muted);
         check("keyed at the radio: power and SWR shown",
               p.meter->po_text && p.meter->po_text->find("4.5 W") != std::string::npos
                   && p.meter->po_text->find("SWR 1.21") != std::string::npos);
         rig_client.run("t\nq\n");      // what WSJT-X polls
     }},
    {600, [](Panel &p) {
         rig_client.thread.join();
         check("keyed at the radio: rigctld PTT reads 1", rig_client.reply == "1\nRPRT 0\n");
         kill(p.sim, SIGUSR1);
     }},
    {1200, [](Panel &p) {
         check("released at the radio: back to RX", !p.ext_tx && !p.muted && label(p.b_trx) == "RX");
         p.on_paddle(true);                // as keyer::Paddle would, but in USB
     }},
    {500, [](Panel &p) {
         check("CW key ignored outside CW mode", !p.ext_tx && !p.muted && p.tone.idle());
         p.on_paddle(false);
         p.set_mode(Mode::CW);
     }},
    {700, [](Panel &p) { p.on_paddle(true); }},
    {700, [](Panel &p) {
         // the CW LO is 12.7 kHz below the dial: bin 512 + 12700 / 48000 * 1024
         const size_t at = peak_bin(p);
         check("CW key: KD1 keys a carrier on the dial frequency", at >= 778 && at <= 788);
         check("CW key: panel shows TX", p.ext_tx && label(p.b_trx) == "TX (RADIO)" && p.muted);
         check("CW key: sidetone sounds", !p.tone.idle());
         p.on_paddle(false);
     }},
    {1500, [](Panel &p) {
         check("CW key up: back to RX after the hang time", !p.ext_tx && !p.muted && label(p.b_trx) == "RX");
         check("CW key up: sidetone ends", p.tone.idle());
         kill(p.sim, SIGUSR1);             // a key plugged into the QMX itself, in CW
     }},
    {500, [](Panel &p) {
         check("keyed at the radio in CW: sidetone sounds", p.ext_tx && !p.tone.idle());
         kill(p.sim, SIGUSR1);
     }},
    {1200, [](Panel &p) {
         check("key up at the radio: sidetone ends, back to RX", p.tone.idle() && !p.ext_tx && !p.muted);
         p.set_mode(Mode::USB);
         QmxSettings s = p.qmx_settings();
         check("CW key settings defaults", s.keyer_port.empty() && s.keyer_mode == keyer::Mode::IAMBIC_B
                                               && s.keyer_wpm == 20 && !p.paddle);
         s.keyer_port = "/dev/rigface-no-such-port";
         s.keyer_wpm = 25;
         p.apply_qmx_settings(s);
         check("CW key on a missing port reported",
               !p.paddle && p.paddle_error.find("no-such-port") != std::string::npos
                   && p.cfg["keyer_wpm"].num() == 25);
         s.keyer_port.clear();
         p.apply_qmx_settings(s);
         check("CW key turned off", !p.paddle && p.paddle_error.empty());
         check("no S-meter calibration on a level just retuned", !p.calibrate_smeter());
     }},
    {1200, [](Panel &p) {
         const std::optional<double> cal = p.calibrate_smeter();
         check("S-meter calibration stored", cal && p.cfg["qmx_smeter_cal"].num() == *cal
                                                 && p.radio->caps.smeter_cal == *cal);
     }},
    {100, [](Panel &p) { meter_readings.push_back(p.meter->dbm); }},
    {100, [](Panel &p) { meter_readings.push_back(p.meter->dbm); }},
    {100, [](Panel &p) { meter_readings.push_back(p.meter->dbm); }},
    {100, [](Panel &p) { meter_readings.push_back(p.meter->dbm); }},
    {100, [](Panel &p) { meter_readings.push_back(p.meter->dbm); }},
    {100, [](Panel &p) { meter_readings.push_back(p.meter->dbm); }},
    {100, [](Panel &p) { meter_readings.push_back(p.meter->dbm); }},
    {100, [](Panel &p) { meter_readings.push_back(p.meter->dbm); }},
    {100, [](Panel &p) { meter_readings.push_back(p.meter->dbm); }},
    {100, [](Panel &p) {
         meter_readings.push_back(p.meter->dbm);
         std::sort(meter_readings.begin(), meter_readings.end());
         const double median = meter_readings[meter_readings.size() / 2];
         std::printf("     meter %.1f dBm (median of 1 s) after calibrating to S9\n", median);
         check("S-meter reads S9 after calibration", std::fabs(median - S9_DBM) < 4.0);
     }},
    {300, [](Panel &p) {
         check("QMX status from IF;", p.qmx_radio() && !p.qmx_radio()->rit_on
                                          && !gtk_widget_get_visible(p.b_rit));
         base_offset = p.radio->if_offset;
         at_radio(p, "RT1;RU200;");        // RIT turned on at the radio
     }},
    {1000, [](Panel &p) {
         const std::shared_ptr<QmxRadio> q = p.qmx_radio();
         check("RIT at the radio shown", q->rit_on && q->rit == 200 && gtk_widget_get_visible(p.b_rit)
                                             && label(p.b_rit) == "RIT +200");
         check("receiver follows the RIT (LO from PL)", p.radio->if_offset == base_offset - 200);
         at_radio(p, "RC;RT0;ZZSWR1;");    // RIT off, and a high-SWR trip
     }},
    {1600, [](Panel &p) {
         check("RIT off again", !p.qmx_radio()->rit_on && !gtk_widget_get_visible(p.b_rit)
                                    && p.radio->if_offset == base_offset);
         check("SWR protection banner", gtk_widget_get_visible(p.swr_bar) && p.qmx_radio()->swr_locked);
         p.reset_swr();
     }},
    {1600, [](Panel &p) {
         check("SWR protection reset (SR0;)", !gtk_widget_get_visible(p.swr_bar) && !p.qmx_radio()->swr_locked);
         check("CW memory keys hidden outside CW", !gtk_widget_get_visible(p.cw_row));
         p.set_mode(Mode::CW);
         check("CW memory keys shown in CW", gtk_widget_get_visible(p.cw_row));
         check("CW memory needs a callsign", !p.send_cw_memory(0) && !p.cw_error.empty());
         p.cfg["cw_call"] = "K1ABC";
         check("CW memory text", p.cw_memory_text(0) == "CQ CQ DE K1ABC K1ABC K"
                                     && label(p.cw_keys[1].value) == "CQ POTA");
         p.set_cw_wpm(40);
     }},
    {600, [](Panel &p) {
         p.qmx_radio()->post([](QmxRadio::Cat &cat) {
             ks_reply = cat.query("KS").value_or("none");
             return false;
         });
     }},
    {400, [](Panel &p) {
         check("CW speed sent to the QMX (KS)", ks_reply == "040" && label(p.k_wpm.value) == "40");
         key(p, "F4");                     // AGN?: 1.2 s at 40 WPM
     }},
    {700, [](Panel &p) {
         check("CW memory sending (KY)", p.qmx_radio()->cw_sending && p.ext_tx
                                             && gtk_widget_has_css_class(p.cw_keys[3].button, "on"));
     }},
    {2200, [](Panel &p) {
         check("CW memory done", !p.qmx_radio()->cw_sending && !p.ext_tx
                                     && !gtk_widget_has_css_class(p.cw_keys[3].button, "on"));
         p.send_cw_memory(0);
     }},
    {700, [](Panel &p) {
         check("long CW memory sending", p.qmx_radio()->cw_sending && p.ext_tx);
         check("CW memory: sidetone sends it too", !p.tone.idle());
         key(p, "Escape");
     }},
    {1800, [](Panel &p) {
         // the radio finishes the word it has (nothing stops KY), then TX hangs 0.5 s;
         // the whole message would take 6.6 s
         check("Esc stops CW memory after the word", !p.qmx_radio()->cw_sending && !p.ext_tx);
         p.set_cw_radio_memories(true);    // the messages stored in the radio instead
     }},
    {1500, [](Panel &p) {
         check("radio's CW messages on the keys", p.cw_memory_text(0) == "CQ CQ DE N0CALL N0CALL K"
                                                      && p.cw_memory_text(1) == "TU 73"
                                                      && label(p.cw_keys[1].value) == "TU 73"
                                                      && gtk_widget_get_sensitive(p.cw_keys[1].button)
                                                      && !gtk_widget_get_sensitive(p.cw_keys[2].button)
                                                      && p.cw_error.empty());
         check("an empty key sends nothing", !p.send_cw_memory(2));
         check("radio's CW message sent", p.send_cw_memory(1));
     }},
    {2600, [](Panel &p) {
         check("radio's CW message done", !p.qmx_radio()->cw_sending && !p.ext_tx);
         p.set_cw_radio_memories(false);
         check("the panel's own memories again", p.cw_memory_text(0) == "CQ CQ DE K1ABC K1ABC K"
                                                     && gtk_widget_get_sensitive(p.cw_keys[2].button));
         p.set_mode(Mode::USB);
         check("CW memories only in CW", !p.send_cw_memory(3) && !gtk_widget_get_visible(p.cw_row));
         p.read_qmx_menu([](bool ok) { menu_read = ok; });
     }},
    {2500, [](Panel &p) {
         const qmx::MenuItem *mode = menu_item(p, "Keyer mode");
         const qmx::MenuItem *thr = menu_item(p, "Threshold S");
         check("QMX menu read (MM / ML)", menu_read && mode && mode->value == "IAMBIC A"
                                              && mode->choices.size() == 4 && thr && thr->value == "4"
                                              && menu_item(p, "Band config.")
                                              && menu_item(p, "Band config.")->columns == 16);
         if (!mode || !thr)
             return;
         p.write_qmx_menu({{*mode, "IAMBIC B"}, {*thr, "99"}},
                          [](std::map<std::string, std::string> v, std::vector<std::string> r) {
                              menu_written = true;
                              menu_values = v;
                              menu_refused = r;
                          });
     }},
    {800, [](Panel &p) {
         const qmx::MenuItem *mode = menu_item(p, "Keyer mode");
         check("QMX menu written, bad value refused",
               menu_written && mode && mode->value == "IAMBIC B" && menu_refused.size() == 1
                   && menu_values[menu_item(p, "Threshold S")->path] == "4");
         p.show_qmx_menu();
     }},
    {2500, [](Panel &p) {
         check("QMX menu window lists the settings", p.settings_win != nullptr);
         if (p.settings_win)
             gtk_window_destroy(GTK_WINDOW(p.settings_win));
         p.show_cw_memories();
         check("CW memories window opens", p.settings_win != nullptr);
         if (p.settings_win)
             gtk_window_destroy(GTK_WINDOW(p.settings_win));
     }},
    {700, [](Panel &p) {
         check("QMX follows VFO", p.radio->rx_freq == 7'030'000);
         const Radio *before = p.radio.get();
         QmxSettings s = p.qmx_settings();
         check("QMX settings defaults", s.port.empty() && s.usb_tx_audio && !s.iq_swap && !s.key_prompt);
         s.key_prompt = true;
         s.iq_swap = true;
         s.smeter_cal = -30;
         s.mic_gain = 6.5;
         p.apply_qmx_settings(s);
         check("QMX settings applied live",
               p.radio.get() == before && p.rx.iq_swap && p.radio->caps.smeter_cal == -30
                   && p.qmx_radio()->key_prompt
                   && p.radio->mic_gain() == 6.5);
         check("QMX settings stored", p.cfg["qmx_iq_swap"].boolean() && p.cfg["qmx_key_prompt"].boolean() && p.qmx_settings().mic_gain == 6.5);
         s.iq_swap = false;
         p.apply_qmx_settings(s);
         p.show_qmx_settings();
         check("QMX settings window opens", p.settings_win != nullptr);
     }},
    {2500, [](Panel &p) {
         check("still streaming with the window open", p.radio && p.radio->streaming);
         gtk_window_destroy(GTK_WINDOW(p.settings_win));
         check("QMX settings window closes", p.settings_win == nullptr);
         check("rigctld listening", p.rigctld && p.rigctld->running());
         // what WSJT-X does through Hamlib: tune, set the mode, key and unkey
         rig_client.run("\\chk_vfo\nF 14074000.000000\nM CW 0\nT 1\nt\nf\nm\nT 0\nq\n");
         // and a program that would use flrig, at the same time: the knobs
         check("flrig protocol listening", p.flrig_server && p.flrig_server->running());
         flrig_client.run(flrig_call("main.get_version") + flrig_call("rig.set_volume", "<i4>41</i4>")
                              + flrig_call("rig.get_volume") + flrig_call("rig.get_AB", "", true),
                          flrig_port);
     }},
    {1500, [](Panel &p) {
         rig_client.thread.join();
         const std::string want = "0\nRPRT 0\nRPRT 0\nRPRT 0\n1\n14074000\nCW\n500\nRPRT 0\nRPRT 0\n";
         check("rigctld over TCP", rig_client.reply == want);
         if (rig_client.reply != want)
             std::printf("     got: \"%s\"\n", rig_client.reply.c_str());
         check("rigctld tuned the panel",
               vfo_freq(p) == 14'074'000 && p.vfo_mode() == Mode::CW && p.radio->rx_freq == 14'074'000);
         check("rigctld PTT released", !p.tx_on && !p.radio->mox);
         check("rigctld client gone", p.rigctld->clients() == 0);
         flrig_client.thread.join();
         auto count = [](const std::string &in, const std::string &what) {
             int n = 0;
             for (size_t at = 0; (at = in.find(what, at)) != std::string::npos; at += what.size())
                 ++n;
             return n;
         };
         check("flrig over TCP: four replies",
               count(flrig_client.reply, "HTTP/1.1 200 OK\r\n") == 4
                   && count(flrig_client.reply, "</methodResponse>\r\n") == 4
                   && flrig_client.reply.find("<value>2.0.05</value>") != std::string::npos
                   && flrig_client.reply.find("<value><i4>41</i4></value>") != std::string::npos
                   && flrig_client.reply.find(p.cfg["cur"].integer() ? "<value>B</value>" : "<value>A</value>")
                          != std::string::npos);
         check("flrig set the volume, and the AF knob shows it",
               p.cfg["af"].integer() == 41 && int(gtk_range_get_value(GTK_RANGE(p.sliders["af"]))) == 41);
         check("flrig client gone", p.flrig_server->clients() == 0);

         p.apply_audio_settings("fakesink", "audiotestsrc is-live=true");
         check("audio settings stored", p.cfg["audio_sink"].str() == "fakesink"
                                            && p.cfg["audio_source"].str() == "audiotestsrc is-live=true");
         check("speaker reopened", p.audio != nullptr);
         p.show_audio_settings();
         check("audio settings window opens", p.settings_win != nullptr);
     }},
    {800, [](Panel &p) {
         check("still streaming after the audio change", p.radio && p.radio->streaming);
         gtk_window_destroy(GTK_WINDOW(p.settings_win));

         // ---- a rig behind Hamlib's rigctld: control and meters, no I/Q
         check("Hamlib: this panel's own rigctld port is refused as a radio",
               (p.connect("hamlib:127.0.0.1:" + std::to_string(rigctld_port)), !p.radio)
                   && p.status.find("own rig control") != std::string::npos);
         check("Hamlib: a pretend rigctld to connect to", far_rig.start());
         p.connect("hamlib:127.0.0.1:" + std::to_string(far_rig.port));
         check("Hamlib: connected", p.radio && std::strcmp(p.radio->caps.kind, "hamlib") == 0);
         check("Hamlib: the rig's modes and range",
               p.radio && p.radio->caps.modes == std::vector<Mode>({Mode::LSB, Mode::USB, Mode::CW, Mode::DIGI})
                   && p.radio->caps.freq_hi == 54'000'000);
     }},
    {1200, [](Panel &p) {
         check("Hamlib: streaming", p.radio && p.radio->streaming);
         check("Hamlib: the panel starts where the rig is", vfo_freq(p) == 7'030'000 && p.vfo_mode() == Mode::CW);
         check("Hamlib: nothing was sent to the rig for that", far_rig.f == 7'030'000 && far_rig.m == Mode::CW);
         check("Hamlib: the S-meter is the rig's (S9 - 12 dB)", std::fabs(p.now.dbm - (-73.0 - 12.0)) < 0.6);
         check("Hamlib: no FM or AM key, no RF or PWR knob",
               !gtk_widget_get_visible(p.mode_key(Mode::FM).button)
                   && !gtk_widget_get_visible(p.sliders["rf_gain"]) && !gtk_widget_get_visible(p.sliders["power"]));
         check("Hamlib: the rig's audio settings are offered",
               (p.show_audio_settings(), p.settings_win != nullptr));
         if (p.settings_win)
             gtk_window_destroy(GTK_WINDOW(p.settings_win));
         p.select_band("20");
         p.set_mode(Mode::DIGI);
     }},
    {700, [](Panel &p) {
         check("Hamlib: tuned at the panel, the rig follows",
               far_rig.f == vfo_freq(p) && vfo_freq(p) > 14'000'000 && far_rig.m == Mode::DIGI);
         far_rig.f = 14'033'000;                // the rig's own knob
         far_rig.m = Mode::CW;
         far_rig.db = 20.0;
     }},
    {1200, [](Panel &p) {
         check("Hamlib: tuned at the rig, the panel follows", vfo_freq(p) == 14'033'000 && p.vfo_mode() == Mode::CW);
         check("Hamlib: S9 + 20 dB", std::fabs(p.now.dbm - (-73.0 + 20.0)) < 0.6);
         p.other_vfo()["freq"] = int64_t(14'035'000);
         p.toggle_split();
     }},
    {500, [](Panel &p) {
         check("Hamlib: split, the rig transmits on the other VFO's frequency", far_rig.sp && far_rig.tf == 14'035'000);
         p.toggle_split();
         p.set_tx(true);
     }},
    {500, [](Panel &p) {
         check("Hamlib: TRANSMIT keys the rig", p.tx_on && far_rig.tx);
         check("Hamlib: split off again", !far_rig.sp);
         p.set_tx(false);
     }},
    {500, [](Panel &p) {
         check("Hamlib: and unkeys it", !far_rig.tx);
         far_rig.tx = true;                     // the rig's own PTT
     }},
    {700, [](Panel &p) {
         check("Hamlib: keyed at the rig, the panel shows transmit", p.ext_tx && !p.tx_on);
         far_rig.tx = false;
         p.set_tx(true);
     }},
    {600, [](Panel &p) {
         check("Hamlib: transmitting again", far_rig.tx);
         p.disconnect();                        // while transmitting
         far_rig.thread.join();
         check("Hamlib: disconnecting leaves the rig receiving", !far_rig.tx);
         gtk_window_close(GTK_WINDOW(p.win));
     }},
};

struct Run {
    std::unique_ptr<Panel> panel;
    size_t next = 0;
};

gboolean advance(gpointer data)
{
    auto *r = static_cast<Run *>(data);
    STEPS[r->next].run(*r->panel);
    if (++r->next < STEPS.size())
        g_timeout_add(guint(STEPS[r->next].wait_ms), advance, r);
    return G_SOURCE_REMOVE;
}

void activate(GtkApplication *app, gpointer data)
{
    auto *r = static_cast<Run *>(data);
    Args args;
    args.demo = "hpsdr";
    args.rate = 192000;
    args.audio_sink = "fakesink";
    args.rigctld_port = rigctld_port = free_tcp_port();
    do
        flrig_port = free_tcp_port();
    while (flrig_port == rigctld_port);
    args.flrig_port = flrig_port;
    r->panel = std::make_unique<Panel>(app, args);
    gtk_window_present(GTK_WINDOW(r->panel->win));
    g_timeout_add(guint(STEPS[0].wait_ms), advance, r);
}

}  // namespace

int main(int argc, char **argv)
{
    if (const std::optional<int> status = audio_devices_child(argc, argv))
        return *status;
    char dir[] = "/tmp/rigface-smoke-XXXXXX";
    if (!mkdtemp(dir))
        return 2;
    g_setenv("XDG_CONFIG_HOME", dir, TRUE);          // never touch the real settings

    // A theme that fails to load leaves switches invisible and drop-downs bare
    // (Ubuntu's Yaru did on GTK 4.22, when the dark variant was asked for the
    // new way): GTK only says so in a warning. CI runs this with GTK_THEME=Yaru.
    static int theme_errors = 0;
    g_log_set_writer_func(
        +[](GLogLevelFlags level, const GLogField *fields, gsize n, gpointer) {
            for (gsize i = 0; i < n; ++i)
                if (!std::strcmp(fields[i].key, "MESSAGE") && fields[i].length < 0
                    && std::strstr(static_cast<const char *>(fields[i].value), "Theme parser error"))
                    ++theme_errors;
            return g_log_writer_default(level, fields, n, nullptr);
        },
        nullptr, nullptr);

    Run run;
    GtkApplication *app = gtk_application_new("io.github.rigface.smoke", G_APPLICATION_NON_UNIQUE);
    g_signal_connect(app, "activate", G_CALLBACK(activate), &run);
    g_application_run(G_APPLICATION(app), 0, nullptr);
    const bool finished = run.next == STEPS.size();
    char *saved = g_build_filename(dir, "rigface", "config.json", nullptr);
    check("settings saved on close", g_file_test(saved, G_FILE_TEST_EXISTS));
    check("the desktop's theme loaded without errors", theme_errors == 0);
    g_free(saved);
    run.panel.reset();
    g_object_unref(app);
    if (!finished)
        check("ran to the end", false);
    std::printf(failures ? "FAILED: %d check(s)\n" : "gui smoke test passed\n", failures);
    return failures ? 1 : 0;
}
