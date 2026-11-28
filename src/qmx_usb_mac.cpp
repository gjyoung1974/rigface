// Finding a QMX and its sound card on macOS: the I/O Registry for the serial
// ports and the USB device behind them, Core Audio for the sound card.
#include "qmx.h"

#include <algorithm>
#include <cctype>
#include <cstdio>

#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOBSD.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/serial/IOSerialKeys.h>

namespace rigface::qmx {

namespace {

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

std::string text_of(CFTypeRef ref)         // takes the reference
{
    std::string out;
    if (ref && CFGetTypeID(ref) == CFStringGetTypeID()) {
        char buf[512];
        if (CFStringGetCString(static_cast<CFStringRef>(ref), buf, sizeof buf, kCFStringEncodingUTF8))
            out = buf;
    }
    if (ref)
        CFRelease(ref);
    return out;
}

/// A property of the serial port's own registry entry.
std::string own(io_registry_entry_t e, CFStringRef key)
{
    return text_of(IORegistryEntryCreateCFProperty(e, key, kCFAllocatorDefault, 0));
}

/// A property of the USB device the serial port belongs to.
CFTypeRef above(io_registry_entry_t e, CFStringRef key)
{
    return IORegistryEntrySearchCFProperty(e, kIOServicePlane, key, kCFAllocatorDefault,
                                           kIORegistryIterateRecursively | kIORegistryIterateParents);
}

/// One USB serial port: both device nodes and what its USB device says of itself.
struct Serial {
    std::string cu, tty;                   // /dev/cu.usbmodem…, /dev/tty.usbmodem…
    std::string vendor, product, serial;
    uint32_t location = 0;                 // where on the bus: one number per USB device
    bool usb = false;
};

std::vector<Serial> serial_ports()
{
    std::vector<Serial> out;
    io_iterator_t it = 0;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching(kIOSerialBSDServiceValue),
                                     &it) != KERN_SUCCESS)
        return out;
    while (io_object_t e = IOIteratorNext(it)) {
        Serial s;
        s.cu = own(e, CFSTR(kIOCalloutDeviceKey));
        s.tty = own(e, CFSTR(kIODialinDeviceKey));
        s.vendor = text_of(above(e, CFSTR("USB Vendor Name")));
        s.product = text_of(above(e, CFSTR("USB Product Name")));
        s.serial = text_of(above(e, CFSTR("USB Serial Number")));
        if (CFTypeRef n = above(e, CFSTR("locationID"))) {
            if (CFGetTypeID(n) == CFNumberGetTypeID())
                s.usb = CFNumberGetValue(static_cast<CFNumberRef>(n), kCFNumberSInt32Type, &s.location);
            CFRelease(n);
        }
        IOObjectRelease(e);
        if (!s.cu.empty())
            out.push_back(s);
    }
    IOObjectRelease(it);
    // usbmodem14201 before usbmodem14203: the QMX's first port is its CAT port
    std::sort(out.begin(), out.end(), [](const Serial &a, const Serial &b) {
        return a.cu.size() != b.cu.size() ? a.cu.size() < b.cu.size() : a.cu < b.cu;
    });
    return out;
}

// ---- Core Audio --------------------------------------------------------------

struct Card {
    AudioDeviceID id = 0;
    std::string uid, name;
    bool in = false, out = false, usb = false;
};

template <typename T>
bool get(AudioObjectID obj, AudioObjectPropertySelector sel, T &value,
         AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal)
{
    const AudioObjectPropertyAddress a = {sel, scope, kAudioObjectPropertyElementMain};
    UInt32 size = sizeof value;
    return AudioObjectGetPropertyData(obj, &a, 0, nullptr, &size, &value) == noErr;
}

bool has_streams(AudioObjectID dev, AudioObjectPropertyScope scope)
{
    const AudioObjectPropertyAddress a = {kAudioDevicePropertyStreams, scope,
                                          kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    return AudioObjectGetPropertyDataSize(dev, &a, 0, nullptr, &size) == noErr && size > 0;
}

std::vector<Card> cards()
{
    std::vector<Card> out;
    const AudioObjectPropertyAddress a = {kAudioHardwarePropertyDevices,
                                          kAudioObjectPropertyScopeGlobal,
                                          kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &a, 0, nullptr, &size) != noErr)
        return out;
    std::vector<AudioDeviceID> ids(size / sizeof(AudioDeviceID));
    if (ids.empty()
        || AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, nullptr, &size, ids.data())
               != noErr)
        return out;
    ids.resize(size / sizeof(AudioDeviceID));
    for (AudioDeviceID id : ids) {
        Card c;
        c.id = id;
        CFStringRef s = nullptr;
        if (get(id, kAudioDevicePropertyDeviceUID, s))
            c.uid = text_of(s);
        s = nullptr;
        if (get(id, kAudioObjectPropertyName, s))
            c.name = text_of(s);
        UInt32 transport = 0;
        c.usb = get(id, kAudioDevicePropertyTransportType, transport)
                && transport == kAudioDeviceTransportTypeUSB;
        c.in = has_streams(id, kAudioObjectPropertyScopeInput);
        c.out = has_streams(id, kAudioObjectPropertyScopeOutput);
        out.push_back(c);
    }
    return out;
}

/// Whether this sound card is on the USB device the serial port is on. The
/// USB audio driver puts the device's serial number, or failing that its bus
/// location, in the card's UID; a card that only says it is a QMX is taken
/// when nothing ties it to the port.
int match(const Card &c, const Serial &s)
{
    if (!c.usb)
        return 0;
    const std::string uid = lower(c.uid);
    char loc[16];
    std::snprintf(loc, sizeof loc, "%x", unsigned(s.location));
    if (s.usb && s.location && uid.find(loc) != std::string::npos)
        return 3;
    if (s.serial.size() >= 4 && uid.find(lower(s.serial)) != std::string::npos)
        return 2;
    const std::string text = uid + " " + lower(c.name);
    if (text.find("qmx") != std::string::npos || text.find("qrp labs") != std::string::npos)
        return 1;
    return 0;
}

Port port_of(const std::string &tty, const Serial &s)
{
    Port p{tty, "", "", s.product.empty() ? "QMX" : s.product};
    int best_in = 0, best_out = 0;
    for (const Card &c : cards()) {
        const int m = match(c, s);
        // Core Audio's device numbers last until the card is unplugged, which
        // is as long as this connection does.
        if (c.in && m > best_in) {
            best_in = m;
            p.audio_in = "osxaudiosrc device=" + std::to_string(c.id);
        }
        if (c.out && m > best_out) {
            best_out = m;
            p.audio_out = "osxaudiosink device=" + std::to_string(c.id);
        }
    }
    return p;
}

bool is_qmx(const Serial &s)
{
    const std::string text = lower(s.vendor + " " + s.product);
    return text.find("qrp labs") != std::string::npos || text.find("qmx") != std::string::npos;
}

}  // namespace

std::vector<Port> find()
{
    std::vector<Port> out;
    std::vector<uint32_t> seen;
    for (const Serial &s : serial_ports()) {
        // a QMX can show up to three serial ports
        if (!s.usb || !is_qmx(s) || std::find(seen.begin(), seen.end(), s.location) != seen.end())
            continue;
        seen.push_back(s.location);
        out.push_back(port_of(s.cu, s));
    }
    return out;
}

Port port_at(const std::string &tty)
{
    for (const Serial &s : serial_ports())
        if (s.cu == tty || s.tty == tty)
            return port_of(tty, s);
    return {tty, "", "", "QMX"};
}

}  // namespace rigface::qmx
