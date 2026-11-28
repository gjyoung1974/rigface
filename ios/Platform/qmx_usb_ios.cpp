// The QMX on USB, iPadOS. There are no serial ports here: the radio's CAT
// port is reached through this app's own USB driver (ios/Driver), which the
// user switches on once in Settings. The driver's bytes are put on a socket,
// so the QMX code reads, writes and select()s as it does on a serial port.
//
// The radio's sound card needs no driver: iPadOS has it as a USB audio
// device (audio_ios.mm).
#include "qmx.h"

#include <TargetConditionals.h>

#if TARGET_OS_SIMULATOR

namespace rigface::qmx {

std::vector<Port> find() { return {}; }
Port port_at(const std::string &tty) { return Port{tty, "", "", ""}; }
int open_serial(const std::string &) { throw IoError("no USB in the simulator"); }

}  // namespace rigface::qmx

#else

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <memory>
#include <thread>

#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <dispatch/dispatch.h>

#include "RigfaceSerialShared.h"

namespace rigface::qmx {

namespace {

const char USB[] = "usb";                  // the port's name here: there is one

/// The driver's service for the first QMX serial port, or 0. The caller releases it.
io_service_t driver()
{
    io_iterator_t it = IO_OBJECT_NULL;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceNameMatching(RIGFACE_SERIAL_SERVICE), &it)
        != KERN_SUCCESS)
        return IO_OBJECT_NULL;
    // a QMX can show up to three serial ports: CAT is the first interface
    io_service_t best = IO_OBJECT_NULL;
    long best_n = 0;
    while (io_service_t s = IOIteratorNext(it)) {
        long n = 255;
        if (CFTypeRef v = IORegistryEntrySearchCFProperty(s, kIOServicePlane, CFSTR("bInterfaceNumber"),
                                                          kCFAllocatorDefault,
                                                          kIORegistryIterateRecursively | kIORegistryIterateParents)) {
            if (CFGetTypeID(v) == CFNumberGetTypeID())
                CFNumberGetValue(static_cast<CFNumberRef>(v), kCFNumberLongType, &n);
            CFRelease(v);
        }
        if (!best || n < best_n) {
            if (best)
                IOObjectRelease(best);
            best = s;
            best_n = n;
        } else {
            IOObjectRelease(s);
        }
    }
    IOObjectRelease(it);
    return best;
}

/// One open port: the connection to the driver and our end of the socket.
struct Link {
    io_connect_t conn = IO_OBJECT_NULL;
    int fd = -1;                           // our end; the QMX code has the other
    IONotificationPortRef port = nullptr;
    dispatch_queue_t queue = nullptr;      // everything that reads from the driver
    bool closed = false;                   // on `queue`

    /// On `queue`, once: no callbacks come after it.
    void close()
    {
        closed = true;
        if (port)
            IONotificationPortDestroy(port);
        if (conn)
            IOServiceClose(conn);          // the driver forgets what we were waiting for
        if (fd >= 0)
            ::close(fd);
        port = nullptr;
        conn = IO_OBJECT_NULL;
        fd = -1;
    }
};

void wait_for_data(const std::shared_ptr<Link> &link);

/// Everything the driver has, onto the socket. On `queue`.
void drain(const std::shared_ptr<Link> &link)
{
    for (;;) {
        RigfaceSerialData d = {};
        size_t size = sizeof d;
        if (IOConnectCallStructMethod(link->conn, kRigfaceSerialRead, nullptr, 0, &d, &size) != KERN_SUCCESS) {
            link->closed = true;           // unplugged, or the driver was switched off
            shutdown(link->fd, SHUT_RDWR); // the QMX code reads end-of-file
            return;
        }
        if (!d.length)
            return;
        // the socket holds far more than the radio says in the time the QMX
        // code takes to read it; if it is ever full, those bytes are dropped
        (void)::send(link->fd, d.bytes, d.length, 0);
    }
}

void data_ready(void *refcon, IOReturn, void **, uint32_t)
{
    // made in wait_for_data(): ours now
    std::unique_ptr<std::weak_ptr<Link>> held(static_cast<std::weak_ptr<Link> *>(refcon));
    const std::shared_ptr<Link> link = held->lock();
    if (!link || link->closed)
        return;
    drain(link);
    if (!link->closed)
        wait_for_data(link);
}

/// Ask the driver to say when there is something to read. On `queue`.
void wait_for_data(const std::shared_ptr<Link> &link)
{
    // weak: a wait the driver never answers must not keep the port open
    auto *held = new std::weak_ptr<Link>(link);
    uint64_t ref[kIOAsyncCalloutCount] = {};
    ref[kIOAsyncCalloutFuncIndex] = reinterpret_cast<uint64_t>(&data_ready);
    ref[kIOAsyncCalloutRefconIndex] = reinterpret_cast<uint64_t>(held);
    if (IOConnectCallAsyncScalarMethod(link->conn, kRigfaceSerialWait, IONotificationPortGetMachPort(link->port),
                                       ref, kIOAsyncCalloutCount, nullptr, 0, nullptr, nullptr)
        != KERN_SUCCESS) {
        delete held;
        link->closed = true;
        shutdown(link->fd, SHUT_RDWR);
    }
}

/// The QMX code's writes, to the driver, until it closes its end.
void pump_out(const std::shared_ptr<Link> &link)
{
    for (;;) {
        uint8_t buf[kRigfaceSerialMax];
        const ssize_t n = ::recv(link->fd, buf, sizeof buf, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        if (IOConnectCallStructMethod(link->conn, kRigfaceSerialWrite, buf, size_t(n), nullptr, nullptr)
            != KERN_SUCCESS) {
            shutdown(link->fd, SHUT_RDWR);
            break;
        }
    }
    dispatch_sync(link->queue, ^{
        link->close();
    });
}

}  // namespace

std::vector<Port> find()
{
    const io_service_t s = driver();
    if (!s)
        return {};
    IOObjectRelease(s);
    return {port_at(USB)};
}

Port port_at(const std::string &)
{
    return Port{USB, USB, USB, "QMX"};
}

int open_serial(const std::string &)
{
    const io_service_t s = driver();
    if (!s)
        throw IoError("no QMX on USB (is its driver on? Settings, Rigface, Drivers)");
    auto link = std::make_shared<Link>();
    const kern_return_t ret = IOServiceOpen(s, mach_task_self(), 0, &link->conn);
    IOObjectRelease(s);
    if (ret != KERN_SUCCESS) {
        char why[64];
        std::snprintf(why, sizeof why, "the QMX's USB driver refused (0x%x)", unsigned(ret));
        throw IoError(why);
    }
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) {
        IOServiceClose(link->conn);
        throw IoError(std::strerror(errno));
    }
    for (int fd : pair) {
        const int on = 1;
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);   // a closed end is an error, not a signal
    }
    fcntl(pair[0], F_SETFL, fcntl(pair[0], F_GETFL) | O_NONBLOCK);
    link->fd = pair[1];
    link->queue = dispatch_queue_create("rigface.qmx.usb", DISPATCH_QUEUE_SERIAL);
    link->port = IONotificationPortCreate(kIOMainPortDefault);
    IONotificationPortSetDispatchQueue(link->port, link->queue);
    dispatch_async(link->queue, ^{
        wait_for_data(link);
    });
    std::thread([link] { pump_out(link); }).detach();
    return pair[0];
}

}  // namespace rigface::qmx

#endif
