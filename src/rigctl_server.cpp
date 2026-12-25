// rigctl::Server: the rigctld protocol, or flrig's, on a TCP port, in the GLib
// main loop, so that every command runs on the GTK thread like the panel's own
// controls.
#include <stdexcept>

#ifdef _WIN32
#include <winsock2.h>                      // IPPROTO_TCP, TCP_NODELAY
#else
#include <netinet/in.h>
#include <netinet/tcp.h>
#endif

#include <gio/gio.h>

#include "rigctl.h"

namespace rigctl {

struct Server::Client {
    Server *server;
    GSocketConnection *conn;
    GSource *source = nullptr;
    std::unique_ptr<Conn> session;

    Client(Server *s, GSocketConnection *c, std::unique_ptr<Conn> proto)
        : server(s), conn(G_SOCKET_CONNECTION(g_object_ref(c))), session(std::move(proto))
    {
    }
    ~Client()
    {
        if (source) {
            g_source_destroy(source);
            g_source_unref(source);
        }
        g_io_stream_close(G_IO_STREAM(conn), nullptr, nullptr);
        g_object_unref(conn);
    }

    /// False when the connection is to be dropped.
    bool readable()
    {
        GSocket *sock = g_socket_connection_get_socket(conn);
        char buf[1024];
        GError *err = nullptr;
        const gssize n = g_socket_receive(sock, buf, sizeof buf, nullptr, &err);
        if (n < 0) {
            const bool again = g_error_matches(err, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK);
            g_error_free(err);
            return again;
        }
        if (n == 0)
            return false;
        const std::string reply = session->feed(std::string(buf, size_t(n)));
        // Replies are short; a client that lets them fill the socket's buffer is not reading.
        for (size_t at = 0; at < reply.size();) {
            const gssize sent = g_socket_send(sock, reply.data() + at, reply.size() - at, nullptr, &err);
            if (sent <= 0) {
                if (err)
                    g_error_free(err);
                return false;
            }
            at += size_t(sent);
        }
        return !session->quit();
    }
};

namespace {

gboolean on_readable(GSocket *, GIOCondition, gpointer data)
{
    auto *c = static_cast<Server::Client *>(data);
    if (c->readable())
        return G_SOURCE_CONTINUE;
    c->server->drop_client(c);             // deletes c
    return G_SOURCE_REMOVE;
}

}  // namespace

Server::Server(Make make) : make_(std::move(make)) {}

Server::~Server()
{
    stop();
}

void Server::drop_client(Client *c)
{
    for (auto it = clients_.begin(); it != clients_.end(); ++it)
        if (it->get() == c) {
            clients_.erase(it);
            return;
        }
}

void Server::start(const std::string &address, int port)
{
    stop();
    GSocketService *service = g_socket_service_new();
    auto listen = [&](const char *addr, GError **err) {
        GInetAddress *inet = g_inet_address_new_from_string(addr);
        if (!inet) {
            g_set_error(err, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "not an IP address: %s", addr);
            return false;
        }
        GSocketAddress *sa = g_inet_socket_address_new(inet, guint16(port));
        const bool ok = g_socket_listener_add_address(G_SOCKET_LISTENER(service), sa,
                                                      G_SOCKET_TYPE_STREAM, G_SOCKET_PROTOCOL_TCP,
                                                      nullptr, nullptr, err);
        g_object_unref(sa);
        g_object_unref(inet);
        return ok;
    };
    GError *err = nullptr;
    bool ok;
    if (address.empty() || address == "localhost") {
        ok = listen("127.0.0.1", &err);
        if (ok)
            listen("::1", nullptr);        // as well, where the machine has IPv6
    } else if (address == "*") {
        ok = g_socket_listener_add_inet_port(G_SOCKET_LISTENER(service), guint16(port), nullptr, &err);
    } else {
        ok = listen(address.c_str(), &err);
    }
    if (!ok) {
        const std::string msg = err ? err->message : "cannot listen";
        if (err)
            g_error_free(err);
        g_socket_listener_close(G_SOCKET_LISTENER(service));
        g_object_unref(service);
        throw std::runtime_error(msg);
    }
    auto incoming = +[](GSocketService *, GSocketConnection *conn, GObject *, gpointer self) -> gboolean {
        auto *s = static_cast<Server *>(self);
        auto c = std::make_unique<Client>(s, conn, s->make_());
        GSocket *sock = g_socket_connection_get_socket(conn);
        g_socket_set_blocking(sock, FALSE);
        g_socket_set_option(sock, IPPROTO_TCP, TCP_NODELAY, 1, nullptr);
        c->source = g_socket_create_source(sock, GIOCondition(G_IO_IN | G_IO_HUP | G_IO_ERR), nullptr);
        g_source_set_callback(c->source, G_SOURCE_FUNC(on_readable), c.get(), nullptr);
        g_source_attach(c->source, nullptr);
        s->clients_.push_back(std::move(c));
        return TRUE;
    };
    g_signal_connect(service, "incoming", G_CALLBACK(incoming), this);
    g_socket_service_start(service);
    service_ = service;
}

void Server::stop()
{
    clients_.clear();
    if (service_) {
        g_socket_service_stop(service_);
        g_socket_listener_close(G_SOCKET_LISTENER(service_));
        g_signal_handlers_disconnect_by_data(service_, this);
        g_object_unref(service_);
        service_ = nullptr;
    }
}

}  // namespace rigctl
