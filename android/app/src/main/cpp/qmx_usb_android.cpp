// The QMX on USB, Android. There are no serial ports for an app here: the
// radio's CAT port is reached through Android's USB host API, which is
// Kotlin's to use (QmxUsb.kt). It puts the port's bytes on a socket, so the
// QMX code reads, writes and select()s as it does on a serial port.
//
// The radio's sound card needs none of this: Android has it as a USB audio
// device (audio_android.cpp).
#include "qmx.h"

#include <fcntl.h>

#include "jni_util.h"

namespace rigface::qmx {

namespace {

const char USB[] = "usb";                  // the port's name here: there is one

}  // namespace

std::vector<Port> find()
{
    const bool there = android::env()->CallStaticBooleanMethod(android::platform(),
                                                               android::platform_method("qmxPresent", "()Z"));
    if (android::threw() || !there)
        return {};
    return {port_at(USB)};
}

Port port_at(const std::string &)
{
    return Port{USB, USB, USB, "QMX"};
}

int open_serial(const std::string &)
{
    // our end of the socket, or why not (QmxUsb.open)
    const jint fd = android::env()->CallStaticIntMethod(android::platform(),
                                                        android::platform_method("qmxOpen", "()I"));
    if (android::threw())
        throw IoError("the USB port could not be opened");
    switch (fd) {
    case -1: throw IoError("no QMX on USB");
    case -2: throw IoError("allow Rigface to use the QMX: it connects when you do");
    default: break;
    }
    if (fd < 0)
        throw IoError("the QMX's USB serial port could not be opened");
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    return fd;
}

}  // namespace rigface::qmx
