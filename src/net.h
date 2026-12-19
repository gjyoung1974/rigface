// BSD sockets as the system has them: its own on Linux, macOS and the phones,
// Winsock on Windows. Included in place of <sys/socket.h> and its company;
// the few calls that differ between the two are wrapped here.
//
// What is left to the caller: buffers are passed as `char *` (Winsock's
// declarations want that, and the others take anything), and a socket is kept
// in an int, -1 when there is none.
#pragma once

#include <cerrno>
#include <cstring>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#ifndef SIO_UDP_CONNRESET                  // older MinGW headers leave it out
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace rigface::net {

/// Before the first socket of the program; calling it again does nothing.
inline void init()
{
#ifdef _WIN32
    static const int started = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data);
    }();
    (void)started;
#endif
}

/// A UDP socket, or -1.
///
/// On Windows a datagram sent to a port nobody listens on comes back as an
/// error from a later receive ("connection reset"), and goes on doing so:
/// that is switched off, for a radio that is not there yet is nothing a
/// receive should fail on.
inline int udp_socket()
{
    init();
    const int s = int(socket(AF_INET, SOCK_DGRAM, 0));
#ifdef _WIN32
    if (s >= 0) {
        BOOL report = FALSE;
        DWORD done = 0;
        WSAIoctl(SOCKET(s), SIO_UDP_CONNRESET, &report, sizeof report, nullptr, 0, &done, nullptr,
                 nullptr);
    }
#endif
    return s;
}

inline void close(int s)
{
#ifdef _WIN32
    closesocket(SOCKET(s));
#else
    ::close(s);
#endif
}

/// Wait up to `ms` for something to read: > 0 if there is, 0 if the time ran
/// out, < 0 on an error.
inline int wait_readable(int s, int ms)
{
#ifdef _WIN32
    WSAPOLLFD p = {SOCKET(s), POLLRDNORM, 0};
    return WSAPoll(&p, 1, ms);
#else
    pollfd p = {s, POLLIN, 0};
    return poll(&p, 1, ms);
#endif
}

inline void set_nonblocking(int s)
{
#ifdef _WIN32
    u_long on = 1;
    ioctlsocket(SOCKET(s), FIONBIO, &on);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
#endif
}

inline void set_option(int s, int level, int name, int value)
{
    setsockopt(s, level, name, reinterpret_cast<const char *>(&value), sizeof value);
}

/// Why the last socket call failed.
inline std::string last_error()
{
#ifdef _WIN32
    const int code = WSAGetLastError();
    char text[256] = "";
    FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, DWORD(code),
                   0, text, sizeof text, nullptr);
    std::string out = text;
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' '))
        out.pop_back();
    return out.empty() ? "socket error " + std::to_string(code) : out;
#else
    return std::strerror(errno);
#endif
}

}  // namespace rigface::net
