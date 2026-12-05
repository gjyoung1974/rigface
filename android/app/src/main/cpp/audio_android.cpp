// Speaker and microphone on Android, through AAudio: the same classes as
// audio.cpp makes from GStreamer on the desktop (see audio.h).
//
// The `sink` and `source` strings name GStreamer elements there. Here the
// only name that means anything is "usb": the sound card of a radio on USB
// (the QMX), which carries its I/Q to us and our transmit audio to it.
// Anything else is where Android would play or record anyway, except that
// with a radio's sound card plugged in Android would choose that: then the
// speaker, headphones and microphone are asked for by name
// (Platform.audioDevice).
//
// Android opens each stream on a device of its own, but not two inputs at
// once: see MicIn and IQIn below.
#include "audio.h"

#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>

#include <aaudio/AAudio.h>
#include <android/log.h>

#include "jni_util.h"

namespace rigface {

namespace {

using android::env;

/// One writer, one reader, no locks: the DSP thread fills it, the sound
/// card's thread empties it.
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

constexpr size_t PRIME = AUDIO_RATE / 25;          // 40 ms queued before playing (again)
constexpr size_t TOO_MUCH = AUDIO_RATE / 8;        // more than 125 ms queued: drop a block
// Transmit audio comes from the microphone in bigger, less regular pieces
// than the receiver's from the radio, and nobody hears its delay: queue more,
// so that it is not chopped up.
constexpr size_t PRIME_TX = AUDIO_RATE / 10;       // 100 ms
constexpr size_t TOO_MUCH_TX = AUDIO_RATE * 3 / 10;   // 300 ms

/// Counts the times sound devices came or went (headphones, the radio).
std::atomic<int> routes{0};

// Platform.audioDevice()'s kinds
enum Kind { LISTEN = 0, MICROPHONE = 1, RADIO_OUT = 2, RADIO_IN = 3 };

/// The device to open for that: its id, 0 for Android's own choice, or -1
/// if there is none (a radio's sound card that is not plugged in).
int device(Kind kind)
{
    const jint id = env()->CallStaticIntMethod(android::platform(),
                                               android::platform_method("audioDevice", "(I)I"), jint(kind));
    return android::threw() ? 0 : id;
}

/// A radio's sound card counts as recording too. The first time, Android
/// asks: this attempt fails, the next one has the answer.
void need_permission()
{
    const bool ok = env()->CallStaticBooleanMethod(android::platform(),
                                                   android::platform_method("mayRecord", "()Z"));
    if (android::threw() || !ok)
        throw AudioError("allow Rigface to record audio, then try again");
}

/// Android turns what is played into the radio's sound card down by its
/// media volume, like music into headphones: at a third of the slider the
/// radio got the voice 33 dB down and put out milliwatts. Full volume for
/// as long as the transmit audio is open, then back to what it was.
void radio_volume(bool full)
{
    env()->CallStaticVoidMethod(android::platform(), android::platform_method("radioVolume", "(Z)V"),
                                jboolean(full));
    android::threw();
}

void on_error(AAudioStream *, void *user, aaudio_result_t)
{
    static_cast<std::atomic<bool> *>(user)->store(true);
}

/// A started stream of 48 kHz float samples, or null and why. `lost` is set
/// when its device goes.
///
/// `fast` asks for low latency, which Android gives through its MMAP path
/// where it can. A phone has one such path each way, so only the two streams
/// that are always open may be fast: the speaker and the radio's I/Q. Asking
/// for a second one fails over to the ordinary path, but on a Pixel the
/// attempt alone takes the path from the stream that had it, which then
/// reads silence for good: the microphone, opened to transmit, left the
/// receiver deaf (a flat scope at -220 dBm) until the radio was connected again.
AAudioStream *open(bool input, bool fast, int device_id, int channels, aaudio_input_preset_t preset,
                   AAudioStream_dataCallback on_data, void *user, std::atomic<bool> *lost, std::string &why)
{
    AAudioStreamBuilder *b = nullptr;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) {
        why = "no audio";
        return nullptr;
    }
    AAudioStreamBuilder_setDirection(b, input ? AAUDIO_DIRECTION_INPUT : AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setSampleRate(b, AUDIO_RATE);
    AAudioStreamBuilder_setChannelCount(b, channels);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setPerformanceMode(b, fast ? AAUDIO_PERFORMANCE_MODE_LOW_LATENCY
                                                   : AAUDIO_PERFORMANCE_MODE_NONE);
    if (device_id > 0)
        AAudioStreamBuilder_setDeviceId(b, device_id);
    if (input)
        AAudioStreamBuilder_setInputPreset(b, preset);
    AAudioStreamBuilder_setDataCallback(b, on_data, user);
    AAudioStreamBuilder_setErrorCallback(b, on_error, lost);
    AAudioStream *s = nullptr;
    aaudio_result_t rc = AAudioStreamBuilder_openStream(b, &s);
    AAudioStreamBuilder_delete(b);
    if (rc == AAUDIO_OK && (AAudioStream_getSampleRate(s) != AUDIO_RATE || AAudioStream_getChannelCount(s) != channels
                            || AAudioStream_getFormat(s) != AAUDIO_FORMAT_PCM_FLOAT)) {
        why = "the sound card will not do " + std::to_string(AUDIO_RATE) + " Hz with "
              + std::to_string(channels) + (channels == 1 ? " channel" : " channels");
        AAudioStream_close(s);
        return nullptr;
    }
    if (rc == AAUDIO_OK)
        rc = AAudioStream_requestStart(s);
    if (rc != AAUDIO_OK) {
        why = AAudio_convertResultToText(rc);
        if (s)
            AAudioStream_close(s);
        return nullptr;
    }
    lost->store(false);
    return s;
}

void shut(AAudioStream *&s)
{
    if (!s)
        return;
    AAudioStream_requestStop(s);
    AAudioStream_close(s);                 // no callback runs after this
    s = nullptr;
}

struct Out {
    bool radio = false;                    // plays into a radio's sound card
    size_t prime = PRIME, too_much = TOO_MUCH;
    Ring ring{AUDIO_RATE};
    std::atomic<bool> primed{false};
    std::atomic<int> gaps{0}, dropped{0};  // times it ran dry while playing; blocks not queued
    std::atomic<long> played{0};           // samples that reached the sound card
    std::atomic<float> peak{0.0f};         // the loudest sample queued
    std::atomic<bool> lost{false};
    std::mutex lock;                       // the rest: write() and close() may be different threads
    AAudioStream *stream = nullptr;
    int device_id = 0;
    int seen = 0;                          // `routes` when the device was chosen
    double retry_at = 0.0;                 // not before then, after a failure
    bool closed = false;

    static aaudio_data_callback_result_t play(AAudioStream *, void *user, void *data, int32_t frames)
    {
        Out *o = static_cast<Out *>(user);
        float *dst = static_cast<float *>(data);
        size_t got = 0;
        // after running dry, wait for a little to queue up: one gap, not many
        if (o->primed || o->ring.queued() >= o->prime) {
            o->primed = true;
            got = o->ring.read(dst, size_t(frames));
            o->played += long(got);
            if (got < size_t(frames)) {
                o->primed = false;
                ++o->gaps;
            }
        }
        if (got < size_t(frames))
            std::memset(dst + got, 0, (size_t(frames) - got) * sizeof(float));
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }

    /// Under `lock`. False and why if there is no stream now.
    bool start(std::string &why)
    {
        shut(stream);
        seen = routes;
        device_id = device(radio ? RADIO_OUT : LISTEN);
        if (device_id < 0) {
            why = "the QMX's sound card is not there";
            return false;
        }
        primed = false;
        // the radio's is open only while transmitting: not fast (see open())
        stream = open(false, !radio, device_id, 1, AAUDIO_INPUT_PRESET_GENERIC, play, this, &lost, why);
        if (stream && radio)
            radio_volume(true);
        return stream != nullptr;
    }

    /// Headphones in or out, or the device gone: move to where the sound
    /// should go now. Under `lock`.
    void follow()
    {
        const bool moved = seen != routes && device(radio ? RADIO_OUT : LISTEN) != device_id;
        seen = routes;
        if (!moved && !lost && stream)
            return;
        const double now = monotonic();
        if (!moved && now < retry_at)
            return;
        std::string why;
        if (!start(why))
            retry_at = now + 1.0;
    }
};

}  // namespace

// ---- devices -----------------------------------------------------------------

std::vector<AudioDevice> audio_devices(bool)
{
    return {};                             // Android chooses the route
}

// ---- AudioOut ----------------------------------------------------------------

AudioOut::AudioOut(const std::string &sink, bool /*prompt*/)
{
    auto *o = new Out;
    o->radio = sink == "usb";
    if (o->radio) {
        o->prime = PRIME_TX;
        o->too_much = TOO_MUCH_TX;
    }
    std::string why;
    if (!o->start(why)) {
        delete o;
        throw AudioError(why);
    }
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
    if (!o || !n)
        return;
    if (o->lost || o->seen != routes) {
        std::lock_guard<std::mutex> g(o->lock);
        if (!o->closed)
            o->follow();
    }
    // If the sound card runs slower than the radio, drop a block rather
    // than let latency build up.
    if (o->radio) {
        float peak = o->peak;
        for (size_t i = 0; i < n; ++i)
            peak = std::max(peak, std::fabs(samples[i]));
        o->peak = peak;
    }
    if (o->ring.queued() > o->too_much) {
        ++o->dropped;
        return;
    }
    o->ring.write(samples, n);
}

void AudioOut::close()
{
    Out *o = reinterpret_cast<Out *>(pipe_);
    if (!o)
        return;
    std::lock_guard<std::mutex> g(o->lock);
    if (o->radio && !o->closed) {          // how the over's audio went, for `adb logcat -s rigface`
        __android_log_print(ANDROID_LOG_INFO, "rigface",
                            "transmit audio: %.1f s to the radio, peak %.2f of full scale, ran dry %d times, "
                            "dropped %d blocks",
                            double(o->played.load()) / AUDIO_RATE, double(o->peak.load()), o->gaps.load(),
                            o->dropped.load());
        radio_volume(false);
    }
    o->closed = true;
    shut(o->stream);
}

// ---- MicIn and IQIn ----------------------------------------------------------
//
// One input at a time. Android lets each stream name its device, and says
// that it opened the microphone, but a Pixel's sound hardware records from
// one device only: with the radio's I/Q being read, a stream on "the
// microphone" was given the radio's sound card too, and the radio's own I/Q
// went out as the voice. So the input is shared out as on the iPad
// (ios/Platform/audio_ios.mm): receiving, it is the radio's sound card;
// sending voice, it is lent to the microphone, and the receiver is given
// silence meanwhile (the radio is still there, and the panel hears nothing
// while it transmits anyway).

namespace {

struct Iq {
    AAudioStream *stream = nullptr;
    std::atomic<bool> lost{false};
    IQIn::Callback callback;

    static aaudio_data_callback_result_t record(AAudioStream *, void *user, void *data, int32_t frames)
    {
        const float *in = static_cast<const float *>(data);
        std::vector<cfloat> out(static_cast<size_t>(frames));
        for (size_t k = 0; k < out.size(); ++k)
            out[k] = cfloat(in[2 * k], in[2 * k + 1]);
        static_cast<Iq *>(user)->callback(std::move(out));
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }

    /// False and why if the radio's sound card cannot be read now.
    bool start(std::string &why)
    {
        shut(stream);
        const int id = device(RADIO_IN);
        if (id < 0) {
            why = "Android has no USB sound card: the QMX's is not there";
            return false;
        }
        // "unprocessed": no gain control, noise suppression or echo cancelling on the I/Q
        stream = open(true, true, id, 2, AAUDIO_INPUT_PRESET_UNPROCESSED, record, this, &lost, why);
        return stream != nullptr;
    }
};

struct Mic {
    AAudioStream *stream = nullptr;
    std::atomic<bool> lost{false};
    MicIn::Callback callback;

    // "Voice recognition" is level too, by Android's rules: 90 dB SPL comes
    // out 22 dB under full scale, so speech at arm's length peaks near 0.01
    // (measured on a Pixel 10a: 0.0125), where a desktop's microphone gives
    // ten times that. Brought up here, so that the microphone gain setting
    // means the same on every platform; the transmitter's ALC has the peaks.
    static constexpr float PREAMP = 16.0f; // 24 dB

    static aaudio_data_callback_result_t record(AAudioStream *, void *user, void *data, int32_t frames);
};

/// Who has the input. `lock` is held by the microphone's thread for each
/// block, so nothing slow is done under it but opening and closing streams.
struct Input {
    std::mutex lock;
    Iq *iq = nullptr;                      // the radio's I/Q, wanted
    bool lent = false;                     // ... but the microphone has the input
};

Input &input()
{
    static Input i;
    return i;
}

/// The microphone is done: the input is the radio's again. If its sound card
/// will not start, the radio finds out (IQIn::error) and tries again itself.
void give_back()
{
    Input &in = input();
    std::lock_guard<std::mutex> g(in.lock);
    if (!in.lent)
        return;
    in.lent = false;
    std::string why;
    if (in.iq && !in.iq->start(why))
        in.iq->lost = true;
}

aaudio_data_callback_result_t Mic::record(AAudioStream *, void *user, void *data, int32_t frames)
{
    float *s = static_cast<float *>(data);
    for (int32_t i = 0; i < frames; ++i)
        s[i] *= PREAMP;
    static_cast<Mic *>(user)->callback(s, size_t(frames));
    Input &in = input();
    std::lock_guard<std::mutex> g(in.lock);
    if (in.iq && in.lent)                  // the receiver's share of the time: silence
        in.iq->callback(std::vector<cfloat>(size_t(frames)));
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

}  // namespace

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
    need_permission();
    auto *m = new Mic;
    m->callback = callback_;
    std::string why;
    Input &in = input();
    {
        std::lock_guard<std::mutex> g(in.lock);
        if (in.iq)
            shut(in.iq->stream);           // the input is the microphone's now
        in.lent = true;
    }
    // "voice recognition": the microphone without Android's own gain control.
    // Not fast: see open().
    m->stream = open(true, false, device(MICROPHONE), 1, AAUDIO_INPUT_PRESET_VOICE_RECOGNITION, Mic::record, m,
                     &m->lost, why);
    if (!m->stream) {
        delete m;
        give_back();
        throw AudioError("microphone: " + why);
    }
    pipe_ = reinterpret_cast<GstElement *>(m);
}

void MicIn::stop()
{
    Mic *m = reinterpret_cast<Mic *>(pipe_);
    if (!m)
        return;
    pipe_ = nullptr;
    shut(m->stream);                       // its thread is done with input() after this
    delete m;
    give_back();
}

IQIn::IQIn(const std::string &, Callback callback) : callback_(std::move(callback))
{
    need_permission();
    auto *q = new Iq;
    q->callback = callback_;
    Input &in = input();
    std::lock_guard<std::mutex> g(in.lock);
    std::string why;
    if (!in.lent && !q->start(why)) {      // lent: it starts when the microphone is done
        delete q;
        throw AudioError(why);
    }
    in.iq = q;
    pipe_ = reinterpret_cast<GstElement *>(q);
}

IQIn::~IQIn()
{
    close();
}

std::string IQIn::error()
{
    Iq *q = reinterpret_cast<Iq *>(pipe_);
    return q && q->lost ? "the QMX's sound card stopped" : "";
}

void IQIn::close()
{
    Iq *q = reinterpret_cast<Iq *>(pipe_);
    if (!q)
        return;
    pipe_ = nullptr;
    Input &in = input();
    {
        std::lock_guard<std::mutex> g(in.lock);
        if (in.iq == q)
            in.iq = nullptr;
    }
    shut(q->stream);
    delete q;
}

}  // namespace rigface

// Platform.kt: a sound device came or went.
extern "C" JNIEXPORT void JNICALL Java_io_github_rigface_Platform_audioRoutesChanged(JNIEnv *, jclass)
{
    ++rigface::routes;
}
