#pragma once
// Meteor HRPT PM/Manchester demodulator ported from NadirStation src/polarhrpt.{h,cpp}
// Copyright (C) 2026 AGcov (BI2QYN), AGPL-3.0.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace nadirstation
{
namespace polar
{
namespace detail
{
constexpr double kTwoPi = 6.283185307179586;
inline void fft(std::vector<std::complex<double>>& a) {
    const std::size_t n = a.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (std::size_t len = 2; len <= n; len <<= 1) {
        const double ang = -kTwoPi / double(len);
        const std::complex<double> wl(std::cos(ang), std::sin(ang));
        for (std::size_t i = 0; i < n; i += len) {
            std::complex<double> w(1.0, 0.0);
            for (std::size_t k = 0; k < len / 2; ++k) {
                const auto u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v; a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}
} // namespace detail
using detail::kTwoPi;
inline void fft(std::vector<std::complex<double>>& a) { detail::fft(a); }

class MeteorDemod {
public:
    void configure(double sampleRate, double bitRate = 665400.0);
    void reset();
    // Soft bits (positive = 1 before the polarity the deframer settles), scaled so mean |b| = 1.
    void process(const std::vector<std::complex<float>>& iq, std::vector<float>& soft,
                 std::vector<std::complex<float>>* constellation = nullptr);
    double carrierOffsetHz() const { return freq_ * fs_ / 6.283185307179586; }
    double lockMeasure() const { return lock_; }      // 0..1, from the bit-decision SNR
    double snrDb() const { return snrDb_; }
    void reacquire();
    bool acquired() const { return !acquiring_; }
    int acquisitions() const { return acquisitions_; }
    void setSearchSpanHz(double hz) { searchHz_ = hz; }
private:
    void acquire();
    void runSamples(const std::complex<float>* x, std::size_t n, std::vector<float>& soft,
                    std::vector<std::complex<float>>* constellation);
    double fs_ = 3e6, rb_ = 665400.0, T_ = 4.5;
    double searchHz_ = 150000.0;
    // carrier
    double phase_ = 0.0, freq_ = 0.0, kp_ = 0.0, ki_ = 0.0;
    double amp_ = 0.0;            // carrier amplitude (mean of the in-phase part)
    double pow_ = 0.0;            // input power, for the AGC
    // Fractional-delay Manchester pulse, centred on the bit transition.
    static constexpr int phases_ = 128;
    int radius_ = 0;
    std::vector<float> taps_;
    std::vector<std::complex<float>> history_;
    double next_ = 0.0;           // next bit centre relative to history_
    double period_ = 4.5;
    double tKp_ = 0.0, tKi_ = 0.0;
    double yAvg_ = 1.0, yVar_ = 1.0;
    double lock_ = 0.0, snrDb_ = 0.0;
    bool acquiring_ = true;
    int acquisitions_ = 0;
    std::vector<std::complex<float>> acqBuf_;
    std::size_t acqLength_ = 1u << 16;
};
} // namespace polar
} // namespace nadirstation

namespace nadirstation { namespace polar {
// MeteorDemod
inline void MeteorDemod::configure(double sampleRate, double bitRate) {
    fs_ = sampleRate;
    rb_ = bitRate;
    T_ = fs_ / rb_;
    // Average phase error across short blocks to reject the Manchester transitions.
    const double zeta = 0.707, bn = 850.0 / fs_;
    const double wn = 2.0 * bn / (zeta + 1.0 / (4.0 * zeta));
    kp_ = 2.0 * zeta * wn;
    ki_ = wn * wn;
    // A band-limited Manchester pulse. Smoothing the two half-bit rectangles
    // accounts for the rounded transitions observed in the 3 MS/s downlink.
    radius_ = int(std::ceil(0.85 * T_));
    const int count = 2 * radius_ + 1;
    taps_.resize(phases_ * count);
    for (int p = 0; p < phases_; ++p) {
        auto* taps = taps_.data() + p * count;
        double dc = 0.0;
        for (int i = -radius_; i <= radius_; ++i) {
            const double u = (i - double(p) / phases_) / T_;
            const double scale = 0.08 * std::sqrt(2.0);
            taps[i + radius_] = float(0.5 * (std::erf((u + 0.5) / scale) +
                std::erf((u - 0.5) / scale) - 2.0 * std::erf(u / scale)));
            dc += taps[i + radius_];
        }
        // Reject the residual carrier even for non-integer samples per bit.
        for (int i = 0; i < count; ++i) taps[i] -= float(dc / count);
    }
    tKp_ = 0.00055;
    tKi_ = 0.00000025;
    acqLength_ = std::size_t(1) << 16;
    while (double(acqLength_) / fs_ < 0.02) acqLength_ <<= 1;
    reset();
}

inline void MeteorDemod::reset() {
    phase_ = freq_ = 0.0;
    amp_ = 0.0;
    pow_ = 0.0;
    history_.clear();
    next_ = 0.0;
    period_ = T_;
    yAvg_ = 1.0;
    yVar_ = 1.0;
    lock_ = 0.0;
    snrDb_ = 0.0;
    acquiring_ = true;
    acqBuf_.clear();
    acquisitions_ = 0;
}

inline void MeteorDemod::reacquire() {
    const int count = acquisitions_;
    reset();
    acquisitions_ = count;
}

inline void MeteorDemod::acquire() {
    // The residual carrier is a clean line (Manchester leaves nothing at DC): average a few FFTs and
    // take the strongest bin within the search span, refined by a parabola through its neighbours.
    const std::size_t n = 1u << 15;
    std::vector<double> mag(n, 0.0);
    std::vector<std::complex<double>> a(n);
    int blocks = 0;
    for (std::size_t at = 0; at + n <= acqBuf_.size(); at += n) {
        for (std::size_t i = 0; i < n; ++i) {
            const double w = 0.5 - 0.5 * std::cos(kTwoPi * double(i) / double(n));
            a[i] = std::complex<double>(acqBuf_[at + i]) * w;
        }
        fft(a);
        for (std::size_t i = 0; i < n; ++i) mag[i] += std::norm(a[i]);
        ++blocks;
    }
    if (blocks == 0) return;
    const long span = long(std::min(searchHz_, 0.45 * fs_) / fs_ * double(n));
    long best = 0;
    double bestV = -1.0;
    for (long k = -span; k <= span; ++k) {
        const std::size_t i = std::size_t((k + long(n)) % long(n));
        if (mag[i] > bestV) { bestV = mag[i]; best = k; }
    }
    auto m = [&](long k) { return mag[std::size_t((k + long(n)) % long(n))]; };
    const double l = m(best - 1), c = m(best), r = m(best + 1);
    const double den = l - 2.0 * c + r;
    const double frac = std::fabs(den) > 1e-30 ? 0.5 * (l - r) / den : 0.0;
    freq_ = kTwoPi * (double(best) + std::clamp(frac, -0.5, 0.5)) / double(n);
    std::complex<double> carrier{};
    const auto step = std::polar(1.0, -freq_);
    std::complex<double> osc{1.0, 0.0};
    for (std::size_t i = 0; i < 2048; ++i) {
        carrier += std::complex<double>(acqBuf_[i]) * osc;
        osc *= step;
    }
    phase_ = std::arg(carrier);
    double p = 0.0;
    for (const auto& z : acqBuf_) p += std::norm(z);
    pow_ = p / double(acqBuf_.size());
    amp_ = std::sqrt(pow_) * 0.5;
    acquiring_ = false;
    ++acquisitions_;
}

inline void MeteorDemod::process(const std::vector<std::complex<float>>& iq, std::vector<float>& soft,
                          std::vector<std::complex<float>>* constellation) {
    if (acquiring_) {
        acqBuf_.insert(acqBuf_.end(), iq.begin(), iq.end());
        if (acqBuf_.size() < acqLength_) return;
        acquire();
        std::vector<std::complex<float>> buf;
        buf.swap(acqBuf_);
        // Bit-clock phase: the one that gives the most energy out of the matched filter on the
        // acquisition block (the carrier loop is run over it first).
        runSamples(buf.data(), buf.size(), soft, constellation);
        return;
    }
    runSamples(iq.data(), iq.size(), soft, constellation);
}

inline void MeteorDemod::runSamples(const std::complex<float>* x, std::size_t n, std::vector<float>& soft,
                             std::vector<std::complex<float>>* constellation) {
    // Recursive mixer within a short block. Re-anchor it at each loop update
    // so that oscillator roundoff never accumulates across blocks.
    history_.reserve(history_.size() + n);
    for (std::size_t at = 0; at < n; at += 32) {
        const std::size_t count = std::min<std::size_t>(32, n - at);
        auto osc = std::polar(1.0, -phase_);
        const auto step = std::polar(1.0, -freq_);
        std::complex<double> mean{};
        double power = 0.0;
        for (std::size_t j = 0; j < count; ++j) {
            const auto z = std::complex<double>(x[at + j]) * osc;
            osc *= step;
            mean += z;
            power += std::norm(z);
            history_.emplace_back(float(z.imag()), float(z.real()));
        }
        const double dt = double(count);
        pow_ += 1e-4 * (power - dt * pow_);
        amp_ += 2e-4 * (mean.real() - dt * amp_);
        const double scale = std::max(std::abs(amp_), 0.10 * std::sqrt(pow_) + 1e-12);
        const double error = std::clamp(mean.imag() / scale, -dt, dt);
        phase_ += freq_ * dt + kp_ * error;
        freq_ += ki_ * error;
        phase_ = std::remainder(phase_, kTwoPi);
    }

    const int count = 2 * radius_ + 1;
    auto matched = [&](double t) {
        const int i = int(t);
        const int p = std::min(phases_ - 1, int((t - i) * phases_));
        const auto* x0 = history_.data() + i - radius_;
        const auto* taps = taps_.data() + p * count;
        std::complex<float> z{};
        for (int j = 0; j < count; ++j) z += x0[j] * taps[j];
        return z;
    };
    const double delta = 0.12 * T_;
    const double end = double(history_.size()) - radius_ - delta;
    if (next_ == 0.0) {
        double best = -1.0;
        for (int p = 0; p < 32; ++p) {
            const double first = radius_ + delta + T_ * p / 32.0;
            double score = 0.0;
            for (double t = first; t < std::min(end, first + 4000.0 * T_); t += T_)
                score += std::abs(matched(t).real());
            if (score > best) { best = score; next_ = first; }
        }
        yAvg_ = std::max(1e-9, best / 4000.0);
    }
    soft.reserve(soft.size() + std::size_t(n / T_) + 1);
    while (next_ < end) {
        const auto z = matched(next_);
        const double y = z.real();
        const double ay = std::abs(y);
        yAvg_ += 0.002 * (ay - yAvg_);
        yVar_ += 0.002 * ((ay - yAvg_) * (ay - yAvg_) - yVar_);
        const double gain = 1.0 / std::max(yAvg_, 1e-9);
        // Early/late gradient of the matched pulse, with limited influence
        // from near-zero decisions and impulsive interference.
        const double slope = matched(next_ + delta).real() - matched(next_ - delta).real();
        const double error = std::clamp(slope * gain * std::clamp(y * gain, -1.0, 1.0), -2.0, 2.0);
        period_ = std::clamp(period_ + tKi_ * error * T_, T_ * 0.999, T_ * 1.001);
        next_ += period_ + tKp_ * error * T_;
        soft.push_back(float(y * gain));
        if (constellation && constellation->size() < 4096)
            constellation->emplace_back(float(y * gain), float(z.imag() * gain));
    }
    const auto drop = std::size_t(std::max(0.0, next_ - radius_ - delta - 1.0));
    if (drop > 0) {
        history_.erase(history_.begin(), history_.begin() + drop);
        next_ -= double(drop);
    }
    const double snr = yAvg_ * yAvg_ / std::max(yVar_, 1e-12);
    snrDb_ = 10.0 * std::log10(std::max(snr, 1e-6));
    lock_ = std::clamp((snrDb_ - 3.0) / 10.0, 0.0, 1.0);
}
} }
