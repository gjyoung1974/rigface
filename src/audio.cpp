#include "audio.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>

#include <gst/gst.h>

#ifdef __linux__
#include <csignal>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace rigface {

namespace {

void init()
{
    static std::once_flag once;
    std::call_once(once, [] { gst_init(nullptr, nullptr); });
}

/// `sink` with a PulseAudio (or PipeWire) sink's buffer made short, for sound
/// that answers a key: 5 ms at a time and 10 ms at most, where the speaker's
/// own stream has 20 and 80. Other sinks are left as they are.
///
/// Measured from the key to the sink's monitor (PipeWire 1.4.2, the tone
/// written 20 ms ahead as PanelCore::tone_loop does, ten starts of the stream
/// each): 13 to 22 ms with this, 19 as a rule; 17 to 44 with 10 and 40 ms,
/// and a different delay at each start. What the sound device adds comes on
/// top of either.
std::string prompt_sink(const std::string &sink)
{
    // WASAPI: the shortest period the device has, in place of the 10 ms default
    if (sink.rfind("wasapi2sink", 0) == 0 && sink.find("low-latency=") == std::string::npos)
        return sink + " low-latency=true";
    if (sink.rfind("pulsesink", 0) != 0)
        return sink;
    std::string out = sink;
    for (const char *key : {" buffer-time=", " latency-time="})
        for (size_t at; (at = out.find(key)) != std::string::npos;) {
            const size_t end = out.find(' ', at + 1);
            out.erase(at, end == std::string::npos ? std::string::npos : end - at);
        }
    return out + " buffer-time=10000 latency-time=5000";
}

std::string default_sink()
{
#ifdef _WIN32
    // the device the user has made the default; autoaudiosink would also take
    // the older DirectSound and WASAPI elements, which wait longer
    if (GstElementFactory *f = gst_element_factory_find("wasapi2sink")) {
        gst_object_unref(f);
        return "wasapi2sink";
    }
#endif
    if (GstElementFactory *f = gst_element_factory_find("pulsesink")) {
        gst_object_unref(f);
        return "pulsesink buffer-time=80000 latency-time=20000";
    }
    return "autoaudiosink";
}

GstElement *launch(const std::string &desc)
{
    init();
    GError *err = nullptr;
    GstElement *pipe = gst_parse_launch(desc.c_str(), &err);
    if (err) {
        std::string msg = err->message;
        g_error_free(err);
        if (pipe)
            gst_object_unref(pipe);
        throw AudioError(msg);
    }
    if (!pipe)
        throw AudioError("could not build the audio pipeline");
    return pipe;
}

void shut(GstElement *&pipe)
{
    if (pipe) {
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(pipe);
        pipe = nullptr;
    }
}

/// Run `fn(data, bytes)` on the next sample of an appsink.
template <typename Fn>
void pull(GstElement *sink, Fn fn)
{
    GstSample *sample = nullptr;
    g_signal_emit_by_name(sink, "pull-sample", &sample);
    if (!sample)
        return;
    GstBuffer *buf = gst_sample_get_buffer(sample);
    GstMapInfo map;
    if (buf && gst_buffer_map(buf, &map, GST_MAP_READ)) {
        fn(map.data, map.size);
        gst_buffer_unmap(buf, &map);
    }
    gst_sample_unref(sample);
}

void on_new_sample(GstElement *pipe, GCallback handler, gpointer self)
{
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    g_signal_connect(sink, "new-sample", handler, self);
    gst_object_unref(sink);
}

/// The properties a device's element was given, as `factory prop=value …`:
/// whatever differs from a fresh element of the same kind.
std::string describe(GstElement *el)
{
    GstElementFactory *f = gst_element_get_factory(el);
    if (!f)
        return "";
    GstElement *plain = gst_element_factory_create(f, nullptr);
    std::string out = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f));
    guint n = 0;
    GParamSpec **specs = g_object_class_list_properties(G_OBJECT_GET_CLASS(el), &n);
    for (guint i = 0; plain && i < n; ++i) {
        const GParamSpec *p = specs[i];
        const GType t = G_TYPE_FUNDAMENTAL(p->value_type);
        if ((p->flags & G_PARAM_READWRITE) != G_PARAM_READWRITE || (p->flags & G_PARAM_CONSTRUCT_ONLY)
            || std::string(p->name) == "name" || std::string(p->name) == "parent")
            continue;
        if (t != G_TYPE_STRING && t != G_TYPE_BOOLEAN && t != G_TYPE_INT && t != G_TYPE_UINT
            && t != G_TYPE_INT64 && t != G_TYPE_UINT64 && t != G_TYPE_ENUM && t != G_TYPE_DOUBLE)
            continue;
        GValue a = G_VALUE_INIT, b = G_VALUE_INIT;
        g_value_init(&a, p->value_type);
        g_value_init(&b, p->value_type);
        g_object_get_property(G_OBJECT(el), p->name, &a);
        g_object_get_property(G_OBJECT(plain), p->name, &b);
        const bool same = t == G_TYPE_STRING
                              ? g_strcmp0(g_value_get_string(&a), g_value_get_string(&b)) == 0
                              : gst_value_compare(&a, &b) == GST_VALUE_EQUAL;
        if (!same && !(t == G_TYPE_STRING && !g_value_get_string(&a))) {
            if (gchar *v = gst_value_serialize(&a)) {
                out += std::string(" ") + p->name + "=" + v;
                g_free(v);
            }
        }
        g_value_unset(&a);
        g_value_unset(&b);
    }
    g_free(specs);
    if (plain)
        gst_object_unref(plain);
    if (out.rfind("pulsesink", 0) == 0)    // as default_sink(): keep latency down
        out += " buffer-time=80000 latency-time=20000";
    return out;
}

std::string quote(const std::string &text)
{
    GValue v = G_VALUE_INIT;
    g_value_init(&v, G_TYPE_STRING);
    g_value_set_string(&v, text.c_str());
    gchar *s = gst_value_serialize(&v);
    std::string out = s ? s : text;
    g_free(s);
    g_value_unset(&v);
    return out;
}

const char *api_of(const std::string &element)
{
    if (element.rfind("pipewire", 0) == 0)
        return "PipeWire";
    if (element.rfind("pulse", 0) == 0)
        return "PulseAudio";
    if (element.rfind("alsa", 0) == 0)
        return "ALSA";
    return nullptr;                        // one API on macOS, and one taken on Windows
}

// ---- devices -----------------------------------------------------------------

// In a process about to end (`ending`) the monitor is left running: stopping it
// joins its thread, which GStreamer 1.28.2 (Ubuntu 26.04) crashes in.
std::vector<AudioDevice> list_devices(bool sources, bool ending = false)
{
    init();
    GstDeviceMonitor *mon = gst_device_monitor_new();
    gst_device_monitor_add_filter(mon, sources ? "Audio/Source" : "Audio/Sink", nullptr);
    // Started, every provider lists what it has; unstarted probing is patchy.
    const bool started = gst_device_monitor_start(mon);
    GList *devices = gst_device_monitor_get_devices(mon);
    std::vector<AudioDevice> out;
    std::vector<const char *> apis;
    for (GList *l = devices; l; l = l->next) {
        GstDevice *dev = GST_DEVICE(l->data);
        bool is_default = false, monitor = false;
        std::string node;
        if (GstStructure *props = gst_device_get_properties(dev)) {
            gboolean b = FALSE;
            is_default = gst_structure_get_boolean(props, "is-default", &b) && b;
            const char *cls = gst_structure_get_string(props, "device.class");
            monitor = cls && std::string(cls) == "monitor";     // what a sink plays: not a mic
            if (const char *nn = gst_structure_get_string(props, "node.name"))
                node = nn;
            gst_structure_free(props);
        }
        GstElement *el = monitor ? nullptr : gst_device_create_element(dev, nullptr);
        if (el) {
            gst_object_ref_sink(el);
            std::string element = describe(el);
            gst_object_unref(el);
#ifdef _WIN32
            // Windows has every device three times over: WASAPI as GStreamer
            // does it now, as it did before, and DirectSound. The first only.
            if (element.rfind("wasapi2", 0) != 0)
                element.clear();
#endif
            // PipeWire names the device by a serial number that changes when it is
            // plugged in again; its node name does not.
            if (element.rfind("pipewire", 0) == 0 && !node.empty())
                element = element.substr(0, element.find(' ')) + " target-object=" + quote(node);
            gchar *name = gst_device_get_display_name(dev);
            const bool dup = std::any_of(out.begin(), out.end(),
                                         [&](const AudioDevice &d) { return d.element == element; });
            if (!element.empty() && !dup) {
                out.push_back({std::string(name ? name : element) + (is_default ? " (default)" : ""),
                               element});
                const char *api = api_of(element);
                if (api && std::find(apis.begin(), apis.end(), api) == apis.end())
                    apis.push_back(api);
            }
            g_free(name);
        }
    }
    g_list_free_full(devices, gst_object_unref);
    if (!ending) {
        if (started)
            gst_device_monitor_stop(mon);
        gst_object_unref(mon);
    }
    if (apis.size() > 1)                   // the same card can appear through each of them
        for (AudioDevice &d : out)
            if (const char *api = api_of(d.element))
                d.name += std::string("  ·  ") + api;
    return out;
}

#ifdef __linux__
// GStreamer's PipeWire elements share one connection to PipeWire in a process,
// and its device provider, asked for the devices while a pipewiresink or
// pipewiresrc of ours is open on that connection, never answers (pipewire
// 1.4.2: its loop thread spins with the loop locked, so the streams stop too).
// So the devices are listed by a child process, which has no streams, and
// which can be given up on.
constexpr const char *CHILD_ARG = "--audio-devices";
constexpr const char *CHILD_MAGIC = "rigface audio devices";
constexpr int CHILD_TIMEOUT_MS = 5000;

std::string one_line(std::string text)
{
    for (char &c : text)
        if (c == '\t' || c == '\n' || c == '\r')
            c = ' ';
    return text;
}

std::vector<AudioDevice> list_in_child(bool sources)
{
    std::vector<AudioDevice> out;
    // by this name the program is found even if its file has been replaced
    const char *argv[] = {"/proc/self/exe", CHILD_ARG, sources ? "sources" : "sinks", nullptr};
    GPid pid = 0;
    int fd = -1;
    GError *err = nullptr;
    if (!g_spawn_async_with_pipes(nullptr, const_cast<char **>(argv), nullptr,
                                  G_SPAWN_DO_NOT_REAP_CHILD, nullptr, nullptr, &pid, nullptr, &fd,
                                  nullptr, &err)) {
        std::fprintf(stderr, "sound devices not listed: %s\n", err->message);
        g_error_free(err);
        return out;
    }
    std::string text;
    const gint64 give_up = g_get_monotonic_time() + CHILD_TIMEOUT_MS * 1000;
    bool ended = false;
    while (!ended) {
        const gint64 left = (give_up - g_get_monotonic_time()) / 1000;
        pollfd p{fd, POLLIN, 0};
        if (left <= 0 || poll(&p, 1, int(left)) <= 0)
            break;
        char buf[4096];
        const ssize_t n = read(fd, buf, sizeof buf);
        if (n > 0)
            text.append(buf, size_t(n));
        else
            ended = true;
    }
    close(fd);
    if (!ended) {
        std::fprintf(stderr, "sound devices not listed: no answer in %d s\n", CHILD_TIMEOUT_MS / 1000);
        kill(pid, SIGKILL);
    }
    waitpid(pid, nullptr, 0);
    g_spawn_close_pid(pid);
    // "<magic>", then a device a line: name, tab, element
    size_t at = text.find('\n');
    if (!ended || at == std::string::npos || text.substr(0, at) != CHILD_MAGIC)
        return out;
    for (++at; at < text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos)
            end = text.size();
        const std::string line = text.substr(at, end - at);
        const size_t tab = line.find('\t');
        if (tab != std::string::npos && tab + 1 < line.size())
            out.push_back({line.substr(0, tab), line.substr(tab + 1)});
        at = end + 1;
    }
    return out;
}
#endif

}  // namespace

std::vector<AudioDevice> audio_devices(bool sources)
{
#ifdef __linux__
    return list_in_child(sources);
#else
    return list_devices(sources);
#endif
}

std::optional<int> audio_devices_child([[maybe_unused]] int argc, [[maybe_unused]] char **argv)
{
#ifdef __linux__
    if (argc == 3 && !std::strcmp(argv[1], CHILD_ARG)) {
        std::string text = std::string(CHILD_MAGIC) + "\n";
        for (const AudioDevice &d : list_devices(!std::strcmp(argv[2], "sources"), true))
            text += one_line(d.name) + "\t" + one_line(d.element) + "\n";
        std::fputs(text.c_str(), stdout);
        std::fflush(stdout);
        _exit(0);                          // not through GStreamer's own ending
    }
#endif
    return std::nullopt;
}

// ---- AudioOut ----------------------------------------------------------------

AudioOut::AudioOut(const std::string &sink_, bool prompt)
{
    init();
    // one ear only (ear_sink()): the mono stream made stereo, all of it on one
    // side. Without the element that does it (gst-plugins-good), both ears.
    std::string sink = sink_, ear;
    for (const char *side : {"left:", "right:"})
        if (sink.rfind(side, 0) == 0) {
            sink.erase(0, std::strlen(side));
            if (GstElementFactory *f = gst_element_factory_find("audiopanorama")) {
                gst_object_unref(f);
                ear = std::string("audiopanorama method=simple panorama=") + (side[0] == 'l' ? "-1" : "1")
                      + " ! audioconvert ! ";
            }
        }
    const std::string to = sink.empty() ? default_sink() : sink;
    pipe_ = launch("appsrc name=src format=time is-live=true "
                   "caps=audio/x-raw,format=S16LE,rate=" + std::to_string(AUDIO_RATE)
                   + ",channels=1,layout=interleaved ! audioconvert ! audioresample ! " + ear
                   + (prompt ? prompt_sink(to) : to));
    src_ = gst_bin_get_by_name(GST_BIN(pipe_), "src");
    gst_element_set_state(pipe_, GST_STATE_PLAYING);
    // A pipewiresink that has its format and no buffer yet waits for one in
    // PipeWire's loop thread, with the loop locked (pipewire 1.4.2,
    // on_param_changed()): until audio came, nothing else of PipeWire's could be
    // opened in this process, and opening it from the main thread waited for ever.
    if (sink.rfind("pipewire", 0) == 0) {
        const std::vector<float> silence(AUDIO_RATE / 50);
        write(silence.data(), silence.size());
    }
}

AudioOut::~AudioOut()
{
    if (src_)
        gst_object_unref(src_);
    shut(pipe_);
}

void AudioOut::write(const float *samples, size_t n)
{
    // If the sound card runs slower than the radio, drop a block rather
    // than let latency build up.
    guint64 queued = 0;
    g_object_get(src_, "current-level-bytes", &queued, nullptr);
    if (queued > AUDIO_RATE * 2 / 8 || !n)
        return;
    GstBuffer *buf = gst_buffer_new_allocate(nullptr, n * sizeof(gint16), nullptr);
    GstMapInfo map;
    if (gst_buffer_map(buf, &map, GST_MAP_WRITE)) {
        gint16 *out = reinterpret_cast<gint16 *>(map.data);
        for (size_t i = 0; i < n; ++i) {
            float v = std::max(-1.0f, std::min(1.0f, samples[i]));
            out[i] = GINT16_TO_LE(static_cast<gint16>(v * 32767.0f));
        }
        gst_buffer_unmap(buf, &map);
        GstFlowReturn ret;
        g_signal_emit_by_name(src_, "push-buffer", buf, &ret);
    }
    gst_buffer_unref(buf);
}

void AudioOut::close()
{
    gst_element_set_state(pipe_, GST_STATE_NULL);
}

// ---- MicIn -------------------------------------------------------------------

MicIn::MicIn(Callback callback, const std::string &source)
    : callback_(std::move(callback)), source_(source.empty() ? "autoaudiosrc" : source)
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
    pipe_ = launch(source_ + " ! audioconvert ! audioresample "
                   "! audio/x-raw,format=F32LE,rate=" + std::to_string(AUDIO_RATE)
                   + ",channels=1 ! appsink name=sink emit-signals=true sync=false "
                   "max-buffers=50 drop=true");
    auto handler = +[](GstElement *sink, gpointer self) -> GstFlowReturn {
        pull(sink, [self](const guint8 *data, gsize bytes) {
            static_cast<MicIn *>(self)->callback_(reinterpret_cast<const float *>(data),
                                                  bytes / sizeof(float));
        });
        return GST_FLOW_OK;
    };
    on_new_sample(pipe_, G_CALLBACK(handler), this);
    gst_element_set_state(pipe_, GST_STATE_PLAYING);
}

void MicIn::stop()
{
    shut(pipe_);
}

// ---- IQIn --------------------------------------------------------------------

IQIn::IQIn(const std::string &source, Callback callback) : callback_(std::move(callback))
{
    pipe_ = launch(source + " ! audioconvert ! audioresample "
                   "! audio/x-raw,format=F32LE,rate=" + std::to_string(AUDIO_RATE)
                   + ",channels=2,layout=interleaved "
                   "! appsink name=sink emit-signals=true sync=false "
                   "max-buffers=50 drop=true");
    auto handler = +[](GstElement *sink, gpointer self) -> GstFlowReturn {
        pull(sink, [self](const guint8 *data, gsize bytes) {
            const float *a = reinterpret_cast<const float *>(data);
            const size_t n = bytes / (2 * sizeof(float));
            std::vector<cfloat> iq(n);
            for (size_t i = 0; i < n; ++i)
                iq[i] = cfloat(a[2 * i], a[2 * i + 1]);
            static_cast<IQIn *>(self)->callback_(std::move(iq));
        });
        return GST_FLOW_OK;
    };
    on_new_sample(pipe_, G_CALLBACK(handler), this);
    gst_element_set_state(pipe_, GST_STATE_PLAYING);
}

IQIn::~IQIn()
{
    shut(pipe_);
}

std::string IQIn::error()
{
    if (!pipe_)
        return "";
    GstBus *bus = gst_element_get_bus(pipe_);
    GstMessage *msg = gst_bus_pop_filtered(
        bus, static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
    gst_object_unref(bus);
    if (!msg)
        return "";
    std::string text = "stream ended";
    if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *err = nullptr;
        gst_message_parse_error(msg, &err, nullptr);
        text = err ? err->message : "error";
        if (err)
            g_error_free(err);
    }
    gst_message_unref(msg);
    return text;
}

void IQIn::close()
{
    shut(pipe_);
}

}  // namespace rigface
