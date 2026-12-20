#pragma once
// NadirStation METEOR HRPT CADU deframer (soft bits, dual polarity, flywheel).
// Ported from NadirStation src/polarhrpt.{h,cpp}, Copyright (C) 2026 AGcov (BI2QYN), AGPL-3.0.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <vector>

namespace nadirstation { namespace polar {

namespace detail {
inline int nadirPopcount(std::uint32_t x) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_popcount(x);
#elif defined(_MSC_VER)
    return int(__popcnt(x));
#else
    int c = 0; while (x) { c += int(x & 1u); x >>= 1; } return c;
#endif
}
}
using detail::nadirPopcount;

// Frame sync on soft bits: 32-bit marker, 8192-bit frames, both polarities, flywheel.
class MeteorDeframer {
public:
    struct Frame {
        std::array<std::uint8_t, 1024> bytes{};
        std::array<std::uint8_t, 1024> weak{};
        bool discontinuity = false;
    };
    std::vector<Frame> feed(const std::vector<float>& soft);
    void reset();
    bool locked() const { return locked_; }
    std::size_t frames() const { return frames_; }
    std::size_t flywheelFrames() const { return flywheel_; }
    std::size_t markerErrorsTotal() const { return markerErrors_; }
    void discardPending() { bits_.clear(); gap_ = frames_ != 0; locked_ = false; }
    std::size_t lockLosses() const { return losses_; }
private:
    std::vector<float> bits_;
    bool locked_ = false, inverted_ = false, gap_ = false;
    int misses_ = 0;
    std::size_t frames_ = 0, flywheel_ = 0, markerErrors_ = 0, losses_ = 0;
};

// MeteorDeframer
namespace {
constexpr std::uint32_t kAsm = 0x1ACFFC1Du;
constexpr int kFrameBits = 8192;
}

inline void MeteorDeframer::reset() {
    bits_.clear();
    inverted_ = locked_ = gap_ = false;
    misses_ = 0;
    frames_ = flywheel_ = markerErrors_ = losses_ = 0;
}

inline std::vector<MeteorDeframer::Frame> MeteorDeframer::feed(const std::vector<float>& soft) {
    std::vector<Frame> out;
    bits_.insert(bits_.end(), soft.begin(), soft.end());
    auto marker = [&](std::size_t pos) {
        std::uint32_t word = 0;
        for (int i = 0; i < 32; ++i) word = (word << 1) | (bits_[pos + i] > 0);
        return word;
    };
    // Normalised soft correlation. Clip spikes so one strong impulse cannot
    // decide the frame polarity or drown out the rest of the marker.
    auto score = [&](std::size_t pos) {
        float dot = 0, energy = 0;
        for (int i = 0; i < 32; ++i) {
            const float b = std::clamp(bits_[pos + i], -2.5f, 2.5f);
            dot += (kAsm & (0x80000000u >> i)) ? b : -b;
            energy += b * b;
        }
        return dot / std::sqrt(32 * energy + 1e-12f);
    };

    std::size_t pos = 0;
    while (bits_.size() - pos >= kFrameBits + 32) {
        if (!locked_) {
            // Check every offset, including candidates inside an earlier false
            // hit. Keep two frames of lookahead for weak-signal confirmation.
            if (bits_.size() - pos < 2 * kFrameBits + 32) break;
            auto word = marker(pos);
            while (bits_.size() - pos >= 2 * kFrameBits + 32) {
                const int errors = nadirPopcount(word ^ kAsm);
                if (errors <= 8 || errors >= 24) {
                    const float sign = errors >= 24 ? -1.f : 1.f;
                    const float a = score(pos) * sign;
                    const float b = score(pos + kFrameBits) * sign;
                    if (a > 0.38f && b > 0.32f) {
                        const float c = score(pos + 2 * kFrameBits) * sign;
                        if (a + b > 1.65f || (c > 0.32f && a + b + c > 1.87f)) {
                            inverted_ = sign < 0;
                            locked_ = true;
                            misses_ = 0;
                            break;
                        }
                    }
                }
                word = (word << 1) | (bits_[pos + 32] > 0);
                ++pos;
            }
            if (!locked_) break;
        }
        const auto next = pos + kFrameBits;
        const float confidence = score(next) * (inverted_ ? -1.f : 1.f);
        if (confidence < 0.35f) {
            if (++misses_ > 4) {
                ++losses_;
                gap_ = true;
                locked_ = false;
                ++pos;
                continue;
            }
            ++flywheel_;
        } else {
            misses_ = 0;
        }
        markerErrors_ += nadirPopcount(marker(next) ^ (inverted_ ? ~kAsm : kAsm));
        auto& frame = out.emplace_back();
        frame.discontinuity = gap_;
        gap_ = false;
        for (int i = 0; i < 4; ++i) frame.bytes[i] = std::uint8_t(kAsm >> (24 - 8 * i));
        for (int i = 32; i < kFrameBits; ++i) {
            if (std::abs(bits_[pos + i]) < 0.70f)
                frame.weak[i / 8] |= std::uint8_t(0x80u >> (i % 8));
            if ((bits_[pos + i] > 0) != inverted_)
                frame.bytes[i / 8] |= std::uint8_t(0x80u >> (i % 8));
        }
        ++frames_;
        pos = next;
    }
    bits_.erase(bits_.begin(), bits_.begin() + pos);
    return out;
}

} }
