#include "spot_feed.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>

#include <gio/gio.h>

namespace rigface {

struct SpotFeed::State {
    std::atomic<bool> alive{true};
    std::atomic<bool> busy{false};         // a POTA fetch is under way
    GCancellable *cancel = g_cancellable_new();
    OnSpots on_spots;
    OnStatus on_status;
    ~State() { g_object_unref(cancel); }
};

namespace {

using StatePtr = std::shared_ptr<SpotFeed::State>;

/// Run fn on the main thread, unless the feed it belongs to was stopped by then.
void post(const StatePtr &st, std::function<void()> fn)
{
    struct Job {
        StatePtr st;
        std::function<void()> fn;
    };
    g_main_context_invoke_full(
        nullptr, G_PRIORITY_DEFAULT,
        +[](gpointer data) -> gboolean {
            auto *j = static_cast<Job *>(data);
            if (j->st->alive)
                j->fn();
            return G_SOURCE_REMOVE;
        },
        new Job{st, std::move(fn)}, +[](gpointer data) { delete static_cast<Job *>(data); });
}

void post_status(const StatePtr &st, const std::string &text)
{
    post(st, [st, text] {
        if (st->on_status)
            st->on_status(text);
    });
}

std::string message(GError *err)
{
    std::string m = err ? err->message : "unknown error";
    g_clear_error(&err);
    return m;
}

/// Run work(cancellable) in a GTask thread; it keeps the state alive.
void run_in_thread(const StatePtr &st, std::function<void(GCancellable *)> work)
{
    struct Job {
        StatePtr st;
        std::function<void(GCancellable *)> work;
    };
    GTask *task = g_task_new(nullptr, st->cancel, nullptr, nullptr);
    g_task_set_task_data(task, new Job{st, std::move(work)},
                         +[](gpointer data) { delete static_cast<Job *>(data); });
    g_task_run_in_thread(task, +[](GTask *, gpointer, gpointer data, GCancellable *c) {
        static_cast<Job *>(data)->work(c);
    });
    g_object_unref(task);
}

/// Sleep up to `seconds`, returning early (false) if cancelled.
bool nap(GCancellable *c, double seconds)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (std::chrono::steady_clock::now() < end) {
        if (g_cancellable_is_cancelled(c))
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    return !g_cancellable_is_cancelled(c);
}

/// GET https://host/path; the whole response, or empty with `error` set.
std::optional<std::string> https_get(const char *host, const char *path, GCancellable *c,
                                     std::string &error)
{
    GSocketClient *client = g_socket_client_new();
    g_socket_client_set_tls(client, TRUE);
    g_socket_client_set_timeout(client, 20);
    // A packaged program (Rigface.app) carries its own certificate authorities,
    // since the TLS library's built-in path is that of the machine it was built on.
    if (const char *ca = g_getenv("RIGFACE_CA_FILE"))
        if (GTlsDatabase *db = g_tls_file_database_new(ca, nullptr))
            g_signal_connect_data(
                client, "event",
                G_CALLBACK(+[](GSocketClient *, GSocketClientEvent event, GSocketConnectable *,
                               GIOStream *io, gpointer db) {
                    if (event == G_SOCKET_CLIENT_TLS_HANDSHAKING)
                        g_tls_connection_set_database(G_TLS_CONNECTION(io), G_TLS_DATABASE(db));
                }),
                db, +[](gpointer db, GClosure *) { g_object_unref(db); }, GConnectFlags(0));
    GError *err = nullptr;
    GSocketConnection *conn = g_socket_client_connect_to_host(client, host, 443, c, &err);
    g_object_unref(client);
    if (!conn) {
        error = message(err);
        if (error.find("TLS") != std::string::npos)
            error += " (is glib-networking installed?)";
        return std::nullopt;
    }
    const std::string req = std::string("GET ") + path + " HTTP/1.1\r\nHost: " + host
                            + "\r\nUser-Agent: rigface\r\nAccept: application/json\r\n"
                              "Connection: close\r\n\r\n";
    std::string resp;
    GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(conn));
    GInputStream *in = g_io_stream_get_input_stream(G_IO_STREAM(conn));
    bool ok = g_output_stream_write_all(out, req.data(), req.size(), nullptr, c, &err);
    while (ok) {
        char buf[16384];
        const gssize n = g_input_stream_read(in, buf, sizeof buf, c, &err);
        if (n < 0)
            ok = false;
        else if (n == 0)
            break;
        else
            resp.append(buf, size_t(n));
        if (resp.size() > (8u << 20))      // nobody's spot list is this long
            break;
    }
    g_io_stream_close(G_IO_STREAM(conn), nullptr, nullptr);
    g_object_unref(conn);
    // a TLS server may end without close_notify once the body is complete
    if (!ok && resp.empty()) {
        error = message(err);
        return std::nullopt;
    }
    g_clear_error(&err);
    return resp;
}

/// Telnet negotiation (IAC sequences) out of the stream; refuse every option.
std::string strip_telnet(const std::string &in, std::string &reply)
{
    std::string out;
    for (size_t i = 0; i < in.size(); ++i) {
        const unsigned char ch = static_cast<unsigned char>(in[i]);
        if (ch != 255) {
            out += char(ch);
            continue;
        }
        if (i + 1 >= in.size())
            break;
        const unsigned char cmd = static_cast<unsigned char>(in[i + 1]);
        if (cmd >= 251 && cmd <= 254 && i + 2 < in.size()) {    // WILL WONT DO DONT
            const unsigned char opt = static_cast<unsigned char>(in[i + 2]);
            if (cmd == 251)                // WILL -> DONT
                reply += std::string{char(255), char(254), char(opt)};
            else if (cmd == 253)           // DO -> WONT
                reply += std::string{char(255), char(252), char(opt)};
            i += 2;
        } else {
            i += 1;
        }
    }
    return out;
}

void cluster_loop(const StatePtr &st, const std::string &host, int port, const std::string &call,
                  GCancellable *c)
{
    while (!g_cancellable_is_cancelled(c)) {
        GSocketClient *client = g_socket_client_new();
        g_socket_client_set_timeout(client, 15);
        GError *err = nullptr;
        GSocketConnection *conn = g_socket_client_connect_to_host(client, host.c_str(), guint16(port), c, &err);
        g_object_unref(client);
        if (!conn) {
            if (g_cancellable_is_cancelled(c))
                break;
            post_status(st, "DX cluster " + host + ": " + message(err));
            nap(c, 30);
            continue;
        }
        g_socket_set_timeout(g_socket_connection_get_socket(conn), 5);
        GInputStream *in = g_io_stream_get_input_stream(G_IO_STREAM(conn));
        GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(conn));
        std::string pending;               // text after the last newline
        bool logged_in = false;
        int quiet = 0;                     // read timeouts in a row
        std::string why;
        auto send = [&](const std::string &s) {
            GError *e = nullptr;
            if (!g_output_stream_write_all(out, s.data(), s.size(), nullptr, c, &e))
                why = message(e);
        };
        auto login = [&] {
            logged_in = true;
            send(call + "\r\n");
            post_status(st, "");
        };
        while (why.empty() && !g_cancellable_is_cancelled(c)) {
            char buf[4096];
            const gssize n = g_input_stream_read(in, buf, sizeof buf, c, &err);
            if (n < 0 && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_TIMED_OUT)) {
                g_clear_error(&err);
                if (!logged_in)            // no prompt we know: log in anyway
                    login();
                else if (++quiet * 5 > 600) // ten minutes of nothing: start over
                    why = "no data";
                continue;
            }
            if (n <= 0) {
                why = n == 0 ? "closed by the cluster" : message(err);
                break;
            }
            quiet = 0;
            std::string reply;
            pending += strip_telnet(std::string(buf, size_t(n)), reply);
            if (!reply.empty())
                send(reply);
            if (!logged_in) {
                std::string low = pending;
                for (char &ch : low)
                    ch = char(std::tolower(static_cast<unsigned char>(ch)));
                if (low.find("login") != std::string::npos || low.find("call") != std::string::npos)
                    login();
            }
            std::vector<spots::Spot> got;
            const int64_t now = g_get_real_time() / 1000000;
            for (size_t eol; (eol = pending.find('\n')) != std::string::npos;) {
                if (auto s = spots::parse_cluster(pending.substr(0, eol), now))
                    got.push_back(std::move(*s));
                pending.erase(0, eol + 1);
            }
            if (pending.size() > 4096)
                pending.clear();
            if (!got.empty())
                post(st, [st, got] {
                    if (st->on_spots)
                        st->on_spots(got, false);
                });
        }
        g_io_stream_close(G_IO_STREAM(conn), nullptr, nullptr);
        g_object_unref(conn);
        if (g_cancellable_is_cancelled(c))
            break;
        post_status(st, "DX cluster " + host + ": " + why + "; reconnecting");
        nap(c, 30);
    }
}

}  // namespace

SpotFeed::SpotFeed(OnSpots on_spots, OnStatus on_status)
    : state_(std::make_shared<State>())
{
    state_->alive = false;
    state_->on_spots = std::move(on_spots);
    state_->on_status = std::move(on_status);
}

SpotFeed::~SpotFeed()
{
    stop();
}

bool SpotFeed::running() const
{
    return state_->alive;
}

void SpotFeed::stop()
{
    if (timer_)
        g_source_remove(timer_);
    timer_ = 0;
    state_->alive = false;
    g_cancellable_cancel(state_->cancel);
    // a fresh state for the next start; workers of this one see it dead
    auto next = std::make_shared<State>();
    next->alive = false;
    next->on_spots = state_->on_spots;
    next->on_status = state_->on_status;
    state_ = next;
}

void SpotFeed::start_pota()
{
    stop();
    state_->alive = true;
    poll_pota();
    timer_ = g_timeout_add_seconds(
        spots::POTA_POLL_S,
        +[](gpointer self) -> gboolean {
            static_cast<SpotFeed *>(self)->poll_pota();
            return G_SOURCE_CONTINUE;
        },
        this);
}

void SpotFeed::poll_pota()
{
    const StatePtr st = state_;
    if (st->busy.exchange(true))
        return;
    run_in_thread(st, [st](GCancellable *c) {
        std::string error;
        const std::optional<std::string> resp = https_get(spots::POTA_HOST, spots::POTA_PATH, c, error);
        std::optional<std::string> body;
        if (resp)
            body = spots::http_body(*resp, &error);
        std::vector<spots::Spot> got;
        if (body) {
            got = spots::parse_pota(*body);
            if (got.empty() && body->find('[') == std::string::npos)
                error = "unexpected reply";
        }
        st->busy = false;
        if (g_cancellable_is_cancelled(c))
            return;
        if (!error.empty()) {
            post_status(st, std::string("POTA spots: ") + error);
            return;
        }
        post(st, [st, got] {
            if (st->on_status)
                st->on_status("");
            if (st->on_spots)
                st->on_spots(got, true);
        });
    });
}

void SpotFeed::start_cluster(const std::string &host, int port, const std::string &call)
{
    stop();
    state_->alive = true;
    const StatePtr st = state_;
    run_in_thread(st, [st, host, port, call](GCancellable *c) { cluster_loop(st, host, port, call, c); });
}

}  // namespace rigface
