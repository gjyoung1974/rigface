// A fuzzing driver for compilers without libFuzzer (g++, Apple's clang): it
// calls the same LLVMFuzzerTestOneInput as libFuzzer would, first with every
// file of the corpus and then with random mutations of them. It has no
// coverage feedback, so it finds less than libFuzzer does; what it is for is
// running the harnesses under the sanitizers on any machine.
//
//   fuzz_x [-runs=N] [-seed=S] [-timeout=SECONDS] corpus-dir-or-file...
//
// The options are libFuzzer's, and any other -option is ignored, so the two
// can be started the same way. An input that crashes, trips a sanitizer or
// runs past the timeout is left in ./crash-<pid> to be run again:
//
//   fuzz_x crash-1234
#include <algorithm>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

#if defined(__has_feature)
#  if __has_feature(address_sanitizer)
#    define RIGFACE_ASAN 1
#  endif
#endif
#if defined(__SANITIZE_ADDRESS__)
#  define RIGFACE_ASAN 1
#endif
#ifdef RIGFACE_ASAN
#  include <sanitizer/common_interface_defs.h>
#endif

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

namespace {

using Bytes = std::vector<uint8_t>;

const Bytes *current = nullptr;            // the input being run
char crash_path[64];

/// Only what a signal handler may do.
void save_current()
{
    if (!current)
        return;
    const int fd = ::open(crash_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return;
    size_t at = 0;
    while (at < current->size()) {
        const ssize_t n = ::write(fd, current->data() + at, current->size() - at);
        if (n <= 0)
            break;
        at += size_t(n);
    }
    ::close(fd);
    static const char msg[] = "\nthe failing input was saved as ";
    (void)!::write(2, msg, sizeof msg - 1);
    (void)!::write(2, crash_path, std::strlen(crash_path));
    (void)!::write(2, "\n", 1);
    current = nullptr;                     // once: abort() comes back here as SIGABRT
}

void on_signal(int sig)
{
    if (sig == SIGALRM) {
        static const char msg[] = "\ntimeout: the input ran too long";
        (void)!::write(2, msg, sizeof msg - 1);
    }
    save_current();
    std::signal(sig, SIG_DFL);
    if (sig == SIGALRM)
        ::_exit(1);
    ::raise(sig);
}

// Text that parsers tend to mishandle, spliced into inputs.
const char *const TOKENS[] = {
    "\n", "\r\n", "\r\n\r\n", " ", "\t", ";", "|", ":", ",", "\"", "\\", "\\u", "\\uD800", "[", "]", "{", "}",
    "-", "+", ".", "e", "0", "1", "-1", "255", "256", "65535", "65536", "2147483647", "2147483648",
    "4294967295", "4294967296", "9223372036854775807", "9223372036854775808", "18446744073709551615",
    "99999999999999999999999999", "1e308", "1e999", "-1e999", "0x", "7fffffff", "ffffffff",
    "ffffffffffffffff", "fffffffffffffff0", "nan", "inf", "\xff", "\xff\xfb", "\xff\xfd", "%s", "%n",
};

struct Mutator {
    std::mt19937_64 rng;
    const std::vector<Bytes> &corpus;

    size_t below(size_t n) { return n ? size_t(rng() % n) : 0; }

    void once(Bytes &b)
    {
        switch (below(9)) {
        case 0:                            // change a byte
            if (!b.empty())
                b[below(b.size())] = uint8_t(rng());
            break;
        case 1:                            // flip a bit
            if (!b.empty())
                b[below(b.size())] ^= uint8_t(1u << below(8));
            break;
        case 2:                            // insert a byte
            b.insert(b.begin() + long(below(b.size() + 1)), uint8_t(rng()));
            break;
        case 3:                            // remove a run
            if (!b.empty()) {
                const size_t at = below(b.size());
                const size_t n = 1 + below(std::min<size_t>(b.size() - at, 16));
                b.erase(b.begin() + long(at), b.begin() + long(at + n));
            }
            break;
        case 4:                            // repeat a run, sometimes many times
            if (!b.empty()) {
                const size_t at = below(b.size());
                const size_t n = 1 + below(std::min<size_t>(b.size() - at, 32));
                const Bytes run(b.begin() + long(at), b.begin() + long(at + n));
                const size_t times = below(8) ? 1 : 1 + below(64);
                for (size_t i = 0; i < times; ++i)
                    b.insert(b.begin() + long(at), run.begin(), run.end());
            }
            break;
        case 5: {                          // insert a token
            const char *t = TOKENS[below(std::size(TOKENS))];
            b.insert(b.begin() + long(below(b.size() + 1)), t, t + std::strlen(t));
            break;
        }
        case 6:                            // a piece of another input
            if (!corpus.empty()) {
                const Bytes &o = corpus[below(corpus.size())];
                if (!o.empty()) {
                    const size_t at = below(o.size());
                    const size_t n = 1 + below(o.size() - at);
                    b.insert(b.begin() + long(below(b.size() + 1)), o.begin() + long(at),
                             o.begin() + long(at + n));
                }
            }
            break;
        case 7:                            // overwrite digits with a token
            for (size_t i = 0; i < b.size(); ++i)
                if (b[i] >= '0' && b[i] <= '9' && below(4) == 0) {
                    size_t end = i;
                    while (end < b.size() && b[end] >= '0' && b[end] <= '9')
                        ++end;
                    const char *t = TOKENS[below(std::size(TOKENS))];
                    b.erase(b.begin() + long(i), b.begin() + long(end));
                    b.insert(b.begin() + long(i), t, t + std::strlen(t));
                    break;
                }
            break;
        case 8:                            // cut short
            if (!b.empty())
                b.resize(below(b.size()));
            break;
        }
    }
};

void run_one(const Bytes &b, unsigned timeout)
{
    current = &b;
    ::alarm(timeout);
    LLVMFuzzerTestOneInput(b.data(), b.size());
    ::alarm(0);
    current = nullptr;
}

}  // namespace

int main(int argc, char **argv)
{
    long runs = 100000;
    uint64_t seed = 1;
    unsigned timeout = 10;
    std::vector<Bytes> corpus;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a.rfind("-runs=", 0) == 0) {
            runs = std::atol(a.c_str() + 6);
        } else if (a.rfind("-seed=", 0) == 0) {
            seed = std::strtoull(a.c_str() + 6, nullptr, 10);
        } else if (a.rfind("-timeout=", 0) == 0) {
            timeout = unsigned(std::atoi(a.c_str() + 9));
        } else if (a.size() > 1 && a[0] == '-') {
            continue;                      // one of libFuzzer's, not ours
        } else {
            namespace fs = std::filesystem;
            std::vector<fs::path> files;
            std::error_code ec;
            if (fs::is_directory(a, ec)) {
                for (const auto &e : fs::recursive_directory_iterator(a, ec))
                    if (e.is_regular_file())
                        files.push_back(e.path());
            } else if (fs::is_regular_file(a, ec)) {
                files.push_back(a);
            } else {
                std::fprintf(stderr, "%s: no such file or directory\n", a.c_str());
                return 2;
            }
            std::sort(files.begin(), files.end());         // the same run on every machine
            for (const fs::path &p : files) {
                std::ifstream in(p, std::ios::binary);
                corpus.emplace_back(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            }
        }
    }

    std::snprintf(crash_path, sizeof crash_path, "crash-%ld", long(::getpid()));
    for (int sig : {SIGSEGV, SIGBUS, SIGABRT, SIGFPE, SIGILL, SIGALRM})
        std::signal(sig, on_signal);
    std::set_terminate([] {
        std::fprintf(stderr, "\nuncaught exception");
        if (std::exception_ptr e = std::current_exception()) {
            try {
                std::rethrow_exception(e);
            } catch (const std::exception &x) {
                std::fprintf(stderr, ": %s", x.what());
            } catch (...) {
            }
        }
        std::fprintf(stderr, "\n");
        std::abort();
    });
#ifdef RIGFACE_ASAN
    __sanitizer_set_death_callback(save_current);
#endif

    for (const Bytes &b : corpus)
        run_one(b, timeout);
    run_one(Bytes(), timeout);

    Mutator mut{std::mt19937_64(seed), corpus};
    for (long i = 0; i < runs; ++i) {
        Bytes b = corpus.empty() ? Bytes() : corpus[mut.below(corpus.size())];
        for (size_t n = 1 + mut.below(6); n > 0; --n)
            mut.once(b);
        if (b.size() > 65536)
            b.resize(65536);
        run_one(b, timeout);
    }
    std::printf("%s: %zu corpus inputs and %ld mutations, no failures\n", argv[0], corpus.size(), runs);
    return 0;
}
