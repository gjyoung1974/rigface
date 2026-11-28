#import "RFPanel+Core.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

using namespace rigface;

static NSString *ns(const std::string &s)
{
    return [NSString stringWithUTF8String:s.c_str()] ?: @"";
}

static std::string str(NSString *s)
{
    return s.UTF8String ?: "";
}

// ---- the core's hooks ------------------------------------------------------------------

void IOSPanel::show()
{
    const Display &d = display;
    if (scope.rate != d.rate) {
        scope.rate = d.rate;
        scope.clear();
    }
    scope.avg = d.avg_weight;
    scope.auto_floor = d.floor_auto;
    scope.retune(d.freq - d.offset);
    [owner changed];
    [owner scopeChanged];
}

void IOSPanel::show_caps()
{
    [owner changed];
}

void IOSPanel::show_spots()
{
    const int64_t at = unix_now();
    flags.clear();
    for (const spots::Spot &sp : spot_list)
        flags.push_back({sp.freq, sp.call, spots::describe(sp, at), sp.pota});
    [owner scopeChanged];
}

void IOSPanel::show_cw_keys()
{
    [owner changed];
}

void IOSPanel::show_status()
{
    [owner changed];
}

void IOSPanel::transverters_changed()
{
    plan = band_plan();
    [owner changed];
    [owner scopeChanged];
}

void IOSPanel::on_spectrum(const std::vector<float> &power)
{
    scope.push(power);
    [owner scopeChanged];
}

void IOSPanel::on_tx_spectrum(const std::vector<float> &power, int rate)
{
    txscope.live = true;
    txscope.push(power, rate);
}

// ---- Swift's view of it ------------------------------------------------------------------

@interface RFBand ()
- (instancetype)initWithName:(NSString *)name usable:(BOOL)usable transverter:(BOOL)transverter;
@end

@implementation RFBand
- (instancetype)initWithName:(NSString *)name usable:(BOOL)usable transverter:(BOOL)transverter
{
    if ((self = [super init])) {
        _name = [name copy];
        _usable = usable;
        _transverter = transverter;
    }
    return self;
}
@end

@implementation RFPanel {
    std::unique_ptr<IOSPanel> _core;
}

- (instancetype)initWithDemo:(BOOL)demo
{
    if ((self = [super init])) {
        // the settings file lives in the app's own container
        NSString *dir = NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES).firstObject;
        if (dir)
            set_config_dir(str(dir));
        Args args;
        if (demo)
            args.demo = "hpsdr";
        _core = std::make_unique<IOSPanel>(args, [](PanelCore::Fn fn) {
            dispatch_async(dispatch_get_main_queue(), ^{
                fn();
            });
        });
        _core->owner = self;
        _core->plan = _core->band_plan();
    }
    return self;
}

- (IOSPanel *)core
{
    return _core.get();
}

- (void)changed
{
    if (self.onChange)
        self.onChange();
}

- (void)scopeChanged
{
    if (self.onScope)
        self.onScope();
}

- (void)start
{
    _core->start();
}

- (BOOL)tick
{
    return _core->tick();
}

- (void)shutdown
{
    _core->shutdown();
}

- (void)saveSettings
{
    _core->save_config();
}

// ---- what the panel shows

- (NSString *)modeName
{
    return ns(mode_name(_core->display.mode));
}

- (NSArray<NSString *> *)modes
{
    NSMutableArray<NSString *> *out = [NSMutableArray array];
    const Caps c = _core->caps();
    for (Mode m : MODES)
        if (c.has_mode(m))
            [out addObject:ns(mode_name(m))];
    return out;
}

- (NSArray<RFBand *> *)bands
{
    NSMutableArray<RFBand *> *out = [NSMutableArray array];
    for (const BandKey &b : hf_bands())
        [out addObject:[[RFBand alloc] initWithName:ns(b.name) usable:_core->band_usable(b.name) transverter:NO]];
    for (const Xvtr &x : _core->transverters())
        [out addObject:[[RFBand alloc] initWithName:ns(x.name) usable:_core->band_usable(x.name) transverter:YES]];
    return out;
}

- (NSString *)band { return ns(_core->display.band); }
- (int64_t)readout { return _core->display.readout; }
- (NSString *)entry { return _core->entry ? ns(*_core->entry) : nil; }
- (BOOL)vfoB { return _core->display.cur == 1; }
- (BOOL)split { return _core->display.split; }

- (NSString *)otherVfo
{
    const Display &d = _core->display;
    return ns(fmt("%s%s  %s  %s", d.split ? "TX " : "", d.cur ? "A" : "B", fmt_freq(d.other_freq).c_str(),
                  mode_name(d.other_mode)));
}

- (BOOL)tx { return _core->display.tx; }
- (BOOL)txHere { return _core->display.tx_here; }
- (NSInteger)txKey { return _core->display.tx_key; }

- (NSString *)filterText
{
    const Display &d = _core->display;
    return ns(fmt("FIL%d%s  %s", d.filter + 1, d.filter_edited ? "*" : "", fmt_width(d.lo, d.hi).c_str()));
}

- (NSString *)agc { return ns(_core->display.agc); }
- (NSInteger)nb { return _core->display.nb; }
- (NSInteger)nr { return _core->display.nr; }
- (BOOL)anf { return _core->display.anf; }
- (BOOL)anfLive { return _core->display.anf_live; }
- (BOOL)anfUsable { return _core->display.mode != Mode::CW && _core->display.mode != Mode::FM; }

- (NSString *)apfText
{
    const Display &d = _core->display;
    return d.apf ? ns(fmt("%d Hz", int(std::lround(d.pitch / dsp::apf_q(d.apf))))) : @"OFF";
}

- (BOOL)apfLive { return _core->display.apf_live > 0; }
- (BOOL)cw { return _core->display.mode == Mode::CW; }
- (NSInteger)pitch { return _core->display.pitch; }
- (NSString *)spotText { return ns(_core->display.spot); }
- (NSString *)stepText { return ns(fmt_step(_core->display.step)); }
- (NSString *)spanText { return ns(fmt("%d kHz", _core->display.rate / 1000)); }
- (BOOL)canSpan { return _core->caps().rates.size() > 1; }
- (BOOL)peak { return _core->display.peak; }
- (NSString *)avgName { return ns(avg_name(_core->display.avg)); }
- (BOOL)floorAuto { return _core->display.floor_auto; }

- (NSString *)gainText
{
    const int rf = _core->display.rf_gain;
    return ns(rf < 0 ? fmt("ATT %d dB", -rf) : fmt("RF %+d dB", rf));
}

- (NSString *)transverterText
{
    const Display &d = _core->display;
    if (!d.xvtr)
        return nil;
    return ns(fmt("XVTR %s  IF %s", d.xvtr->name.c_str(), fmt_freq(d.freq - d.xvtr->lo).c_str()));
}

- (BOOL)hasRfGain { return _core->caps().has_rf_gain; }
- (BOOL)hasDrive { return _core->caps().has_drive; }
- (NSInteger)af { return NSInteger(_core->cfg["af"].integer()); }
- (NSInteger)rfGain { return _core->display.rf_gain; }
- (NSInteger)power { return NSInteger(_core->cfg["power"].integer()); }
- (BOOL)cwMemories { return _core->display.cw_memories; }
- (NSInteger)cwMemoryOn { return _core->cw_memory_on(); }
- (NSInteger)wpm { return NSInteger(_core->cfg["keyer_wpm"].integer(20)); }

- (NSString *)cwMemoryLabel:(NSInteger)n
{
    return n >= 0 && n < CW_MEMORIES ? ns(_core->cw_memory_label(int(n))) : @"";
}

// ---- what -tick measured

- (BOOL)live { return _core->now.live; }
- (double)dbm { return _core->now.dbm; }
- (NSString *)sText { return ns(s_units(_core->now.dbm)); }
- (double)sFraction { return s_fraction(_core->now.dbm); }
- (double)po { return _core->now.po; }

- (NSString *)poText
{
    const Readings &r = _core->now;
    return ns(r.po_text ? *r.po_text : fmt("%d %%", int(std::lround(r.po * 100))));
}

- (BOOL)driving { return _core->display.tx && _core->now.drive.has_value(); }
- (double)drv { return _core->now.drive ? _core->now.drive->drv : 0; }
- (double)drvPeak { return _core->now.drive ? _core->now.drive->drv_peak : 0; }
- (double)alcDb { return _core->now.drive ? _core->now.drive->alc_db : 0; }
- (BOOL)swrLocked { return _core->now.swr_locked; }
- (NSString *)ritText { return _core->now.rit ? ns(fmt("RIT %+d", *_core->now.rit)) : nil; }
- (BOOL)overflow { return _core->now.ovf; }
- (NSString *)statusLine { return ns(_core->status_line()); }

// ---- operating controls

- (void)setFrequency:(double)hz { _core->set_freq(hz); }
- (void)tuneSteps:(NSInteger)steps { _core->tune(double(steps) * _core->step()); }
- (void)tuneBy:(int64_t)hz { _core->on_digit_tune(hz, 0); }
- (void)selectBand:(NSString *)name { _core->select_band(str(name)); }

- (void)selectMode:(NSString *)name
{
    if (const std::optional<Mode> m = mode_from(str(name)))
        _core->set_mode(*m);
}

- (void)cycleFilter { _core->cycle_filter(); }
- (void)cycleAgc { _core->cycle_agc(); }
- (void)cycleNb { _core->cycle_nb(); }
- (void)cycleNr { _core->cycle_nr(); }
- (void)toggleAnf { _core->toggle_anf(); }
- (void)cycleApf { _core->cycle_apf(); }
- (void)cycleStep { _core->cycle_step(); }
- (void)cycleSpan { _core->cycle_span(); }
- (void)togglePeak { _core->toggle_peak(); }
- (void)cycleAvg { _core->cycle_avg(); }
- (void)toggleFloor { _core->toggle_floor(); }
- (void)cyclePitch { _core->cycle_pitch(); }
- (void)zeroBeat { _core->zero_beat(); }
- (void)swapVfo { _core->swap_vfo(); }
- (void)copyVfo { _core->copy_vfo(); }
- (void)toggleSplit { _core->toggle_split(); }
- (void)setKnob:(NSString *)name value:(NSInteger)value { _core->set_knob(str(name), int(value)); }
- (void)setTransmit:(BOOL)on tune:(BOOL)tune { _core->set_tx(on, tune); }

- (BOOL)press:(NSString *)key
{
    const bool used = _core->press(str(key));
    [self changed];                        // the typed frequency shows as it grows
    return used;
}

- (void)sendCwMemory:(NSInteger)n { _core->send_cw_memory(int(n)); }
- (void)stopCw { _core->stop_cw(); }
- (void)cycleWpm { _core->cycle_wpm(); }
- (void)resetSwr { _core->reset_swr(); }

// ---- connection

- (NSString *)radioAddress { return ns(_core->cfg["radio"].str()); }
- (void)connect:(NSString *)address { _core->connect(trim(str(address))); }
- (void)search { _core->search(); }
- (void)startDemo { _core->start_demo(); }
- (void)disconnect { _core->disconnect(); }

// ---- a QMX on USB

- (BOOL)qmxPresent { return !qmx::find().empty(); }
- (BOOL)qmxIqSwap { return _core->qmx_settings().iq_swap; }
- (BOOL)qmxTxAudio { return _core->qmx_settings().usb_tx_audio; }
- (double)micGain { return _core->qmx_settings().mic_gain; }

- (void)setQmxIqSwap:(BOOL)swap txAudio:(BOOL)txAudio micGain:(double)gain connect:(BOOL)connect
{
    QmxSettings s = _core->qmx_settings();
    s.iq_swap = swap;
    s.usb_tx_audio = txAudio;
    s.mic_gain = std::clamp(gain, 0.5, 20.0);
    // one QMX, on the one USB port, with its own sound card
    s.port.clear();
    s.audio_in.clear();
    s.audio_out.clear();
    _core->apply_qmx_settings(s, connect);
}

// ---- spots

- (BOOL)spotsPota { return _core->cfg["spots_pota"].boolean(); }
- (NSString *)spotsCluster { return ns(_core->cfg["spots_cluster"].str()); }
- (NSString *)spotsCall { return ns(_core->cfg["spots_call"].str()); }
- (NSInteger)spotsAge { return NSInteger(_core->cfg["spots_age"].integer(15)); }

- (NSString *)setSpotsPota:(BOOL)pota cluster:(NSString *)cluster call:(NSString *)call age:(NSInteger)minutes
{
    const std::string where = trim(str(cluster));
    std::string host;
    int port = 0;
    if (!where.empty() && !spots::parse_host_port(where, host, port))
        return @"The DX cluster must be host:port (the port is a number).";
    _core->cfg["spots_pota"] = bool(pota);
    _core->cfg["spots_cluster"] = where;
    _core->cfg["spots_call"] = trim(str(call));
    _core->cfg["spots_age"] = int(std::clamp<NSInteger>(minutes, 1, 240));
    _core->save_config();
    _core->start_spots();
    return nil;
}

@end
