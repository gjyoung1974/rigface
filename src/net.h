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
#include <netinet/tcp.h>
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

/// A TCP connection to `host`:`port`, waiting at most `ms` for it: the socket
/// (blocking), or -1 with the reason in `why`. Keepalive and no delay are set:
/// what goes over it is short commands and their answers.
inline int tcp_connect(const std::string &host, int port, int ms, std::string &why)
{
    init();
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo *list = nullptr;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &list) != 0 || !list) {
        why = "no such host";
        return -1;
    }
    why = "no address";
    int s = -1;
    for (const addrinfo *a = list; a && s < 0; a = a->ai_next) {
        s = int(socket(a->ai_family, a->ai_socktype, a->ai_protocol));
        if (s < 0) {
            why = last_error();
            continue;
        }
        set_nonblocking(s);
        bool ok = ::connect(s, a->ai_addr, socklen_t(a->ai_addrlen)) == 0;
        if (!ok) {
#ifdef _WIN32
            const bool pending = WSAGetLastError() == WSAEWOULDBLOCK;
            WSAPOLLFD p = {SOCKET(s), POLLWRNORM, 0};
            const int n = pending ? WSAPoll(&p, 1, ms) : -1;
#else
            const bool pending = errno == EINPROGRESS;
            pollfd p = {s, POLLOUT, 0};
            const int n = pending ? poll(&p, 1, ms) : -1;
#endif
            if (!pending) {
                why = last_error();
            } else if (n == 0) {
                why = "no answer";
            } else {
                int err = 0;
                socklen_t len = sizeof err;
                getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&err), &len);
                ok = n > 0 && err == 0;
                if (!ok) {
#ifdef _WIN32
                    WSASetLastError(err);
#else
                    errno = err;
#endif
                    why = err ? last_error() : "no answer";
                }
            }
        }
        if (!ok) {
            close(s);
            s = -1;
        }
    }
    freeaddrinfo(list);
    if (s < 0)
        return -1;
#ifdef _WIN32
    u_long off = 0;
    ioctlsocket(SOCKET(s), FIONBIO, &off);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) & ~O_NONBLOCK);
#endif
    set_option(s, SOL_SOCKET, SO_KEEPALIVE, 1);
    set_option(s, IPPROTO_TCP, TCP_NODELAY, 1);
#ifdef SO_NOSIGPIPE
    set_option(s, SOL_SOCKET, SO_NOSIGPIPE, 1);     // macOS, iOS: no signal for a closed peer
#endif
    why.clear();
    return s;
}

/// Send all of `data`; false once the connection is gone.
inline bool send_all(int s, const char *data, size_t len)
{
#ifdef MSG_NOSIGNAL
    const int flags = MSG_NOSIGNAL;
#else
    const int flags = 0;
#endif
    while (len) {
        const auto n = ::send(s, data, int(len), flags);
        if (n <= 0)
            return false;
        data += n;
        len -= size_t(n);
    }
    return true;
}

}  // namespace rigface::net
