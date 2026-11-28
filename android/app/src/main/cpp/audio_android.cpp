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
// Unlike iPadOS, Android opens each stream on its own device, so the radio's
// I/Q keeps coming while the microphone is open.
#include "audio.h"

#include <atomic>
#include <cstring>
#include <mutex>

#include <aaudio/AAudio.h>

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

void on_error(AAudioStream *, void *user, aaudio_result_t)
{
    static_cast<std::atomic<bool> *>(user)->store(true);
}

/// A started stream of 48 kHz float samples, or null and why. `lost` is set
/// when its device goes.
AAudioStream *open(bool input, int device_id, int channels, aaudio_input_preset_t preset,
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
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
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
    Ring ring{AUDIO_RATE};
    std::atomic<bool> primed{false};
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
        if (o->primed || o->ring.queued() >= PRIME) {
            o->primed = true;
            got = o->ring.read(dst, size_t(frames));
            if (got < size_t(frames))
                o->primed = false;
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
        stream = open(false, device_id, 1, AAUDIO_INPUT_PRESET_GENERIC, play, this, &lost, why);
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

AudioOut::AudioOut(const std::string &sink)
{
    auto *o = new Out;
    o->radio = sink == "usb";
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
    if (o->ring.queued() > TOO_MUCH)
        return;
    o->ring.write(samples, n);
}

void AudioOut::close()
{
    Out *o = reinterpret_cast<Out *>(pipe_);
    if (!o)
        return;
    std::lock_guard<std::mutex> g(o->lock);
    o->closed = true;
    shut(o->stream);
}

// ---- MicIn -------------------------------------------------------------------

namespace {

struct Mic {
    AAudioStream *stream = nullptr;
    std::atomic<bool> lost{false};
    MicIn::Callback callback;

    static aaudio_data_callback_result_t record(AAudioStream *, void *user, void *data, int32_t frames)
    {
        static_cast<Mic *>(user)->callback(static_cast<const float *>(data), size_t(frames));
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }
};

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
    // "voice recognition": the microphone without Android's own gain control
    m->stream = open(true, device(MICROPHONE), 1, AAUDIO_INPUT_PRESET_VOICE_RECOGNITION, Mic::record, m,
                     &m->lost, why);
    if (!m->stream) {
        delete m;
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
    shut(m->stream);
    delete m;
}

// ---- IQIn --------------------------------------------------------------------
//
// The QMX's sound card in I/Q mode: I on the left, Q on the right.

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
};

}  // namespace

IQIn::IQIn(const std::string &, Callback callback) : callback_(std::move(callback))
{
    need_permission();
    const int id = device(RADIO_IN);
    if (id < 0)
        throw AudioError("Android has no USB sound card: the QMX's is not there");
    auto *q = new Iq;
    q->callback = callback_;
    std::string why;
    // "unprocessed": no gain control, noise suppression or echo cancelling on the I/Q
    q->stream = open(true, id, 2, AAUDIO_INPUT_PRESET_UNPROCESSED, Iq::record, q, &q->lost, why);
    if (!q->stream) {
        delete q;
        throw AudioError(why);
    }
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
    shut(q->stream);
    delete q;
}

}  // namespace rigface

// Platform.kt: a sound device came or went.
extern "C" JNIEXPORT void JNICALL Java_io_github_rigface_Platform_audioRoutesChanged(JNIEnv *, jclass)
{
    ++rigface::routes;
}
