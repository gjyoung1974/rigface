// The operating logic (PanelCore, src/core.h) as Kotlin sees it: the native
// half of io.github.rigface.Panel.
//
// Everything here belongs to the main thread. What the panel shows goes over
// as one JSON document (snapshot) whenever the core says it changed; the
// meter and the scope are read in numbers on every tick and every draw.
#include <algorithm>
#include <cmath>
#include <memory>

#include <android/bitmap.h>
#include <android/log.h>

#include "core.h"
#include "qmx.h"
#include "jni_util.h"
#include "scope_model.h"

using namespace rigface;
using android::jstr;
using android::str;

namespace {

/// The operating logic with the scope's data: what ScopeView draws.
class AndroidPanel : public PanelCore {
public:
    AndroidPanel(const Args &args, Post post) : PanelCore(args, std::move(post)) {}

    ScopeModel scope;
    std::vector<ScopeSpot> flags;          // spot_list, as the scope draws it
    std::vector<PlanSegment> plan;
    int plan_version = 0, flags_version = 0;   // so Kotlin fetches them only when they change
    jobject owner = nullptr;               // the Panel object
    jmethodID on_changed = nullptr, on_scope = nullptr;

    void changed() { android::env()->CallVoidMethod(owner, on_changed); }
    void scope_changed() { android::env()->CallVoidMethod(owner, on_scope); }

protected:
    void show() override
    {
        const Display &d = display;
        if (scope.rate != d.rate) {
            scope.rate = d.rate;
            scope.clear();
        }
        scope.avg = d.avg_weight;
        scope.auto_floor = d.floor_auto;
        scope.retune(d.freq - d.offset);
        changed();
        scope_changed();
    }
    void show_caps() override { changed(); }
    void show_spots() override
    {
        const int64_t at = unix_now();
        flags.clear();
        for (const spots::Spot &sp : spot_list)
            flags.push_back({sp.freq, sp.call, spots::describe(sp, at), sp.pota});
        ++flags_version;
        scope_changed();
    }
    void show_cw_keys() override { changed(); }
    void show_status() override { changed(); }
    void transverters_changed() override
    {
        plan = band_plan();
        ++plan_version;
        changed();
        scope_changed();
    }
    void on_spectrum(const std::vector<float> &power) override
    {
        scope.push(power);
        scope_changed();
    }
    void snap_floor() override { scope.snap_floor(); }
};

std::unique_ptr<AndroidPanel> g;

Json::Array strings(const std::vector<std::string> &v)
{
    Json::Array out;
    for (const std::string &s : v)
        out.emplace_back(s);
    return out;
}

/// What the panel shows: RFPanel's properties on the iPad, here in one go.
std::string snapshot()
{
    const Display &d = g->display;
    const Caps c = g->caps();
    Json::Object o;
    o["mode"] = mode_name(d.mode);
    std::vector<std::string> modes;
    for (Mode m : MODES)
        if (c.has_mode(m))
            modes.push_back(mode_name(m));
    o["modes"] = strings(modes);
    Json::Array bands;
    auto band = [&](const std::string &name, bool xvtr) {
        bands.push_back(Json::Object{{"name", name}, {"usable", g->band_usable(name)}, {"xvtr", xvtr}});
    };
    for (const BandKey &b : hf_bands())
        band(b.name, false);
    for (const Xvtr &x : g->transverters())
        band(x.name, true);
    o["bands"] = bands;
    o["band"] = d.band;
    o["readout"] = d.readout;
    if (g->entry)                          // a frequency being typed
        o["entry"] = *g->entry;
    o["vfoB"] = d.cur == 1;
    o["split"] = d.split;
    o["otherVfo"] = fmt("%s%s  %s  %s", d.split ? "TX " : "", d.cur ? "A" : "B", fmt_freq(d.other_freq).c_str(),
                        mode_name(d.other_mode));
    o["tx"] = d.tx;
    o["txKey"] = d.tx_key;
    o["filter"] = fmt("FIL%d%s  %s", d.filter + 1, d.filter_edited ? "*" : "", fmt_width(d.lo, d.hi).c_str());
    o["agc"] = d.agc;
    o["nb"] = d.nb;
    o["nr"] = d.nr;
    o["anf"] = d.anf;
    o["anfLive"] = d.anf_live;
    o["anfUsable"] = d.mode != Mode::CW && d.mode != Mode::FM;
    o["apf"] = d.apf ? fmt("%d Hz", int(std::lround(d.pitch / dsp::apf_q(d.apf)))) : std::string("OFF");
    o["apfLive"] = d.apf_live > 0;
    o["cw"] = d.mode == Mode::CW;
    o["pitch"] = d.pitch;
    o["spot"] = d.spot;
    o["step"] = fmt_step(d.step);
    o["span"] = fmt("%d kHz", d.rate / 1000);
    o["canSpan"] = c.rates.size() > 1;
    o["peak"] = d.peak;
    o["avg"] = avg_name(d.avg);
    o["floorAuto"] = d.floor_auto;
    o["gain"] = d.rf_gain < 0 ? fmt("ATT %d dB", -d.rf_gain) : fmt("RF %+d dB", d.rf_gain);
    if (d.xvtr)
        o["xvtr"] = fmt("XVTR %s  IF %s", d.xvtr->name.c_str(), fmt_freq(d.freq - d.xvtr->lo).c_str());
    o["hasRfGain"] = c.has_rf_gain;
    o["rfGainLo"] = c.rf_gain_lo;
    o["rfGainHi"] = c.rf_gain_hi;
    o["hasDrive"] = c.has_drive;
    o["af"] = int(g->cfg["af"].integer());
    o["rfGain"] = d.rf_gain;
    o["power"] = int(g->cfg["power"].integer());
    o["cwMemories"] = d.cw_memories;
    o["cwMemoryOn"] = g->cw_memory_on();
    o["wpm"] = int(g->cfg["keyer_wpm"].integer(20));
    std::vector<std::string> labels;
    for (int n = 0; n < CW_MEMORIES; ++n)
        labels.push_back(g->cw_memory_label(n));
    o["cwLabels"] = strings(labels);
    return Json(o).dump();
}

/// What the RADIO sheet edits.
std::string settings()
{
    const QmxSettings q = g->qmx_settings();
    Json::Object o;
    o["radio"] = g->cfg["radio"].str();
    o["qmxPresent"] = !qmx::find().empty();
    o["qmxIqSwap"] = q.iq_swap;
    o["qmxTxAudio"] = q.usb_tx_audio;
    o["micGain"] = q.mic_gain;
    o["spotsPota"] = g->cfg["spots_pota"].boolean();
    o["spotsCluster"] = g->cfg["spots_cluster"].str();
    o["spotsCall"] = g->cfg["spots_call"].str();
    o["spotsAge"] = int(g->cfg["spots_age"].integer(15));
    return Json(o).dump();
}

}  // namespace

#define PANEL(ret, name, ...) \
    extern "C" JNIEXPORT ret JNICALL Java_io_github_rigface_Panel_##name([[maybe_unused]] JNIEnv *e, \
                                                                          [[maybe_unused]] jobject self, ##__VA_ARGS__)
/// A control with nothing to say: one call into the core.
#define CONTROL(name, call) \
    PANEL(void, name) \
    { \
        if (g) \
            g->call; \
    }

// ---- the panel's life

/// Make the panel, if there is none, and bring it up. The settings file
/// lives in `dir`, the app's own.
PANEL(void, open, jstring dir, jboolean demo)
{
    if (g)
        return;
    android::init_main();
    set_config_dir(str(dir));
    Args args;
    if (demo)
        args.demo = "hpsdr";
    g = std::make_unique<AndroidPanel>(args, android::post_main);
    g->owner = e->NewGlobalRef(self);
    jclass cls = e->GetObjectClass(self);
    g->on_changed = e->GetMethodID(cls, "changed", "()V");
    g->on_scope = e->GetMethodID(cls, "scopeChanged", "()V");
    g->plan = g->band_plan();
    g->start();
}

/// Transmit off, the radio closed, the settings saved, the panel gone.
PANEL(void, close)
{
    if (!g)
        return;
    g->shutdown();
    const jobject owner = g->owner;
    g.reset();
    e->DeleteGlobalRef(owner);
}

CONTROL(saveSettings, save_config())

/// About 30 times a second: what was measured, into `out` (see Panel.kt for
/// the order). True when the slow readings (status, OVF) were refreshed too.
PANEL(jboolean, tick, jdoubleArray out)
{
    if (!g)
        return false;
    const bool slow = g->tick();
    const Readings &r = g->now;
    const jdouble v[] = {
        double(r.live),
        double(g->display.tx),
        r.dbm,
        s_fraction(r.dbm),
        r.po,
        double(g->display.tx && r.drive.has_value()),
        r.drive ? r.drive->drv : 0.0,
        r.drive ? r.drive->drv_peak : 0.0,
        r.drive ? r.drive->alc_db : 0.0,
        double(r.swr_locked),
        double(r.ovf),
        double(r.rit.has_value()),
        double(r.rit.value_or(0)),
    };
    e->SetDoubleArrayRegion(out, 0, jsize(std::size(v)), v);
    return slow;
}

PANEL(jstring, snapshot)
{
    return jstr(g ? snapshot() : "{}");
}

PANEL(jstring, settings)
{
    return jstr(g ? settings() : "{}");
}

PANEL(jstring, sText)
{
    return jstr(g ? s_units(g->now.dbm) : "");
}

PANEL(jstring, poText)
{
    if (!g)
        return jstr("");
    const Readings &r = g->now;
    return jstr(r.po_text ? *r.po_text : fmt("%d %%", int(std::lround(r.po * 100))));
}

PANEL(jstring, statusLine)
{
    return jstr(g ? g->status_line() : "");
}

PANEL(jstring, scopeMessage)
{
    return jstr(g ? g->scope_message : "");
}

// ---- operating controls

PANEL(void, setFrequency, jdouble hz)
{
    if (g)
        g->set_freq(hz);
}

PANEL(void, tuneBy, jlong hz)
{
    if (g)
        g->on_digit_tune(int64_t(hz), 0);
}

PANEL(void, tuneSteps, jint steps)
{
    if (g)
        g->tune(double(steps) * g->step());
}

PANEL(void, selectBand, jstring name)
{
    if (g)
        g->select_band(str(name));
}

PANEL(void, selectMode, jstring name)
{
    if (!g)
        return;
    if (const std::optional<Mode> m = mode_from(str(name)))
        g->set_mode(*m);
}

CONTROL(cycleFilter, cycle_filter())
CONTROL(cycleAgc, cycle_agc())
CONTROL(cycleNb, cycle_nb())
CONTROL(cycleNr, cycle_nr())
CONTROL(toggleAnf, toggle_anf())
CONTROL(cycleApf, cycle_apf())
CONTROL(cycleStep, cycle_step())
CONTROL(cycleSpan, cycle_span())
CONTROL(togglePeak, toggle_peak())
CONTROL(cycleAvg, cycle_avg())
CONTROL(toggleFloor, toggle_floor())
CONTROL(cyclePitch, cycle_pitch())
CONTROL(zeroBeat, zero_beat())
CONTROL(swapVfo, swap_vfo())
CONTROL(copyVfo, copy_vfo())
CONTROL(toggleSplit, toggle_split())
CONTROL(stopCw, stop_cw())

/// The QMX's whole configuration menu, into the log (`adb logcat -s rigface`):
/// for finding out why a radio does what it does (`am start ... --ez menu true`).
PANEL(void, logQmxMenu)
{
    if (!g)
        return;
    // what the session has set, which the menu (the saved settings) does not show
    if (const std::shared_ptr<QmxRadio> q = g->qmx_radio())
        q->post([](QmxRadio::Cat &cat) {
            for (const char *cmd : {"SS", "Q9", "MD", "IF", "TQ"})
                __android_log_print(ANDROID_LOG_INFO, "rigface", "menu: %s; -> %s", cmd,
                                    cat.query(cmd).value_or("(no answer)").c_str());
            return false;
        });
    g->read_qmx_menu([](bool ok) {
        if (!ok || !g) {
            __android_log_print(ANDROID_LOG_INFO, "rigface", "menu: the QMX's menu could not be read");
            return;
        }
        for (const qmx::MenuItem &m : g->qmx_menu)
            __android_log_print(ANDROID_LOG_INFO, "rigface", "menu: %*s%s%s%s", m.depth * 2, "", m.name.c_str(),
                                m.has_value() ? " = " : "", m.has_value() ? m.value.c_str() : "");
        __android_log_print(ANDROID_LOG_INFO, "rigface", "menu: end");
    });
}
CONTROL(cycleWpm, cycle_wpm())
CONTROL(resetSwr, reset_swr())

/// "af", "rf_gain" or "power".
PANEL(void, setKnob, jstring name, jint value)
{
    if (g)
        g->set_knob(str(name), value);
}

PANEL(void, setTransmit, jboolean on, jboolean tune)
{
    if (g)
        g->set_tx(on, tune);
}

/// A key by name: a digit, ".", "BackSpace", "Return", "Escape", the arrows, "F1".."F8".
PANEL(jboolean, press, jstring key)
{
    if (!g)
        return false;
    const bool used = g->press(str(key));
    g->changed();                          // the typed frequency shows as it grows
    return used;
}

PANEL(void, sendCwMemory, jint n)
{
    if (g)
        g->send_cw_memory(n);
}

// ---- connection

PANEL(void, connect, jstring address)
{
    if (g)
        g->connect(trim(str(address)));
}

CONTROL(search, search())
CONTROL(startDemo, start_demo())
CONTROL(disconnect, disconnect())

/// Keep these, and connect to the QMX if asked (else a QMX in use takes them up).
PANEL(void, setQmx, jboolean swap, jboolean tx_audio, jdouble gain, jboolean connect)
{
    if (!g)
        return;
    QmxSettings s = g->qmx_settings();
    s.iq_swap = swap;
    s.usb_tx_audio = tx_audio;
    s.mic_gain = std::clamp(double(gain), 0.5, 20.0);
    // one QMX, on the one USB port, with its own sound card
    s.port.clear();
    s.audio_in.clear();
    s.audio_out.clear();
    g->apply_qmx_settings(s, connect);
}

/// Null if taken, else what is wrong with it.
PANEL(jstring, setSpots, jboolean pota, jstring cluster, jstring call, jint minutes)
{
    if (!g)
        return nullptr;
    const std::string where = trim(str(cluster));
    std::string host;
    int port = 0;
    if (!where.empty() && !spots::parse_host_port(where, host, port))
        return jstr("The DX cluster must be host:port (the port is a number).");
    g->cfg["spots_pota"] = bool(pota);
    g->cfg["spots_cluster"] = where;
    g->cfg["spots_call"] = trim(str(call));
    g->cfg["spots_age"] = std::clamp(int(minutes), 1, 240);
    g->save_config();
    g->start_spots();
    return nullptr;
}

// ---- the scope

/// What the scope draws besides its traces, into `out` (see ScopeView.kt for the order).
PANEL(void, scopeInfo, jdoubleArray out)
{
    if (!g)
        return;
    const Display &d = g->display;
    const ScopeModel &m = g->scope;
    const jdouble v[] = {
        double(g->now.live),
        double(m.rate),
        double(m.center),
        m.floor,
        double(m.db.has_value()),
        double(d.peak && m.peak.has_value()),
        double(d.offset),
        d.lo,
        d.hi,
        double(d.mode == Mode::CW),
        double(d.pitch),
        double(std::clamp<int64_t>(d.other_freq - d.freq + d.offset, -10'000'000, 10'000'000)),
        d.other_lo,
        d.other_hi,
        double(d.split),
        double(d.cur),
        double(g->step()),
        double(g->plan_version),
        double(g->flags_version),
    };
    e->SetDoubleArrayRegion(out, 0, jsize(std::size(v)), v);
}

/// The trace and the peak-hold trace, BINS values in dBFS each, where there are any.
PANEL(void, scopeTraces, jfloatArray db, jfloatArray peak)
{
    if (!g)
        return;
    float buf[BINS];
    auto copy = [&](const std::optional<std::vector<double>> &from, jfloatArray to) {
        if (!from || from->size() < BINS)
            return;
        std::copy_n(from->begin(), BINS, buf);
        e->SetFloatArrayRegion(to, 0, BINS, buf);
    };
    copy(g->scope.db, db);
    copy(g->scope.peak, peak);
}

/// The waterfall into a BINS x WF_ROWS bitmap (ARGB_8888), newest row first.
PANEL(void, scopeWaterfall, jobject bitmap)
{
    if (!g)
        return;
    AndroidBitmapInfo info;
    void *pixels = nullptr;
    if (AndroidBitmap_getInfo(e, bitmap, &info) != ANDROID_BITMAP_RESULT_SUCCESS
        || info.format != ANDROID_BITMAP_FORMAT_RGBA_8888 || info.width != BINS || info.height != WF_ROWS
        || AndroidBitmap_lockPixels(e, bitmap, &pixels) != ANDROID_BITMAP_RESULT_SUCCESS)
        return;
    const std::vector<uint32_t> &wf = g->scope.waterfall();
    for (int y = 0; y < WF_ROWS; ++y) {
        auto *dst = reinterpret_cast<uint32_t *>(static_cast<uint8_t *>(pixels) + size_t(y) * info.stride);
        const uint32_t *src = wf.data() + size_t(y) * BINS;
        for (int x = 0; x < BINS; ++x) {
            // 0x00RRGGBB to the bitmap's bytes: R, G, B, A
            const uint32_t p = src[x];
            dst[x] = 0xff000000u | ((p & 0xff) << 16) | (p & 0xff00) | ((p >> 16) & 0xff);
        }
    }
    AndroidBitmap_unlockPixels(e, bitmap);
}

/// The band plan: kind (PlanSegment::Kind), lo and hi in Hz for each segment.
PANEL(jdoubleArray, bandPlan)
{
    std::vector<jdouble> v;
    if (g)
        for (const PlanSegment &s : g->plan) {
            v.push_back(double(s.kind));
            v.push_back(s.lo);
            v.push_back(s.hi);
        }
    jdoubleArray out = e->NewDoubleArray(jsize(v.size()));
    e->SetDoubleArrayRegion(out, 0, jsize(v.size()), v.data());
    return out;
}

/// The spots' flags, in spot_list's order: [{"freq", "call", "pota"}...].
PANEL(jstring, spotFlags)
{
    Json::Array a;
    if (g)
        for (const ScopeSpot &s : g->flags)
            a.push_back(Json::Object{{"freq", s.freq}, {"call", s.call}, {"pota", s.pota}});
    return jstr(Json(a).dump());
}

/// A tap (snap) or drag on the scope, where one pixel is hz_per_px wide.
PANEL(void, scopeTune, jdouble f, jboolean snap, jdouble hz_per_px)
{
    if (g)
        g->on_scope_tune(f, snap, hz_per_px);
}

PANEL(void, setPassband, jdouble lo, jdouble hi, jboolean shift)
{
    if (g)
        g->set_passband(lo, hi, shift);
}

CONTROL(resetPassband, reset_passband())

PANEL(void, tuneSpot, jint n)
{
    if (g && n >= 0)
        g->tune_spot(size_t(n));
}

PANEL(void, setOtherFreq, jdouble hz)
{
    if (g)
        g->set_other_freq(hz);
}
