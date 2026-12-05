#include "scope_model.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "radio.h"

namespace rigface {

namespace {

std::vector<uint32_t> palette()
{
    struct Stop {
        double pos;
        double rgb[3];
    };
    const Stop stops[] = {{0.00, {0, 0, 0}}, {0.18, {0, 10, 70}}, {0.40, {10, 70, 200}},
                          {0.58, {40, 190, 230}}, {0.74, {245, 235, 70}}, {0.90, {245, 60, 30}},
                          {1.00, {255, 255, 255}}};
    const int nstops = sizeof stops / sizeof stops[0];
    std::vector<uint32_t> lut(256);
    for (int i = 0; i < 256; ++i) {
        const double x = i / 255.0;
        int k = 1;
        while (k < nstops - 1 && x > stops[k].pos)
            ++k;
        const double f = (x - stops[k - 1].pos) / (stops[k].pos - stops[k - 1].pos);
        uint32_t c[3];
        for (int ch = 0; ch < 3; ++ch)
            c[ch] = uint32_t(stops[k - 1].rgb[ch] + (stops[k].rgb[ch] - stops[k - 1].rgb[ch]) * f);
        lut[i] = (c[0] << 16) | (c[1] << 8) | c[2];
    }
    return lut;
}

/// The q-th percentile with linear interpolation between neighbours.
double percentile(std::vector<double> v, double q)
{
    std::sort(v.begin(), v.end());
    const double pos = q / 100.0 * double(v.size() - 1);
    const size_t i = size_t(pos);
    if (i + 1 >= v.size())
        return v.back();
    return v[i] + (v[i + 1] - v[i]) * (pos - double(i));
}

}  // namespace

std::string s_units(double dbm)
{
    if (dbm <= -73)
        return std::string("S") + std::to_string(std::max(0, std::min(9, int(std::nearbyint((dbm + 127) / 6)))));
    return std::string("S9+") + std::to_string(int((dbm + 73) / 5) * 5);
}

double s_fraction(double dbm)
{
    const double f = dbm <= -73 ? (dbm + 127) / 54 * 0.6 : 0.6 + (dbm + 73) / 60 * 0.4;
    return std::max(0.0, std::min(1.0, f));
}

ScopeModel::ScopeModel() : lut_(palette()), wf_(size_t(WF_ROWS) * BINS, 0) {}

void ScopeModel::clear()
{
    avg_.reset();
    db.reset();
    peak.reset();
    std::fill(wf_.begin(), wf_.end(), 0);
}

bool ScopeModel::push(const std::vector<float> &power)
{
    const long n = long(power.size());
    const int z = std::max(1, zoom);
    if (n < BINS || rate <= 0)
        return false;
    // the part on display: n / zoom bins, each column the strongest of its own
    const double width = double(n) / z;
    const double first = double(n) / 2 + focus / (double(rate) * z) * double(n) - width / 2;
    std::vector<double> p(BINS, 0.0);
    for (int i = 0; i < BINS; ++i) {
        const long b0 = std::lround(first + width * i / BINS);
        const long b1 = std::max(b0 + 1, std::lround(first + width * (i + 1) / BINS));
        for (long b = std::max(0L, b0); b < std::min(n, b1); ++b)
            p[i] = std::max(p[i], double(power[size_t(b)]));
    }
    if (!avg_) {
        avg_ = p;
    } else {
        for (int i = 0; i < BINS; ++i)
            (*avg_)[i] += std::clamp(avg, 0.05, 1.0) * (p[i] - (*avg_)[i]);
    }
    std::vector<double> level(BINS);
    for (int i = 0; i < BINS; ++i)
        level[i] = 10 * std::log10((*avg_)[i] + 1e-20);
    if (auto_floor || !db) {
        const double noise = percentile(level, 50);
        floor += (db && !snap_floor_ ? 0.05 : 1.0) * (noise - floor);
        snap_floor_ = false;
    }
    // peak hold: each bin keeps its highest level, falling back at PEAK_DECAY
    const double now = monotonic();
    if (!peak) {
        peak = level;
    } else {
        const double fall = PEAK_DECAY * std::min(1.0, now - peak_t_);
        for (int i = 0; i < BINS; ++i)
            (*peak)[i] = std::max(level[i], (*peak)[i] - fall);
    }
    peak_t_ = now;
    db = std::move(level);
    if (++tick_ % 2 == 0) {
        std::memmove(wf_.data() + BINS, wf_.data(), size_t(WF_ROWS - 1) * BINS * sizeof(uint32_t));
        for (int i = 0; i < BINS; ++i) {
            const double v = ((*db)[i] - (floor - WF_BELOW)) * (255 / std::clamp(wf_range, 10.0, 120.0));
            wf_[i] = lut_[size_t(std::max(0.0, std::min(255.0, v)))];
        }
        return true;
    }
    return false;
}

void ScopeModel::retune(int64_t new_center)
{
    frac_ += double(new_center - center) * BINS / rate;
    center = new_center;
    const long n = std::lrint(frac_);
    if (n == 0)
        return;
    frac_ -= n;
    const size_t k = size_t(std::labs(n));
    if (k >= size_t(BINS)) {
        std::fill(wf_.begin(), wf_.end(), 0);
        avg_.reset();
        peak.reset();
        return;
    }
    const size_t keep = BINS - k;
    for (int row = 0; row < WF_ROWS; ++row) {
        uint32_t *r = wf_.data() + size_t(row) * BINS;
        if (n > 0) {
            std::memmove(r, r + k, keep * sizeof(uint32_t));
            std::fill(r + keep, r + BINS, 0);
        } else {
            std::memmove(r + k, r, keep * sizeof(uint32_t));
            std::fill(r, r + k, 0);
        }
    }
    if (avg_) {
        double *a = avg_->data();
        if (n > 0)
            std::memmove(a, a + k, keep * sizeof(double));
        else
            std::memmove(a + k, a, keep * sizeof(double));
    }
    if (peak) {
        double *a = peak->data();
        if (n > 0) {
            std::memmove(a, a + k, keep * sizeof(double));
            std::fill(a + keep, a + BINS, -300.0);
        } else {
            std::memmove(a + k, a, keep * sizeof(double));
            std::fill(a, a + k, -300.0);
        }
    }
}

// ---- the transmitted spectrum

void TxScopeModel::clear()
{
    db.reset();
    peak_.reset();
}

bool TxScopeModel::push(const std::vector<float> &power, int rate)
{
    const size_t n = power.size();
    if (n < 2 || rate <= 0)
        return false;
    std::vector<double> col(COLS, 1e-20);
    for (int c = 0; c < COLS; ++c) {       // the strongest bin in each column's span
        const double f0 = -span / 2 + span * c / COLS, f1 = -span / 2 + span * (c + 1) / COLS;
        const long b0 = std::lround(f0 / rate * double(n) + double(n) / 2);
        const long b1 = std::max(b0 + 1, std::lround(f1 / rate * double(n) + double(n) / 2));
        for (long b = std::max(0L, b0); b < std::min(long(n), b1); ++b)
            col[size_t(c)] = std::max(col[size_t(c)], double(power[size_t(b)]));
    }
    std::vector<double> level(COLS);
    for (int c = 0; c < COLS; ++c)
        level[size_t(c)] = 10 * std::log10(col[size_t(c)]);
    if (!db) {
        db = level;
        peak_ = level;
    } else {
        for (int c = 0; c < COLS; ++c) {
            (*db)[size_t(c)] += 0.5 * (level[size_t(c)] - (*db)[size_t(c)]);
            (*peak_)[size_t(c)] = std::max(level[size_t(c)], (*peak_)[size_t(c)] - 0.6);
        }
    }
    return true;
}

}  // namespace rigface
