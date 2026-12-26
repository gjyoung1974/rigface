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

/// A WAV file's sound as one channel of samples in -1..1 (the channels of a
/// stereo file averaged), and its sample rate. 16-bit PCM only, at most
/// max_seconds of it. False if the file is not there or is not that.
inline bool read_wav(const std::string &path, std::vector<float> &out, int &rate, double max_seconds = 120.0)
{
    std::FILE *f = std::fopen(path.c_str(), "rb");
    if (!f)
        return false;
    auto le = [](const unsigned char *p, int n) {
        uint32_t v = 0;
        for (int i = 0; i < n; ++i)
            v |= uint32_t(p[i]) << (8 * i);
        return v;
    };
    unsigned char h[12];
    bool ok = std::fread(h, 1, 12, f) == 12 && std::equal(h, h + 4, "RIFF") && std::equal(h + 8, h + 12, "WAVE");
    int channels = 0;
    rate = 0;
    out.clear();
    while (ok) {                           // chunk by chunk, to the data
        unsigned char c[8];
        if (std::fread(c, 1, 8, f) != 8) {
            ok = false;
            break;
        }
        const uint32_t size = le(c + 4, 4);
        if (std::equal(c, c + 4, "fmt ")) {
            unsigned char fmt[16];
            if (size < 16 || std::fread(fmt, 1, 16, f) != 16 || le(fmt, 2) != 1 || le(fmt + 14, 2) != 16) {
                ok = false;                // not plain 16-bit PCM
                break;
            }
            channels = int(le(fmt + 2, 2));
            rate = int(le(fmt + 4, 4));
            if (channels < 1 || channels > 2 || rate < 8000 || rate > 192000
                || std::fseek(f, long(size - 16 + (size & 1)), SEEK_CUR) != 0)
                ok = false;
        } else if (std::equal(c, c + 4, "data")) {
            if (!channels) {
                ok = false;
                break;
            }
            const size_t frames = std::min<uint64_t>(size / (2u * unsigned(channels)),
                                                     uint64_t(max_seconds * rate));
            std::vector<unsigned char> raw(frames * 2 * size_t(channels));
            const size_t got = std::fread(raw.data(), 2 * size_t(channels), frames, f);
            out.resize(got);
            for (size_t i = 0; i < got; ++i) {
                long sum = 0;
                for (int ch = 0; ch < channels; ++ch)
                    sum += int16_t(le(raw.data() + (i * size_t(channels) + size_t(ch)) * 2, 2));
                out[i] = float(sum) / float(channels) / 32768.0f;
            }
            break;
        } else if (std::fseek(f, long(size + (size & 1)), SEEK_CUR) != 0) {
            ok = false;
        }
    }
    std::fclose(f);
    return ok && rate > 0 && !out.empty();
}

}  // namespace rigface
