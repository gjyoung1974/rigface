// Speaker and microphone on iPadOS, through AVAudioEngine: the same classes
// as audio.cpp makes from GStreamer on the desktop (see audio.h).
//
// The `sink` and `source` strings name GStreamer elements there. Here iPadOS
// routes audio itself (speaker, headphones, Bluetooth), and the only name
// that means anything is "usb": the sound card of a radio on USB (the QMX),
// which carries its I/Q to us and our transmit audio to it.
//
// iPadOS has one input and one output at a time, so with a QMX they are
// shared out: receiving, the input is the radio's sound card and the output
// the speaker; sending voice, the input is the microphone and the output the
// radio's sound card.
#import <AVFoundation/AVFoundation.h>
#import <QuartzCore/QuartzCore.h>

#include "audio.h"

#include <atomic>
#include <cmath>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>

namespace rigface {

namespace {

/// One writer, one reader, no locks: the DSP thread fills it, the sound
/// card's render thread empties it.
struct Ring {
    explicit Ring(size_t n) : buf(n) {}
    size_t queued() const { return w.load() - r.load(); }
    void write(const float *s, size_t n)
    {
        const size_t at = w.load(), size = buf.size();
        n = std::min(n, size - (at - r.load()));
        for (size_t i = 0; i < n; ++i)
            buf[(at + i) % size] = s[i];
        w.store(at + n);
    }
    size_t read(float *s, size_t n)
    {
        const size_t at = r.load(), size = buf.size();
        n = std::min(n, w.load() - at);
        for (size_t i = 0; i < n; ++i)
            s[i] = buf[(at + i) % size];
        r.store(at + n);
        return n;
    }
    std::vector<float> buf;
    std::atomic<size_t> r{0}, w{0};
};

void route_changed();

/// The app's audio session: playing and recording, out of the speaker.
void session()
{
    static std::once_flag once;
    std::call_once(once, [] {
        AVAudioSession *s = AVAudioSession.sharedInstance;
        NSError *err = nil;
        [s setCategory:AVAudioSessionCategoryPlayAndRecord
                  mode:AVAudioSessionModeDefault
               options:AVAudioSessionCategoryOptionDefaultToSpeaker
                       | AVAudioSessionCategoryOptionAllowBluetoothA2DP
                 error:&err];
        [s setPreferredSampleRate:AUDIO_RATE error:nil];
        [s setPreferredIOBufferDuration:0.01 error:nil];
        [s setActive:YES error:&err];
        if (err)
            NSLog(@"rigface: audio session: %@", err.localizedDescription);
        [NSNotificationCenter.defaultCenter addObserverForName:AVAudioSessionRouteChangeNotification
                                                        object:nil
                                                         queue:NSOperationQueue.mainQueue
                                                    usingBlock:^(NSNotification *) {
                                                        route_changed();
                                                    }];
    });
}

AVAudioFormat *mono()
{
    return [[AVAudioFormat alloc] initStandardFormatWithSampleRate:AUDIO_RATE channels:1];
}

struct Out {
    AVAudioEngine *engine = nil;
    AVAudioSourceNode *node = nil;
    id observer = nil;                     // restarts the engine when the route changes
    bool radio = false;                    // plays into a radio's sound card
    std::shared_ptr<Ring> ring = std::make_shared<Ring>(AUDIO_RATE);
    std::shared_ptr<std::atomic<bool>> primed = std::make_shared<std::atomic<bool>>(false);
};

/// Lets a tap's block call out only while its owner still wants it to.
struct Gate {
    std::mutex lock;
    bool open = true;
};

/// What is recorded: one engine for the microphone and a radio's I/Q, since
/// there is one input.
struct Capture {
    std::recursive_mutex lock;             // everything here
    AVAudioEngine *engine = nil;
    std::shared_ptr<Gate> gate;
    MicIn::Callback mic;                   // wanted while set
    IQIn::Callback iq;
    int radio_out = 0;                     // the output is a radio's (voice going to the QMX)
    bool speaker = false;                  // we sent the output to the speaker, away from the radio
    std::string error;                     // why there is no I/Q ...
    double error_since = 0.0;              // ... since then
};

Capture &capture()
{
    static Capture c;
    return c;
}

AVAudioSessionPortDescription *input_of(AVAudioSessionPort type)
{
    for (AVAudioSessionPortDescription *p in AVAudioSession.sharedInstance.availableInputs)
        if ([p.portType isEqualToString:type])
            return p;
    return nil;
}

bool is_usb(NSArray<AVAudioSessionPortDescription *> *ports)
{
    return ports.count && [ports.firstObject.portType isEqualToString:AVAudioSessionPortUSBAudio];
}

/// Share out the input and output (see the top of this file). Under c.lock.
void route(Capture &c)
{
    AVAudioSession *s = AVAudioSession.sharedInstance;
    AVAudioSessionPortDescription *usb = input_of(AVAudioSessionPortUSBAudio);
    if (c.radio_out) {
        // voice to the radio: this iPad's microphone in, the radio's sound card out
        if (AVAudioSessionPortDescription *own = input_of(AVAudioSessionPortBuiltInMic))
            [s setPreferredInput:own error:nil];
        [s overrideOutputAudioPort:AVAudioSessionPortOverrideNone error:nil];
        c.speaker = false;
    } else if (c.iq && usb) {
        [s setPreferredInput:usb error:nil];
        // the radio's sound card has an output too, and iPadOS would play the
        // receiver into it; headphones, where there are any, are left alone
        if (!c.speaker && is_usb(s.currentRoute.outputs)) {
            [s overrideOutputAudioPort:AVAudioSessionPortOverrideSpeaker error:nil];
            c.speaker = true;
        }
    } else {
        [s setPreferredInput:nil error:nil];
        if (c.speaker)
            [s overrideOutputAudioPort:AVAudioSessionPortOverrideNone error:nil];
        c.speaker = false;
    }
}

double seconds()
{
    return CACurrentMediaTime();
}

void stop_capture(Capture &c)
{
    if (c.gate) {
        std::lock_guard<std::mutex> g(c.gate->lock);
        c.gate->open = false;
    }
    c.gate.reset();
    if (c.engine) {
        [c.engine.inputNode removeTapOnBus:0];
        [c.engine stop];
    }
    c.engine = nil;
}

/// (Re)start recording for whoever wants it, with the input as it is now.
/// Under c.lock. False (and why) if the microphone was wanted and cannot be had.
bool start_capture(Capture &c, std::string *why = nullptr)
{
    stop_capture(c);
    if (!c.mic && !c.iq)
        return true;
    const auto fail = [&](const std::string &text) {
        if (c.iq && c.error.empty())
            c.error_since = seconds();
        if (c.iq)
            c.error = text;
        if (why)
            *why = text;
        return false;
    };
    AVAudioEngine *engine = [[AVAudioEngine alloc] init];
    AVAudioInputNode *in = engine.inputNode;
    AVAudioFormat *hw = [in outputFormatForBus:0];
    if (hw.sampleRate <= 0 || hw.channelCount == 0)
        return fail("no audio input");

    // I/Q only from the radio's own sound card, as it is: stereo at 48 kHz
    const bool usb = is_usb(AVAudioSession.sharedInstance.currentRoute.inputs);
    std::string iq_error;
    if (c.iq && !c.radio_out) {
        if (!usb)
            iq_error = "the QMX's sound card is not the audio input";
        else if (hw.channelCount < 2)
            iq_error = "the QMX's sound card is not in stereo";
        else if (std::fabs(hw.sampleRate - AUDIO_RATE) > 1.0)
            iq_error = "the QMX's sound card is running at " + std::to_string(int(hw.sampleRate)) + " Hz, not 48000";
    }
    const bool as_iq = c.iq && !c.radio_out && iq_error.empty();
    if (c.iq && c.error.empty() && !iq_error.empty())
        c.error_since = seconds();
    c.error = iq_error;

    AVAudioFormat *want = [[AVAudioFormat alloc] initStandardFormatWithSampleRate:AUDIO_RATE channels:1];
    AVAudioConverter *conv = nil;
    const MicIn::Callback mic = as_iq ? nullptr : c.mic;       // never the radio's I/Q as a voice
    if (mic && !(conv = [[AVAudioConverter alloc] initFromFormat:hw toFormat:want]))
        return fail("the microphone's format cannot be converted");
    const IQIn::Callback iq = c.iq;
    const double ratio = AUDIO_RATE / hw.sampleRate;
    const std::shared_ptr<Gate> gate = std::make_shared<Gate>();
    [in installTapOnBus:0
             bufferSize:1024
                 format:hw
                  block:^(AVAudioPCMBuffer *buf, AVAudioTime *) {
                      std::lock_guard<std::mutex> g(gate->lock);
                      if (!gate->open)
                          return;
                      const size_t n = buf.frameLength;
                      if (as_iq) {
                          const float *i = buf.floatChannelData[0], *q = buf.floatChannelData[1];
                          std::vector<cfloat> out(n);
                          for (size_t k = 0; k < n; ++k)
                              out[k] = cfloat(i[k], q[k]);
                          iq(std::move(out));
                          return;
                      }
                      // the input is lent to the microphone: the radio is still
                      // there, and hears nothing meanwhile
                      if (iq)
                          iq(std::vector<cfloat>(size_t(double(n) * ratio)));
                      if (!mic)
                          return;
                      AVAudioPCMBuffer *out =
                          [[AVAudioPCMBuffer alloc] initWithPCMFormat:want
                                                        frameCapacity:AVAudioFrameCount(double(n) * ratio) + 64];
                      __block BOOL given = NO;
                      [conv convertToBuffer:out
                                      error:nil
                         withInputFromBlock:^AVAudioBuffer *(AVAudioPacketCount, AVAudioConverterInputStatus *st) {
                             if (given) {
                                 *st = AVAudioConverterInputStatus_NoDataNow;
                                 return nil;
                             }
                             given = YES;
                             *st = AVAudioConverterInputStatus_HaveData;
                             return buf;
                         }];
                      if (out.frameLength)
                          mic(out.floatChannelData[0], out.frameLength);
                  }];
    NSError *err = nil;
    if (![engine startAndReturnError:&err]) {
        [in removeTapOnBus:0];
        return fail(err.localizedDescription.UTF8String ?: "could not start recording");
    }
    c.engine = engine;
    c.gate = gate;
    return true;
}

/// Headphones in or out, the radio plugged in or gone, or our own doing.
void route_changed()
{
    Capture &c = capture();
    std::lock_guard<std::recursive_mutex> g(c.lock);
    if (!c.mic && !c.iq)
        return;
    route(c);
    start_capture(c);
}

/// The first time, iPadOS asks whether the app may listen (a radio's sound
/// card counts): this attempt fails, the next one has the answer.
void need_permission()
{
    AVAudioApplication *app = AVAudioApplication.sharedInstance;
    if (app.recordPermission == AVAudioApplicationRecordPermissionUndetermined) {
        [AVAudioApplication requestRecordPermissionWithCompletionHandler:^(BOOL) {}];
        throw AudioError("waiting for permission to use the microphone");
    }
    if (app.recordPermission != AVAudioApplicationRecordPermissionGranted)
        throw AudioError("Rigface may not use the microphone (Settings, Privacy, Microphone)");
}

constexpr size_t PRIME = AUDIO_RATE / 25;          // 40 ms queued before playing (again)
constexpr size_t TOO_MUCH = AUDIO_RATE / 8;        // more than 125 ms queued: drop a block

}  // namespace

// ---- devices -----------------------------------------------------------------

std::vector<AudioDevice> audio_devices(bool)
{
    return {};                             // iPadOS chooses the route
}

// ---- AudioOut ----------------------------------------------------------------

AudioOut::AudioOut(const std::string &sink, bool /*prompt*/)
{
    session();
    auto *o = new Out;
    if ((o->radio = sink == "usb")) {      // the output is the radio's until close()
        Capture &c = capture();
        std::lock_guard<std::recursive_mutex> g(c.lock);
        ++c.radio_out;
        route(c);
        start_capture(c);
    }
    o->engine = [[AVAudioEngine alloc] init];
    const std::shared_ptr<Ring> ring = o->ring;
    const std::shared_ptr<std::atomic<bool>> primed = o->primed;
    o->node = [[AVAudioSourceNode alloc]
        initWithFormat:mono()
           renderBlock:^OSStatus(BOOL *, const AudioTimeStamp *, AVAudioFrameCount frames,
                                 AudioBufferList *out) {
               float *dst = static_cast<float *>(out->mBuffers[0].mData);
               size_t got = 0;
               // after running dry, wait for a little to queue up: one gap, not many
               if (*primed || ring->queued() >= PRIME) {
                   *primed = true;
                   got = ring->read(dst, frames);
                   if (got < frames)
                       *primed = false;
               }
               if (got < frames)
                   std::memset(dst + got, 0, (frames - got) * sizeof(float));
               return noErr;
           }];
    [o->engine attachNode:o->node];
    [o->engine connect:o->node to:o->engine.mainMixerNode format:mono()];
    NSError *err = nil;
    if (![o->engine startAndReturnError:&err]) {
        const std::string why = err.localizedDescription.UTF8String ?: "could not start";
        o->engine = nil;
        pipe_ = reinterpret_cast<GstElement *>(o);
        close();
        delete o;
        pipe_ = nullptr;
        throw AudioError(why);
    }
    // headphones plugged in, a Bluetooth speaker gone: the engine stops and is started again
    AVAudioEngine *engine = o->engine;
    o->observer = [NSNotificationCenter.defaultCenter
        addObserverForName:AVAudioEngineConfigurationChangeNotification
                    object:engine
                     queue:NSOperationQueue.mainQueue
                usingBlock:^(NSNotification *) {
                    if (!engine.running)
                        [engine startAndReturnError:nil];
                }];
    pipe_ = reinterpret_cast<GstElement *>(o);
}

AudioOut::~AudioOut()
{
    close();
    delete reinterpret_cast<Out *>(pipe_);
}

void AudioOut::write(const float *samples, size_t n)
{
    Out *o = reinterpret_cast<Out *>(pipe_);
    // If the sound card runs slower than the radio, drop a block rather
    // than let latency build up.
    if (!o || !n || o->ring->queued() > TOO_MUCH)
        return;
    o->ring->write(samples, n);
}

void AudioOut::close()
{
    Out *o = reinterpret_cast<Out *>(pipe_);
    if (!o)
        return;
    if (o->observer)
        [NSNotificationCenter.defaultCenter removeObserver:o->observer];
    o->observer = nil;
    [o->engine stop];
    o->engine = nil;
    if (o->radio) {                        // the output goes back to the listener
        o->radio = false;
        Capture &c = capture();
        std::lock_guard<std::recursive_mutex> g(c.lock);
        --c.radio_out;
        route(c);
        start_capture(c);
    }
}

// ---- MicIn -------------------------------------------------------------------

MicIn::MicIn(Callback callback, const std::string &source)
    : callback_(std::move(callback)), source_(source)
{
}

MicIn::~MicIn()
{
    stop();
}

void MicIn::start()
{
    if (pipe_)
        return;
    session();
    need_permission();
    Capture &c = capture();
    std::lock_guard<std::recursive_mutex> g(c.lock);
    c.mic = callback_;
    std::string why;
    if (!start_capture(c, &why)) {
        c.mic = nullptr;
        start_capture(c);
        throw AudioError(why);
    }
    pipe_ = reinterpret_cast<GstElement *>(&c);
}

void MicIn::stop()
{
    if (!pipe_)
        return;
    pipe_ = nullptr;
    Capture &c = capture();
    std::lock_guard<std::recursive_mutex> g(c.lock);
    c.mic = nullptr;
    start_capture(c);
}

// ---- IQIn --------------------------------------------------------------------
//
// The QMX's sound card in I/Q mode: I on the left, Q on the right.

IQIn::IQIn(const std::string &, Callback callback) : callback_(std::move(callback))
{
    session();
    need_permission();
    Capture &c = capture();
    std::lock_guard<std::recursive_mutex> g(c.lock);
    if (!input_of(AVAudioSessionPortUSBAudio))
        throw AudioError("iPadOS has no USB sound card: the QMX's is not there");
    c.iq = callback_;
    c.error.clear();
    route(c);
    // If iPadOS has not moved the input yet, route_changed() starts again when it has.
    start_capture(c);
    pipe_ = reinterpret_cast<GstElement *>(&c);
}

IQIn::~IQIn()
{
    close();
}

std::string IQIn::error()
{
    Capture &c = capture();
    std::lock_guard<std::recursive_mutex> g(c.lock);
    // not at once: changing the input takes iPadOS a moment
    return pipe_ && !c.error.empty() && seconds() - c.error_since > 3.0 ? c.error : "";
}

void IQIn::close()
{
    if (!pipe_)
        return;
    pipe_ = nullptr;
    Capture &c = capture();
    std::lock_guard<std::recursive_mutex> g(c.lock);
    c.iq = nullptr;
    c.error.clear();
    route(c);
    start_capture(c);
}

}  // namespace rigface
