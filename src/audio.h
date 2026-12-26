// Speaker and microphone through GStreamer (PipeWire / PulseAudio / ALSA; Core Audio on
// macOS; WASAPI on Windows).
#pragma once

#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "radio.h"

typedef struct _GstElement GstElement;

namespace rigface {

constexpr int AUDIO_RATE = 48000;

/// A pipeline could not be built; what() is GStreamer's message.
struct AudioError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

/// A sound device the desktop knows of, and the GStreamer element that opens it.
struct AudioDevice {
    std::string name;                      // for people
    std::string element;                   // e.g. pulsesink device=alsa_output.usb-…
};

/// Playback (sinks) or capture (sources) devices, from GstDeviceMonitor:
/// PipeWire, PulseAudio or ALSA, whichever the system has. On Linux a child
/// process (this program again) does the asking, and none are listed if it
/// does not answer within a few seconds: see audio_devices_child().
std::vector<AudioDevice> audio_devices(bool sources);

/// First thing in main(): if this process is the child audio_devices() starts,
/// list the devices on standard output and give the exit status. A program
/// with audio.cpp in it that leaves this out would start itself all over.
std::optional<int> audio_devices_child(int argc, char **argv);

/// A QMX's own sound card (by name or element). Never the speaker or the
/// microphone: its capture is the I/Q the panel already reads, and its playback
/// is the radio's transmit audio, which in DIGI keys the transmitter by itself
/// (received audio played there goes straight back out on the air).
/// Inline: the phone and tablet apps have their own audio in place of
/// audio.cpp, and core.cpp asks this on all of them.
inline bool is_qmx_device(const std::string &name_or_element)
{
    // "QMX Transceiver Analog Stereo", alsa_output.usb-QRP_Labs_QMX_Transceiver-02…
    return name_or_element.find("QMX") != std::string::npos
        || name_or_element.find("QRP_Labs") != std::string::npos;
}

/// `sink` (as AudioOut takes it) playing in one ear only: the left (ear < 0)
/// or the right. For the two receivers, one in each. The phone and tablet's
/// own outputs have no such thing, and play both in both.
inline std::string ear_sink(const std::string &sink, int ear)
{
#if defined(__ANDROID__) || defined(RIGFACE_SIM_THREAD)
    (void)ear;
    return sink;
#else
    return (ear < 0 ? "left:" : "right:") + sink;
#endif
}

class AudioOut {
public:
    /// `sink`: a GStreamer element description; empty for the default output;
    /// or either made one ear's by ear_sink().
    /// `prompt`: for sound that answers a key (the CW sidetone), written a
    /// little at a time as it is wanted: the sound system is asked to keep as
    /// little waiting as it can, where it can be asked.
    explicit AudioOut(const std::string &sink = "", bool prompt = false);
    ~AudioOut();
    AudioOut(const AudioOut &) = delete;
    AudioOut &operator=(const AudioOut &) = delete;

    void write(const float *samples, size_t n);
    void close();

private:
    GstElement *pipe_ = nullptr;
    GstElement *src_ = nullptr;
};

/// Captures only while started, so the mic is closed during receive.
class MicIn {
public:
    using Callback = std::function<void(const float *samples, size_t n)>;
    explicit MicIn(Callback callback, const std::string &source = "");
    ~MicIn();
    MicIn(const MicIn &) = delete;
    MicIn &operator=(const MicIn &) = delete;

    void start();
    void stop();

private:
    Callback callback_;
    std::string source_;
    GstElement *pipe_ = nullptr;
};

/// Stereo capture from a radio whose sound card carries I (left) and Q (right).
class IQIn {
public:
    using Callback = std::function<void(std::vector<cfloat> &&iq)>;
    IQIn(const std::string &source, Callback callback);
    ~IQIn();
    IQIn(const IQIn &) = delete;
    IQIn &operator=(const IQIn &) = delete;

    /// Message of a pending pipeline error, or empty.
    std::string error();
    void close();

private:
    Callback callback_;
    GstElement *pipe_ = nullptr;
};

}  // namespace rigface
