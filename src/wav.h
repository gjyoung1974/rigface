// A WAV file being written: mono, 16 bit. In a header alone, so that the
// phone and tablet apps get it with core.cpp.
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

namespace rigface {

class WavWriter {
public:
    /// Throws std::runtime_error if the file cannot be made.
    WavWriter(const std::string &path, int rate) : path_(path), rate_(rate)
    {
        f_ = std::fopen(path.c_str(), "wbx");      // never over a file that is there
        if (!f_)
            throw std::runtime_error("cannot write " + path);
        header();
    }
    ~WavWriter()
    {
        header();
        if (std::fclose(f_) != 0)
            failed_ = true;
    }
    WavWriter(const WavWriter &) = delete;
    WavWriter &operator=(const WavWriter &) = delete;

    /// Samples in -1..1. One thread at a time (with silence()).
    void write(const float *samples, size_t n)
    {
        buf_.resize(n * 2);
        for (size_t i = 0; i < n; ++i) {
            const long v = std::lround(std::clamp(samples[i], -1.0f, 1.0f) * 32767.0f);
            buf_[2 * i] = (unsigned char)(v & 0xff);
            buf_[2 * i + 1] = (unsigned char)((v >> 8) & 0xff);
        }
        put(n);
    }
    void silence(size_t n)
    {
        buf_.assign(n * 2, 0);
        put(n);
    }

    const std::string &path() const { return path_; }
    /// So far; any thread.
    double seconds() const { return double(frames_.load()) / rate_; }
    /// The disk is full or gone, or the file has reached the format's 4 GB:
    /// nothing more is being written. Any thread.
    bool failed() const { return failed_; }

private:
    static constexpr uint64_t MAX_FRAMES = 0x7ff00000;     // 2 bytes each: under 4 GB

    void put(size_t n)
    {
        if (failed_ || !n)
            return;
        if (frames_ + n > MAX_FRAMES || std::fwrite(buf_.data(), 2, n, f_) != n) {
            failed_ = true;
            return;
        }
        frames_ += n;
        // the sizes in the header, about once a second: a file cut short by a
        // crash or a power cut still plays
        if (frames_ - marked_ >= uint64_t(rate_))
            header();
    }
    void header()
    {
        const uint32_t data = uint32_t(frames_.load() * 2);
        unsigned char h[44] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ',
                               16, 0, 0, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                               2, 0, 16, 0, 'd', 'a', 't', 'a', 0, 0, 0, 0};
        auto le32 = [&h](int at, uint32_t v) {
            for (int i = 0; i < 4; ++i)
                h[at + i] = (unsigned char)(v >> (8 * i));
        };
        le32(4, 36 + data);
        le32(24, uint32_t(rate_));
        le32(28, uint32_t(rate_) * 2);
        le32(40, data);
        if (std::fseek(f_, 0, SEEK_SET) != 0 || std::fwrite(h, 1, sizeof h, f_) != sizeof h
            || std::fseek(f_, 0, SEEK_END) != 0 || std::fflush(f_) != 0)
            failed_ = true;
        marked_ = frames_;
    }

    std::string path_;
    int rate_;
    std::FILE *f_ = nullptr;
    std::vector<unsigned char> buf_;
    std::atomic<uint64_t> frames_{0};
    uint64_t marked_ = 0;                  // frames_ when the header was last written
    std::atomic<bool> failed_{false};
};

}  // namespace rigface
