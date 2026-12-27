#include "sim.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "net.h"
#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#else
#include <termios.h>
#endif

namespace rigface::sim {

namespace {

/// Windows wakes sleepers on a 15.6 ms tick unless asked for better, and the
/// streams here are paced in steps of 10.
void fine_timer()
{
#ifdef _WIN32
    static const MMRESULT asked = timeBeginPeriod(1);
    (void)asked;
#endif
}

/// Whether the process that started this one (`parent`, if not 0) has ended.
bool parent_gone(int parent)
{
    if (!parent)
        return false;
#ifdef _WIN32
    // a process id can be given out again, so the process is held on to
    static const HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, DWORD(parent));
    return !process || WaitForSingleObject(process, 0) != WAIT_TIMEOUT;
#else
    return getppid() != parent;
#endif
}

constexpr int RATES[] = {48000, 96000, 192000, 384000};
constexpr double FS_DBM = -12.0;           // antenna level that hits ADC full scale at 0 dB gain
constexpr double TWO_PI = 2.0 * M_PI;

struct Ham {
    double start, phone, end;              // band start, phone segment start, band end
};
const Ham HAM[] = {{1.8e6, 1.84e6, 2.0e6}, {3.5e6, 3.6e6, 4.0e6}, {7.0e6, 7.05e6, 7.3e6},
                   {10.1e6, 10.15e6, 10.15e6}, {14.0e6, 14.1e6, 14.35e6},
                   {18.068e6, 18.11e6, 18.168e6}, {21.0e6, 21.15e6, 21.45e6},
                   {24.89e6, 24.93e6, 24.99e6}, {28.0e6, 28.3e6, 29.7e6}};
struct Broadcast {
    double start, end, step;               // step: channel spacing
};
const Broadcast BROADCAST[] = {{0.53e6, 1.7e6, 10e3}, {5.9e6, 6.2e6, 5e3}, {7.3e6, 7.45e6, 5e3},
                               {9.4e6, 9.9e6, 5e3}, {11.6e6, 12.1e6, 5e3},
                               {13.57e6, 13.87e6, 5e3}, {15.1e6, 15.8e6, 5e3},
                               {17.48e6, 17.9e6, 5e3}};
const double NOISE_F[] = {1e6, 4e6, 7e6, 14e6, 21e6, 30e6};
const double NOISE_DBM_HZ[] = {-135, -140, -145, -152, -158, -162};
constexpr double ADC_DBFS_HZ = -152.0;
const double NOTES[] = {262, 294, 330, 392, 440, 523};

const char *morse(char c)
{
    static const char *const LETTERS[] = {
        ".-", "-...", "-.-.", "-..", ".", "..-.", "--.", "....", "..", ".---", "-.-", ".-..",
        "--", "-.", "---", ".--.", "--.-", ".-.", "...", "-", "..-", "...-", ".--", "-..-",
        "-.--", "--.."};
    static const char *const DIGITS[] = {"-----", ".----", "..---", "...--", "....-",
                                         ".....", "-....", "--...", "---..", "----."};
    if (c >= 'A' && c <= 'Z')
        return LETTERS[c - 'A'];
    if (c >= '0' && c <= '9')
        return DIGITS[c - '0'];
    return "";
}

/// CRC-32 (the zlib one) of the arguments as little-endian 64-bit integers.
uint32_t hash(std::initializer_list<int64_t> values)
{
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        ready = true;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (int64_t v : values)
        for (int b = 0; b < 8; ++b)
            crc = table[(crc ^ uint8_t(uint64_t(v) >> (8 * b))) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

std::vector<float> morse_bits(const std::string &text)
{
    std::vector<float> bits;
    for (char ch : text) {
        if (ch == ' ') {
            bits.insert(bits.end(), 4, 0.0f);
            continue;
        }
        for (const char *sym = morse(ch); *sym; ++sym) {
            bits.insert(bits.end(), *sym == '-' ? 3 : 1, 1.0f);
            bits.push_back(0.0f);
        }
        bits.insert(bits.end(), 2, 0.0f);
    }
    bits.insert(bits.end(), 14, 0.0f);
    return bits;
}

std::string callsign(uint32_t h)
{
    static const char *const PREFIX[] = {"K", "W", "N", "DL", "G", "JA", "VK", "EA"};
    std::string s = PREFIX[h % 8];
    s += char('0' + (h >> 3) % 10);
    s += char('A' + (h >> 7) % 26);
    s += char('A' + (h >> 12) % 26);
    s += char('A' + (h >> 17) % 26);
    return s;
}

/// Channel numbers k with max(lo, a) <= k * step <= min(hi, b).
void slots(double lo, double hi, double a, double b, double step, int64_t &first, int64_t &last)
{
    first = int64_t(std::ceil(std::max(lo, a) / step));
    last = int64_t(std::floor(std::min(hi, b) / step));
}

double interp(double x, const double *xs, const double *ys, int n)
{
    if (x <= xs[0])
        return ys[0];
    for (int i = 1; i < n; ++i)
        if (x <= xs[i])
            return ys[i - 1] + (ys[i] - ys[i - 1]) * (x - xs[i - 1]) / (xs[i] - xs[i - 1]);
    return ys[n - 1];
}

inline double frac(double x)
{
    return x - std::floor(x);
}

/// exp(2*pi*j*cycles)
inline cfloat phasor(double cycles)
{
    const float ph = static_cast<float>(TWO_PI * frac(cycles));
    return cfloat(std::cos(ph), std::sin(ph));
}

inline cfloat mul(cfloat a, cfloat b)
{
    return cfloat(a.real() * b.real() - a.imag() * b.imag(),
                  a.real() * b.imag() + a.imag() * b.real());
}

/// exp(2*pi*j*f*t) for the samples n0 .. n0+n-1 at `rate`, one rotation per sample.
class Carrier {
public:
    Carrier(double f, int64_t n0, int rate)
    {
        const double ph = TWO_PI * frac(f * (double(n0) / rate)), w = TWO_PI * f / rate;
        re_ = std::cos(ph);
        im_ = std::sin(ph);
        wr_ = std::cos(w);
        wi_ = std::sin(w);
    }
    cfloat next()
    {
        const cfloat v(static_cast<float>(re_), static_cast<float>(im_));
        const double re = re_ * wr_ - im_ * wi_;
        im_ = re_ * wi_ + im_ * wr_;
        re_ = re;
        return v;
    }

private:
    double re_, im_, wr_, wi_;
};

double now_s()
{
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

}  // namespace

std::vector<Station> band_signals(double lo, double hi)
{
    std::vector<Station> out;
    int64_t first, last;
    for (const Ham &b : HAM) {
        slots(lo, hi, b.start + 500, b.phone - 500, 500, first, last);
        for (int64_t k = first; k <= last; ++k) {
            const uint32_t h = hash({1, k});
            if (h % 100 < 12)
                out.push_back({Kind::CW, double(k * 500 + int64_t((h >> 8) % 200) - 100), h});
        }
        slots(lo, hi, b.phone + 3000, b.end - 3000, 3000, first, last);
        for (int64_t k = first; k <= last; ++k) {
            const uint32_t h = hash({2, k});
            if (h % 100 < 22)
                out.push_back({Kind::SSB, double(k * 3000), h});
        }
    }
    for (const Broadcast &b : BROADCAST) {
        slots(lo, hi, b.start, b.end, b.step, first, last);
        for (int64_t k = first; k <= last; ++k) {
            const uint32_t h = hash({3, k});
            if (h % 100 < 45)
                out.push_back({Kind::AM, k * b.step, h});
        }
    }
    return out;
}

const std::vector<Station> &Band::stations()
{
    if (rate != key_rate_ || rx_freq != key_freq_) {
        key_rate_ = rate;
        key_freq_ = rx_freq;
        const double half = rate / 2.0;
        sigs_ = band_signals(rx_freq - half, rx_freq + half);
    }
    return sigs_;
}

std::vector<cfloat> Band::noise(size_t n, bool antenna)
{
    double dens = std::pow(10.0, ADC_DBFS_HZ / 10);
    if (antenna) {
        const double ant = interp(double(rx_freq), NOISE_F, NOISE_DBM_HZ, 6);
        dens += std::pow(10.0, (ant - FS_DBM + gain) / 10);
    }
    const float sigma = static_cast<float>(std::sqrt(dens * rate / 2));
    std::vector<cfloat> z(n);
    for (cfloat &v : z) {
        const float re = normal_(rng_) * sigma;
        v = cfloat(re, normal_(rng_) * sigma);
    }
    return z;
}

std::vector<cfloat> Band::generate(size_t n)
{
    const double t0 = double(n0) / rate;
    std::vector<cfloat> out = noise(n);
    for (const Station &s : stations()) {
        const uint32_t h = s.seed;
        if (s.kind != Kind::AM) {
            const int period = 8 + h % 20;
            if (hash({int64_t(h), int64_t(t0 / period)}) % 100 >= 65)
                continue;                  // station is listening
        }
        const double dbm = -100.0 + (h >> 12) % 50;
        const double qsb = 0.55 + 0.45 * std::sin(TWO_PI * t0 / (5 + h % 13) + h % 7);
        const float amp = static_cast<float>(qsb * std::pow(10.0, (dbm - FS_DBM + gain) / 20));
        Carrier carrier(s.freq - double(rx_freq), n0, rate);

        if (s.kind == Kind::CW) {
            const std::vector<float> env = cw_env(h, n);
            for (size_t i = 0; i < n; ++i)
                out[i] += carrier.next() * (env[i] * amp);
        } else if (s.kind == Kind::SSB) {
            // Five wandering harmonics with a syllable envelope; single sideband.
            const double sign = s.freq < 10e6 ? -1.0 : 1.0;
            const double f0 = 380 + 15 * (h % 5);
            const double dev = 40 / (TWO_PI * 0.5);
            float a[5];
            const double weight[5] = {1.0, 0.8, 0.6, 0.4, 0.3};
            for (int k = 0; k < 5; ++k)
                a[k] = static_cast<float>(
                    weight[k] * (0.5 + 0.5 * std::sin(TWO_PI * (1.1 + 0.4 * k) * t0 + k + h % 5)));
            for (size_t i = 0; i < n; ++i) {
                const double t = double(n0 + int64_t(i)) / rate;
                const double cyc = f0 * t + dev * std::sin(TWO_PI * 0.5 * t + h % 9);
                const cfloat w = phasor(sign * cyc);
                cfloat v(a[4], 0.0f);
                for (int k = 3; k >= 0; --k)
                    v = mul(v, w) + a[k];
                v = mul(v, w);
                const double e = 0.5 + 0.5 * std::sin(TWO_PI * 3.1 * t + h % 11);
                out[i] += mul(carrier.next(), v) * (static_cast<float>(0.4 * e * e) * amp);
            }
        } else {
            for (size_t i = 0; i < n; ++i) {
                const double t = double(n0 + int64_t(i)) / rate;
                const int64_t idx = int64_t(t / 0.25);
                const double note = NOTES[((idx * 2654435761LL + h) >> 7) % 6];
                const float ph = static_cast<float>(TWO_PI * frac(note * t));
                const float m = 0.5f + 0.2f * std::sin(ph) + 0.1f * std::sin(2 * ph);
                out[i] += carrier.next() * (m * amp);
            }
        }
    }
    n0 += int64_t(n);
    return out;
}

std::vector<float> Band::cw_env(uint32_t h, size_t n)
{
    auto it = cw_.find(h);
    if (it == cw_.end()) {
        const std::string call = callsign(h);
        it = cw_.emplace(h, morse_bits("CQ CQ DE " + call + " " + call + " K")).first;
    }
    const std::vector<float> &bits = it->second;
    const int64_t len = int64_t(bits.size());
    const double dot = 1.2 / (14 + h % 16);
    const int64_t pad = int64_t(0.003 * rate);          // 6 ms raised edges
    const size_t total = n + 2 * size_t(pad);
    std::vector<double> c(total + 1, 0.0);              // running sum of the keying
    for (size_t i = 0; i < total; ++i) {
        const double tt = double(n0 - pad + int64_t(i)) / rate;
        int64_t k = int64_t(tt / dot) % len;
        if (k < 0)
            k += len;
        c[i + 1] = c[i] + bits[size_t(k)];
    }
    std::vector<float> env(n);
    for (size_t i = 0; i < n; ++i)
        env[i] = static_cast<float>((c[i + 2 * pad + 1] - c[i]) / double(2 * pad + 1));
    return env;
}

std::vector<uint8_t> pack24(const std::vector<cfloat> &x)
{
    std::vector<uint8_t> out(x.size() * 8, 0);
    for (size_t i = 0; i < x.size(); ++i) {
        const float part[2] = {x[i].real(), x[i].imag()};
        for (int c = 0; c < 2; ++c) {
            const double s = std::max(-8388608.0, std::min(8388607.0, part[c] * 8388607.0));
            const int32_t v = static_cast<int32_t>(s);
            uint8_t *p = &out[i * 8 + 3 * c];
            p[0] = (v >> 16) & 0xFF;
            p[1] = (v >> 8) & 0xFF;
            p[2] = v & 0xFF;
        }
    }
    return out;
}

// ---- HPSDR Protocol 1 ----------------------------------------------------------

int serve(int port, const std::string &host, bool verbose, int parent, const std::atomic<bool> *stop)
{
    fine_timer();
    const int sock = net::udp_socket();
#ifndef _WIN32                             // there it would let two simulators share the port
    net::set_option(sock, SOL_SOCKET, SO_REUSEADDR, 1);
#endif
    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(uint16_t(port));
    if (inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1
        || bind(sock, reinterpret_cast<sockaddr *>(&addr), sizeof addr) < 0) {
        std::fprintf(stderr, "rigface-sim: cannot listen on %s:%d: %s\n", host.c_str(), port,
                     net::last_error().c_str());
        return 1;
    }
    net::set_nonblocking(sock);

    Band band;
    bool running = false;
    sockaddr_in client = {};
    uint32_t seq = 0;
    bool mox = false;
    int64_t tx_freq = 7100000;
    double tx_phase = 0.0;
    std::vector<cfloat> tx;                // looped-back transmit samples, 48 kHz
    double next_t = 0.0;
    double last_ep2 = 0.0;
    int cc_addr = 0;
    int drive = 0;                         // 0..255, as the client set it
    double tx_level = 0.0;                 // envelope of the transmit samples, decaying
    const uint8_t mac[6] = {0x00, 0x1c, 0xc0, 0xa2, 0x13, 0xdd};
    if (verbose) {
        std::printf("simulated Radioberry listening on %s:%d\n", host.c_str(), port);
        std::fflush(stdout);
    }

    for (;;) {
        double now = now_s();
        const double wait = running ? std::max(0.0, next_t - now) : stop ? 0.1 : 1.0;
        if (net::wait_readable(sock, int(std::ceil(wait * 1000))) > 0) {
            for (;;) {
                uint8_t d[2048];
                sockaddr_in from = {};
                socklen_t flen = sizeof from;
                const long len = long(recvfrom(sock, reinterpret_cast<char *>(d), sizeof d, 0,
                                               reinterpret_cast<sockaddr *>(&from), &flen));
                if (len < 0)
                    break;
                if (len < 4 || d[0] != 0xef || d[1] != 0xfe)
                    continue;
                if (d[2] == 2) {
                    uint8_t reply[60] = {0xef, 0xfe, uint8_t(running ? 3 : 2)};
                    std::memcpy(reply + 3, mac, 6);
                    reply[9] = 73;
                    reply[10] = 6;
                    sendto(sock, reinterpret_cast<const char *>(reply), sizeof reply, 0,
                           reinterpret_cast<sockaddr *>(&from), flen);
                } else if (d[2] == 4) {
                    running = d[3] & 1;
                    client = from;
                    seq = 0;
                    next_t = last_ep2 = now_s();
                    tx.clear();
                    if (verbose) {
                        char ip[INET_ADDRSTRLEN] = "";
                        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
                        std::printf("stream %s %s:%d\n", running ? "start" : "stop", ip,
                                    ntohs(from.sin_port));
                        std::fflush(stdout);
                    }
                } else if (d[2] == 1 && d[3] == 2 && len == 1032) {
                    last_ep2 = now_s();
                    for (size_t off : {size_t(8), size_t(520)}) {
                        const uint8_t c0 = d[off + 3];
                        mox = c0 & 1;
                        const int reg = c0 >> 1;
                        if (reg == 0) {
                            band.rate = RATES[d[off + 4] & 3];
                        } else if (reg == 1) {
                            tx_freq = (int64_t(d[off + 4]) << 24) | (d[off + 5] << 16)
                                      | (d[off + 6] << 8) | d[off + 7];
                        } else if (reg == 2) {
                            band.rx_freq = (int64_t(d[off + 4]) << 24) | (d[off + 5] << 16)
                                           | (d[off + 6] << 8) | d[off + 7];
                        } else if (reg == 9) {
                            drive = d[off + 4];
                        } else if (reg == 10 && (d[off + 7] & 0x40)) {
                            band.gain = (d[off + 7] & 0x3F) - 12;
                        }
                        if (mox) {
                            for (size_t i = 0; i < 63; ++i) {
                                const uint8_t *s = d + off + 8 + 8 * i;
                                const int16_t re = int16_t((s[4] << 8) | s[5]);
                                const int16_t im = int16_t((s[6] << 8) | s[7]);
                                tx.emplace_back(re / 32768.0f, im / 32768.0f);
                                tx_level = std::max(double(std::abs(tx.back())), tx_level * 0.999);
                            }
                        }
                    }
                }
            }
        }
        now = now_s();
        if (parent_gone(parent))
            return 0;                      // the GUI that started us is gone
        if (stop && *stop) {
            net::close(sock);
            return 0;
        }
        if (!running)
            continue;
        if (now - last_ep2 > 2.0) {        // client went away
            running = false;
            continue;
        }
        if (now < next_t)
            continue;
        const int m = band.rate / 48000;
        const int npk = 4 * m;             // ~10.5 ms per burst
        const size_t n = size_t(npk) * 126;
        std::vector<cfloat> x;
        if (mox) {
            x = band.noise(n, false);
            band.n0 += int64_t(n);
            const size_t need = n / m;
            if (tx.size() >= need) {
                // the transmitter's signal lands at its own frequency (split)
                const double w = 2 * M_PI * double(tx_freq - band.rx_freq) / band.rate;
                for (size_t i = 0; i < n; ++i) {
                    tx_phase = std::fmod(tx_phase + w, 2 * M_PI);
                    x[i] += tx[i / m] * 0.1f
                            * cfloat(float(std::cos(tx_phase)), float(std::sin(tx_phase)));
                }
                size_t drop = need;
                if (tx.size() - drop > 4800)        // keep loopback delay bounded
                    drop = tx.size() - 4800;
                tx.erase(tx.begin(), tx.begin() + drop);
            }
        } else {
            tx.clear();
            tx_level = 0.0;
            x = band.generate(n);
        }
        bool overflow = false;
        for (const cfloat &v : x)
            if (std::fabs(v.real()) >= 1.0f || std::fabs(v.imag()) >= 1.0f)
                overflow = true;
        for (cfloat &v : x)                // mirrored, as a Protocol 1 radio sends it
            v = std::conj(v);
        const std::vector<uint8_t> raw = pack24(x);
        for (int p = 0; p < npk; ++p) {
            uint8_t pkt[1032] = {0xef, 0xfe, 0x01, 0x06, uint8_t(seq >> 24), uint8_t(seq >> 16),
                                 uint8_t(seq >> 8), uint8_t(seq)};
            ++seq;
            for (int f = 0; f < 2; ++f) {
                uint8_t *frame = pkt + 8 + 512 * f;
                frame[0] = frame[1] = frame[2] = 0x7f;
                frame[3] = uint8_t((cc_addr << 3) | int(mox));
                // like a Hermes: forward and reverse power sensors (AIN1, AIN2),
                // the power following drive x envelope squared
                const double fwd = mox ? std::pow(drive / 255.0 * std::min(1.0, tx_level), 2) : 0.0;
                const int ain1 = int(std::lround(4095 * fwd)), ain2 = int(std::lround(4095 * fwd * 0.04));
                frame[4] = cc_addr == 0 ? uint8_t(overflow) : cc_addr == 2 ? uint8_t(ain2 >> 8) : 0;
                frame[5] = cc_addr == 2 ? uint8_t(ain2) : 0;
                frame[6] = cc_addr == 1 ? uint8_t(ain1 >> 8) : 0;
                frame[7] = cc_addr == 0 ? 73 : cc_addr == 1 ? uint8_t(ain1) : 0;
                cc_addr = (cc_addr + 1) % 4;
                std::memcpy(frame + 8, raw.data() + size_t(p * 2 + f) * 504, 504);
            }
            sendto(sock, reinterpret_cast<const char *>(pkt), sizeof pkt, 0,
                   reinterpret_cast<sockaddr *>(&client), sizeof client);
        }
        next_t += double(n) / band.rate;
        if (now - next_t > 0.25)
            next_t = now;
    }
}

// ---- QMX -------------------------------------------------------------------------

namespace {

constexpr int QMX_IF = 12000;              // the QMX's LO sits this far below the dial ...
constexpr int QMX_CW = 700;                // ... and this much further in CW

bool all_digits(const std::string &s)
{
    return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) {
        return std::isdigit(c);
    });
}

std::string strip(const std::string &s)
{
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a])))
        ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
        --b;
    return s.substr(a, b - a);
}

std::string lower(std::string s)
{
    for (char &c : s)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

/// A corner of the QMX configuration menu, for MM / ML (types as in the manual).
struct MenuNode {
    std::string name;
    int type, param;
    std::string value;
    std::vector<MenuNode> kids;
};

std::vector<MenuNode> qmx_menu()
{
    return {
        {"Audio", 0, 0, "", {
            {"AGC settings", 0, 0, "", {{"Attack", 4, 0, "12", {}}, {"Threshold S", 3, 1, "4", {}}}},
            {"Sidetone volume", 4, 0, "40", {}},
        }},
        {"CW", 0, 0, "", {
            {"CW Keyer", 0, 0, "", {{"Keyer mode", 5, 3, "IAMBIC A", {}}, {"Keyer speed", 3, 2, "20", {}}}},
            {"Choose filters", 0, 0, "", {{"50", 7, 6, "ENABLED", {}}, {"100", 7, 6, "DISABLED", {}}}},
            {"Messages", 0, 0, "", {{"Interval", 3, 3, "0", {}},
                                    {"Message 1", 2, 50, "CQ CQ DE N0CALL N0CALL K", {}},
                                    {"Message 2", 2, 50, "", {}},
                                    {"Message 3", 2, 50, "TU 73", {}}}},
        }},
        {"System config", 0, 0, "", {
            {"CAT config", 0, 0, "", {{"MM Effect", 5, 7, "Immediate", {}}, {"Callsign", 2, 10, "N0CALL", {}}}},
            {"Factory reset", 1, 0, "", {}},
        }},
        {"Protection", 0, 0, "", {{"Max. PA voltage", 8, 4, "11.5", {}}}},
        {"Band config.[16]", 0, 0, "", {}},
    };
}

const std::map<int, std::vector<std::string>> QMX_LISTS = {
    {3, {"Straight", "IAMBIC A", "IAMBIC B", "Ultimatic"}},
    {6, {"DISABLED", "ENABLED"}},
    {7, {"Immediate", "On demand"}},
};

/// The node a '|' path names, by name (any case) or index; nullptr if none.
MenuNode *menu_find(std::vector<MenuNode> &menu, const std::string &path)
{
    std::vector<MenuNode> *level = &menu;
    MenuNode *node = nullptr;
    size_t at = 0;
    for (;;) {
        const size_t bar = path.find('|', at);
        const std::string part = path.substr(at, bar == std::string::npos ? bar : bar - at);
        node = nullptr;
        if (all_digits(part)) {            // numeric: an index, even if a name is numeric too
            const size_t i = size_t(std::stoul(part));
            if (i < level->size())
                node = &(*level)[i];
        } else {
            for (MenuNode &n : *level) {
                std::string name = n.name;
                if (const size_t b = name.find('['); b != std::string::npos)
                    name.erase(b);
                if (lower(name) == lower(part))
                    node = &n;
            }
        }
        if (!node || bar == std::string::npos)
            return node;
        level = &node->kids;
        at = bar + 1;
    }
}

/// The radio's end of the simulated QMX's CAT port: a pseudo-terminal, which
/// a program opens as it would the real serial port. Windows has none of
/// those; there it is a named pipe, which opens and reads like a COM port
/// for what the panel does with one (see qmx_serial_win.cpp).
class CatPort {
public:
    /// Make the port; false (with the reason printed) if that cannot be done.
    bool open();
    /// What a program opens to reach it.
    const std::string &name() const { return name_; }
    /// Bytes that arrive within `ms`: how many, or 0 if none did.
    size_t read(char *buf, size_t len, int ms);
    /// Nobody reading is no error: the reply is lost, as on a real port.
    void write(const std::string &text);

private:
    std::string name_;
#ifdef _WIN32
    void listen();

    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    OVERLAPPED io_ = {};                   // the connection or the read under way
    bool connected_ = false, reading_ = false;
    char pending_[1024];
#else
    int master_ = -1;
#endif
};

#ifdef _WIN32
bool CatPort::open()
{
    name_ = "\\\\.\\pipe\\rigface-sim-qmx-" + std::to_string(GetCurrentProcessId());
    pipe_ = CreateNamedPipeA(name_.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                             PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 4096, 4096, 0,
                             nullptr);
    io_.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    if (pipe_ == INVALID_HANDLE_VALUE || !io_.hEvent) {
        std::fprintf(stderr, "rigface-sim: named pipe: error %lu\n", GetLastError());
        return false;
    }
    listen();
    return true;
}

/// Wait for a program to open the pipe (again: it survives reconnects).
void CatPort::listen()
{
    connected_ = reading_ = false;
    ResetEvent(io_.hEvent);
    if (ConnectNamedPipe(pipe_, &io_) || GetLastError() == ERROR_PIPE_CONNECTED)
        SetEvent(io_.hEvent);              // there already
}

size_t CatPort::read(char *buf, size_t len, int ms)
{
    if (connected_ && !reading_) {
        ResetEvent(io_.hEvent);
        if (!ReadFile(pipe_, pending_, sizeof pending_, nullptr, &io_)
            && GetLastError() != ERROR_IO_PENDING) {
            DisconnectNamedPipe(pipe_);    // the program closed it
            listen();
        } else {
            reading_ = true;
        }
    }
    if (WaitForSingleObject(io_.hEvent, DWORD(ms)) != WAIT_OBJECT_0)
        return 0;
    if (!connected_) {
        connected_ = true;                 // the next call starts reading
        return 0;
    }
    reading_ = false;
    DWORD got = 0;
    if (!GetOverlappedResult(pipe_, &io_, &got, FALSE)) {
        DisconnectNamedPipe(pipe_);
        listen();
        return 0;
    }
    got = std::min(got, DWORD(len));
    std::memcpy(buf, pending_, got);
    return got;
}

void CatPort::write(const std::string &text)
{
    if (!connected_)
        return;
    OVERLAPPED io = {};
    io.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    DWORD sent = 0;
    if (!WriteFile(pipe_, text.data(), DWORD(text.size()), nullptr, &io)
        && GetLastError() == ERROR_IO_PENDING)
        GetOverlappedResult(pipe_, &io, &sent, TRUE);
    CloseHandle(io.hEvent);
}
#else
bool CatPort::open()
{
    master_ = posix_openpt(O_RDWR | O_NOCTTY);
    if (master_ < 0 || grantpt(master_) < 0 || unlockpt(master_) < 0) {
        std::perror("rigface-sim: pseudo-terminal");
        return false;
    }
    name_ = ptsname(master_);
    // the slave stays open so the port survives reconnects
    const int slave = ::open(name_.c_str(), O_RDWR | O_NOCTTY);
    termios raw;
    if (slave < 0 || tcgetattr(slave, &raw) < 0) {
        std::perror("rigface-sim: pseudo-terminal");
        return false;
    }
    cfmakeraw(&raw);
    tcsetattr(slave, TCSAFLUSH, &raw);
    fcntl(master_, F_SETFL, fcntl(master_, F_GETFL) | O_NONBLOCK);
    return true;
}

size_t CatPort::read(char *buf, size_t len, int ms)
{
    pollfd pfd = {master_, POLLIN, 0};
    if (poll(&pfd, 1, ms) <= 0)
        return 0;
    const ssize_t got = ::read(master_, buf, len);
    return got > 0 ? size_t(got) : 0;
}

void CatPort::write(const std::string &text)
{
    if (::write(master_, text.data(), text.size()) < 0) {
    }
}
#endif

}  // namespace

int serve_qmx(int iq_port, int parent)
{
    CatPort port;
    if (!port.open())
        return 1;
    std::printf("%s\n", port.name().c_str());
    std::fflush(stdout);

    fine_timer();
    const int sock = net::udp_socket();
    sockaddr_in dest = {};
    dest.sin_family = AF_INET;
    dest.sin_port = htons(uint16_t(iq_port));
    dest.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    Band band;
    band.rate = 48000;
    std::map<std::string, int64_t> st = {{"FA", 7100000}, {"FB", 7100000}, {"MD", 2}, {"TQ", 0},
                                         {"KD", 0}, {"Q9", 0}, {"SS", 2},
                                         {"RT", 0}, {"KS", 20}, {"SR", 0}};
    int64_t rit = 0;                       // Hz, used while RT1
    int vfo_mode = 0;                      // 0 VFO A, 1 VFO B, 2 split (A receives, B transmits)
    bool lose_ft = false;                  // ZZFT1: the next FT / SP set is not taken
    auto rx_vfo = [&st, &vfo_mode]() -> int64_t { return vfo_mode == 1 ? st["FB"] : st["FA"]; };
    auto tx_vfo = [&st, &vfo_mode]() -> int64_t { return vfo_mode ? st["FB"] : st["FA"]; };
    std::string ky;                        // CW text not yet sent
    double ky_next = 0.0;                  // when its next character is done
    std::vector<MenuNode> menu = qmx_menu();
    // SIGUSR1 keys and unkeys the radio as its own PTT or paddle would
    // (the tests send these; there are no such signals on Windows)
    static volatile sig_atomic_t hw_key = 0;
    sig_atomic_t hw_seen = 0;
    int64_t hum_n = 0;
    // SIGUSR2 switches split at the radio, as its own menu would
    static volatile sig_atomic_t hw_split = 0;
#ifndef _WIN32
    std::signal(SIGUSR1, [](int) { hw_key = !hw_key; });
    std::signal(SIGUSR2, [](int) { hw_split = 1; });
#endif
    std::string buf;
    const size_t n = 480;                  // 10 ms per datagram
    double next_t = now_s();

    auto lo = [&st, &rit, &rx_vfo]() -> int64_t {
        const int64_t md = st["MD"];
        return rx_vfo() + (st["RT"] ? rit : 0) - QMX_IF - (md == 3 ? QMX_CW : md == 7 ? -QMX_CW : 0);
    };

    // MM: menu discovery (path?), Get (path) and Set (path=value)
    auto mm = [&](const std::string &arg) -> std::string {
        if (!arg.empty() && arg.back() == '?') {
            MenuNode *n = menu_find(menu, arg.substr(0, arg.size() - 1));
            return n ? "MM" + std::to_string(n->type) + "|" + std::to_string(n->param) + "|" + n->name : "?";
        }
        const size_t eq = arg.find('=');
        MenuNode *n = menu_find(menu, arg.substr(0, eq));
        if (!n || n->type == 0 || n->type == 1 || n->type == 6)
            return "?";
        if (eq == std::string::npos)
            return "MM" + n->value;
        const std::string v = arg.substr(eq + 1);
        if (n->type == 5 || n->type == 7) {           // a list: its text, or its index
            const std::vector<std::string> &l = QMX_LISTS.at(n->param);
            for (size_t i = 0; i < l.size(); ++i)
                if (lower(l[i]) == lower(v) || v == std::to_string(i)) {
                    n->value = l[i];
                    return "";
                }
            return "?";
        }
        if ((n->type == 3 || n->type == 4) && !all_digits(v))
            return "?";
        if (n->type == 8 && (v.empty() || v.find_first_not_of("0123456789.") != std::string::npos))
            return "?";
        if (n->type == 2 && v.empty())     // the radio refuses empty text; " " clears it
            return "?";
        if ((n->type == 2 || n->type == 3) && v.size() > size_t(n->param))
            return "?";
        if (n->type == 4 && std::stoi(v) > 255)
            return "?";
        n->value = v.substr(0, v.find_last_not_of(' ') + 1);
        return "";
    };

    // One CAT command -> its reply, or "" if it has none.
    auto cat = [&](const std::string &cmd) -> std::string {
        const std::string code = cmd.substr(0, 2), arg = cmd.size() > 2 ? cmd.substr(2) : "";
        const bool sending = st["KD"] || st["TQ"] || !ky.empty();
        if ((code == "TX" || code == "RX") && arg.empty()) {
            st["TQ"] = code == "TX" && !st["SR"];          // SWR protection: no transmit
            // RX; does not stop KY text on the real radio (1_04_009): nothing does
        } else if (code == "KD" && arg == "1" && st["SR"]) {
            return "";
        } else if (code == "KY") {         // CW text for the keyer; TS-480 compatibility off
            if (arg.empty() && st["MD"] != 3 && st["MD"] != 7)
                return "?";                // as the real radio, outside CW
            if (arg.empty())
                return ky.empty() ? "KY2" : ky.size() > 60 ? "KY1" : "KY0";
            if (arg[0] != ' ' || ky.size() + arg.size() - 1 > 80)
                return "?";
            if (ky.empty())
                ky_next = now_s() + 12.0 / double(std::max<int64_t>(st["KS"], 5));
            if (!st["SR"])
                ky += arg.substr(1);
        } else if (code == "IF" && arg.empty()) {
            char out[64];
            const bool tx = st["TQ"] || st["KD"] || !ky.empty();
            const int64_t rt = rit;
            std::snprintf(out, sizeof out, "IF%011lld     %c%04lld%d0000%d%d%d0%d000 ",
                          static_cast<long long>(tx ? tx_vfo() : rx_vfo()),
                          rt < 0 ? '-' : '+', static_cast<long long>(std::llabs(rt)),
                          int(st["RT"]), int(tx), int(st["MD"]), int(vfo_mode == 1),
                          int(vfo_mode == 2));
            return out;
        } else if ((code == "RU" || code == "RD") && all_digits(arg)) {
            rit += (code == "RU" ? 1 : -1) * std::stoll(arg);
            rit = std::clamp<int64_t>(rit, -9999, 9999);
        } else if (code == "RC" && arg.empty()) {
            rit = 0;
        } else if (code == "SR") {         // any number resets the lock
            if (arg.empty())
                return st["SR"] ? "SR1" : "SR0";
            st["SR"] = 0;
        } else if (cmd == "ZZSWR1") {      // the simulator's own: a high-SWR trip
            st["SR"] = 1;
            st["TQ"] = st["KD"] = 0;
            ky.clear();
        } else if (code == "MM") {
            return mm(arg);
        } else if (code == "ML" && all_digits(arg)) {
            auto l = QMX_LISTS.find(std::stoi(arg));
            if (l == QMX_LISTS.end())
                return "?";
            std::string out = "ML";
            for (size_t i = 0; i < l->second.size(); ++i)
                out += (i ? "|" : "") + l->second[i];
            return out;
        } else if (code == "MU" && arg.empty()) {
        } else if (cmd == "ZZFT1") {       // the simulator's own: the next FT / SP set is lost
            lose_ft = true;
        } else if ((code == "FT" || code == "SP") && !arg.empty() && lose_ft) {
            lose_ft = false;
        } else if (code == "FR" || code == "FT" || code == "SP") {
            // FR and FT both set the VFO mode: 0 A, 1 B, 2 split; SP1 is split
            if (arg.empty())
                return code + (code == "FR" ? (vfo_mode == 1 ? "1" : "0")
                               : code == "FT" ? (vfo_mode ? "1" : "0")
                                              : (vfo_mode == 2 ? "1" : "0"));
            if (code == "SP" && (arg == "0" || arg == "1"))
                vfo_mode = arg == "1" ? 2 : vfo_mode == 2 ? 0 : vfo_mode;
            else if (code != "SP" && (arg == "0" || arg == "1" || arg == "2"))
                vfo_mode = arg[0] - '0';
            else
                return "?";
        } else if (code == "MD" && !arg.empty() && !ky.empty()) {
            return "?";                    // as the real radio, while it sends KY text
        } else if (code == "TQ" && !arg.empty()) {
            return "?";                    // read only
        } else if (code == "TQ") {         // transmitting, also when keyed with KD1;
            return st["TQ"] || st["KD"] || !ky.empty() ? "TQ1" : "TQ0";
        } else if (st.count(code)) {
            if (arg.empty()) {
                char out[32];
                const int width = (code == "FA" || code == "FB") ? 11 : code == "KS" ? 3 : 1;
                std::snprintf(out, sizeof out, "%s%0*lld", code.c_str(), width,
                              static_cast<long long>(st[code]));
                return out;
            }
            if (!all_digits(arg) || arg.size() > 15)
                return "?";
            st[code] = std::stoll(arg);
        } else if (cmd == "ID") {
            return "ID020";
        } else if (cmd == "VN") {
            return "VN1_04_004QMX";
        } else if (cmd == "PL") {
            return "PL" + std::to_string(lo()) + "|20|22|274|625";
        } else if (cmd == "PC") {
            return sending ? "PC45" : "PC0";
        } else if (cmd == "SW") {
            return sending ? "SW121" : "SW";
        } else {
            return "?";
        }
        return "";
    };

    for (;;) {
        const double wait = std::max(0.0, next_t - now_s());
        char d[1024];
        if (const size_t got = port.read(d, sizeof d, int(std::ceil(wait * 1000)))) {
            buf.append(d, got);
            size_t end;
            while ((end = buf.find(';')) != std::string::npos) {
                std::string reply = cat(strip(buf.substr(0, end)));
                buf.erase(0, end + 1);
                if (!reply.empty())
                    port.write(reply + ';');
            }
        }
        if (parent_gone(parent))
            return 0;
        const double now = now_s();
        if (now < next_t)
            continue;
        while (!ky.empty() && now >= ky_next) {   // KY text goes out a character at a time
            ky.erase(0, 1);
            ky_next += 12.0 / double(std::max<int64_t>(st["KS"], 5));
        }
        if (hw_split) {
            hw_split = 0;
            vfo_mode = vfo_mode == 2 ? 0 : 2;
        }
        if (hw_key != hw_seen) {           // keyed at the radio: a carrier, as in CW
            hw_seen = hw_key;
            st["TQ"] = hw_seen;
            st["KD"] = hw_seen;
        }
        band.rx_freq = lo();
        std::vector<cfloat> x;
        if (st["KD"] || st["TQ"] || !ky.empty()) {   // receiver sees only our own carrier
            x = band.noise(n, false);
            if (st["KD"] || !ky.empty()) {
                const int64_t tx = tx_vfo();
                Carrier carrier(double(tx - band.rx_freq), band.n0, band.rate);
                for (cfloat &v : x)
                    v += carrier.next() * 0.1f;
            }
            band.n0 += int64_t(n);
        } else {
            x = band.generate(n);
        }
        // the bottom of the sound card's I and Q is the radio's own: an offset
        // and mains hum here, a carrier in the middle of the scope if left in
        for (size_t i = 0; i < x.size(); ++i) {
            const float hum = 0.003f * float(std::sin(2.0 * M_PI * 60.0 * double(hum_n++) / band.rate));
            x[i] += cfloat(0.01f + hum, -0.006f + hum);
        }
        if (st["Q9"])                      // no I/Q until IQ mode is switched on
            sendto(sock, reinterpret_cast<const char *>(x.data()), int(x.size() * sizeof(cfloat)), 0,
                   reinterpret_cast<sockaddr *>(&dest), sizeof dest);
        next_t += double(n) / band.rate;
        if (now - next_t > 0.25)
            next_t = now;
    }
}

}  // namespace rigface::sim
