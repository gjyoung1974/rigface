// Fetching spots in the background on iPadOS: the POTA feed with NSURLSession
// every minute, a DX cluster's telnet stream on a socket in a thread. Results
// come back on the main thread, as with the desktop's GIO version
// (spot_feed.cpp); the parsing is shared (spots.cpp).
#import <Foundation/Foundation.h>

#include "spot_feed.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <ctime>
#include <thread>

#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace rigface {

struct SpotFeed::State {
    std::atomic<bool> alive{true};
    std::atomic<bool> busy{false};         // a POTA fetch is under way
    std::atomic<bool> cancel{false};
    OnSpots on_spots;
    OnStatus on_status;
    dispatch_source_t timer = nil;         // the POTA poll
};

namespace {

using StatePtr = std::shared_ptr<SpotFeed::State>;

/// Run fn on the main thread, unless the feed it belongs to was stopped by then.
void post(const StatePtr &st, std::function<void()> fn)
{
    dispatch_async(dispatch_get_main_queue(), ^{
        if (st->alive)
            fn();
    });
}

void post_status(const StatePtr &st, const std::string &text)
{
    post(st, [st, text] {
        if (st->on_status)
            st->on_status(text);
    });
}

/// Sleep up to `seconds`, returning early (false) if cancelled.
bool nap(const StatePtr &st, double seconds)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (std::chrono::steady_clock::now() < end) {
        if (st->cancel)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    return !st->cancel;
}

/// A TCP connection to host:port, or -1 with `why` set. Gives up after 15 s.
int dial(const StatePtr &st, const std::string &host, int port, std::string &why)
{
    addrinfo hints = {}, *list = nullptr;
    hints.ai_socktype = SOCK_STREAM;
    if (const int rc = getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &list)) {
        why = gai_strerror(rc);
        return -1;
    }
    int sock = -1;
    why = "no address";
    for (addrinfo *a = list; a && sock < 0 && !st->cancel; a = a->ai_next) {
        const int s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (s < 0)
            continue;
        fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
        int rc = connect(s, a->ai_addr, a->ai_addrlen);
        if (rc < 0 && errno == EINPROGRESS) {
            rc = -1;
            for (int waited = 0; waited < 15000 && !st->cancel; waited += 200) {
                pollfd p = {s, POLLOUT, 0};
                if (poll(&p, 1, 200) > 0) {
                    int err = 0;
                    socklen_t len = sizeof err;
                    getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &len);
                    errno = err;
                    rc = err ? -1 : 0;
                    break;
                }
                errno = ETIMEDOUT;
            }
        }
        if (rc == 0) {
            fcntl(s, F_SETFL, fcntl(s, F_GETFL) & ~O_NONBLOCK);
            int one = 1;
            setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
            sock = s;
        } else {
            why = std::strerror(errno);
            close(s);
        }
    }
    freeaddrinfo(list);
    return sock;
}

void cluster_loop(const StatePtr &st, const std::string &host, int port, const std::string &call)
{
    while (!st->cancel) {
        std::string why;
        const int sock = dial(st, host, port, why);
        if (sock < 0) {
            if (st->cancel)
                break;
            post_status(st, "DX cluster " + host + ": " + why);
            nap(st, 30);
            continue;
        }
        why.clear();
        std::string pending;               // text after the last newline
        bool logged_in = false;
        int quiet = 0;                     // read timeouts in a row
        auto send_all = [&](const std::string &s) {
            for (size_t at = 0; at < s.size() && why.empty();) {
                const ssize_t n = send(sock, s.data() + at, s.size() - at, 0);
                if (n <= 0)
                    why = std::strerror(errno);
                else
                    at += size_t(n);
            }
        };
        auto login = [&] {
            logged_in = true;
            send_all(call + "\r\n");
            post_status(st, "");
        };
        while (why.empty() && !st->cancel) {
            pollfd p = {sock, POLLIN, 0};
            // short waits, so stopping the feed is noticed; five seconds of nothing is "quiet"
            bool readable = false;
            for (int waited = 0; waited < 5000 && !st->cancel && !readable; waited += 200)
                readable = poll(&p, 1, 200) > 0;
            if (st->cancel)
                break;
            if (!readable) {
                if (!logged_in)            // no prompt we know: log in anyway
                    login();
                else if (++quiet * 5 > 600) // ten minutes of nothing: start over
                    why = "no data";
                continue;
            }
            char buf[4096];
            const ssize_t n = recv(sock, buf, sizeof buf, 0);
            if (n <= 0) {
                why = n == 0 ? "closed by the cluster" : std::strerror(errno);
                break;
            }
            quiet = 0;
            std::string reply;
            pending += spots::strip_telnet(std::string(buf, size_t(n)), reply);
            if (!reply.empty())
                send_all(reply);
            if (!logged_in) {
                std::string low = pending;
                for (char &ch : low)
                    ch = char(std::tolower(static_cast<unsigned char>(ch)));
                if (low.find("login") != std::string::npos || low.find("call") != std::string::npos)
                    login();
            }
            std::vector<spots::Spot> got;
            const int64_t now = int64_t(std::time(nullptr));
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
        close(sock);
        if (st->cancel)
            break;
        post_status(st, "DX cluster " + host + ": " + why + "; reconnecting");
        nap(st, 30);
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
    if (state_->timer)
        dispatch_source_cancel(state_->timer);
    state_->timer = nil;
    state_->alive = false;
    state_->cancel = true;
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
    dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
    dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, spots::POTA_POLL_S * NSEC_PER_SEC),
                              spots::POTA_POLL_S * NSEC_PER_SEC, NSEC_PER_SEC);
    const StatePtr st = state_;
    dispatch_source_set_event_handler(timer, ^{
        if (st->alive)                     // stop() cancels the timer before `this` can go
            this->poll_pota();
    });
    dispatch_resume(timer);
    state_->timer = timer;
}

void SpotFeed::poll_pota()
{
    const StatePtr st = state_;
    if (st->busy.exchange(true))
        return;
    NSString *where = [NSString stringWithFormat:@"https://%s%s", spots::POTA_HOST, spots::POTA_PATH];
    NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:[NSURL URLWithString:where]];
    req.timeoutInterval = 20;
    req.cachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
    [req setValue:@"rigface" forHTTPHeaderField:@"User-Agent"];
    [req setValue:@"application/json" forHTTPHeaderField:@"Accept"];
    [[NSURLSession.sharedSession
        dataTaskWithRequest:req
          completionHandler:^(NSData *data, NSURLResponse *resp, NSError *err) {
              st->busy = false;
              if (st->cancel)
                  return;
              std::string error;
              std::vector<spots::Spot> got;
              const NSInteger code = [resp isKindOfClass:NSHTTPURLResponse.class]
                                         ? static_cast<NSHTTPURLResponse *>(resp).statusCode
                                         : 0;
              if (err) {
                  error = err.localizedDescription.UTF8String ?: "network error";
              } else if (code != 200) {
                  error = "HTTP " + std::to_string(code);
              } else {
                  const std::string body(static_cast<const char *>(data.bytes), data.length);
                  got = spots::parse_pota(body);
                  if (got.empty() && body.find('[') == std::string::npos)
                      error = "unexpected reply";
              }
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
          }] resume];
}

void SpotFeed::start_cluster(const std::string &host, int port, const std::string &call)
{
    stop();
    state_->alive = true;
    const StatePtr st = state_;
    std::thread([st, host, port, call] { cluster_loop(st, host, port, call); }).detach();
}

}  // namespace rigface
