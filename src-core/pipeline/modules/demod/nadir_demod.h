// NadirStation demodulator (PskDemod/QpskDemod), copied from AGcovStudio/NadirStation, (C) 2026 AGcov (BI2QYN), AGPL-3.0.
#pragma once
#if defined(__GNUC__)
#define NADIR_NOINLINE __attribute__((noinline))
#else
#define NADIR_NOINLINE
#endif
#include <complex>
#include <memory>
#include <mutex>
#include <cstdint>
#include <cstddef>
#include <vector>
#include <array>
#include <cmath>
#include <deque>
#include <cstring>
#if defined(__GNUC__) || defined(__clang__)
#define NADIR_FORCEINLINE inline __attribute__((always_inline))
#elif defined(_MSC_VER)
#define NADIR_FORCEINLINE __forceinline
#else
#define NADIR_FORCEINLINE inline
#endif

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#include <immintrin.h>
#define NADIR_AVX2_DISPATCH 1
#define NADIR_AVX2_TARGET __attribute__((target("avx2,fma")))
#define NADIR_AVX2_INLINE inline __attribute__((always_inline, target("avx2,fma")))
#else
#define NADIR_AVX2_TARGET
#define NADIR_AVX2_INLINE inline
#endif
#if defined(__GNUC__) || defined(__clang__)
#define NADIR_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define NADIR_UNLIKELY(x) (x)
#endif

namespace nadirstation::dsp {
#if defined(NADIR_AVX2_DISPATCH)
inline bool nadirAvx2Available() {
    static const bool available = []() {
        __builtin_cpu_init();
        return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma");
    }();
    return available;
}
#else
inline bool nadirAvx2Available() { return false; }
#endif

struct SpectrumResult {
    std::vector<float> db;
    float peakDb = -120.0f;
    float noiseDb = -120.0f;
    float snrDb = 0.0f;
};

enum class SpectrumWindow : int { Hann = 0, Hamming, Blackman, Nuttall, Rectangular };

std::vector<std::complex<float>> lowpass2(const std::vector<std::complex<float>>& in,
                                          float sampleRate, float cutoffHz);
SpectrumResult spectrum(const std::vector<std::complex<float>>& in, float sampleRate,
                        std::size_t fftSize = 1024,
                        SpectrumWindow window = SpectrumWindow::Hann);
std::vector<float> spectrumPower(const std::complex<float>* samples, std::size_t count,
                                 SpectrumWindow window = SpectrumWindow::Hann);

struct DPSKResult {
    std::vector<uint8_t> bits;
    std::vector<float> soft;
    std::vector<std::complex<float>> symbols;
    const std::complex<float>* symbolsView = nullptr;
    std::size_t symbolsViewCount = 0;
    float carrierOffsetHz = 0.0f;
    float timingQuality = 0.0f;
};

// Lightweight display-only raw-IQ BPSK preview. It never feeds the decoder.
std::vector<std::complex<float>> fastBpskConstellation(const std::vector<std::complex<float>>& iq,
                                                        float sampleRate,
                                                        float bitRate = 660000.0f,
                                                        std::size_t maxPoints = 1200);

// BPSK demod: decimate, AGC, NCO, RRC, Gardner timing on cubic interpolants, carrier loop, FFT acquisition.
class PskDemod {
public:
    PskDemod() = default;
    PskDemod(float sampleRate, float symbolRate = 660000.0f, float rrcAlpha = 0.5f, float loopBandwidth = 0.02f);

    void configure(float sampleRate, float symbolRate = 660000.0f, float rrcAlpha = 0.5f, float loopBandwidth = 0.02f);
    // Carrier loop start frequency, radians per sample at the demodulator rate (sampleRate()).
    void setInitialCarrierOffset(float radiansPerSample) { initialCarrierOffset_ = radiansPerSample; }
    void setQpsk(bool enabled) { qpsk_ = enabled; }
    // Matched filter for an unfiltered (rectangular NRZ) transmitter: integrate-and-dump over one symbol instead of an RRC. Takes effect at the next configure().
    void setRectangularPulse(bool enabled) { rectPulse_ = enabled; }
    void reset();
    DPSKResult process(const std::vector<std::complex<float>>& iq);
    // process() with the two stages run one after the other on the calling thread: identical output, and faster because each stage is a tight loop over a whole block.
    DPSKResult processSplit(const std::vector<std::complex<float>>& iq);
    // Filter-first BPSK: the matched filter is evaluated only where the timing loop needs a value (two per symbol), from a 256-phase polyphase table on the input samples, and the carr...
    void setFilterFirst(bool on) { filterFirst_ = on; }
    DPSKResult processTo(const std::complex<float>* data, std::size_t count, std::vector<std::complex<float>>& outSymbols);
    std::vector<std::complex<float>> frontStage(const std::vector<std::complex<float>>& iq) {
        if (!configured_) configure(inRate_, symbolRate_, rrcAlpha_, loopBw_);
        return front(iq);
    }
    DPSKResult backStage(const std::vector<std::complex<float>>& filtered) { return back(filtered); }

    float sampleRate() const { return rate_; }
    float inputSampleRate() const { return inRate_; }
    int inputDecimation() const { return decim_; }
    int inputUpsampling() const { return up_; }
    float symbolRate() const { return symbolRate_; }
    // Mean of cos(2*phase error) over recent symbols: about 1 when locked, about 0 when not.
    float lockMeasure() const { return static_cast<float>(lock_); }
    // Number of carrier measurements made so far (the first one, then one per lost lock).
    int acquisitions() const { return acquisitions_; }

private:
    void buildFilters();
    std::complex<float> interpolate(double t) const;
    void acquire();
    void track(std::complex<float> z, DPSKResult& out);
    std::vector<std::complex<float>> front(const std::vector<std::complex<float>>& iq);   // stage 1: filters + AGC
    DPSKResult back(const std::vector<std::complex<float>>& agc);                          // stage 2: carrier / timing loops
    DPSKResult processFastBpskFilterFirst(const std::vector<std::complex<float>>& iq);
#if defined(NADIR_AVX2_DISPATCH)
    NADIR_AVX2_TARGET DPSKResult processFastBpskFilterFirstAvx2(const std::vector<std::complex<float>>& iq);
    template <int L> NADIR_AVX2_TARGET DPSKResult processFastBpskFilterFirstAvx2T(const std::complex<float>* data, std::size_t count, std::vector<std::complex<float>>* outSyms);
#endif

    float inRate_ = 6000000.0f, rate_ = 6000000.0f, symbolRate_ = 660000.0f;
    float rrcAlpha_ = 0.5f, loopBw_ = 0.02f;
    int decim_ = 1;
    // Integer upsampling ahead of the chain when the input has fewer than three samples a symbol (a 1.5 MS/s FY-2 recording is 2.27).
    int up_ = 1;
    std::vector<float> upTaps_;
    std::vector<std::complex<float>> upHist_;   // twice upLen_ long: history is stored at pos and pos+upLen_
    std::vector<float> upPoly_;                 // per-phase taps, oldest sample first
    std::size_t upLen_ = 0, upStride_ = 0;
    std::vector<float> upPolyDup_;              // SSE copy of upPoly_: every tap twice, rows padded to 4 floats
    std::vector<float> mfDup_;                  // SSE copy of rrc_: every tap twice, padded to 4 floats
    std::size_t upPos_ = 0;
    void consume(std::complex<float> z, DPSKResult& out);
    double sps_ = 4.0;
    bool configured_ = false;
    bool qpsk_ = false;
    bool rectPulse_ = false;
    float initialCarrierOffset_ = 0.0f;

    // decimator
    std::vector<float> aaTaps_;
    std::vector<float> aaDup_;
    std::vector<std::complex<float>> aaHist_;
    bool decimateSample(std::complex<float> x, std::complex<float>& z);
    std::size_t aaPos_ = 0;
    int aaPhase_ = 0;

    // AGC and carrier NCO
    float power_ = 1.0f;
    double phase_ = 0.0, freq_ = 0.0;      // rad / sample at the demodulator rate
    double cKp_ = 0.0, cKi_ = 0.0;         // per symbol

    // matched filter
    std::vector<float> rrc_;
    std::vector<std::complex<float>> mfHist_;
    std::size_t mfPos_ = 0;
    bool filterFirst_ = true;                 // native-rate polyphase matched filter is the default
    bool filterFirstActive_ = false;          // set in configure(); falls back to upsampling below 1.35 sps
    std::vector<std::complex<float>> ffHist_;   // unused (kept for layout)
    static constexpr int kPhases = 256;
    std::vector<float> ppTaps_;                  // polyphase matched filter (filter-first mode)
    std::vector<float> ppTapsDup_;               // taps duplicated per real/imag lane for SSE dot
    int ppHalf_ = 0;

    // matched-filter output kept for interpolation; buf_[0] is sample number base_
    std::vector<std::complex<float>> buf_;
    std::vector<std::complex<float>> fastOut_;
    double base_ = 0.0;
    double next_ = 2.0;                    // next interpolation instant (absolute sample number)
    double period_ = 4.0;                  // samples per symbol, tracked
    bool midNext_ = false;                 // next interpolant is the mid-symbol one
    std::complex<float> prevSym_{0, 0}, mid_{0, 0};
    double tKp_ = 0.0, tKi_ = 0.0;
    double ampAvg_ = 1.0;

    // acquisition
    std::vector<std::complex<float>> acqBuf_;
    std::size_t acqLength_ = 32768;
    bool acquiring_ = true;
    double lock_ = 0.0;
    long long unlockedSymbols_ = 0;
    int acquisitions_ = 0;
};


// QPSK demod for GK-2A HRIT: fourth-power FFT acquisition, polyphase RRC/timing, Gardner and QPSK carrier loops.
class QpskDemod {
public:
    QpskDemod() = default;
    void configure(float sampleRate, float symbolRate = 3000000.0f, float rrcAlpha = 0.5f,
                   float carrierLoopBw = 0.004f, float timingLoopBw = 0.0008f);
    void setInitialCarrierOffset(float radiansPerSample) { initialCarrierOffset_ = radiansPerSample; }
    void setAvx2(bool on) { useAvx2_ = on; }
    void reset();
    DPSKResult process(const std::vector<std::complex<float>>& iq);
    DPSKResult process(const std::complex<float>* data, std::size_t count);

    float sampleRate() const { return rate_; }
    float inputSampleRate() const { return inRate_; }
    float symbolRate() const { return symbolRate_; }
    float carrierOffsetHz() const { return static_cast<float>(freq_ * rate_ / 6.283185307179586); }
    // Mean of cos(4 * phase error): about 1 when locked, about 0 when not.
    float lockMeasure() const { return static_cast<float>(lock_); }
    // Diagnostics: RMS of the carrier and timing error detector outputs over the last block.
    float carrierErrorRms() const { return cErrRms_; }
    float timingErrorRms() const { return tErrRms_; }
    int acquisitions() const { return acquisitions_; }
    // Es/N0 (dB) the sample-rate-limited receive filter is designed for; call before configure().
    void setMmseDesignSnrDb(double db) { mmseDesignSnrDb_ = db; }
    // Matched-filter half span in symbols (default 4, Hann-tapered; negative = plain truncation).
    void setMatchedFilterSymbols(float s) { mfSymbols_ = s; }
    // Diagnostics only: hold the symbol clock at the nominal period instead of tracking it. Used to tell a timing-loop loss apart from a matched-filter loss.
    void setTimingFreeze(bool on) { freezeTiming_ = on; }
    // Diagnostics only: shift the first sampling instant by this many samples (fractional allowed), so a frozen clock can be aimed at the true one.
    void setTimingOffset(double samples) { timingOffset_ = samples; }
    // Loop damping. 0.707 is the usual compromise; a wider loop with a higher damping factor can hold a narrower bandwidth without the overshoot that loses lock on a drifting clock.
    void setLoopDamping(double z) { zeta_ = z; }
    // Force the low-rate branch (Mueller & Muller timing detector, MMSE receive filter) even at two samples per symbol, to compare the two detectors on the same signal.
    void setForceLowRate(bool on) { forceMm_ = on; }
    // Offset QPSK (ELEKTRO-L HRIT): Q is sampled half a symbol after I, and the Gardner detector runs on each rail at its own instants (I mid-point at t - T/2, Q mid-point at t).
    void setOffsetQ(bool on) { oqpsk_ = on; }
    // Use the two symbol-rate cyclic lines of an OQPSK waveform to acquire its carrier phase and symbol clock together.
    void setOqpskCyclicAcquisition(bool on) { oqpskCyclicAcquisition_ = on; }
    // Rectangular (unshaped) transmit pulses: the matched filter becomes an integrate-and-dump over one symbol instead of a root-raised cosine.
    void setRectangularPulse(bool on) { rectPulse_ = on; }
    // Carrier acquisition at low SNR: the fourth-power spectrum is averaged over `blocks` FFTs and only lines within +-maxHz of the tuned frequency are considered, so an out-of-band s...
    void setAcquisition(int blocks, float maxHz) { acqBlocks_ = blocks < 1 ? 1 : blocks; acqMaxHz_ = maxHz; }

private:
    void acquire();
    void acquireOqpsk();
    void track(float zr, float zi, DPSKResult& out);
    void trackOqpsk(float zr, float zi, DPSKResult& out);
#if defined(NADIR_AVX2_DISPATCH)
    NADIR_AVX2_TARGET void trackOqpskAvx2(float zr, float zi, DPSKResult& out);
    template <int TAPS> NADIR_AVX2_TARGET void trackOqpskAvx2T(float zr, float zi, DPSKResult& out);
    template <int TAPS> NADIR_AVX2_TARGET DPSKResult processFastOqpskAvx2T(const std::complex<float>* data, std::size_t count);
    NADIR_AVX2_TARGET DPSKResult processFastOqpskAvx2(const std::complex<float>* data, std::size_t count);
    NADIR_AVX2_TARGET DPSKResult processFastQpskAvx2(const std::complex<float>* data, std::size_t count);
#endif
    void pruneBuf();
    void mfPair(double t, float& re, float& im) const;
    float mfRe(double t) const;
    float mfIm(double t) const;

    // Below 1.5 samples a symbol (RTL-SDR at 3.2 MS/s for the 3 Msym/s HRIT link) the tuner's IF filter and the sampling cut away the roll-off, so Gardner has almost nothing to work f...
    bool lowRate_ = false;
    double mmseDesignSnrDb_ = 0.0;                // design Es/N0 of the low-rate receive filter
    double clampFrac_ = 0.005;                    // period limit, fraction of the nominal period
    bool freezeTiming_ = false;                   // diagnostics: do not track the symbol clock
    double timingOffset_ = 0.0;                   // diagnostics: initial sampling instant, samples
    double zeta_ = 0.70710678;                     // loop damping factor
    bool forceMm_ = false;                         // diagnostics: use the low-rate timing detector
    bool oqpsk_ = false;                           // offset QPSK: Q half a symbol after I
    bool oqpskCyclicAcquisition_ = false;
    bool rectPulse_ = false;                       // integrate-and-dump matched filter
    int acqBlocks_ = 1;                            // fourth-power spectra averaged at acquisition
    float acqMaxHz_ = 0.0f;                        // search limit, Hz (0 = whole band)
    float cErrRms_ = 0.0f, tErrRms_ = 0.0f;       // diagnostics: detector jitter
    float cErrAcc_ = 0.0f, tErrAcc_ = 0.0f; long cErrN_ = 0, tErrN_ = 0;
    float mfSymbols_ = -6.0f;                      // matched-filter half span, symbols (negative: no taper)
    std::complex<float> dc_{0.0f, 0.0f};
    float inRate_ = 6e6f, rate_ = 6e6f, symbolRate_ = 3e6f, alpha_ = 0.5f;
    float cBw_ = 0.004f, tBw_ = 0.0008f;
    int decim_ = 1;
    double sps_ = 2.0;
    bool configured_ = false;
    bool useAvx2_ = true;
    float initialCarrierOffset_ = 0.0f;

    std::vector<float> aaTaps_;
    std::vector<float> aaInterleavedTaps_;
    std::vector<std::complex<float>> aaHist_;
    std::size_t aaPos_ = 0;
    int aaPhase_ = 0;

    float power_ = 1.0f;
    double phase_ = 0.0, freq_ = 0.0, cKp_ = 0.0, cKi_ = 0.0, tKp_ = 0.0, tKi_ = 0.0;
    // The carrier NCO as a rotating phasor instead of cos/sin per sample; re-derived from phase_ and freq_ every kNcoResync samples so rounding and the small-angle updates cannot drift.
    std::complex<float> rot_{1.0f, 0.0f}, step_{1.0f, 0.0f};
    int ncoCount_ = 0;
    static constexpr int kNcoResync = 256;

    int half_ = 8;                      // matched filter half span, samples
    int mfTaps_ = 24;                   // polyphase row length; padded to a multiple of 8 when tail >= 4
    static constexpr int kPhases = 256;
    std::vector<float> table_;          // RRC at tau = -(half+1) .. (half+1), step 1/kPhases
    // The same filter laid out for evaluation: row r (0..kPhases) holds the 2*half+2 taps for fractional position r/kPhases, every tap repeated for the re and im lanes, contiguous.
    std::vector<float> poly_;            // scalar taps per polyphase row (taps floats per row)
    float agcScale_ = 1.0f;
    int agcCount_ = 0;

    std::vector<float> bufRe_, bufIm_;      // NCO-corrected samples, real and imag; index 0 is sample base_
    std::vector<std::complex<float>> fastOut_;
    std::size_t bufLen_ = 0;                // live entries in bufRe_/bufIm_ (capacity is fixed at configure)
    std::size_t pruneCount_ = 0;            // samples since the last pruneBuf(), carried across process() calls
    static constexpr std::size_t kBufCap = 262144;
    double base_ = 0.0;
    double bufEnd_ = 0.0;               // base_ + buf_.size(), kept in step to avoid per-sample conversion
    double next_ = 0.0;                 // next on-time instant (absolute sample number)
    double period_ = 2.0;
    double lookAhead_ = 0.0;            // oqpsk_ ? 0.5*period_ + 1 : 0
    double aheadTail_ = 0.0;            // half_ + 2
    double sampleTrigger_ = 0.0;        // next_ + lookAhead_ + aheadTail_
    double periodMin_ = 0.0, periodMax_ = 0.0;
    std::complex<float> prevSym_{0, 0};
    float ampAvg_ = 0.0f;

    std::vector<std::complex<float>> acqBuf_;
    std::size_t acqLength_ = 65536;
    bool acquiring_ = true;
    float lock_ = 0.0f;
    long long unlockedSymbols_ = 0;
    unsigned lockSkip_ = 0;
    int acquisitions_ = 0;
};

// Old demodulator name retained so command-line tools build unchanged.

// Compatibility wrapper for offline tests over one contiguous vector.
DPSKResult differentialDpsk660k(const std::vector<std::complex<float>>& iq,
                                 float sampleRate,
                                 float bitRate = 660000.0f,
                                 int polarity = 0,
                                 uint8_t* nrzmLastBit = nullptr);


// Removes the narrow stationary DC component across input blocks, before any tuning shift.
class DcBlocker {
public:
    void configure(bool enabled, double sampleRate) {
        alpha_ = enabled && sampleRate > 0.0
            ? static_cast<float>(-std::expm1(-125.66370614359172 / sampleRate)) : 0.0f;
        estimate_ = {};
    }

    void process(std::complex<float>* samples, std::size_t count) {
        if (alpha_ == 0.0f) return;
        for (std::size_t index = 0; index < count; ++index) {
            const auto residual = samples[index] - estimate_;
            estimate_ += alpha_ * residual;
            samples[index] = residual;
        }
    }

private:
    float alpha_ = 0.0f;
    std::complex<float> estimate_{};
};

// Shift the capture by shiftHz with a continuous double-precision rotator across blocks.
class FrequencyShifter {
public:
    void configure(double shiftHz, double sampleRate) {
        shiftHz_ = shiftHz;
        step_ = (sampleRate > 0.0) ? 2.0 * 3.14159265358979323846 * shiftHz / sampleRate : 0.0;
        phase_ = 0.0;
    }
    bool active() const { return shiftHz_ != 0.0 && step_ != 0.0; }
    double shiftHz() const { return shiftHz_; }
    void process(std::complex<float>* data, std::size_t n) {
        if (!active() || n == 0) return;
        // A rotator in double precision, re-anchored every block from the exact phase: no drift in amplitude or frequency however long the pass is.
        double re = std::cos(phase_), im = std::sin(phase_);
        const double stepRe = std::cos(step_), stepIm = std::sin(step_);
        for (std::size_t i = 0; i < n; ++i) {
            const double x = data[i].real(), y = data[i].imag();
            data[i] = {static_cast<float>(x * re - y * im), static_cast<float>(x * im + y * re)};
            const double nextRe = re * stepRe - im * stepIm;
            im = re * stepIm + im * stepRe;
            re = nextRe;
            if ((i & 4095u) == 4095u) {
                const double scale = 1.0 / std::sqrt(re * re + im * im);
                re *= scale;
                im *= scale;
            }
        }
        phase_ = std::fmod(phase_ + step_ * static_cast<double>(n), 2.0 * 3.14159265358979323846);
    }
private:
    double shiftHz_ = 0.0;
    double step_ = 0.0;
    double phase_ = 0.0;
};

}

#if defined(__SSE2__)
#include <emmintrin.h>
#endif
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <numeric>

namespace nadirstation::dsp {
namespace {
constexpr float PI = 3.14159265358979323846f;

struct SpectrumTables {
    SpectrumWindow shape;
    std::vector<float> windowTable;
    std::vector<std::complex<float>> twiddle;

    SpectrumTables(std::size_t fftSize, SpectrumWindow window)
        : shape(window), windowTable(fftSize), twiddle(fftSize / 2) {
        for (std::size_t i = 0; i < fftSize; ++i) {
            const float phase = 2.0f * PI * i / static_cast<float>(fftSize - 1);
            float w = 1.0f;
            switch (window) {
            case SpectrumWindow::Hann: w = 0.5f - 0.5f * std::cos(phase); break;
            case SpectrumWindow::Hamming: w = 0.54f - 0.46f * std::cos(phase); break;
            case SpectrumWindow::Blackman: w = 0.42f - 0.5f * std::cos(phase) + 0.08f * std::cos(2.0f * phase); break;
            case SpectrumWindow::Nuttall:
                w = 0.355768f - 0.487396f * std::cos(phase) + 0.144232f * std::cos(2.0f * phase) - 0.012604f * std::cos(3.0f * phase); break;
            case SpectrumWindow::Rectangular: break;
            }
            windowTable[i] = w;
        }
        const auto n = fftSize;
        for (std::size_t k = 0; k < n / 2; ++k) {
            const double ang = -2.0 * 3.141592653589793238462643383279502884 * static_cast<double>(k) / static_cast<double>(n);
            twiddle[k] = std::complex<float>(static_cast<float>(std::cos(ang)), static_cast<float>(std::sin(ang)));
        }
    }
};

std::shared_ptr<const SpectrumTables> spectrumTables(std::size_t size, SpectrumWindow shape) {
    static std::mutex mutex;
    static std::shared_ptr<const SpectrumTables> cached;
    std::lock_guard<std::mutex> lock(mutex);
    if (!cached || cached->windowTable.size() != size || cached->shape != shape)
        cached = std::make_shared<SpectrumTables>(size, shape);
    return cached;
}

inline void fft(std::vector<std::complex<float>>& a, const std::vector<std::complex<float>>& twiddle) {
    const std::size_t n = a.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (std::size_t len = 2; len <= n; len <<= 1) {
        const std::size_t half = len >> 1;
        const std::size_t stride = n / len;
        for (std::size_t i = 0; i < n; i += len) {
            for (std::size_t j = 0; j < half; ++j) {
                const auto u = a[i + j];
                const auto x = a[i + j + half];
                const auto tw = twiddle[j * stride];
                const std::complex<float> v{x.real() * tw.real() - x.imag() * tw.imag(),
                                            x.real() * tw.imag() + x.imag() * tw.real()};
                a[i + j] = u + v;
                a[i + j + half] = u - v;
            }
        }
    }
}

inline float median(std::vector<float> v) {
    if (v.empty()) return 0.0f;
    auto mid = v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2);
    std::nth_element(v.begin(), mid, v.end());
    return *mid;
}

inline std::vector<std::complex<float>> fir(const std::vector<std::complex<float>>& in,
                                     const std::vector<float>& h) {
    // The RRC is an odd-length linear-phase filter, so h[k] == h[N-1-k].
    const std::size_t n = in.size();
    const std::size_t taps = h.size();
    std::vector<std::complex<float>> out(n);
    if (n == 0 || taps == 0) return out;
    const std::size_t half = taps / 2;
    for (std::size_t i = 0; i < n; ++i) {
        if (i + 1 < taps) {
            std::complex<float> acc{0, 0};
            const std::size_t maxK = std::min<std::size_t>(taps, i + 1);
            for (std::size_t k = 0; k < maxK; ++k) acc += in[i - k] * h[k];
            out[i] = acc;
            continue;
        }
        std::complex<float> acc = in[i - half] * h[half];
        for (std::size_t k = 0; k < half; ++k) {
            acc += (in[i - k] + in[i - (taps - 1 - k)]) * h[k];
        }
        out[i] = acc;
    }
    return out;
}


struct TimedSymbols {
    std::vector<std::complex<float>> value;
    float omega = 0.0f;
    float timingError = 0.0f;
};

}

inline std::vector<std::complex<float>> lowpass2(const std::vector<std::complex<float>>& in,
                                          float sampleRate, float cutoffHz) {
    if (in.empty()) return {};
    const float norm = std::clamp(cutoffHz / sampleRate, 0.0001f, 0.49f);
    const int taps = 65;
    std::vector<float> h(taps);
    const int m = taps / 2;
    float sum = 0.0f;
    for (int n = 0; n < taps; ++n) {
        const float x = static_cast<float>(n - m);
        const float v = (std::fabs(x) < 1e-6f) ? 2.0f * norm : std::sin(2.0f * PI * norm * x) / (PI * x);
        const float w = 0.54f - 0.46f * std::cos(2.0f * PI * n / static_cast<float>(taps - 1));
        h[n] = v * w;
        sum += h[n];
    }
    for (float& v : h) v /= sum;
    return fir(in, h);
}

inline std::vector<float> spectrumPower(const std::complex<float>* samples, std::size_t count, SpectrumWindow window) {
    const std::size_t fftSize = count;
    if (fftSize < 2 || (fftSize & (fftSize - 1))) return {};
    const auto tables = spectrumTables(fftSize, window);
    const auto& windowTable = tables->windowTable;
    std::vector<std::complex<float>> a(fftSize);
    for (std::size_t i = 0; i < fftSize; ++i) {
        const std::complex<float> x = samples[i];
        // One non-finite sample would make every bin NaN and the display blank.
        a[i] = (std::isfinite(x.real()) && std::isfinite(x.imag())) ? x * windowTable[i] : std::complex<float>{};
    }
    fft(a, tables->twiddle);
    std::vector<float> power(fftSize);
    for (std::size_t i = 0; i < fftSize; ++i) {
        const std::size_t k = (i + fftSize / 2) & (fftSize - 1);
        power[i] = std::norm(a[k]) / static_cast<float>(fftSize * fftSize);
    }
    return power;
}

inline SpectrumResult spectrum(const std::vector<std::complex<float>>& in, float sampleRate, std::size_t fftSize,
                        SpectrumWindow window) {
    SpectrumResult r;
    if (in.size() < fftSize) return r;
    const auto power = spectrumPower(in.data() + (in.size() - fftSize), fftSize, window);
    if (power.empty()) return r;
    r.db.resize(fftSize);
    for (std::size_t i = 0; i < fftSize; ++i)
        r.db[i] = 10.0f * std::log10(std::max(power[i], 1e-14f));
    r.peakDb = *std::max_element(r.db.begin(), r.db.end());
    const float hzPerBin = sampleRate / static_cast<float>(fftSize);
    // Input SNR: median-smoothed noise floor vs bins above it after 5-bin smoothing.
    std::vector<float> lin(fftSize);
    for (std::size_t i = 0; i < fftSize; ++i) lin[i] = std::pow(10.0f, r.db[i] / 10.0f);
    std::vector<float> sorted(lin);
    std::nth_element(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(fftSize / 2), sorted.end());
    const double floorPower = std::max(1e-14f, sorted[fftSize / 2]);
    r.noiseDb = static_cast<float>(10.0 * std::log10(floorPower));
    double signalPower = 0.0;
    std::size_t occupied = 0;
    for (std::size_t i = 0; i < fftSize; ++i) {
        double smooth = 0.0;
        int count = 0;
        for (std::size_t k = (i >= 2 ? i - 2 : 0); k <= std::min(fftSize - 1, i + 2); ++k) { smooth += lin[k]; ++count; }
        smooth /= count;
        if (smooth > 2.0 * floorPower) {
            signalPower += lin[i] - floorPower;
            ++occupied;
        }
    }
    r.snrDb = (occupied > 0 && signalPower > 0.0)
        ? static_cast<float>(std::max(0.0, 10.0 * std::log10(signalPower / (floorPower * static_cast<double>(occupied)))))
        : 0.0f;
    (void)hzPerBin;
    return r;
}

inline std::vector<std::complex<float>> fastBpskConstellation(const std::vector<std::complex<float>>& iq,
                                                        float sampleRate,
                                                        float bitRate,
                                                        std::size_t maxPoints) {
    if (iq.size() < 64 || sampleRate <= 0.0f || bitRate <= 0.0f || maxPoints == 0) return {};
    const float sps = sampleRate / bitRate;
    if (sps < 1.5f) return {};

    const std::size_t window = std::min<std::size_t>(iq.size(), 65536);
    const std::size_t start = iq.size() - window;

    // Estimate BPSK carrier phase from z^2. The average of z^2 removes the 180-degree data ambiguity and gives a stable visual rotation estimate.
    std::complex<float> phase2{0.0f, 0.0f};
    float meanRe = 0.0f, meanIm = 0.0f;
    for (std::size_t i = start; i < iq.size(); ++i) {
        meanRe += iq[i].real();
        meanIm += iq[i].imag();
        const auto z = iq[i];
        phase2 += z * z;
    }
    const float invN = 1.0f / static_cast<float>(window);
    const float meanMag = std::hypot(meanRe * invN, meanIm * invN);
    if (std::abs(phase2) < 1e-8f) return {};
    const float phase = -0.5f * std::atan2(phase2.imag(), phase2.real());
    const std::complex<float> rot(std::cos(phase), std::sin(phase));

    const std::size_t step = std::max<std::size_t>(1, static_cast<std::size_t>(std::lround(sps)));
    const std::size_t count = std::min(maxPoints, window / step);
    std::vector<std::complex<float>> out;
    out.reserve(count);
    const std::size_t stride = std::max<std::size_t>(1, (window / step) / std::max<std::size_t>(1, count));
    for (std::size_t n = 0; n < window && out.size() < count; n += stride * step) {
        const std::size_t idx = start + std::min(n, window - 1);
        auto z = iq[idx] * rot;
        if (meanMag > 1e-5f) z /= meanMag;
        // Clamp only for the GUI; the actual decoder never sees these points.
        const float mag = std::abs(z);
        if (mag > 3.0f) z *= 3.0f / mag;
        out.push_back(z);
    }
    return out;
}


// ---- PskDemod ---------------------------------------------------------------------------
namespace {
constexpr double kPi = 3.141592653589793238462643383279502884;
constexpr double kOutputScale = 1.0;   // symbol amplitude after normalisation (mean |Re| = 1)
#ifndef PSK_MIN_SPS
#define PSK_MIN_SPS 4.0f
#endif
#ifndef PSK_TIMING_SIGN
#define PSK_TIMING_SIGN 1.0
#endif
// Loop bandwidths normalised to the symbol rate; narrowed after low-SNR and drift tests.
#ifndef PSK_TIMING_BW
#define PSK_TIMING_BW 0.0005
#endif
#ifndef PSK_CBW_SCALE
#define PSK_CBW_SCALE 0.1
#endif
constexpr double kLockAlpha = 1.0 / 2000.0;     // lock measure averaging, per symbol
// Lock threshold: locked loop averages near 1, spinning loop near 0; 0.04 avoids false reacquisition.
#ifndef PSK_UNLOCKED_LEVEL
#define PSK_UNLOCKED_LEVEL 0.04
#endif
constexpr double kUnlockedLevel = PSK_UNLOCKED_LEVEL;
constexpr long long kUnlockedSymbolsBeforeReacquire = 50000;

inline void fftInPlace(std::vector<std::complex<double>>& a) {
    const std::size_t n = a.size();
    if (n < 2) return;
    struct Plan {
        std::size_t n = 0;
        std::vector<std::size_t> bitrev;
        std::vector<std::complex<double>> twiddles;
    };
    thread_local Plan plan;
    if ((n & (n - 1)) == 0 && plan.n != n) {
        plan.n = n;
        plan.bitrev.resize(n);
        for (std::size_t i = 0; i < n; ++i) plan.bitrev[i] = i;
        for (std::size_t i = 1, j = 0; i < n; ++i) {
            std::size_t bit = n >> 1;
            for (; j & bit; bit >>= 1) j ^= bit;
            j ^= bit;
            plan.bitrev[i] = j;
        }
        plan.twiddles.resize(n - 1);
        std::size_t off = 0;
        for (std::size_t len = 2; len <= n; len <<= 1) {
            const std::size_t half = len >> 1;
            const double ang = -2.0 * kPi / static_cast<double>(len);
            for (std::size_t k = 0; k < half; ++k) {
                plan.twiddles[off + k] = std::complex<double>(std::cos(ang * static_cast<double>(k)),
                                                              std::sin(ang * static_cast<double>(k)));
            }
            off += half;
        }
    }
    if ((n & (n - 1)) == 0) {
        for (std::size_t i = 1; i < n; ++i) {
            const std::size_t j = plan.bitrev[i];
            if (i < j) std::swap(a[i], a[j]);
        }
        std::size_t off = 0;
        for (std::size_t len = 2; len <= n; len <<= 1) {
            const std::size_t half = len >> 1;
            const std::complex<double>* tw = plan.twiddles.data() + off;
            for (std::size_t i = 0; i < n; i += len) {
                for (std::size_t k = 0; k < half; ++k) {
                    const auto u = a[i + k];
                    const auto v = a[i + k + half] * tw[k];
                    a[i + k] = u + v;
                    a[i + k + half] = u - v;
                }
            }
            off += half;
        }
        return;
    }
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (std::size_t len = 2; len <= n; len <<= 1) {
        const double ang = -2.0 * kPi / static_cast<double>(len);
        const std::complex<double> wl(std::cos(ang), std::sin(ang));
        for (std::size_t i = 0; i < n; i += len) {
            std::complex<double> w(1.0, 0.0);
            for (std::size_t k = 0; k < len / 2; ++k) {
                const auto u = a[i + k];
                const auto v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

inline void loopGains(double bw, double& kp, double& ki, double zeta = 0.70710678) {
    const double d = 1.0 + 2.0 * zeta * bw + bw * bw;
    kp = 4.0 * zeta * bw / d;
    ki = 4.0 * bw * bw / d;
}

inline std::vector<float> windowedSinc(int taps, double cutoff) {   // cutoff in cycles per sample
    std::vector<float> h(static_cast<std::size_t>(taps));
    double sum = 0.0;
    const int mid = taps / 2;
    for (int i = 0; i < taps; ++i) {
        const double m = i - mid;
        const double s = m == 0 ? 2.0 * cutoff : std::sin(2.0 * kPi * cutoff * m) / (kPi * m);
        const double w = taps > 1 ? 0.42 - 0.5 * std::cos(2.0 * kPi * i / (taps - 1)) + 0.08 * std::cos(4.0 * kPi * i / (taps - 1)) : 1.0;
        h[static_cast<std::size_t>(i)] = static_cast<float>(s * w);
        sum += s * w;
    }
    for (auto& v : h) v = static_cast<float>(v / sum);
    return h;
}

// Root-raised-cosine impulse response, unit DC gain.
inline std::vector<float> rootRaisedCosine(double sps, double alpha, int taps) {
    std::vector<float> h(static_cast<std::size_t>(taps));
    const int mid = taps / 2;
    double sum = 0.0;
    for (int i = 0; i < taps; ++i) {
        const double t = (i - mid) / sps;
        double v;
        if (std::fabs(t) < 1e-9) {
            v = 1.0 - alpha + 4.0 * alpha / kPi;
        } else if (std::fabs(std::fabs(4.0 * alpha * t) - 1.0) < 1e-9) {
            v = alpha / std::sqrt(2.0) * ((1 + 2 / kPi) * std::sin(kPi / (4 * alpha)) + (1 - 2 / kPi) * std::cos(kPi / (4 * alpha)));
        } else {
            v = (std::sin(kPi * t * (1 - alpha)) + 4 * alpha * t * std::cos(kPi * t * (1 + alpha))) /
                (kPi * t * (1 - (4 * alpha * t) * (4 * alpha * t)));
        }
        h[static_cast<std::size_t>(i)] = static_cast<float>(v);
        sum += v;
    }
    for (auto& v : h) v = static_cast<float>(v / sum);
    return h;
}
// Root-raised-cosine impulse response at t symbols from its centre.
inline double rrcAt(double t, double alpha) {
    if (std::fabs(t) < 1e-9) return 1.0 - alpha + 4.0 * alpha / kPi;
    if (std::fabs(std::fabs(4.0 * alpha * t) - 1.0) < 1e-9)
        return alpha / std::sqrt(2.0) * ((1 + 2 / kPi) * std::sin(kPi / (4 * alpha)) + (1 - 2 / kPi) * std::cos(kPi / (4 * alpha)));
    return (std::sin(kPi * t * (1 - alpha)) + 4 * alpha * t * std::cos(kPi * t * (1 + alpha))) /
           (kPi * t * (1 - (4 * alpha * t) * (4 * alpha * t)));
}
}  // namespace

inline PskDemod::PskDemod(float sampleRate, float symbolRate, float rrcAlpha, float loopBandwidth) {
    configure(sampleRate, symbolRate, rrcAlpha, loopBandwidth);
}

inline void PskDemod::configure(float sampleRate, float symbolRate, float rrcAlpha, float loopBandwidth) {
    if (sampleRate <= 0.0f || symbolRate <= 0.0f) return;
    inRate_ = sampleRate;
    symbolRate_ = symbolRate;
    rrcAlpha_ = std::clamp(rrcAlpha, 0.05f, 1.0f);
    loopBw_ = std::clamp(loopBandwidth, 0.0005f, 0.25f);
    filterFirstActive_ = filterFirst_ && !qpsk_ && sampleRate >= 1.35f * symbolRate;
    const int bySymbol = std::max(1, static_cast<int>(std::floor(sampleRate / (symbolRate * PSK_MIN_SPS))));
    const int byCeiling = sampleRate > 6.0e6f ? std::max(1, static_cast<int>(std::floor(sampleRate / 6.0e6f))) : 1;
    decim_ = qpsk_ ? bySymbol : std::max(bySymbol, byCeiling);
    // Below 3 sps the cubic timing interpolator is too coarse; upsample to at least 4 sps.
    up_ = 1;
    if (filterFirstActive_) {
        // polyphase matched filter: works from the input samples at any rate above 1.3 per symbol, so no upsampling; decimate only very wide captures, and never below ~1.35 samples/symbol
        decim_ = sampleRate > 8.0e6f ? std::max(1, static_cast<int>(std::floor(sampleRate / 6.0e6f))) : 1;
        const int bySps = std::max(1, static_cast<int>(std::floor(sampleRate / (symbolRate * 1.35f))));
        decim_ = std::min(decim_, bySps);
    } else if (!qpsk_ && sampleRate < 3.0f * symbolRate) {
        up_ = std::max(2, static_cast<int>(std::ceil(4.0 * symbolRate / sampleRate)));
        decim_ = 1;
    }
    rate_ = inRate_ * static_cast<float>(up_) / static_cast<float>(decim_);
    sps_ = static_cast<double>(rate_) / symbolRate_;
    buildFilters();
    reset();
    configured_ = true;
}

inline void PskDemod::buildFilters() {
    if (decim_ > 1) {
        // Only what would alias onto the signal has to go: the signal spans +-(1+alpha)*Rs/2 and an alias lands on it from rate - (1+alpha)*Rs/2 upwards.
        const double edge = 0.5 * (1.0 + rrcAlpha_) * symbolRate_;
        const double transition = std::max(1e-3, (static_cast<double>(rate_) - 2.0 * edge) / inRate_);
        const int taps = std::clamp(static_cast<int>(std::ceil(6.0 / transition)), 4 * decim_ + 1, 255) | 1;
        aaTaps_ = windowedSinc(taps, 0.5 / decim_);
        aaDup_.assign(2 * aaTaps_.size(), 0.0f);
        for (std::size_t j = 0; j < aaTaps_.size(); ++j)
            aaDup_[2 * j] = aaDup_[2 * j + 1] = aaTaps_[j];
    } else {
        aaTaps_.assign(1, 1.0f);
        aaDup_.assign(2, 1.0f);
    }
    if (up_ > 1) {
        // Interpolation filter for zero-stuffing by up_: pass the original band, cut at the original Nyquist frequency; gain up_ so the stuffed zeros do not lower the level.
        const int taps = (16 * up_) | 1;
        upTaps_ = windowedSinc(taps, 0.5 / up_);
        for (auto& v : upTaps_) v *= static_cast<float>(up_);
        upLen_ = (upTaps_.size() + static_cast<std::size_t>(up_) - 1) / static_cast<std::size_t>(up_);
        // upPoly_[p][j] = tap of phase p applied to the j-th oldest of the last upLen_ input samples.
        upPoly_.assign(static_cast<std::size_t>(up_) * upLen_, 0.0f);
        for (int p = 0; p < up_; ++p)
            for (std::size_t k = 0; k < upLen_; ++k) {
                const std::size_t t = static_cast<std::size_t>(p) + k * static_cast<std::size_t>(up_);
                if (t < upTaps_.size()) upPoly_[static_cast<std::size_t>(p) * upLen_ + (upLen_ - 1 - k)] = upTaps_[t];
            }
        upStride_ = (2 * upLen_ + 3) / 4 * 4;
        upPolyDup_.assign(static_cast<std::size_t>(up_) * upStride_, 0.0f);
        for (int p = 0; p < up_; ++p)
            for (std::size_t j = 0; j < upLen_; ++j) {
                const float v = upPoly_[static_cast<std::size_t>(p) * upLen_ + j];
                upPolyDup_[static_cast<std::size_t>(p) * upStride_ + 2 * j] = v;
                upPolyDup_[static_cast<std::size_t>(p) * upStride_ + 2 * j + 1] = v;
            }
    } else {
        upTaps_.clear();
        upPoly_.clear();
        upLen_ = 0;
    }
    const int half = static_cast<int>(std::lround(4.0 * sps_));
    if (rectPulse_) {
        // Integrate-and-dump: each tap is the overlap of its sample cell with a one-symbol window, so a fractional samples-per-symbol is matched exactly. Odd length and symmetric.
        const int h = static_cast<int>(std::ceil(0.5 * sps_ + 0.5));
        rrc_.assign(static_cast<std::size_t>(2 * h + 1), 0.0f);
        double sum = 0.0;
        for (int k = -h; k <= h; ++k) {
            const double lo = std::max(k - 0.5, -0.5 * sps_), hi = std::min(k + 0.5, 0.5 * sps_);
            const double w = std::max(0.0, hi - lo);
            rrc_[static_cast<std::size_t>(k + h)] = static_cast<float>(w);
            sum += w;
        }
        for (auto& v : rrc_) v = static_cast<float>(v / sum);
    } else {
        rrc_ = rootRaisedCosine(sps_, rrcAlpha_, 2 * half + 1);
    }
    if (filterFirstActive_) {
        // polyphase matched filter: ppTaps_ taps for each of kPhases fractional positions mu in [0, 1), tap j (j = 0 .. 2*ppHalf_-1) weighting input sample floor(t) - ppHalf_ + 1 + j
        ppHalf_ = static_cast<int>(std::ceil(4.0 * sps_)) + 1;
        const int L = 2 * ppHalf_;
        ppTaps_.assign(static_cast<std::size_t>(kPhases) * static_cast<std::size_t>(L), 0.0f);
        ppTapsDup_.assign(static_cast<std::size_t>(kPhases) * static_cast<std::size_t>(2 * L), 0.0f);
        for (int p = 0; p < kPhases; ++p) {
            const double mu = static_cast<double>(p) / kPhases;
            double norm = 0.0;
            for (int j = 0; j < L; ++j) {
                const double off = (mu + (ppHalf_ - 1 - j)) / sps_;
                const double v = std::fabs(off) <= 4.0 ? rrcAt(off, rrcAlpha_) : 0.0;
                ppTaps_[static_cast<std::size_t>(p) * static_cast<std::size_t>(L) + static_cast<std::size_t>(j)] = static_cast<float>(v);
                norm += v;
            }
            const float inv = norm > 0.0 ? static_cast<float>(1.0 / norm) : 1.0f;
            for (int j = 0; j < L; ++j) {
                const float scaled = ppTaps_[static_cast<std::size_t>(p) * static_cast<std::size_t>(L) + static_cast<std::size_t>(j)] * inv;
                ppTaps_[static_cast<std::size_t>(p) * static_cast<std::size_t>(L) + static_cast<std::size_t>(j)] = scaled;
                ppTapsDup_[static_cast<std::size_t>(p) * static_cast<std::size_t>(2 * L) + static_cast<std::size_t>(2 * j)] = scaled;
                ppTapsDup_[static_cast<std::size_t>(p) * static_cast<std::size_t>(2 * L) + static_cast<std::size_t>(2 * j + 1)] = scaled;
            }
        }
    }
    mfDup_.assign((2 * rrc_.size() + 3) / 4 * 4, 0.0f);
    for (std::size_t j = 0; j < rrc_.size(); ++j) mfDup_[2 * j] = mfDup_[2 * j + 1] = rrc_[j];
    loopGains(loopBw_ * PSK_CBW_SCALE, cKp_, cKi_);
    loopGains(PSK_TIMING_BW, tKp_, tKi_);
}

inline void PskDemod::reset() {
    upHist_.assign(up_ > 1 ? 2 * upLen_ + 4 : 0, {0, 0});
    upPos_ = 0;
    aaHist_.assign(2 * aaTaps_.size(), {0, 0});
    aaPos_ = 0;
    aaPhase_ = 0;
    power_ = 1.0f;
    phase_ = 0.0;
    freq_ = initialCarrierOffset_;
    mfHist_.assign(2 * rrc_.size() + 4, {0, 0});
    ffHist_.assign(rrc_.empty() ? 0 : rrc_.size() - 1, {0, 0});
    mfPos_ = 0;
    buf_.clear();
    base_ = 0.0;
    next_ = filterFirstActive_ && !ppTaps_.empty() ? static_cast<double>(ppHalf_ + 1) : 2.0;
    period_ = sps_;
    midNext_ = false;
    prevSym_ = mid_ = {0, 0};
    ampAvg_ = 0.0;
    acqBuf_.clear();
    acquiring_ = true;
    lock_ = 0.0;
    unlockedSymbols_ = 0;
}

// Carrier offset from the squared signal.
inline void PskDemod::acquire() {
    const std::size_t n = acqBuf_.size();
    std::complex<double> mean{0, 0};
    for (const auto& z : acqBuf_) mean += std::complex<double>(z);
    mean /= static_cast<double>(n);
    std::vector<std::complex<double>> a(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double w = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(n));
        const std::complex<double> z = std::complex<double>(acqBuf_[i]) - mean;
        a[i] = (qpsk_ ? z * z * z * z : z * z) * w;
    }
    fftInPlace(a);
    std::size_t best = 0;
    double bestPower = -1.0;
    for (std::size_t k = 0; k < n; ++k) {
        const double p = std::norm(a[k]);
        if (p > bestPower) { bestPower = p; best = k; }
    }
    auto logPower = [&](std::size_t k) { return std::log(std::max(std::norm(a[k % n]), 1e-300)); };
    const double l = logPower(best + n - 1), c = logPower(best), r = logPower(best + 1);
    const double den = l - 2.0 * c + r;
    const double delta = std::fabs(den) > 1e-12 ? std::clamp(0.5 * (l - r) / den, -0.5, 0.5) : 0.0;
    double bin = static_cast<double>(best) + delta;
    if (bin > static_cast<double>(n) / 2.0) bin -= static_cast<double>(n);
    // Line at 2*offset, in cycles per sample -> offset in radians per sample.
    freq_ = 2.0 * kPi * (bin / static_cast<double>(n)) / (qpsk_ ? 4.0 : 2.0);
    phase_ = 0.0;
    // A carrier reacquisition often follows a signal fade.
    std::fill(mfHist_.begin(), mfHist_.end(), std::complex<float>{0.0f, 0.0f});
    mfPos_ = 0;
    buf_.clear();
    base_ = 0.0;
    next_ = filterFirstActive_ && !ppTaps_.empty() ? static_cast<double>(ppHalf_ + 1) : 2.0;
    period_ = sps_;
    midNext_ = false;
    prevSym_ = mid_ = {0.0f, 0.0f};
    ampAvg_ = 0.0;
    lock_ = 0.0;
    unlockedSymbols_ = 0;
    ++acquisitions_;
}

inline bool PskDemod::decimateSample(std::complex<float> x, std::complex<float>& z) {
    const std::size_t aaN = aaTaps_.size();
    aaHist_[aaPos_] = x;
    aaHist_[aaPos_ + aaN] = x;
    aaPos_ = (aaPos_ + 1) % aaN;
    if (++aaPhase_ < decim_) return false;
    aaPhase_ = 0;
    float re = 0.0f, im = 0.0f;
    std::size_t k = 0;
#if defined(__SSE2__)
    __m128 sums = _mm_setzero_ps();
    const auto* samples = reinterpret_cast<const float*>(aaHist_.data() + aaPos_);
    for (; k + 1 < aaN; k += 2) {
        sums = _mm_add_ps(sums, _mm_mul_ps(_mm_loadu_ps(samples + 2 * k),
                                           _mm_loadu_ps(aaDup_.data() + 2 * k)));
    }
    alignas(16) float lanes[4];
    _mm_store_ps(lanes, sums);
    re = lanes[0] + lanes[2];
    im = lanes[1] + lanes[3];
#endif
    for (; k < aaN; ++k) {
        const auto sample = aaHist_[aaPos_ + k];
        re += sample.real() * aaTaps_[k];
        im += sample.imag() * aaTaps_[k];
    }
    z = {re, im};
    return true;
}

inline std::complex<float> PskDemod::interpolate(double t) const {
    if (filterFirstActive_ && !ppTaps_.empty()) {
        const double ft = std::floor(t);
        const long long i = static_cast<long long>(ft - base_);
        const int L = 2 * ppHalf_;
        const int p = std::clamp(static_cast<int>((t - ft) * kPhases), 0, kPhases - 1);
        const float* h = ppTaps_.data() + static_cast<std::size_t>(p) * static_cast<std::size_t>(L);
        const long long first = i - ppHalf_ + 1;
        float re = 0.0f, im = 0.0f;
        if (first >= 0 && first + L <= static_cast<long long>(buf_.size())) {
            const std::complex<float>* x = buf_.data() + first;
            for (int j = 0; j < L; ++j) { re += x[j].real() * h[j]; im += x[j].imag() * h[j]; }
        } else {
            for (int j = 0; j < L; ++j) {
                const long long k = first + j;
                if (k < 0 || k >= static_cast<long long>(buf_.size())) continue;
                re += buf_[static_cast<std::size_t>(k)].real() * h[j];
                im += buf_[static_cast<std::size_t>(k)].imag() * h[j];
            }
        }
        return {re, im};
    }
    const double ft = static_cast<double>(static_cast<long long>(t));   // t > 0
    const std::size_t i = static_cast<std::size_t>(ft - base_);
    const double mu = t - ft;
    const double cm1 = -mu * (mu - 1.0) * (mu - 2.0) / 6.0;
    const double c0 = (mu + 1.0) * (mu - 1.0) * (mu - 2.0) / 2.0;
    const double c1 = -(mu + 1.0) * mu * (mu - 2.0) / 2.0;
    const double c2 = (mu + 1.0) * mu * (mu - 1.0) / 6.0;
    return buf_[i - 1] * static_cast<float>(cm1) + buf_[i] * static_cast<float>(c0) +
           buf_[i + 1] * static_cast<float>(c1) + buf_[i + 2] * static_cast<float>(c2);
}

inline DPSKResult PskDemod::process(const std::vector<std::complex<float>>& iq) {
    DPSKResult out;
    if (iq.empty()) return out;
    if (!configured_) configure(inRate_, symbolRate_, rrcAlpha_, loopBw_);
    if (filterFirstActive_ && up_ == 1 && decim_ == 1 && !rectPulse_ && !acquiring_)
    {
#if defined(NADIR_AVX2_DISPATCH)
        if (nadirAvx2Available())
        {
            const int Lfast = 2 * ppHalf_;
            if (Lfast == 16) return processFastBpskFilterFirstAvx2T<16>(iq.data(), iq.size(), &fastOut_);
            if (Lfast == 20) return processFastBpskFilterFirstAvx2T<20>(iq.data(), iq.size(), &fastOut_);
            return processFastBpskFilterFirstAvx2(iq);
        }
#endif
        return processFastBpskFilterFirst(iq);
    }
    out.symbols.reserve(static_cast<std::size_t>(static_cast<double>(iq.size()) / (decim_ * sps_)) + 8);

    for (const auto& x : iq) {
        if (up_ > 1) {
            // 0b.
            const std::size_t L = upLen_;
            upHist_[upPos_] = x;
            upHist_[upPos_ + L] = x;
            const std::complex<float>* h = upHist_.data() + upPos_ + 1;
            for (int p = 0; p < up_; ++p) {
#if defined(__SSE2__)
                // taps are stored doubled (t,t,t,t...) and padded with zeros to a multiple of four floats
                const float* tp = upPolyDup_.data() + static_cast<std::size_t>(p) * upStride_;
                const float* hf = reinterpret_cast<const float*>(h);
                __m128 a0 = _mm_setzero_ps(), a1 = _mm_setzero_ps();
                std::size_t k = 0;
                for (; k + 8 <= upStride_; k += 8) {
                    a0 = _mm_add_ps(a0, _mm_mul_ps(_mm_loadu_ps(hf + k), _mm_loadu_ps(tp + k)));
                    a1 = _mm_add_ps(a1, _mm_mul_ps(_mm_loadu_ps(hf + k + 4), _mm_loadu_ps(tp + k + 4)));
                }
                for (; k < upStride_; k += 4) a0 = _mm_add_ps(a0, _mm_mul_ps(_mm_loadu_ps(hf + k), _mm_loadu_ps(tp + k)));
                alignas(16) float lane[4];
                _mm_store_ps(lane, _mm_add_ps(a0, a1));
                consume(std::complex<float>(lane[0] + lane[2], lane[1] + lane[3]), out);
#else
                const float* tp = upPoly_.data() + static_cast<std::size_t>(p) * L;
                float r0 = 0, i0 = 0;
                for (std::size_t k = 0; k < L; ++k) { r0 += h[k].real() * tp[k]; i0 += h[k].imag() * tp[k]; }
                consume(std::complex<float>(r0, i0), out);
#endif
            }
            if (++upPos_ == L) upPos_ = 0;
            continue;
        }
        std::complex<float> z;
        if (decim_ > 1) {
            if (!decimateSample(x, z)) continue;
        } else {
            z = x;
        }
        consume(z, out);
    }

    // HRIT consumes the full complex soft symbols. The BPSK-only soft array would otherwise allocate and scan three million unused values per second.
    if (!qpsk_) {
        out.soft.reserve(out.symbols.size());
        for (const auto& s : out.symbols) out.soft.push_back(std::clamp(std::fabs(s.real()) / 2.54f, 0.0f, 1.0f));
    }
    out.carrierOffsetHz = static_cast<float>(freq_ * rate_ / (2.0 * kPi));
    out.timingQuality = static_cast<float>(std::clamp(1.0 - std::fabs(period_ - sps_) / sps_ * 20.0, 0.0, 1.0));
    return out;
}

// ---- two-stage version of process() (processSplit) ------------------------------------------------------------------------------- front(): everything in process() up to and inc...
inline std::vector<std::complex<float>> PskDemod::front(const std::vector<std::complex<float>>& iq) {
    std::vector<std::complex<float>> out;
    out.reserve(iq.size() * static_cast<std::size_t>(std::max(up_, 1)) / static_cast<std::size_t>(std::max(decim_, 1)) + 8);
    const auto agc = [&](std::complex<float> z) {
        if (!std::isfinite(z.real()) || !std::isfinite(z.imag())) z = {0.0f, 0.0f};
        power_ += 0.001f * (std::norm(z) - power_);
        z *= 1.0f / std::sqrt(std::max(power_, 1e-20f));
        out.push_back(z);
    };
    for (const auto& x : iq) {
        if (up_ > 1) {
            const std::size_t L = upLen_;
            upHist_[upPos_] = x;
            upHist_[upPos_ + L] = x;
            const std::complex<float>* h = upHist_.data() + upPos_ + 1;
            for (int p = 0; p < up_; ++p) {
#if defined(__SSE2__)
                const float* tp = upPolyDup_.data() + static_cast<std::size_t>(p) * upStride_;
                const float* hf = reinterpret_cast<const float*>(h);
                __m128 a0 = _mm_setzero_ps(), a1 = _mm_setzero_ps();
                std::size_t k = 0;
                for (; k + 8 <= upStride_; k += 8) {
                    a0 = _mm_add_ps(a0, _mm_mul_ps(_mm_loadu_ps(hf + k), _mm_loadu_ps(tp + k)));
                    a1 = _mm_add_ps(a1, _mm_mul_ps(_mm_loadu_ps(hf + k + 4), _mm_loadu_ps(tp + k + 4)));
                }
                for (; k < upStride_; k += 4) a0 = _mm_add_ps(a0, _mm_mul_ps(_mm_loadu_ps(hf + k), _mm_loadu_ps(tp + k)));
                alignas(16) float lane[4];
                _mm_store_ps(lane, _mm_add_ps(a0, a1));
                agc(std::complex<float>(lane[0] + lane[2], lane[1] + lane[3]));
#else
                const float* tp = upPoly_.data() + static_cast<std::size_t>(p) * L;
                float r0 = 0, i0 = 0;
                for (std::size_t k = 0; k < L; ++k) { r0 += h[k].real() * tp[k]; i0 += h[k].imag() * tp[k]; }
                agc(std::complex<float>(r0, i0));
#endif
            }
            if (++upPos_ == L) upPos_ = 0;
            continue;
        }
        std::complex<float> z;
        if (decim_ > 1) {
            if (!decimateSample(x, z)) continue;
        } else {
            z = x;
        }
        agc(z);
    }
    return out;
}

// back(): acquisition and the tracking chain, as consume() does after the AGC.
inline DPSKResult PskDemod::back(const std::vector<std::complex<float>>& agc) {
    DPSKResult out;
    out.symbols.reserve(static_cast<std::size_t>(static_cast<double>(agc.size()) / sps_) + 8);
    for (const auto& z : agc) {
        if (acquiring_) {
            acqBuf_.push_back(z);
            if (acqBuf_.size() < acqLength_) continue;
            acquire();
            acquiring_ = false;
            std::vector<std::complex<float>> held;
            held.swap(acqBuf_);
            for (const auto& hz : held) {
                track(hz, out);
                if (acquiring_) break;
            }
            continue;
        }
        track(z, out);
    }
    if (!qpsk_) {
        out.soft.reserve(out.symbols.size());
        for (const auto& s : out.symbols) out.soft.push_back(std::clamp(std::fabs(s.real()) / 2.54f, 0.0f, 1.0f));
    }
    out.carrierOffsetHz = static_cast<float>(freq_ * rate_ / (2.0 * kPi));
    out.timingQuality = static_cast<float>(std::clamp(1.0 - std::fabs(period_ - sps_) / sps_ * 20.0, 0.0, 1.0));
    return out;
}

namespace {
constexpr int kNcoFastSize = 4096;
inline const std::array<float, kNcoFastSize + 1> &nadirNcoCosineTable() {
    static const std::array<float, kNcoFastSize + 1> table = [] {
        std::array<float, kNcoFastSize + 1> t{};
        for (int i = 0; i <= kNcoFastSize; ++i) t[size_t(i)] = float(std::cos(2.0 * kPi * i / kNcoFastSize));
        return t;
    }();
    return table;
}
}

namespace {
inline double nadirWrapPi(double p) {
    if (p > kPi || p < -kPi) {
        if (p > 4.0 * kPi || p < -4.0 * kPi) p = std::remainder(p, 2.0 * kPi);
        else { while (p > kPi) p -= 2.0 * kPi; while (p < -kPi) p += 2.0 * kPi; }
    }
    return p;
}
inline std::complex<float> ncoConj(double phase);
}

inline DPSKResult PskDemod::processFastBpskFilterFirst(const std::vector<std::complex<float>>& iq) {
    DPSKResult out;
    out.symbols.reserve(static_cast<std::size_t>(static_cast<double>(iq.size()) / sps_) + 16);
    const int L = 2 * ppHalf_;
    const int nfloats = 2 * L;
    const double ahead = static_cast<double>(ppHalf_) + 1.0;
    const double periodMin = sps_ * 0.995, periodMax = sps_ * 1.005;
    float power = power_;
    double phase = phase_, freq = freq_;
    double next = next_, period = period_, base = base_;
    std::complex<float> mid = mid_, prevSym = prevSym_;
    bool midNext = midNext_;
    double ampAvg = ampAvg_, lock = lock_;
    long long unlocked = unlockedSymbols_;
    std::vector<std::complex<float>> &buf = buf_;
    buf.reserve(buf.size() + iq.size() + 64);
    const float *taps = ppTapsDup_.data();
    const float *ncoTab = nadirNcoCosineTable().data();
    std::size_t k = 0;
    for (; k < iq.size(); ++k)
    {
        if (acquiring_)
            break;
        std::complex<float> x = iq[k];
        if (!std::isfinite(x.real()) || !std::isfinite(x.imag()))
            x = {0.0f, 0.0f};
        power += 0.001f * (std::norm(x) - power);
        x *= 1.0f / std::sqrt(std::max(power, 1e-20f));
        phase += freq;
        if (phase > kPi) phase -= 2.0 * kPi;
        else if (phase < -kPi) phase += 2.0 * kPi;
        buf.push_back(x);
        const double bufEnd = base + static_cast<double>(buf.size());
        while (next + ahead < bufEnd)
        {
            const double ft = std::floor(next);
            const long long ii = static_cast<long long>(ft - base);
            const int p = std::min(kPhases - 1, static_cast<int>((next - ft) * kPhases));
            const float *h = taps + static_cast<std::size_t>(p) * static_cast<std::size_t>(nfloats);
            const long long first = ii - ppHalf_ + 1;
            std::complex<float> sV{0.0f, 0.0f};
            if (first >= 0 && first + L <= static_cast<long long>(buf.size()))
            {
#if defined(__SSE2__)
                const float *xf = reinterpret_cast<const float *>(buf.data() + first);
                __m128 a0 = _mm_setzero_ps(), a1 = _mm_setzero_ps();
                int j = 0;
                for (; j + 8 <= nfloats; j += 8)
                {
                    a0 = _mm_add_ps(a0, _mm_mul_ps(_mm_loadu_ps(xf + j), _mm_loadu_ps(h + j)));
                    a1 = _mm_add_ps(a1, _mm_mul_ps(_mm_loadu_ps(xf + j + 4), _mm_loadu_ps(h + j + 4)));
                }
                for (; j + 4 <= nfloats; j += 4)
                    a0 = _mm_add_ps(a0, _mm_mul_ps(_mm_loadu_ps(xf + j), _mm_loadu_ps(h + j)));
                alignas(16) float lane[4];
                _mm_store_ps(lane, _mm_add_ps(a0, a1));
                sV = {lane[0] + lane[2], lane[1] + lane[3]};
#else
                const auto *xp = buf.data() + first;
                float re = 0.0f, im = 0.0f;
                for (int j = 0; j < L; ++j) { re += xp[j].real() * h[2 * j]; im += xp[j].imag() * h[2 * j]; }
                sV = {re, im};
#endif
            }
            else
            {
                float re = 0.0f, im = 0.0f;
                for (int j = 0; j < L; ++j)
                {
                    const long long q = first + j;
                    if (q < 0 || q >= static_cast<long long>(buf.size())) continue;
                    const auto v = buf[static_cast<std::size_t>(q)];
                    re += v.real() * h[2 * j]; im += v.imag() * h[2 * j];
                }
                sV = {re, im};
            }
            const double ncoPhase = phase - freq * (bufEnd - next);
            const double ncoAngle = ncoPhase < 0.0 ? ncoPhase + 2.0 * kPi : ncoPhase;
            const double ncoIndex = ncoAngle * (kNcoFastSize / (2.0 * kPi));
            const int ncoII = static_cast<int>(ncoIndex);
            const float ncoF = static_cast<float>(ncoIndex - ncoII);
            const int ncoI = ncoII & (kNcoFastSize - 1);
            const int ncoJ = (ncoI + kNcoFastSize - kNcoFastSize / 4) & (kNcoFastSize - 1);
            const float ncoC = ncoTab[ncoI] + ncoF * (ncoTab[ncoI + 1] - ncoTab[ncoI]);
            const float ncoS = ncoTab[ncoJ] + ncoF * (ncoTab[ncoJ + 1] - ncoTab[ncoJ]);
            const std::complex<float> s(sV.real() * ncoC + sV.imag() * ncoS, sV.imag() * ncoC - sV.real() * ncoS);
            if (midNext)
            {
                mid = s; midNext = false; next += 0.5 * period; continue;
            }
            const double amp = std::fabs(s.real());
            ampAvg = std::max(ampAvg <= 0.0 ? amp : ampAvg + 0.002 * (amp - ampAvg), 1e-9);
            const double a2 = std::max(ampAvg * ampAvg, 1e-12);
            const double et = PSK_TIMING_SIGN * std::clamp(static_cast<double>(std::real(std::conj(mid) * (prevSym - s))) / a2, -1.0, 1.0);
            const double phaseError = static_cast<double>(s.imag()) * (s.real() >= 0.f ? 1. : -1.);
            const double ec = std::clamp(phaseError / ampAvg, -1.0, 1.0);
            freq += cKi_ * ec / period;
            phase += cKp_ * ec;
            period = std::clamp(period + tKi_ * et, periodMin, periodMax);
            next += 0.5 * period + tKp_ * et * period * 0.5;
            midNext = true;
            prevSym = s;
            out.symbols.push_back(s * static_cast<float>(kOutputScale / ampAvg));
            if (!std::isfinite(freq) || !std::isfinite(phase) || !std::isfinite(period))
            {
                freq = 0.0; phase = 0.0; period = sps_; ampAvg = 0.0; lock = 0.0;
                acquiring_ = true; acqBuf_.clear();
            }
            else
            {
                const double e2 = static_cast<double>(std::norm(s));
                if (e2 > 0.0)
                {
                    const double c2 = (static_cast<double>(s.real()) * s.real() - static_cast<double>(s.imag()) * s.imag()) / e2;
                    lock += kLockAlpha * (c2 - lock);
                }
                unlocked = lock < kUnlockedLevel ? unlocked + 1 : 0;
                if (unlocked > kUnlockedSymbolsBeforeReacquire)
                {
                    acquiring_ = true; acqBuf_.clear(); unlocked = 0;
                }
            }
        }
        if (buf.size() > 8192)
        {
            const double keepFrom = next - (ppHalf_ + 2.0);
            if (keepFrom - base > 8192.0)
            {
                const std::size_t drop = static_cast<std::size_t>(keepFrom - base);
                buf.erase(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(drop));
                base += static_cast<double>(drop);
            }
        }
    }
    power_ = power; phase_ = phase; freq_ = freq; next_ = next; period_ = period; base_ = base;
    mid_ = mid; prevSym_ = prevSym; midNext_ = midNext; ampAvg_ = ampAvg; lock_ = lock; unlockedSymbols_ = unlocked;
    if (k < iq.size())
    {
        for (; k < iq.size(); ++k) consume(iq[k], out);
    }
    if (!qpsk_)
    {
        out.soft.reserve(out.symbols.size());
        for (const auto &s : out.symbols)
            out.soft.push_back(std::clamp(std::fabs(s.real()) / 2.54f, 0.0f, 1.0f));
    }
    out.carrierOffsetHz = static_cast<float>(freq_ * rate_ / (2.0 * kPi));
    out.timingQuality = static_cast<float>(std::clamp(1.0 - std::fabs(period_ - sps_) / sps_ * 20.0, 0.0, 1.0));
    return out;
}

#if defined(NADIR_AVX2_DISPATCH)
NADIR_AVX2_TARGET inline DPSKResult PskDemod::processFastBpskFilterFirstAvx2(const std::vector<std::complex<float>>& iq) {
    DPSKResult out;
    std::vector<std::complex<float>> &syms = fastOut_;
    syms.clear();
    if (syms.capacity() < static_cast<std::size_t>(static_cast<double>(iq.size()) / sps_ * 1.02) + 64)
        syms.reserve(static_cast<std::size_t>(static_cast<double>(iq.size()) / sps_ * 1.02) + 64);
    const int L = 2 * ppHalf_;
    const int nfloats = 2 * L;
    const double ahead = static_cast<double>(ppHalf_) + 1.0;
    const double periodMin = sps_ * 0.995, periodMax = sps_ * 1.005;
    float power = power_;
    double phase = phase_, freq = freq_;
    double next = next_, period = period_, base = base_;
    std::complex<float> mid = mid_, prevSym = prevSym_;
    bool midNext = midNext_;
    double ampAvg = ampAvg_, lock = lock_;
    long long unlocked = unlockedSymbols_;
    std::vector<std::complex<float>> &buf = buf_;
    buf.reserve(buf.size() + iq.size() + 64);
    const float *taps = ppTapsDup_.data();
    const float *ncoTab = nadirNcoCosineTable().data();
    std::size_t k = 0;
    for (; k < iq.size(); ++k)
    {
        if (acquiring_)
            break;
        std::complex<float> x = iq[k];
        if (!std::isfinite(x.real()) || !std::isfinite(x.imag()))
            x = {0.0f, 0.0f};
        power += 0.001f * (std::norm(x) - power);
        x *= 1.0f / std::sqrt(std::max(power, 1e-20f));
        phase += freq;
        if (phase > kPi) phase -= 2.0 * kPi;
        else if (phase < -kPi) phase += 2.0 * kPi;
        buf.push_back(x);
        const double bufEnd = base + static_cast<double>(buf.size());
        while (next + ahead < bufEnd)
        {
            const double ft = std::floor(next);
            const long long ii = static_cast<long long>(ft - base);
            const int p = std::min(kPhases - 1, static_cast<int>((next - ft) * kPhases));
            const float *h = taps + static_cast<std::size_t>(p) * static_cast<std::size_t>(nfloats);
            const long long first = ii - ppHalf_ + 1;
            std::complex<float> sV{0.0f, 0.0f};
            if (first >= 0 && first + L <= static_cast<long long>(buf.size()))
            {
                const float *xf = reinterpret_cast<const float *>(buf.data() + first);
                __m256 a0 = _mm256_setzero_ps(), a1 = _mm256_setzero_ps(), a2 = _mm256_setzero_ps(), a3 = _mm256_setzero_ps();
                __m128 tail = _mm_setzero_ps();
                int j = 0;
                for (; j + 32 <= nfloats; j += 32)
                {
                    a0 = _mm256_fmadd_ps(_mm256_loadu_ps(xf + j), _mm256_loadu_ps(h + j), a0);
                    a1 = _mm256_fmadd_ps(_mm256_loadu_ps(xf + j + 8), _mm256_loadu_ps(h + j + 8), a1);
                    a2 = _mm256_fmadd_ps(_mm256_loadu_ps(xf + j + 16), _mm256_loadu_ps(h + j + 16), a2);
                    a3 = _mm256_fmadd_ps(_mm256_loadu_ps(xf + j + 24), _mm256_loadu_ps(h + j + 24), a3);
                }
                for (; j + 8 <= nfloats; j += 8)
                    a0 = _mm256_fmadd_ps(_mm256_loadu_ps(xf + j), _mm256_loadu_ps(h + j), a0);
                for (; j + 4 <= nfloats; j += 4)
                    tail = _mm_add_ps(tail, _mm_mul_ps(_mm_loadu_ps(xf + j), _mm_loadu_ps(h + j)));
                __m256 asum = _mm256_add_ps(_mm256_add_ps(a0, a1), _mm256_add_ps(a2, a3));
                __m128 sacc = _mm_add_ps(_mm256_castps256_ps128(asum), _mm256_extractf128_ps(asum, 1));
                sacc = _mm_add_ps(sacc, tail);
                alignas(16) float lane[4];
                _mm_store_ps(lane, sacc);
                sV = {lane[0] + lane[2], lane[1] + lane[3]};
            }
            else
            {
                float re = 0.0f, im = 0.0f;
                for (int j = 0; j < L; ++j)
                {
                    const long long q = first + j;
                    if (q < 0 || q >= static_cast<long long>(buf.size())) continue;
                    const auto v = buf[static_cast<std::size_t>(q)];
                    re += v.real() * h[2 * j]; im += v.imag() * h[2 * j];
                }
                sV = {re, im};
            }
            const double ncoPhase = phase - freq * (bufEnd - next);
            const float ncoAngle = ncoPhase < 0.0 ? static_cast<float>(ncoPhase + 2.0 * kPi) : static_cast<float>(ncoPhase);
            const float ncoIndex = ncoAngle * (kNcoFastSize / 6.283185307179586f);
            const int ncoII = static_cast<int>(ncoIndex);
            const float ncoF = ncoIndex - ncoII;
            const int ncoI = ncoII & (kNcoFastSize - 1);
            const int ncoJ = (ncoI + kNcoFastSize - kNcoFastSize / 4) & (kNcoFastSize - 1);
            const float ncoC = ncoTab[ncoI] + ncoF * (ncoTab[ncoI + 1] - ncoTab[ncoI]);
            const float ncoS = ncoTab[ncoJ] + ncoF * (ncoTab[ncoJ + 1] - ncoTab[ncoJ]);
            const float sVr = sV.real(), sVi = sV.imag();
            sV = {sVr * ncoC + sVi * ncoS, sVi * ncoC - sVr * ncoS};
            if (midNext)
            {
                mid = sV; midNext = false; next += 0.5 * period; continue;
            }
            const std::complex<float> s = sV;
            const double amp = std::fabs(s.real());
            ampAvg = std::max(ampAvg <= 0.0 ? amp : ampAvg + 0.002 * (amp - ampAvg), 1e-9);
            const double invAmp = 1.0 / ampAvg;
            const double midDot = static_cast<double>(mid.real()) * (prevSym.real() - s.real()) + static_cast<double>(mid.imag()) * (prevSym.imag() - s.imag());
            const double et = PSK_TIMING_SIGN * std::clamp(midDot * (invAmp * invAmp), -1.0, 1.0);
            const double phaseError = static_cast<double>(s.imag()) * (s.real() >= 0.f ? 1.0 : -1.0);
            const double ec = std::clamp(phaseError * invAmp, -1.0, 1.0);
            freq += cKi_ * ec * (1.0 / period);
            phase += cKp_ * ec;
            period = std::clamp(period + tKi_ * et, periodMin, periodMax);
            next += 0.5 * period + tKp_ * et * period * 0.5;
            midNext = true;
            prevSym = s;
            syms.push_back(s * static_cast<float>(kOutputScale * invAmp));

        }
        if (buf.size() > 8192)
        {
            const double keepFrom = next - (ppHalf_ + 2.0);
            if (keepFrom - base > 8192.0)
            {
                const std::size_t drop = static_cast<std::size_t>(keepFrom - base);
                buf.erase(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(drop));
                base += static_cast<double>(drop);
            }
        }
    }
    const std::size_t fastSyms = syms.size();
    if (fastSyms > 0)
    {
        const std::size_t lockN = std::min<std::size_t>(fastSyms, 256);
        const std::size_t lockStart = fastSyms - lockN;
        float num = 0.0f, den = 0.0f;
        for (std::size_t si = lockStart; si < fastSyms; ++si)
        {
            const float sr = syms[si].real(), si2 = syms[si].imag();
            num += sr * sr - si2 * si2;
            den += sr * sr + si2 * si2;
        }
        if (den > 0.0f)
        {
            const double a = std::min(1.0, kLockAlpha * static_cast<double>(fastSyms));
            lock += a * (static_cast<double>(num) / static_cast<double>(den) - lock);
        }
        unlocked = lock < kUnlockedLevel ? unlocked + static_cast<long long>(fastSyms) : 0;
        if (unlocked > kUnlockedSymbolsBeforeReacquire) { acquiring_ = true; acqBuf_.clear(); unlocked = 0; }
    }
    power_ = power; phase_ = phase; freq_ = freq; next_ = next; period_ = period; base_ = base;
    mid_ = mid; prevSym_ = prevSym; midNext_ = midNext; ampAvg_ = ampAvg; lock_ = lock; unlockedSymbols_ = unlocked;
    if (k < iq.size())
    {
        DPSKResult tail;
        for (; k < iq.size(); ++k) consume(iq[k], tail);
        syms.insert(syms.end(), tail.symbols.begin(), tail.symbols.end());
    }
    out.symbolsView = syms.data();
    out.symbolsViewCount = syms.size();
    out.carrierOffsetHz = static_cast<float>(freq_ * rate_ / (2.0 * kPi));
    out.timingQuality = static_cast<float>(std::clamp(1.0 - std::fabs(period_ - sps_) / sps_ * 20.0, 0.0, 1.0));
    return out;
}


#if defined(NADIR_AVX2_DISPATCH)
template <int L>
NADIR_AVX2_TARGET inline DPSKResult PskDemod::processFastBpskFilterFirstAvx2T(const std::complex<float>* data, std::size_t count, std::vector<std::complex<float>>* outSyms) {
    DPSKResult out;
    std::vector<std::complex<float>> &syms = *outSyms;
    syms.clear();
    if (syms.capacity() < static_cast<std::size_t>(static_cast<double>(count) / sps_ * 1.02) + 64)
        syms.reserve(static_cast<std::size_t>(static_cast<double>(count) / sps_ * 1.02) + 64);
    const int nfloats = 2 * L;
    const double ahead = static_cast<double>(L / 2) + 1.0;
    const double periodMin = sps_ * 0.995, periodMax = sps_ * 1.005;
    float power = power_;
    double phase = phase_, freq = freq_;
    double next = next_, period = period_, base = base_;
    std::complex<float> mid = mid_, prevSym = prevSym_;
    bool midNext = midNext_;
    double ampAvg = ampAvg_, lock = lock_;
    long long unlocked = unlockedSymbols_;
    std::vector<std::complex<float>> &buf = buf_;
    buf.reserve(buf.size() + count + 64);
    const float *taps = ppTapsDup_.data();
    const float *ncoTab = nadirNcoCosineTable().data();
    std::size_t k = 0;
    for (; k < count; ++k)
    {
        if (acquiring_)
            break;
        std::complex<float> x = data[k];
        if (!std::isfinite(x.real()) || !std::isfinite(x.imag()))
            x = {0.0f, 0.0f};
        power += 0.001f * (std::norm(x) - power);
        {
            const float px = std::max(power, 1e-20f);
            __m128 vx = _mm_set_ss(px);
            __m128 vy = _mm_rsqrt_ss(vx);
            vy = _mm_mul_ss(vy, _mm_sub_ss(_mm_set_ss(1.5f), _mm_mul_ss(_mm_mul_ss(_mm_set_ss(0.5f), vx), _mm_mul_ss(vy, vy))));
            x *= _mm_cvtss_f32(vy);
        }
        phase += freq;
        if (phase > kPi) phase -= 2.0 * kPi;
        else if (phase < -kPi) phase += 2.0 * kPi;
        buf.push_back(x);
        const double bufEnd = base + static_cast<double>(buf.size());
        while (next + ahead < bufEnd)
        {
            const double ft = std::floor(next);
            const long long ii = static_cast<long long>(ft - base);
            const int p = std::min(kPhases - 1, static_cast<int>((next - ft) * kPhases));
            const float *h = taps + static_cast<std::size_t>(p) * static_cast<std::size_t>(nfloats);
            const long long first = ii - (L / 2) + 1;
            std::complex<float> sV{0.0f, 0.0f};
            if (first >= 0 && first + L <= static_cast<long long>(buf.size()))
            {
                const float *xf = reinterpret_cast<const float *>(buf.data() + first);
                __m256 a0 = _mm256_setzero_ps(), a1 = _mm256_setzero_ps(), a2 = _mm256_setzero_ps(), a3 = _mm256_setzero_ps();
                __m128 tail = _mm_setzero_ps();
                int j = 0;
                for (; j + 32 <= nfloats; j += 32)
                {
                    a0 = _mm256_fmadd_ps(_mm256_loadu_ps(xf + j), _mm256_loadu_ps(h + j), a0);
                    a1 = _mm256_fmadd_ps(_mm256_loadu_ps(xf + j + 8), _mm256_loadu_ps(h + j + 8), a1);
                    a2 = _mm256_fmadd_ps(_mm256_loadu_ps(xf + j + 16), _mm256_loadu_ps(h + j + 16), a2);
                    a3 = _mm256_fmadd_ps(_mm256_loadu_ps(xf + j + 24), _mm256_loadu_ps(h + j + 24), a3);
                }
                for (; j + 8 <= nfloats; j += 8)
                    a0 = _mm256_fmadd_ps(_mm256_loadu_ps(xf + j), _mm256_loadu_ps(h + j), a0);
                for (; j + 4 <= nfloats; j += 4)
                    tail = _mm_add_ps(tail, _mm_mul_ps(_mm_loadu_ps(xf + j), _mm_loadu_ps(h + j)));
                __m256 asum = _mm256_add_ps(_mm256_add_ps(a0, a1), _mm256_add_ps(a2, a3));
                __m128 sacc = _mm_add_ps(_mm256_castps256_ps128(asum), _mm256_extractf128_ps(asum, 1));
                sacc = _mm_add_ps(sacc, tail);
                alignas(16) float lane[4];
                _mm_store_ps(lane, sacc);
                sV = {lane[0] + lane[2], lane[1] + lane[3]};
            }
            else
            {
                float re = 0.0f, im = 0.0f;
                for (int j = 0; j < L; ++j)
                {
                    const long long q = first + j;
                    if (q < 0 || q >= static_cast<long long>(buf.size())) continue;
                    const auto v = buf[static_cast<std::size_t>(q)];
                    re += v.real() * h[2 * j]; im += v.imag() * h[2 * j];
                }
                sV = {re, im};
            }
            const double ncoPhase = phase - freq * (bufEnd - next);
            const float ncoAngle = ncoPhase < 0.0 ? static_cast<float>(ncoPhase + 2.0 * kPi) : static_cast<float>(ncoPhase);
            const float ncoIndex = ncoAngle * (kNcoFastSize / 6.283185307179586f);
            const int ncoII = static_cast<int>(ncoIndex);
            const float ncoF = ncoIndex - ncoII;
            const int ncoI = ncoII & (kNcoFastSize - 1);
            const int ncoJ = (ncoI + kNcoFastSize - kNcoFastSize / 4) & (kNcoFastSize - 1);
            const float ncoC = ncoTab[ncoI] + ncoF * (ncoTab[ncoI + 1] - ncoTab[ncoI]);
            const float ncoS = ncoTab[ncoJ] + ncoF * (ncoTab[ncoJ + 1] - ncoTab[ncoJ]);
            const float sVr = sV.real(), sVi = sV.imag();
            sV = {sVr * ncoC + sVi * ncoS, sVi * ncoC - sVr * ncoS};
            if (midNext)
            {
                mid = sV; midNext = false; next += 0.5 * period; continue;
            }
            const std::complex<float> s = sV;
            const double amp = std::fabs(s.real());
            ampAvg = std::max(ampAvg <= 0.0 ? amp : ampAvg + 0.002 * (amp - ampAvg), 1e-9);
            const double invAmp = 1.0 / ampAvg;
            const double midDot = static_cast<double>(mid.real()) * (prevSym.real() - s.real()) + static_cast<double>(mid.imag()) * (prevSym.imag() - s.imag());
            const double et = PSK_TIMING_SIGN * std::clamp(midDot * (invAmp * invAmp), -1.0, 1.0);
            const double phaseError = static_cast<double>(s.imag()) * (s.real() >= 0.f ? 1.0 : -1.0);
            const double ec = std::clamp(phaseError * invAmp, -1.0, 1.0);
            freq += cKi_ * ec * (1.0 / period);
            phase += cKp_ * ec;
            period = std::clamp(period + tKi_ * et, periodMin, periodMax);
            next += 0.5 * period + tKp_ * et * period * 0.5;
            midNext = true;
            prevSym = s;
            syms.push_back(s * static_cast<float>(kOutputScale * invAmp));

        }
        if (buf.size() > 8192)
        {
            const double keepFrom = next - (L / 2 + 2.0);
            if (keepFrom - base > 8192.0)
            {
                const std::size_t drop = static_cast<std::size_t>(keepFrom - base);
                buf.erase(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(drop));
                base += static_cast<double>(drop);
            }
        }
    }
    const std::size_t fastSyms = syms.size();
    if (fastSyms > 0)
    {
        const std::size_t lockN = std::min<std::size_t>(fastSyms, 256);
        const std::size_t lockStart = fastSyms - lockN;
        float num = 0.0f, den = 0.0f;
        for (std::size_t si = lockStart; si < fastSyms; ++si)
        {
            const float sr = syms[si].real(), si2 = syms[si].imag();
            num += sr * sr - si2 * si2;
            den += sr * sr + si2 * si2;
        }
        if (den > 0.0f)
        {
            const double a = std::min(1.0, kLockAlpha * static_cast<double>(fastSyms));
            lock += a * (static_cast<double>(num) / static_cast<double>(den) - lock);
        }
        unlocked = lock < kUnlockedLevel ? unlocked + static_cast<long long>(fastSyms) : 0;
        if (unlocked > kUnlockedSymbolsBeforeReacquire) { acquiring_ = true; acqBuf_.clear(); unlocked = 0; }
    }
    power_ = power; phase_ = phase; freq_ = freq; next_ = next; period_ = period; base_ = base;
    mid_ = mid; prevSym_ = prevSym; midNext_ = midNext; ampAvg_ = ampAvg; lock_ = lock; unlockedSymbols_ = unlocked;
    if (k < count)
    {
        DPSKResult tail;
        for (; k < count; ++k) consume(data[k], tail);
        syms.insert(syms.end(), tail.symbols.begin(), tail.symbols.end());
    }
    out.symbolsView = syms.data();
    out.symbolsViewCount = syms.size();
    out.carrierOffsetHz = static_cast<float>(freq_ * rate_ / (2.0 * kPi));
    out.timingQuality = static_cast<float>(std::clamp(1.0 - std::fabs(period_ - sps_) / sps_ * 20.0, 0.0, 1.0));
    return out;
}

#endif
#endif

inline DPSKResult PskDemod::processTo(const std::complex<float>* data, std::size_t count, std::vector<std::complex<float>>& outSymbols) {
    DPSKResult out;
    if (!data || count == 0) {
        out.symbolsView = outSymbols.data();
        out.symbolsViewCount = outSymbols.size();
        return out;
    }
    if (!configured_) configure(inRate_, symbolRate_, rrcAlpha_, loopBw_);
#if defined(NADIR_AVX2_DISPATCH)
    if (filterFirstActive_ && up_ == 1 && decim_ == 1 && !rectPulse_ && !acquiring_ && nadirAvx2Available())
    {
        const int Lfast = 2 * ppHalf_;
        if (Lfast == 16) return processFastBpskFilterFirstAvx2T<16>(data, count, &outSymbols);
        if (Lfast == 20) return processFastBpskFilterFirstAvx2T<20>(data, count, &outSymbols);
    }
#endif
    std::vector<std::complex<float>> tmp(data, data + count);
    auto r = process(tmp);
    if (r.symbolsView && r.symbolsViewCount)
        outSymbols.assign(r.symbolsView, r.symbolsView + r.symbolsViewCount);
    else
        outSymbols = std::move(r.symbols);
    out = r;
    out.symbols.clear();
    out.symbolsView = outSymbols.data();
    out.symbolsViewCount = outSymbols.size();
    return out;
}

inline DPSKResult PskDemod::processSplit(const std::vector<std::complex<float>>& iq) {
    if (iq.empty()) return {};
    if (!configured_) configure(inRate_, symbolRate_, rrcAlpha_, loopBw_);
    return back(front(iq));
}

inline void PskDemod::consume(std::complex<float> z, DPSKResult& out) {
        // A non-finite sample (a driver hiccup, a corrupt file) would poison the AGC and every loop after it for good; treat it as silence.
        if (!std::isfinite(z.real()) || !std::isfinite(z.imag())) z = {0.0f, 0.0f};
        // 2. AGC
        power_ += 0.001f * (std::norm(z) - power_);
        z *= 1.0f / std::sqrt(std::max(power_, 1e-20f));
        // 0. acquisition: hold the samples until the carrier has been measured, then run them through the tracking chain so nothing is lost.
        if (acquiring_) {
            acqBuf_.push_back(z);
            if (acqBuf_.size() < acqLength_) return;
            acquire();
            acquiring_ = false;
            std::vector<std::complex<float>> held;
            held.swap(acqBuf_);
            for (const auto& h : held) {
                track(h, out);
                if (acquiring_) break;   // cannot happen this soon, but keeps the state honest
            }
            return;
        }
        track(z, out);
}

namespace {
constexpr int kNcoCount = 4096;
// exp(-j*phase) from an interpolated cosine table (error about 3e-7), for the filter-first path
inline std::complex<float> ncoConj(double phase) {
    static const auto cosine = [] {
        std::array<float, kNcoCount + 1> table{};
        for (int i = 0; i <= kNcoCount; ++i) table[size_t(i)] = float(std::cos(2.0 * kPi * i / kNcoCount));
        return table;
    }();
    const double angle = phase < 0.0 ? phase + 2.0 * kPi : phase;
    const double index = angle * (kNcoCount / (2.0 * kPi));
    const int ii = int(index);
    const float f = float(index - ii);
    const int i = ii & (kNcoCount - 1);
    const int j = (i + kNcoCount - kNcoCount / 4) & (kNcoCount - 1);
    const float c = cosine[size_t(i)] + f * (cosine[size_t(i + 1)] - cosine[size_t(i)]);
    const float sn = cosine[size_t(j)] + f * (cosine[size_t(j + 1)] - cosine[size_t(j)]);
    return {c, -sn};
}
}  // namespace

inline void PskDemod::track(std::complex<float> z, DPSKResult& out) {
    if (filterFirstActive_) {
        // matched filter already applied in front(); the NCO only advances here and is applied at the interpolants
        phase_ += freq_;
        if (phase_ > kPi) phase_ -= 2.0 * kPi;
        else if (phase_ < -kPi) phase_ += 2.0 * kPi;
        buf_.push_back(z);
    } else {
        // 3. carrier NCO: interpolated cosine table (error about 3e-7), two libm calls a sample otherwise
        {
            static const auto cosine=[] {
                std::array<float,kNcoCount+1> table{};
                for(int i=0;i<=kNcoCount;++i)table[i]=float(std::cos(2.0*kPi*i/kNcoCount));
                return table;
            }();
            const double angle=phase_<0.0?phase_+2.0*kPi:phase_;
            const double index=angle*(kNcoCount/(2.0*kPi));
            const int ii=int(index);const float f=float(index-ii);   // index >= 0, so truncation is the floor
            const int i=ii&(kNcoCount-1);
            const int j=(i+kNcoCount-kNcoCount/4)&(kNcoCount-1);
            const float c=cosine[i]+f*(cosine[i+1]-cosine[i]);
            const float s=cosine[j]+f*(cosine[j+1]-cosine[j]);
            z*=std::complex<float>(c,-s);
        }
        phase_ += freq_;
        if (phase_ > kPi) phase_ -= 2.0 * kPi;
        else if (phase_ < -kPi) phase_ += 2.0 * kPi;
        // 4. matched filter
        const std::size_t mfN = rrc_.size();
        mfHist_[mfPos_] = z;
        mfHist_[mfPos_ + mfN] = z;
        if (++mfPos_ == mfN) mfPos_ = 0;
        // The history is stored twice, so the last mfN samples (oldest first) are w[0..mfN-1]. The RRC is symmetric: pair the samples around the centre tap.
        const std::complex<float>* w = mfHist_.data() + mfPos_;
    #if defined(__SSE2__)
        std::complex<float> y;
        {
            const float* wf = reinterpret_cast<const float*>(w);
            const float* cf = mfDup_.data();
            __m128 a0 = _mm_setzero_ps(), a1 = _mm_setzero_ps();
            const std::size_t n = mfDup_.size();
            std::size_t k = 0;
            for (; k + 8 <= n; k += 8) {
                a0 = _mm_add_ps(a0, _mm_mul_ps(_mm_loadu_ps(wf + k), _mm_loadu_ps(cf + k)));
                a1 = _mm_add_ps(a1, _mm_mul_ps(_mm_loadu_ps(wf + k + 4), _mm_loadu_ps(cf + k + 4)));
            }
            for (; k < n; k += 4) a0 = _mm_add_ps(a0, _mm_mul_ps(_mm_loadu_ps(wf + k), _mm_loadu_ps(cf + k)));
            alignas(16) float lane[4];
            _mm_store_ps(lane, _mm_add_ps(a0, a1));
            y = std::complex<float>(lane[0] + lane[2], lane[1] + lane[3]);
        }
    #else
        const float* c = rrc_.data();
        float yr0 = 0, yi0 = 0, yr1 = 0, yi1 = 0;
        const std::size_t half = mfN / 2;
        std::size_t k = 0;
        for (; k + 2 <= half; k += 2) {
            yr0 += (w[k].real() + w[mfN - 1 - k].real()) * c[k];
            yi0 += (w[k].imag() + w[mfN - 1 - k].imag()) * c[k];
            yr1 += (w[k + 1].real() + w[mfN - 2 - k].real()) * c[k + 1];
            yi1 += (w[k + 1].imag() + w[mfN - 2 - k].imag()) * c[k + 1];
        }
        for (; k < half; ++k) {
            yr0 += (w[k].real() + w[mfN - 1 - k].real()) * c[k];
            yi0 += (w[k].imag() + w[mfN - 1 - k].imag()) * c[k];
        }
        const std::complex<float> y(yr0 + yr1 + w[half].real() * c[half], yi0 + yi1 + w[half].imag() * c[half]);
    #endif
        buf_.push_back(y);
    }

    // 5./6. interpolants while the cubic has its four samples
    const double periodMin = sps_ * 0.995, periodMax = sps_ * 1.005;
    const double ahead = filterFirstActive_ ? static_cast<double>(ppHalf_) + 1.0 : 2.0;
    while (next_ + ahead < base_ + static_cast<double>(buf_.size())) {
        std::complex<float> s = interpolate(next_);
        if (filterFirstActive_) {
            const double dt = (base_ + static_cast<double>(buf_.size())) - next_;
            s *= ncoConj(nadirWrapPi(phase_ - freq_ * dt));
        }
        if (midNext_) {
            mid_ = s;
            midNext_ = false;
            next_ += 0.5 * period_;
            continue;
        }
        const double amp = qpsk_ ? (std::fabs(s.real()) + std::fabs(s.imag())) * 0.5 : std::fabs(s.real());
        // Floored: on dead input (all zeros) the average decays towards zero, and dividing by it turned the symbols and both loops into NaN, which never recovered when signal returned.
        ampAvg_ = std::max(ampAvg_ <= 0.0 ? amp : ampAvg_ + 0.002 * (amp - ampAvg_), 1e-9);
        const double a2 = std::max(ampAvg_ * ampAvg_, 1e-12);
        // Gardner, complex form: carrier-phase independent.
        const double et = PSK_TIMING_SIGN *
            std::clamp(static_cast<double>(std::real(std::conj(mid_) * (prevSym_ - s))) / a2, -1.0, 1.0);
        // Decision-directed BPSK phase error.
        const double phaseError = static_cast<double>(s.imag()) * (s.real() >= 0.f ? 1. : -1.)
            - (qpsk_ ? static_cast<double>(s.real()) * (s.imag() >= 0.f ? 1. : -1.) : 0.);
        const double ec = std::clamp(phaseError / ampAvg_, -1., 1.);
        freq_ += cKi_ * ec / period_;
        phase_ += cKp_ * ec;
        period_ = std::clamp(period_ + tKi_ * et, periodMin, periodMax);
        next_ += 0.5 * period_ + tKp_ * et * period_ * 0.5;
        midNext_ = true;
        prevSym_ = s;
        out.symbols.push_back(s * static_cast<float>(kOutputScale / ampAvg_));
        if (!std::isfinite(freq_) || !std::isfinite(phase_) || !std::isfinite(period_)) {
            // Belt and braces: never carry a broken loop state into the next sample.
            freq_ = 0.0; phase_ = 0.0; period_ = sps_; ampAvg_ = 0.0; lock_ = 0.0;
            acquiring_ = true; acqBuf_.clear();
        }

        // Lock measure: cos(2*phase error), which is 1 on the axis and averages 0 when spinning.
        const double e2 = static_cast<double>(std::norm(s));
        if (e2 > 0.0) {
            const double c2 = (static_cast<double>(s.real()) * s.real() - static_cast<double>(s.imag()) * s.imag()) / e2;
            const double measure = qpsk_ ? 1.0 - 2.0 * c2 * c2 : c2;
            lock_ += kLockAlpha * (measure - lock_);
        }
        // At 3 Mbaud the legacy 50,000-symbol timeout is only 17 ms. A short fade then reacquired the carrier even while valid HRIT frames were still arriving.
        const double unlockLevel=qpsk_?0.015:kUnlockedLevel;
        const long long reacquireAfter=qpsk_?1500000:kUnlockedSymbolsBeforeReacquire;
        unlockedSymbols_ = lock_ < unlockLevel ? unlockedSymbols_ + 1 : 0;
        if (unlockedSymbols_ > reacquireAfter) {
            acquiring_ = true;
            acqBuf_.clear();
            unlockedSymbols_ = 0;
        }
    }
    // Keep only the samples the interpolator can still reach. (next_ is positive, so truncation is the floor; the check is only worth making once the buffer is long)
    const double keepFrom = buf_.size() > 4096 ? static_cast<double>(static_cast<long long>(next_)) - (filterFirstActive_ ? ppHalf_ + 2.0 : 2.0) : base_;
    if (keepFrom - base_ > 8192.0) {
        const std::size_t drop = static_cast<std::size_t>(keepFrom - base_);
        buf_.erase(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(drop));
        base_ += static_cast<double>(drop);
    }
}


// ---- QpskDemod ---------------------------------------------------------------------------

inline void QpskDemod::configure(float sampleRate, float symbolRate, float rrcAlpha, float carrierLoopBw,
                          float timingLoopBw) {
    if (sampleRate <= 0.0f || symbolRate <= 0.0f) return;
    inRate_ = sampleRate;
    symbolRate_ = symbolRate;
    alpha_ = std::clamp(rrcAlpha, 0.05f, 1.0f);
    cBw_ = std::clamp(carrierLoopBw, 0.00001f, 0.05f);
    tBw_ = std::clamp(timingLoopBw, 0.00001f, 0.02f);
    decim_ = std::max(1, static_cast<int>(std::floor(sampleRate / (symbolRate * 2.5f))));
    rate_ = inRate_ / static_cast<float>(decim_);
    sps_ = static_cast<double>(rate_) / symbolRate_;
    if (decim_ > 1) {
        const double edge = 0.5 * (1.0 + alpha_) * symbolRate_;
        const double transition = std::max(1e-3, (static_cast<double>(rate_) - 2.0 * edge) / inRate_);
        const int taps = std::clamp(static_cast<int>(std::ceil(6.0 / transition)), 4 * decim_ + 1, 255) | 1;
        aaTaps_ = windowedSinc(taps, 0.5 / decim_);
    } else {
        aaTaps_.assign(1, 1.0f);
    }
    aaInterleavedTaps_.clear();
    aaInterleavedTaps_.reserve(2 * aaTaps_.size());
    for (float tap : aaTaps_) {
        aaInterleavedTaps_.push_back(tap);
        aaInterleavedTaps_.push_back(tap);
    }
    lowRate_ = (sps_ < 1.5 || forceMm_) && !oqpsk_;
    clampFrac_ = lowRate_ ? 0.001 : 0.005;
    // Matched-filter span, in symbols, and whether to taper it.
    const double mfSym = std::max(2.0, std::fabs(static_cast<double>(mfSymbols_)));
    half_ = static_cast<int>(std::ceil(mfSym * sps_));
    {
        const int rawTaps = 2 * half_ + 2;
        const int rem = rawTaps & 7;
        mfTaps_ = rem >= 4 ? rawTaps + (8 - rem) : rawTaps;
    }
    const int span = half_ + 1;
    table_.assign(static_cast<std::size_t>(2 * span * kPhases + 1), 0.0f);
    double sum = 0.0;
    for (std::size_t i = 0; i < table_.size(); ++i) {
        const double tau = static_cast<double>(i) / kPhases - span;   // samples
        const double t = tau / sps_;                                  // symbols
        double v;
        const double a = alpha_;
        // Integrate and dump over one symbol, as the overlap of each sample's interval with the symbol, so a period that is not a whole number of samples does not make the filter's length...
        if (rectPulse_) v = std::clamp(0.5 * sps_ + 0.5 - std::fabs(tau), 0.0, 1.0);
        else if (std::fabs(t) > mfSym) v = 0.0;
        else if (std::fabs(t) < 1e-9) v = 1.0 - a + 4.0 * a / kPi;
        else if (std::fabs(std::fabs(4.0 * a * t) - 1.0) < 1e-9)
            v = a / std::sqrt(2.0) * ((1 + 2 / kPi) * std::sin(kPi / (4 * a)) + (1 - 2 / kPi) * std::cos(kPi / (4 * a)));
        else
            v = (std::sin(kPi * t * (1 - a)) + 4 * a * t * std::cos(kPi * t * (1 + a))) / (kPi * t * (1 - 16 * a * a * t * t));
        // Hann taper over the half span keeps the truncated filter's sidelobes down; a negative mfSymbols_ asks for the plain truncated RRC instead.
        if (mfSymbols_ > 0 && !rectPulse_) v *= 0.5 + 0.5 * std::cos(kPi * std::clamp(t / mfSym, -1.0, 1.0));
        table_[i] = static_cast<float>(v);
        if (i % kPhases == 0) sum += v;
    }
    if (lowRate_ && !rectPulse_) {
        // Below 1.5 sps the band-limited RX filter is MMSE-designed on the polyphase grid.
        const double fs = static_cast<double>(rate_), rs = static_cast<double>(symbolRate_);
        const double a = alpha_;
        auto rcMag = [&](double f) {   // |RRC(f)|, unity in the pass band
            const double af = std::fabs(f), f1 = 0.5 * (1.0 - a) * rs, f2 = 0.5 * (1.0 + a) * rs;
            if (af <= f1) return 1.0;
            if (af >= f2) return 0.0;
            return std::sqrt(0.5 * (1.0 + std::cos(kPi * (af - f1) / (a * rs))));
        };
        auto P = [&](double f) { return std::fabs(f) < 0.5 * fs ? rcMag(f) : 0.0; };
        const double snr = std::pow(10.0, mmseDesignSnrDb_ / 10.0);
        constexpr int kNf = 1024;
        std::vector<double> rf(kNf), fgrid(kNf);
        for (int j = 0; j < kNf; ++j) {
            const double f = (-0.5 + (j + 0.5) / kNf) * fs;
            double fold = 0.0;
            for (int k = -2; k <= 2; ++k) { const double p = P(f - k * rs); fold += p * p; }
            fgrid[static_cast<std::size_t>(j)] = f;
            rf[static_cast<std::size_t>(j)] = P(f) / (fold + 1.0 / snr);
        }
        sum = 0.0;
        for (std::size_t i = 0; i < table_.size(); ++i) {
            const double tau = static_cast<double>(i) / kPhases - span;   // samples
            const double t = tau / fs;                                     // seconds
            double v = 0.0;
            for (int j = 0; j < kNf; ++j) v += rf[static_cast<std::size_t>(j)] * std::cos(2.0 * kPi * fgrid[static_cast<std::size_t>(j)] * t);
            v /= kNf;
            v *= 0.5 + 0.5 * std::cos(kPi * std::clamp(tau / span, -1.0, 1.0));
            table_[i] = static_cast<float>(v);
            if (i % kPhases == 0) sum += v;
        }
    }
    for (auto& v : table_) v = static_cast<float>(v / sum);
    {
        const int rawTaps = 2 * half_ + 2;
        poly_.assign(static_cast<std::size_t>((kPhases + 1) * mfTaps_), 0.0f);
        for (int r = 0; r <= kPhases; ++r)
            for (int j = 0; j < rawTaps; ++j)
                poly_[static_cast<std::size_t>(r * mfTaps_ + j)] = table_[static_cast<std::size_t>(r + (2 * half_ + 1 - j) * kPhases)];
    }
    loopGains(cBw_, cKp_, cKi_, zeta_);
    loopGains(tBw_, tKp_, tKi_, zeta_);
    reset();
    configured_ = true;
}

inline void QpskDemod::reset() {
    // Mirror the delay line so the decimator always reads one contiguous span.
    aaHist_.assign(2 * aaTaps_.size(), {0, 0});
    aaPos_ = 0;
    aaPhase_ = 0;
    power_ = 1.0f;
    phase_ = 0.0;
    rot_ = {1.0f, 0.0f};
    step_ = {1.0f, 0.0f};
    freq_ = initialCarrierOffset_;
    ncoCount_ = 0;
    bufRe_.assign(kBufCap, 0.0f);
    bufIm_.assign(kBufCap, 0.0f);
    bufLen_ = 0;
    pruneCount_ = 0;
    base_ = 0.0;
    bufEnd_ = 0.0;
    next_ = std::max(static_cast<double>(half_ + 2) + timingOffset_,
                     static_cast<double>(half_) + std::ceil(0.5 * sps_ * (1.0 + clampFrac_)));
    period_ = sps_;
    aheadTail_ = static_cast<double>(mfTaps_ - half_) + 4.0;
    lookAhead_ = oqpsk_ ? 0.5 * period_ + 1.0 : 0.0;
    sampleTrigger_ = next_ + lookAhead_ + aheadTail_;
    periodMin_ = sps_ * (1.0 - clampFrac_);
    periodMax_ = sps_ * (1.0 + clampFrac_);
    prevSym_ = {0, 0};
    ampAvg_ = 0.0;
    acqBuf_.clear();
    dc_ = {0.0f, 0.0f};
    acqLength_ = (rate_ > 1.5e6f ? 65536 : 16384) * static_cast<std::size_t>(acqBlocks_);
    acquiring_ = true;
    lock_ = 0.0;
    unlockedSymbols_ = 0;
}

inline void QpskDemod::acquire() {
    // Fourth-power spectrum, averaged over acqBlocks_ FFTs of equal length (power, not coherent).
    const std::size_t blocks = static_cast<std::size_t>(std::max(1, acqBlocks_));
    const std::size_t n = acqBuf_.size() / blocks;
    std::vector<double> power(n, 0.0);
    std::vector<std::complex<double>> a(n);
    for (std::size_t blk = 0; blk < blocks; ++blk) {
        for (std::size_t i = 0; i < n; ++i) {
            const double w = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(n));
            const std::complex<double> z(acqBuf_[blk * n + i]);
            const std::complex<double> z2 = z * z;
            a[i] = z2 * z2 * w;
        }
        fftInPlace(a);
        for (std::size_t k = 0; k < n; ++k) power[k] += std::norm(a[k]);
    }
    // Search only within the allowed offset (four times it, in the fourth-power spectrum).
    const double maxBin = acqMaxHz_ > 0.0f
        ? std::min(static_cast<double>(n) / 2.0, 4.0 * acqMaxHz_ / static_cast<double>(rate_) * static_cast<double>(n))
        : static_cast<double>(n) / 2.0;
    std::size_t best = 0;
    double bestPower = -1.0;
    for (std::size_t k = 0; k < n; ++k) {
        const double signedBin = k > n / 2 ? static_cast<double>(k) - static_cast<double>(n) : static_cast<double>(k);
        if (std::fabs(signedBin) > maxBin) continue;
        const double p = power[k];
        if (p > bestPower) { bestPower = p; best = k; }
    }
    auto logPower = [&](std::size_t k) { return std::log(std::max(power[k % n], 1e-300)); };
    const double l = logPower(best + n - 1), c = logPower(best), r = logPower(best + 1);
    const double den = l - 2.0 * c + r;
    const double delta = std::fabs(den) > 1e-12 ? std::clamp(0.5 * (l - r) / den, -0.5, 0.5) : 0.0;
    double bin = static_cast<double>(best) + delta;
    if (bin > static_cast<double>(n) / 2.0) bin -= static_cast<double>(n);
    freq_ = 2.0 * kPi * (bin / static_cast<double>(n)) / 4.0;
    phase_ = 0.0;
    rot_ = {1.0f, 0.0f};
    step_ = {1.0f, 0.0f};
    bufLen_ = 0;
    base_ = 0.0;
    bufEnd_ = 0.0;
    next_ = std::max(static_cast<double>(half_ + 2) + timingOffset_,
                     static_cast<double>(half_) + std::ceil(0.5 * sps_ * (1.0 + clampFrac_)));
    period_ = sps_;
    lookAhead_ = oqpsk_ ? 0.5 * period_ + 1.0 : 0.0;
    sampleTrigger_ = next_ + lookAhead_ + aheadTail_;
    periodMin_ = sps_ * (1.0 - clampFrac_);
    periodMax_ = sps_ * (1.0 + clampFrac_);
    prevSym_ = {0, 0};
    ampAvg_ = 0.0;
    lock_ = 0.0;
    unlockedSymbols_ = 0;
    ncoCount_ = 0;
    if (oqpskCyclicAcquisition_) acquireOqpsk();
    ++acquisitions_;
}

inline void QpskDemod::acquireOqpsk() {
    const std::size_t count = acqBuf_.size();
    if (count < 2 || (count & (count - 1)) != 0) return;
    const double symbolBin = static_cast<double>(symbolRate_) * count / rate_;
    if (symbolBin >= 0.5 * count) return;
    std::vector<std::complex<double>> spectrum(count);
    std::vector<double> window(count);
    for (std::size_t i = 0; i < count; ++i) {
        window[i] = 0.5 - 0.5 * std::cos(2.0 * kPi * i / count);
        const auto sample = std::complex<double>(acqBuf_[i]);
        spectrum[i] = sample * sample * window[i];
    }
    fftInPlace(spectrum);
    const auto power = [&](int bin) {
        return std::norm(spectrum[(static_cast<std::size_t>(bin) + count) & (count - 1)]);
    };
    const int nominal = static_cast<int>(std::lround(symbolBin));
    const int range = static_cast<int>(std::min(symbolBin * 0.55, 2.0 * acqMaxHz_ * count / rate_));
    int best = 0;
    double merit = 0;
    for (int bin = -range; bin <= range; ++bin) {
        const double product = power(bin + nominal) * power(bin - nominal);
        if (product > merit) { merit = product; best = bin; }
    }
    if (merit <= 0.0) return;
    const auto peak = [&](int bin) {
        const double left = std::log(std::max(power(bin - 1), 1e-300));
        const double mid = std::log(std::max(power(bin), 1e-300));
        const double right = std::log(std::max(power(bin + 1), 1e-300));
        const double curvature = left - 2.0 * mid + right;
        return bin + (curvature < -1e-12 ? std::clamp(0.5 * (left - right) / curvature, -1.0, 1.0) : 0.0);
    };
    const double mid = 0.5 * (peak(best + nominal) + peak(best - nominal));
    const auto coefficient = [&](double bin) {
        const double delta = -2.0 * kPi * bin / static_cast<double>(count);
        const std::complex<double> step(std::cos(delta), std::sin(delta));
        std::complex<double> oscillator(1.0, 0.0);
        std::complex<double> result(0.0, 0.0);
        for (std::size_t i = 0; i < count; ++i) {
            const auto sample = std::complex<double>(acqBuf_[i]);
            result += sample * sample * window[i] * oscillator;
            oscillator *= step;
        }
        return result;
    };
    const auto above = coefficient(mid + symbolBin);
    const auto below = coefficient(mid - symbolBin);
    const double timingPhase = 0.5 * std::arg(below * std::conj(above));
    const double timing = timingPhase * sps_ / (2.0 * kPi);
    phase_ = 0.5 * std::remainder(std::arg(above) + timingPhase, 2.0 * kPi);
    freq_ = kPi * mid / static_cast<double>(count);
    next_ = timing + std::ceil((next_ - timing) / sps_) * sps_;
}

inline void QpskDemod::pruneBuf() {
    const double minHist = static_cast<double>(half_) + std::ceil(0.5 * periodMax_) + 4.0;
    const double keepFrom = bufLen_ > 16384 ? std::floor(next_) - minHist : base_;
    if (keepFrom - base_ > 16384.0) {
        const std::size_t drop = static_cast<std::size_t>(keepFrom - base_);
        const std::size_t remain = bufLen_ - drop;
        std::memmove(bufRe_.data(), bufRe_.data() + drop, remain * sizeof(float));
        std::memmove(bufIm_.data(), bufIm_.data() + drop, remain * sizeof(float));
        bufLen_ = remain;
        base_ += static_cast<double>(drop);
    }
}

NADIR_FORCEINLINE float qpskDotTaps(const float* x, const float* h, int taps) {
    int j = 0;
#if defined(__SSE2__)
    __m128 s0 = _mm_setzero_ps(), s1 = _mm_setzero_ps();
    for (; j + 8 <= taps; j += 8) {
        s0 = _mm_add_ps(s0, _mm_mul_ps(_mm_loadu_ps(x + j), _mm_loadu_ps(h + j)));
        s1 = _mm_add_ps(s1, _mm_mul_ps(_mm_loadu_ps(x + j + 4), _mm_loadu_ps(h + j + 4)));
    }
    for (; j + 4 <= taps; j += 4)
        s0 = _mm_add_ps(s0, _mm_mul_ps(_mm_loadu_ps(x + j), _mm_loadu_ps(h + j)));
    alignas(16) float lane[4];
    _mm_store_ps(lane, _mm_add_ps(s0, s1));
    float r = lane[0] + lane[1] + lane[2] + lane[3];
    for (; j < taps; ++j) r += x[j] * h[j];
    return r;
#else
    float r = 0.0f;
    for (; j < taps; ++j) r += x[j] * h[j];
    return r;
#endif
}

#if defined(NADIR_AVX2_DISPATCH)
NADIR_AVX2_INLINE float qpskHsum256(__m256 v) {
    __m128 lo = _mm256_castps256_ps128(v);
    __m128 hi = _mm256_extractf128_ps(v, 1);
    __m128 s = _mm_add_ps(lo, hi);
    s = _mm_add_ps(s, _mm_movehl_ps(s, s));
    s = _mm_add_ss(s, _mm_shuffle_ps(s, s, 1));
    return _mm_cvtss_f32(s);
}

template <int TAPS>
NADIR_AVX2_INLINE float qpskDotTapsNAvx2(const float* x, const float* h) {
    int j = 0;
    __m256 s0 = _mm256_setzero_ps(), s1 = _mm256_setzero_ps();
    for (; j + 16 <= TAPS; j += 16) {
        s0 = _mm256_fmadd_ps(_mm256_loadu_ps(x + j), _mm256_loadu_ps(h + j), s0);
        s1 = _mm256_fmadd_ps(_mm256_loadu_ps(x + j + 8), _mm256_loadu_ps(h + j + 8), s1);
    }
    for (; j + 8 <= TAPS; j += 8)
        s0 = _mm256_fmadd_ps(_mm256_loadu_ps(x + j), _mm256_loadu_ps(h + j), s0);
    s0 = _mm256_add_ps(s0, s1);
    float r = qpskHsum256(s0);
    for (; j < TAPS; ++j) r += x[j] * h[j];
    return r;
}

template <int TAPS>
NADIR_AVX2_INLINE void qpskDotPairNAvx2(const float* xr, const float* xi, const float* h, float& re, float& im) {
    int j = 0;
    __m256 r0 = _mm256_setzero_ps(), r1 = _mm256_setzero_ps();
    __m256 i0 = _mm256_setzero_ps(), i1 = _mm256_setzero_ps();
    for (; j + 16 <= TAPS; j += 16) {
        const __m256 h0 = _mm256_loadu_ps(h + j);
        const __m256 h1 = _mm256_loadu_ps(h + j + 8);
        r0 = _mm256_fmadd_ps(_mm256_loadu_ps(xr + j), h0, r0);
        r1 = _mm256_fmadd_ps(_mm256_loadu_ps(xr + j + 8), h1, r1);
        i0 = _mm256_fmadd_ps(_mm256_loadu_ps(xi + j), h0, i0);
        i1 = _mm256_fmadd_ps(_mm256_loadu_ps(xi + j + 8), h1, i1);
    }
    for (; j + 8 <= TAPS; j += 8) {
        const __m256 h0 = _mm256_loadu_ps(h + j);
        r0 = _mm256_fmadd_ps(_mm256_loadu_ps(xr + j), h0, r0);
        i0 = _mm256_fmadd_ps(_mm256_loadu_ps(xi + j), h0, i0);
    }
    r0 = _mm256_add_ps(r0, r1);
    i0 = _mm256_add_ps(i0, i1);
    float rr = qpskHsum256(r0);
    float ii = qpskHsum256(i0);
    for (; j < TAPS; ++j) { rr += xr[j] * h[j]; ii += xi[j] * h[j]; }
    re = rr; im = ii;
}

template <int TAPS>
NADIR_AVX2_INLINE __m256 qpskDotTapsVecNAvx2(const float* x, const float* h) {
    int j = 0;
    __m256 s0 = _mm256_setzero_ps(), s1 = _mm256_setzero_ps();
    for (; j + 16 <= TAPS; j += 16) {
        s0 = _mm256_fmadd_ps(_mm256_loadu_ps(x + j), _mm256_loadu_ps(h + j), s0);
        s1 = _mm256_fmadd_ps(_mm256_loadu_ps(x + j + 8), _mm256_loadu_ps(h + j + 8), s1);
    }
    for (; j + 8 <= TAPS; j += 8)
        s0 = _mm256_fmadd_ps(_mm256_loadu_ps(x + j), _mm256_loadu_ps(h + j), s0);
    return _mm256_add_ps(s0, s1);
}

template <int TAPS>
NADIR_AVX2_INLINE void qpskDotPairVecNAvx2(const float* xr, const float* xi, const float* h, __m256& re, __m256& im) {
    int j = 0;
    __m256 r0 = _mm256_setzero_ps(), r1 = _mm256_setzero_ps();
    __m256 i0 = _mm256_setzero_ps(), i1 = _mm256_setzero_ps();
    for (; j + 16 <= TAPS; j += 16) {
        const __m256 h0 = _mm256_loadu_ps(h + j);
        const __m256 h1 = _mm256_loadu_ps(h + j + 8);
        r0 = _mm256_fmadd_ps(_mm256_loadu_ps(xr + j), h0, r0);
        r1 = _mm256_fmadd_ps(_mm256_loadu_ps(xr + j + 8), h1, r1);
        i0 = _mm256_fmadd_ps(_mm256_loadu_ps(xi + j), h0, i0);
        i1 = _mm256_fmadd_ps(_mm256_loadu_ps(xi + j + 8), h1, i1);
    }
    for (; j + 8 <= TAPS; j += 8) {
        const __m256 h0 = _mm256_loadu_ps(h + j);
        r0 = _mm256_fmadd_ps(_mm256_loadu_ps(xr + j), h0, r0);
        i0 = _mm256_fmadd_ps(_mm256_loadu_ps(xi + j), h0, i0);
    }
    re = _mm256_add_ps(r0, r1);
    im = _mm256_add_ps(i0, i1);
}

NADIR_AVX2_INLINE void qpskHsum4(__m256 v0, __m256 v1, __m256 v2, __m256 v3,
                                  float& o0, float& o1, float& o2, float& o3) {
    __m256 s01 = _mm256_add_ps(_mm256_permute2f128_ps(v0, v1, 0x20), _mm256_permute2f128_ps(v0, v1, 0x31));
    __m256 t01 = _mm256_add_ps(s01, _mm256_permute_ps(s01, 0x4E));
    __m256 u01 = _mm256_add_ps(t01, _mm256_permute_ps(t01, 0xB1));
    o0 = _mm_cvtss_f32(_mm256_castps256_ps128(u01));
    o1 = _mm_cvtss_f32(_mm256_extractf128_ps(u01, 1));
    __m256 s23 = _mm256_add_ps(_mm256_permute2f128_ps(v2, v3, 0x20), _mm256_permute2f128_ps(v2, v3, 0x31));
    __m256 t23 = _mm256_add_ps(s23, _mm256_permute_ps(s23, 0x4E));
    __m256 u23 = _mm256_add_ps(t23, _mm256_permute_ps(t23, 0xB1));
    o2 = _mm_cvtss_f32(_mm256_castps256_ps128(u23));
    o3 = _mm_cvtss_f32(_mm256_extractf128_ps(u23, 1));
}


NADIR_AVX2_INLINE float qpskDotTapsAvx2(const float* x, const float* h, int taps) {
    switch (taps) {
    case 14: return qpskDotTapsNAvx2<14>(x, h);
    case 16: return qpskDotTapsNAvx2<16>(x, h);
    case 18: return qpskDotTapsNAvx2<18>(x, h);
    case 20: return qpskDotTapsNAvx2<20>(x, h);
    case 22: return qpskDotTapsNAvx2<22>(x, h);
    case 24: return qpskDotTapsNAvx2<24>(x, h);
    case 26: return qpskDotTapsNAvx2<26>(x, h);
    case 30: return qpskDotTapsNAvx2<30>(x, h);
    case 32: return qpskDotTapsNAvx2<32>(x, h);
    case 34: return qpskDotTapsNAvx2<34>(x, h);
    default: {
        int j = 0;
        __m256 s0 = _mm256_setzero_ps(), s1 = _mm256_setzero_ps();
        for (; j + 16 <= taps; j += 16) {
            s0 = _mm256_fmadd_ps(_mm256_loadu_ps(x + j), _mm256_loadu_ps(h + j), s0);
            s1 = _mm256_fmadd_ps(_mm256_loadu_ps(x + j + 8), _mm256_loadu_ps(h + j + 8), s1);
        }
        for (; j + 8 <= taps; j += 8)
            s0 = _mm256_fmadd_ps(_mm256_loadu_ps(x + j), _mm256_loadu_ps(h + j), s0);
        s0 = _mm256_add_ps(s0, s1);
        float r = qpskHsum256(s0);
        for (; j < taps; ++j) r += x[j] * h[j];
        return r;
    }
    }
}

NADIR_AVX2_INLINE void qpskDotPairAvx2(const float* xr, const float* xi, const float* h, int taps, float& re, float& im) {
    switch (taps) {
    case 14: qpskDotPairNAvx2<14>(xr, xi, h, re, im); return;
    case 16: qpskDotPairNAvx2<16>(xr, xi, h, re, im); return;
    case 18: qpskDotPairNAvx2<18>(xr, xi, h, re, im); return;
    case 20: qpskDotPairNAvx2<20>(xr, xi, h, re, im); return;
    case 22: qpskDotPairNAvx2<22>(xr, xi, h, re, im); return;
    case 24: qpskDotPairNAvx2<24>(xr, xi, h, re, im); return;
    case 26: qpskDotPairNAvx2<26>(xr, xi, h, re, im); return;
    case 30: qpskDotPairNAvx2<30>(xr, xi, h, re, im); return;
    case 32: qpskDotPairNAvx2<32>(xr, xi, h, re, im); return;
    case 34: qpskDotPairNAvx2<34>(xr, xi, h, re, im); return;
    default: {
        int j = 0;
        __m256 r0 = _mm256_setzero_ps(), r1 = _mm256_setzero_ps();
        __m256 i0 = _mm256_setzero_ps(), i1 = _mm256_setzero_ps();
        for (; j + 16 <= taps; j += 16) {
            const __m256 h0 = _mm256_loadu_ps(h + j);
            const __m256 h1 = _mm256_loadu_ps(h + j + 8);
            r0 = _mm256_fmadd_ps(_mm256_loadu_ps(xr + j), h0, r0);
            r1 = _mm256_fmadd_ps(_mm256_loadu_ps(xr + j + 8), h1, r1);
            i0 = _mm256_fmadd_ps(_mm256_loadu_ps(xi + j), h0, i0);
            i1 = _mm256_fmadd_ps(_mm256_loadu_ps(xi + j + 8), h1, i1);
        }
        for (; j + 8 <= taps; j += 8) {
            const __m256 h0 = _mm256_loadu_ps(h + j);
            r0 = _mm256_fmadd_ps(_mm256_loadu_ps(xr + j), h0, r0);
            i0 = _mm256_fmadd_ps(_mm256_loadu_ps(xi + j), h0, i0);
        }
        r0 = _mm256_add_ps(r0, r1);
        i0 = _mm256_add_ps(i0, i1);
        float rr = qpskHsum256(r0);
        float ii = qpskHsum256(i0);
        for (; j < taps; ++j) { rr += xr[j] * h[j]; ii += xi[j] * h[j]; }
        re = rr; im = ii;
    }
    }
}

#endif

NADIR_NOINLINE static void qpskMfEdge(const float* re, const float* im, const float* h, long first, int taps, std::size_t len, float& outRe, float& outIm) {
    outRe = 0.0f; outIm = 0.0f;
    for (int j = 0; j < taps; ++j) {
        const long idx = first + j;
        if (idx < 0 || static_cast<std::size_t>(idx) >= len) continue;
        outRe += re[idx] * h[j];
        outIm += im[idx] * h[j];
    }
}

NADIR_FORCEINLINE void QpskDemod::mfPair(double t, float& re, float& im) const {
    const double ft = static_cast<double>(static_cast<long long>(t));
    const double mu = t - ft;
    const long first = static_cast<long>(ft - base_) - half_;
    const int taps = mfTaps_;
    int r = static_cast<int>(mu * kPhases + 0.5);
    if (r > kPhases) r = kPhases;
    if (r < 0) r = 0;
    const float* h = poly_.data() + static_cast<std::size_t>(r) * taps;
    if (NADIR_UNLIKELY(first < 0 || static_cast<long>(first) + taps > static_cast<long>(bufLen_))) {
        qpskMfEdge(bufRe_.data(), bufIm_.data(), h, first, taps, bufLen_, re, im);
        return;
    }
    re = qpskDotTaps(bufRe_.data() + first, h, taps);
    im = qpskDotTaps(bufIm_.data() + first, h, taps);
}

NADIR_FORCEINLINE float QpskDemod::mfRe(double t) const {
    const double ft = static_cast<double>(static_cast<long long>(t));
    const double mu = t - ft;
    const long first = static_cast<long>(ft - base_) - half_;
    const int taps = mfTaps_;
    int r = static_cast<int>(mu * kPhases + 0.5);
    if (r > kPhases) r = kPhases;
    if (r < 0) r = 0;
    const float* h = poly_.data() + static_cast<std::size_t>(r) * taps;
    if (NADIR_UNLIKELY(first < 0 || static_cast<long>(first) + taps > static_cast<long>(bufLen_))) {
        float re, im;
        qpskMfEdge(bufRe_.data(), bufIm_.data(), h, first, taps, bufLen_, re, im);
        return re;
    }
    return qpskDotTaps(bufRe_.data() + first, h, taps);
}

NADIR_FORCEINLINE float QpskDemod::mfIm(double t) const {
    const double ft = static_cast<double>(static_cast<long long>(t));
    const double mu = t - ft;
    const long first = static_cast<long>(ft - base_) - half_;
    const int taps = mfTaps_;
    int r = static_cast<int>(mu * kPhases + 0.5);
    if (r > kPhases) r = kPhases;
    if (r < 0) r = 0;
    const float* h = poly_.data() + static_cast<std::size_t>(r) * taps;
    if (NADIR_UNLIKELY(first < 0 || static_cast<long>(first) + taps > static_cast<long>(bufLen_))) {
        float re, im;
        qpskMfEdge(bufRe_.data(), bufIm_.data(), h, first, taps, bufLen_, re, im);
        return im;
    }
    return qpskDotTaps(bufIm_.data() + first, h, taps);
}

inline DPSKResult QpskDemod::process(const std::vector<std::complex<float>>& iq) {
#if defined(NADIR_AVX2_DISPATCH)
    if (useAvx2_ && nadirAvx2Available() && decim_ == 1 && oqpsk_ && !lowRate_ && !freezeTiming_)
    {
        if (!configured_) configure(inRate_, symbolRate_, alpha_, cBw_, tBw_);
        return processFastOqpskAvx2(iq.data(), iq.size());
    }
    if (useAvx2_ && nadirAvx2Available() && decim_ == 1 && !oqpsk_ && !lowRate_ && !freezeTiming_)
    {
        if (!configured_) configure(inRate_, symbolRate_, alpha_, cBw_, tBw_);
        return processFastQpskAvx2(iq.data(), iq.size());
    }
#endif
    DPSKResult out;
    if (iq.empty()) return out;
    if (!configured_) configure(inRate_, symbolRate_, alpha_, cBw_, tBw_);
    out.symbols.reserve(static_cast<std::size_t>(static_cast<double>(iq.size()) / (decim_ * sps_)) + 8);
    if (decim_ == 1) {
        for (const auto& x : iq) {
            float zr = x.real(), zi = x.imag();
            if (lowRate_) {
                const float dcr = dc_.real(), dci = dc_.imag();
                dc_ = {dcr + (zr - dcr) * (1.0f / 4096.0f), dci + (zi - dci) * (1.0f / 4096.0f)};
                zr -= dc_.real(); zi -= dc_.imag();
            }
            power_ += 0.0005f * (zr * zr + zi * zi - power_);
            if (--agcCount_ <= 0) { agcScale_ = 1.0f / std::sqrt(std::max(power_, 1e-20f)); agcCount_ = 8; }
            zr *= agcScale_; zi *= agcScale_;
            if (acquiring_) {
                acqBuf_.push_back({zr, zi});
                if (acqBuf_.size() < acqLength_) continue;
                acquire();
                acquiring_ = false;
                std::vector<std::complex<float>> held;
                held.swap(acqBuf_);
                int heldCount = 0;
                for (const auto& h : held) {
                    track(h.real(), h.imag(), out);
                    if ((++heldCount & 4095) == 0) pruneBuf();
                }
                continue;
            }
            if (oqpsk_ && !lowRate_) trackOqpsk(zr, zi, out);
            else track(zr, zi, out);
            if (++pruneCount_ >= 4096) { pruneCount_ = 0; pruneBuf(); }
        }
        if (cErrN_ > 0) { cErrRms_ = std::sqrt(cErrAcc_ / static_cast<float>(cErrN_)); cErrAcc_ = 0; cErrN_ = 0; }
        if (tErrN_ > 0) { tErrRms_ = std::sqrt(tErrAcc_ / static_cast<float>(tErrN_)); tErrAcc_ = 0; tErrN_ = 0; }
        out.carrierOffsetHz = carrierOffsetHz();
        out.timingQuality = static_cast<float>(std::clamp(1.0 - std::fabs(period_ - sps_) / sps_ * 20.0, 0.0, 1.0));
        return out;
    }
    const std::size_t aaN = aaTaps_.size();
    for (const auto& x : iq) {
        float zr = x.real(), zi = x.imag();
        if (decim_ > 1) {
            aaHist_[aaPos_] = x;
            aaHist_[aaPos_ + aaN] = x;
            if (++aaPos_ == aaN) aaPos_ = 0;
            if (++aaPhase_ < decim_) continue;
            aaPhase_ = 0;
            float re = 0.0f, im = 0.0f;
            std::size_t k = 0;
#if defined(__SSE2__)
            __m128 sums = _mm_setzero_ps();
            const auto* samples = reinterpret_cast<const float*>(aaHist_.data() + aaPos_);
            for (; k + 1 < aaN; k += 2)
                sums = _mm_add_ps(sums, _mm_mul_ps(_mm_loadu_ps(samples + 2 * k),
                                                  _mm_loadu_ps(aaInterleavedTaps_.data() + 2 * k)));
            alignas(16) float lanes[4];
            _mm_store_ps(lanes, sums);
            re = lanes[0] + lanes[2];
            im = lanes[1] + lanes[3];
#endif
            for (; k < aaN; ++k) {
                const auto sample = aaHist_[aaPos_ + k];
                re += sample.real() * aaTaps_[k];
                im += sample.imag() * aaTaps_[k];
            }
            zr = re; zi = im;
        }
        if (lowRate_) {
            const float dcr = dc_.real(), dci = dc_.imag();
            dc_ = {dcr + (zr - dcr) * (1.0f / 4096.0f), dci + (zi - dci) * (1.0f / 4096.0f)};
            zr -= dc_.real(); zi -= dc_.imag();
        }
        power_ += 0.0005f * (zr * zr + zi * zi - power_);
        if (--agcCount_ <= 0) { agcScale_ = 1.0f / std::sqrt(std::max(power_, 1e-20f)); agcCount_ = 8; }
        zr *= agcScale_; zi *= agcScale_;
        if (acquiring_) {
            acqBuf_.push_back({zr, zi});
            if (acqBuf_.size() < acqLength_) continue;
            acquire();
            acquiring_ = false;
            std::vector<std::complex<float>> held;
            held.swap(acqBuf_);
            int heldCount = 0;
            for (const auto& h : held) {
                track(h.real(), h.imag(), out);
                if ((++heldCount & 4095) == 0) pruneBuf();
            }
            continue;
        }
        track(zr, zi, out);
        if (++pruneCount_ >= 4096) { pruneCount_ = 0; pruneBuf(); }
    }
    if (cErrN_ > 0) { cErrRms_ = std::sqrt(cErrAcc_ / static_cast<float>(cErrN_)); cErrAcc_ = 0; cErrN_ = 0; }
    if (tErrN_ > 0) { tErrRms_ = std::sqrt(tErrAcc_ / static_cast<float>(tErrN_)); tErrAcc_ = 0; tErrN_ = 0; }
    out.carrierOffsetHz = carrierOffsetHz();
    out.timingQuality = static_cast<float>(std::clamp(1.0 - std::fabs(period_ - sps_) / sps_ * 20.0, 0.0, 1.0));
    return out;
}

inline DPSKResult QpskDemod::process(const std::complex<float>* data, std::size_t count) {
#if defined(NADIR_AVX2_DISPATCH)
    if (useAvx2_ && nadirAvx2Available() && decim_ == 1 && oqpsk_ && !lowRate_ && !freezeTiming_)
    {
        if (!configured_) configure(inRate_, symbolRate_, alpha_, cBw_, tBw_);
        return processFastOqpskAvx2(data, count);
    }
    if (useAvx2_ && nadirAvx2Available() && decim_ == 1 && !oqpsk_ && !lowRate_ && !freezeTiming_)
    {
        if (!configured_) configure(inRate_, symbolRate_, alpha_, cBw_, tBw_);
        return processFastQpskAvx2(data, count);
    }
#endif
    std::vector<std::complex<float>> tmp;
    if (count) tmp.assign(data, data + count);
    return process(tmp);
}

NADIR_FORCEINLINE void QpskDemod::track(float zr, float zi, DPSKResult& out) {
    if (ncoCount_ <= 0) {
        if (!std::isfinite(freq_ + phase_ + period_)) {
            ncoCount_ = 0; freq_ = 0.0; phase_ = 0.0; period_ = sps_; ampAvg_ = 0.0; lock_ = 0.0;
            acquiring_ = true; acqBuf_.clear();
            return;
        }
        phase_ = std::remainder(phase_, 2.0 * kPi);
        rot_ = {static_cast<float>(std::cos(phase_)), static_cast<float>(-std::sin(phase_))};
        step_ = {static_cast<float>(std::cos(freq_)), static_cast<float>(-std::sin(freq_))};
        ncoCount_ = kNcoResync;
    }
    --ncoCount_;
    {
        const float rr = rot_.real(), ri = rot_.imag();
        const float nr = zr * rr - zi * ri, ni = zr * ri + zi * rr;
        zr = nr; zi = ni;
        const float sr = step_.real(), si = step_.imag();
        rot_ = {rr * sr - ri * si, rr * si + ri * sr};
    }
    phase_ += freq_;
    if (NADIR_UNLIKELY(bufLen_ >= kBufCap)) { acquiring_ = true; acqBuf_.clear(); return; }
    bufRe_[bufLen_] = zr;
    bufIm_[bufLen_] = zi;
    ++bufLen_;
    bufEnd_ += 1.0;

    const double periodMin = periodMin_, periodMax = periodMax_;
    while (sampleTrigger_ < bufEnd_) {
        float sfR, sfI, midRe = 0.0f, midIm = 0.0f;
        if (!oqpsk_) {
            mfPair(next_, sfR, sfI);
            if (!lowRate_) mfPair(next_ - 0.5 * period_, midRe, midIm);
        } else {
            float qAtNext;
            mfPair(next_, sfR, qAtNext);
            midRe = lowRate_ ? 0.0f : mfRe(next_ - 0.5 * period_);
            midIm = qAtNext;
            sfI = mfIm(next_ + 0.5 * period_);
        }
        const double sr = sfR, si = sfI;
        const double amp = 0.5 * (std::fabs(sr) + std::fabs(si));
        ampAvg_ = std::max(ampAvg_ <= 0.0 ? amp : ampAvg_ + 0.001 * (amp - ampAvg_), 1e-9);
        const double invAmp = 1.0 / ampAvg_;
        const double a2inv = std::min(invAmp * invAmp, 1e12);
        double et;
        if (lowRate_) {
            // Mueller & Muller on the decisions: (previous decision x this sample - this decision x previous sample).
            const double dI = sr >= 0.0 ? 1.0 : -1.0, dQ = si >= 0.0 ? 1.0 : -1.0;
            const double pI = prevSym_.real() >= 0.0f ? 1.0 : -1.0, pQ = prevSym_.imag() >= 0.0f ? 1.0 : -1.0;
            et = std::clamp(((pI * sr - dI * static_cast<double>(prevSym_.real())) +
                             (pQ * si - dQ * static_cast<double>(prevSym_.imag()))) * invAmp * 0.5, -1.0, 1.0);
        } else {
            et = std::clamp((static_cast<double>(midRe) * (prevSym_.real() - sr)
                             + static_cast<double>(midIm) * (prevSym_.imag() - si)) * a2inv, -1.0, 1.0);
        }
        const double ec = std::clamp((si * (sr >= 0.0 ? 1.0 : -1.0) - sr * (si >= 0.0 ? 1.0 : -1.0)) * invAmp, -1.0, 1.0);
        {
            // Small-angle phasor updates (|x| stays well under 0.1 rad); the exact values come back at the next resync.
            cErrAcc_ += ec * ec; ++cErrN_;
            const double df = cKi_ * ec / period_, dp = cKp_ * ec;
            freq_ += df;
            phase_ += dp;
            {
                const float cs = static_cast<float>(1.0 - 0.5 * df * df), sn = static_cast<float>(-df);
                step_ = {step_.real() * cs - step_.imag() * sn, step_.real() * sn + step_.imag() * cs};
            }
            {
                const float cs = static_cast<float>(1.0 - 0.5 * dp * dp), sn = static_cast<float>(-dp);
                rot_ = {rot_.real() * cs - rot_.imag() * sn, rot_.real() * sn + rot_.imag() * cs};
            }
        }
        tErrAcc_ += et * et; ++tErrN_;
        period_ = freezeTiming_ ? sps_ : std::clamp(period_ + tKi_ * et, periodMin, periodMax);
        lookAhead_ = oqpsk_ ? 0.5 * period_ + 1.0 : 0.0;
        next_ += period_ + (freezeTiming_ ? 0.0 : tKp_ * et * period_);
        sampleTrigger_ = next_ + lookAhead_ + aheadTail_;
        prevSym_ = {sfR, sfI};
        out.symbols.push_back({sfR * static_cast<float>(invAmp), sfI * static_cast<float>(invAmp)}); 
        const double aa = sr * sr, bb = si * si, e2 = aa + bb;
        if (e2 > 0.0) {
            // cos(4 theta) = Re(z^4) / |z|^4, written out: Re(z^4) = (a^2 - b^2)^2 - (2ab)^2
            const double d = aa - bb, x2 = 2.0 * sr * si;
            lock_ += (1.0 / 4000.0) * (-(d * d - x2 * x2) / (e2 * e2) - lock_);
        }
        unlockedSymbols_ = lock_ < 0.03 ? unlockedSymbols_ + 1 : 0;
        if (unlockedSymbols_ > 3000000) {   // one second of symbols without lock
            acquiring_ = true;
            acqBuf_.clear();
            unlockedSymbols_ = 0;
            return;
        }
    }
}

NADIR_FORCEINLINE void QpskDemod::trackOqpsk(float zr, float zi, DPSKResult& out) {
    if (ncoCount_ <= 0) {
        if (!std::isfinite(freq_ + phase_ + period_)) {
            ncoCount_ = 0; freq_ = 0.0; phase_ = 0.0; period_ = sps_; ampAvg_ = 0.0; lock_ = 0.0;
            acquiring_ = true; acqBuf_.clear();
            return;
        }
        phase_ = std::remainder(phase_, 2.0 * kPi);
        rot_ = {static_cast<float>(std::cos(phase_)), static_cast<float>(-std::sin(phase_))};
        step_ = {static_cast<float>(std::cos(freq_)), static_cast<float>(-std::sin(freq_))};
        ncoCount_ = kNcoResync;
    }
    --ncoCount_;
    {
        const float rr = rot_.real(), ri = rot_.imag();
        const float nr = zr * rr - zi * ri, ni = zr * ri + zi * rr;
        zr = nr; zi = ni;
        const float sr = step_.real(), si = step_.imag();
        rot_ = {rr * sr - ri * si, rr * si + ri * sr};
    }
    phase_ += freq_;
    if (NADIR_UNLIKELY(bufLen_ >= kBufCap)) { acquiring_ = true; acqBuf_.clear(); return; }
    bufRe_[bufLen_] = zr;
    bufIm_[bufLen_] = zi;
    ++bufLen_;
    bufEnd_ += 1.0;

    const double periodMin = periodMin_, periodMax = periodMax_;
    while (sampleTrigger_ < bufEnd_) {
        float sfR, sfI, qAtNext;
        mfPair(next_, sfR, qAtNext);
        const float midRe = mfRe(next_ - 0.5 * period_);
        const float midIm = qAtNext;
        sfI = mfIm(next_ + 0.5 * period_);
        const float amp = 0.5f * (std::fabs(sfR) + std::fabs(sfI));
        ampAvg_ = std::max(ampAvg_ <= 0.0f ? amp : ampAvg_ + 0.001f * (amp - ampAvg_), 1e-9f);
        const float invAmp = 1.0f / ampAvg_;
        const float a2inv = std::min(invAmp * invAmp, 1e12f);
        const float et = std::clamp((midRe * (prevSym_.real() - sfR) + midIm * (prevSym_.imag() - sfI)) * a2inv, -1.0f, 1.0f);
        const float ec = std::clamp((sfI * (sfR >= 0.0f ? 1.0f : -1.0f) - sfR * (sfI >= 0.0f ? 1.0f : -1.0f)) * invAmp, -1.0f, 1.0f);
        {
            cErrAcc_ += double(ec) * ec; ++cErrN_;
            const double df = cKi_ * double(ec) / period_, dp = cKp_ * double(ec);
            freq_ += df;
            phase_ += dp;
            {
                const float cs = static_cast<float>(1.0 - 0.5 * df * df), sn = static_cast<float>(-df);
                step_ = {step_.real() * cs - step_.imag() * sn, step_.real() * sn + step_.imag() * cs};
            }
            {
                const float cs = static_cast<float>(1.0 - 0.5 * dp * dp), sn = static_cast<float>(-dp);
                rot_ = {rot_.real() * cs - rot_.imag() * sn, rot_.real() * sn + rot_.imag() * cs};
            }
        }
        tErrAcc_ += double(et) * et; ++tErrN_;
        period_ = freezeTiming_ ? sps_ : std::clamp(period_ + tKi_ * double(et), periodMin, periodMax);
        lookAhead_ = 0.5 * period_ + 1.0;
        next_ += period_ + (freezeTiming_ ? 0.0 : tKp_ * double(et) * period_);
        sampleTrigger_ = next_ + lookAhead_ + aheadTail_;
        prevSym_ = {sfR, sfI};
        out.symbols.push_back({sfR * invAmp, sfI * invAmp});
        const float aa = sfR * sfR, bb = sfI * sfI, e2 = aa + bb;
        if (e2 > 0.0f) {
            const float d = aa - bb, x2 = 2.0f * sfR * sfI;
            lock_ += (1.0 / 4000.0) * (double(-(d * d - x2 * x2) / (e2 * e2)) - lock_);
        }
        unlockedSymbols_ = lock_ < 0.03 ? unlockedSymbols_ + 1 : 0;
        if (unlockedSymbols_ > std::max<long long>(static_cast<long long>(symbolRate_ * 2.0f), 20000)) {
            acquiring_ = true;
            acqBuf_.clear();
            unlockedSymbols_ = 0;
            return;
        }
    }
}
#if defined(NADIR_AVX2_DISPATCH)
template <int TAPS>
NADIR_AVX2_INLINE void QpskDemod::trackOqpskAvx2T(float zr, float zi, DPSKResult& out) {
    if (ncoCount_ <= 0) {
        if (!std::isfinite(freq_ + period_) || !std::isfinite(rot_.real()) || !std::isfinite(rot_.imag())) {
            ncoCount_ = 0; freq_ = 0.0; phase_ = 0.0; period_ = sps_; ampAvg_ = 0.0; lock_ = 0.0;
            rot_ = {1.0f, 0.0f}; step_ = {1.0f, 0.0f};
            acquiring_ = true; acqBuf_.clear();
            return;
        }
        phase_ = std::atan2(-rot_.imag(), rot_.real());
        rot_ = {static_cast<float>(std::cos(phase_)), static_cast<float>(-std::sin(phase_))};
        step_ = {static_cast<float>(std::cos(freq_)), static_cast<float>(-std::sin(freq_))};
        ncoCount_ = kNcoResync;
    }
    --ncoCount_;
    {
        const float rr = rot_.real(), ri = rot_.imag();
        const float nr = zr * rr - zi * ri, ni = zr * ri + zi * rr;
        zr = nr; zi = ni;
        const float sr = step_.real(), si = step_.imag();
        rot_ = {rr * sr - ri * si, rr * si + ri * sr};
    }
    bufRe_[bufLen_] = zr;
    bufIm_[bufLen_] = zi;
    ++bufLen_;
    bufEnd_ += 1.0;

    const double periodMin = periodMin_, periodMax = periodMax_;
    while (sampleTrigger_ < bufEnd_) {
        const long baseL = static_cast<long>(base_);
        constexpr int taps = TAPS;
        const float* polyData = poly_.data();
        const float* reData = bufRe_.data();
        const float* imData = bufIm_.data();
        float sfR, sfI, qAtNext;
        {
            const long long fi = static_cast<long long>(next_);
            const double mu = next_ - static_cast<double>(fi);
            const long first = static_cast<long>(fi) - baseL - half_;
            const int r = static_cast<int>(mu * kPhases + 0.5);
            const float* h = polyData + static_cast<std::size_t>(r) * taps;
            qpskDotPairNAvx2<TAPS>(reData + first, imData + first, h, sfR, qAtNext);
        }
        float midRe;
        {
            const double tmid = next_ - 0.5 * period_;
            const long long fi = static_cast<long long>(tmid);
            const double mu = tmid - static_cast<double>(fi);
            const long first = static_cast<long>(fi) - baseL - half_;
            const int r = static_cast<int>(mu * kPhases + 0.5);
            const float* h = polyData + static_cast<std::size_t>(r) * taps;
            midRe = qpskDotTapsNAvx2<TAPS>(reData + first, h);
        }
        const float midIm = qAtNext;
        {
            const double tlate = next_ + 0.5 * period_;
            const long long fi = static_cast<long long>(tlate);
            const double mu = tlate - static_cast<double>(fi);
            const long first = static_cast<long>(fi) - baseL - half_;
            const int r = static_cast<int>(mu * kPhases + 0.5);
            const float* h = polyData + static_cast<std::size_t>(r) * taps;
            sfI = qpskDotTapsNAvx2<TAPS>(imData + first, h);
        }
        const float amp = 0.5f * (std::fabs(sfR) + std::fabs(sfI));
        ampAvg_ = std::max(ampAvg_ <= 0.0f ? amp : ampAvg_ + 0.001f * (amp - ampAvg_), 1e-9f);
        const float invAmp = 1.0f / ampAvg_;
        const float a2inv = std::min(invAmp * invAmp, 1e12f);
        const float et = std::clamp((midRe * (prevSym_.real() - sfR) + midIm * (prevSym_.imag() - sfI)) * a2inv, -1.0f, 1.0f);
        const float ec = std::clamp((sfI * std::copysign(1.0f, sfR) - sfR * std::copysign(1.0f, sfI)) * invAmp, -1.0f, 1.0f);
        {
            const float invPeriod = 1.0f / static_cast<float>(period_);
            const double df = cKi_ * double(ec * invPeriod), dp = cKp_ * double(ec);
            freq_ += df;
            {
                const float cs = static_cast<float>(1.0 - 0.5 * df * df), sn = static_cast<float>(-df);
                step_ = {step_.real() * cs - step_.imag() * sn, step_.real() * sn + step_.imag() * cs};
            }
            {
                const float cs = static_cast<float>(1.0 - 0.5 * dp * dp), sn = static_cast<float>(-dp);
                rot_ = {rot_.real() * cs - rot_.imag() * sn, rot_.real() * sn + rot_.imag() * cs};
            }
        }
        period_ = freezeTiming_ ? sps_ : std::clamp(period_ + tKi_ * double(et), periodMin, periodMax);
        lookAhead_ = 0.5 * period_ + 1.0;
        next_ += period_ + (freezeTiming_ ? 0.0 : tKp_ * double(et) * period_);
        sampleTrigger_ = next_ + lookAhead_ + aheadTail_;
        prevSym_ = {sfR, sfI};
        out.symbols.push_back({sfR * invAmp, sfI * invAmp});
        if ((++lockSkip_ & 3u) == 0) {
            const float aa = sfR * sfR, bb = sfI * sfI, e2 = aa + bb;
            if (e2 > 0.0f) {
                const float d = aa - bb, x2 = 2.0f * sfR * sfI;
                lock_ += (4.0f / 4000.0f) * (-(d * d - x2 * x2) / (e2 * e2) - lock_);
            }
        }
        unlockedSymbols_ = lock_ < 0.03f ? unlockedSymbols_ + 1 : 0;
        if (unlockedSymbols_ > std::max<long long>(static_cast<long long>(symbolRate_ * 2.0f), 20000)) {
            acquiring_ = true;
            acqBuf_.clear();
            unlockedSymbols_ = 0;
            return;
        }
    }
}


template <int TAPS>
NADIR_AVX2_TARGET inline DPSKResult QpskDemod::processFastOqpskAvx2T(const std::complex<float>* data, std::size_t count) {
    DPSKResult out;
    if (count == 0) return out;
    if (!configured_) configure(inRate_, symbolRate_, alpha_, cBw_, tBw_);
    const double minP = periodMin_ > 0.0 ? periodMin_ : (sps_ * 0.99);
    const std::size_t maxSyms = static_cast<std::size_t>(double(count + acqLength_) / minP) + 64;
    if (fastOut_.size() < maxSyms) fastOut_.resize(maxSyms);
    std::complex<float>* rawDst = fastOut_.data();
    std::size_t rawN = 0;
    size_t idx = 0;
    const float* __restrict__ polyData = poly_.data();
    float* __restrict__ reData = bufRe_.data();
    float* __restrict__ imData = bufIm_.data();
    const double cKp = cKp_, cKi = cKi_, tKp = tKp_, tKi = tKi_;
    const double lSps = sps_;
    const double lAheadTail = aheadTail_;
    const int lHalf = half_;
    const double lPeriodMin = periodMin_, lPeriodMax = periodMax_;
    constexpr int taps = TAPS;
    bool steadyInit = false;
    std::complex<float> lrot{1.0f, 0.0f}, lstep{1.0f, 0.0f};
    double lfreq = 0.0, lperiod = 1.0, lnext = 0.0, llook = 0.0, ltrigger = 0.0, lbufEnd = 0.0;
    float lampAvg = 0.0f, llock = 0.0f, lpower = 1.0f, lagcScale = 1.0f;
    int lagcCount = 8, lnco = 0;
    unsigned llockSkip = 0;
    long long lunlocked = 0;
    std::complex<float> lprev{0.0f, 0.0f};
    size_t lbufLen = 0;
    bool reacquire = false;

    while (idx < count) {
        const size_t chunk = std::min<size_t>(count - idx, static_cast<size_t>(4096 - (pruneCount_ & 4095)));
        const size_t chunkEnd = idx + chunk;
        if (acquiring_) {
            steadyInit = false;
            reacquire = false;
            for (; idx < chunkEnd && acquiring_; ++idx) {
                const auto& x = data[idx];
                float zr = x.real(), zi = x.imag();
                power_ += 0.0005f * (zr * zr + zi * zi - power_);
                if (--agcCount_ <= 0) { agcScale_ = 1.0f / std::sqrt(std::max(power_, 1e-20f)); agcCount_ = 8; }
                zr *= agcScale_; zi *= agcScale_;
                acqBuf_.push_back({zr, zi});
                if (acqBuf_.size() < acqLength_) continue;
                acquire();
                acquiring_ = false;
                std::vector<std::complex<float>> held;
                held.swap(acqBuf_);
                int heldCount = 0;
                for (const auto& h : held) {
                    trackOqpsk(h.real(), h.imag(), out);
                    if ((++heldCount & 4095) == 0) pruneBuf();
                }
                if (!out.symbols.empty()) {
                    const std::size_t hn = out.symbols.size();
                    if (rawN + hn > fastOut_.size()) {
                        fastOut_.resize(rawN + hn + 1024);
                        rawDst = fastOut_.data();
                    }
                    std::memcpy(static_cast<void *>(rawDst + rawN), static_cast<const void *>(out.symbols.data()),
                                hn * sizeof(std::complex<float>));
                    rawN += hn;
                    out.symbols.clear();
                }
            }
        }
        const long chunkBase = acquiring_ ? 0L : static_cast<long>(base_);
        if (!acquiring_ && !steadyInit) {
            lrot = rot_; lstep = step_;
            lfreq = freq_; lperiod = period_; lnext = next_; llook = lookAhead_;
            ltrigger = sampleTrigger_; lbufEnd = bufEnd_;
            lampAvg = ampAvg_; llock = lock_; lpower = power_; lagcScale = agcScale_;
            lagcCount = agcCount_; lnco = ncoCount_; llockSkip = lockSkip_; lunlocked = unlockedSymbols_;
            lprev = prevSym_; lbufLen = bufLen_;
            reacquire = false;
            steadyInit = true;
        }
        if (steadyInit) {
            while (idx < chunkEnd) {
                const auto& x = data[idx];
                float zr = x.real(), zi = x.imag();
                lpower += 0.0005f * (zr * zr + zi * zi - lpower);
                if (--lagcCount <= 0) { lagcScale = 1.0f / std::sqrt(std::max(lpower, 1e-20f)); lagcCount = 8; }
                zr *= lagcScale; zi *= lagcScale;
                if (lnco <= 0) {
                    rot_ = lrot; step_ = lstep; freq_ = lfreq; period_ = lperiod;
                    ncoCount_ = lnco; ampAvg_ = lampAvg; lock_ = llock;
                    if (!std::isfinite(freq_ + period_) || !std::isfinite(rot_.real()) || !std::isfinite(rot_.imag())) {
                        ncoCount_ = 0; freq_ = 0.0; phase_ = 0.0; period_ = lSps; ampAvg_ = 0.0; lock_ = 0.0;
                        rot_ = {1.0f, 0.0f}; step_ = {1.0f, 0.0f};
                        acquiring_ = true; acqBuf_.clear();
                        ++idx;
                        reacquire = true;
                        break;
                    }
                    phase_ = std::atan2(-rot_.imag(), rot_.real());
                    rot_ = {static_cast<float>(std::cos(phase_)), static_cast<float>(-std::sin(phase_))};
                    step_ = {static_cast<float>(std::cos(freq_)), static_cast<float>(-std::sin(freq_))};
                    ncoCount_ = kNcoResync;
                    lrot = rot_; lstep = step_; lnco = ncoCount_;
                }
                --lnco;
                {
                    const float rr = lrot.real(), ri = lrot.imag();
                    const float nr = zr * rr - zi * ri, ni = zr * ri + zi * rr;
                    zr = nr; zi = ni;
                    const float sr = lstep.real(), si = lstep.imag();
                    lrot = {rr * sr - ri * si, rr * si + ri * sr};
                }
                reData[lbufLen] = zr;
                imData[lbufLen] = zi;
                ++lbufLen;
                lbufEnd += 1.0;
                ++idx;
                while (ltrigger < lbufEnd) {
                    const long baseL = chunkBase;
                    float sfR = 0.0f, sfI = 0.0f, qAtNext = 0.0f, midRe = 0.0f;
                    if constexpr (TAPS % 8 == 0) {
                        long first0, first1, first2;
                        const float *h0, *h1, *h2;
                        {
                            const double ft = std::floor(lnext);
                            const double mu = lnext - ft;
                            first0 = static_cast<long>(ft) - baseL - lHalf;
                            const int r = static_cast<int>(mu * kPhases + 0.5);
                            h0 = polyData + static_cast<std::size_t>(r) * taps;
                        }
                        {
                            const double tmid = lnext - 0.5 * lperiod;
                            const double ft = std::floor(tmid);
                            const double mu = tmid - ft;
                            first1 = static_cast<long>(ft) - baseL - lHalf;
                            const int r = static_cast<int>(mu * kPhases + 0.5);
                            h1 = polyData + static_cast<std::size_t>(r) * taps;
                        }
                        {
                            const double tlate = lnext + 0.5 * lperiod;
                            const double ft = std::floor(tlate);
                            const double mu = tlate - ft;
                            first2 = static_cast<long>(ft) - baseL - lHalf;
                            const int r = static_cast<int>(mu * kPhases + 0.5);
                            h2 = polyData + static_cast<std::size_t>(r) * taps;
                        }
                        __m256 vr, viq, vm, vl;
                        qpskDotPairVecNAvx2<TAPS>(reData + first0, imData + first0, h0, vr, viq);
                        vm = qpskDotTapsVecNAvx2<TAPS>(reData + first1, h1);
                        vl = qpskDotTapsVecNAvx2<TAPS>(imData + first2, h2);
                        qpskHsum4(vr, viq, vm, vl, sfR, qAtNext, midRe, sfI);
                    } else {
                    sfR = sfI = qAtNext = 0.0f;
                    {
                        const double ft = std::floor(lnext);
                        const double mu = lnext - ft;
                        const long first = static_cast<long>(ft) - baseL - lHalf;
                        const int r = static_cast<int>(mu * kPhases + 0.5);
                        const float* h = polyData + static_cast<std::size_t>(r) * taps;
                        qpskDotPairNAvx2<TAPS>(reData + first, imData + first, h, sfR, qAtNext);
                    }
                    midRe = 0.0f;
                    {
                        const double tmid = lnext - 0.5 * lperiod;
                        const double ft = std::floor(tmid);
                        const double mu = tmid - ft;
                        const long first = static_cast<long>(ft) - baseL - lHalf;
                        const int r = static_cast<int>(mu * kPhases + 0.5);
                        const float* h = polyData + static_cast<std::size_t>(r) * taps;
                        midRe = qpskDotTapsNAvx2<TAPS>(reData + first, h);
                    }
                    {
                        const double tlate = lnext + 0.5 * lperiod;
                        const double ft = std::floor(tlate);
                        const double mu = tlate - ft;
                        const long first = static_cast<long>(ft) - baseL - lHalf;
                        const int r = static_cast<int>(mu * kPhases + 0.5);
                        const float* h = polyData + static_cast<std::size_t>(r) * taps;
                        sfI = qpskDotTapsNAvx2<TAPS>(imData + first, h);
                    }
                    }
                    const float midIm = qAtNext;
                    const float amp = 0.5f * (std::fabs(sfR) + std::fabs(sfI));
                    lampAvg = std::max(lampAvg <= 0.0f ? amp : lampAvg + 0.001f * (amp - lampAvg), 1e-9f);
                    const float invAmp = 1.0f / lampAvg;
                    const float a2inv = std::min(invAmp * invAmp, 1e12f);
                    const float et = std::clamp((midRe * (lprev.real() - sfR) + midIm * (lprev.imag() - sfI)) * a2inv, -1.0f, 1.0f);
                    const float ec = std::clamp((sfI * std::copysign(1.0f, sfR) - sfR * std::copysign(1.0f, sfI)) * invAmp, -1.0f, 1.0f);
                    {
                        const float invPeriod = 1.0f / static_cast<float>(lperiod);
                        const double df = cKi * double(ec * invPeriod), dp = cKp * double(ec);
                        lfreq += df;
                        {
                            const float cs = static_cast<float>(1.0 - 0.5 * df * df), sn = static_cast<float>(-df);
                            lstep = {lstep.real() * cs - lstep.imag() * sn, lstep.real() * sn + lstep.imag() * cs};
                        }
                        {
                            const float cs = static_cast<float>(1.0 - 0.5 * dp * dp), sn = static_cast<float>(-dp);
                            lrot = {lrot.real() * cs - lrot.imag() * sn, lrot.real() * sn + lrot.imag() * cs};
                        }
                    }
                    lperiod = std::clamp(lperiod + tKi * double(et), lPeriodMin, lPeriodMax);
                    llook = 0.5 * lperiod + 1.0;
                    lnext += lperiod + tKp * double(et) * lperiod;
                    ltrigger = lnext + llook + lAheadTail;
                    lprev = {sfR, sfI};
                    rawDst[rawN++] = {sfR * invAmp, sfI * invAmp};
                    if ((++llockSkip & 63u) == 0) {
                        const float aa = sfR * sfR, bb = sfI * sfI, e2 = aa + bb;
                        if (e2 > 0.0f) {
                            const float d = aa - bb, x2 = 2.0f * sfR * sfI;
                            llock += (64.0f / 4000.0f) * (-(d * d - x2 * x2) / (e2 * e2) - llock);
                        }
                        lunlocked = llock < 0.03f ? lunlocked + 64 : 0;
                        if (lunlocked > std::max<long long>(static_cast<long long>(symbolRate_ * 2.0f), 20000)) {
                            acquiring_ = true;
                            acqBuf_.clear();
                            lunlocked = 0;
                            reacquire = true;
                            break;
                        }
                    }
                }
                if (reacquire) break;
            }
        }
        if (steadyInit) {
            rot_ = lrot; step_ = lstep; freq_ = lfreq; period_ = lperiod; next_ = lnext;
            lookAhead_ = llook; sampleTrigger_ = ltrigger; bufEnd_ = lbufEnd; bufLen_ = lbufLen;
            ampAvg_ = lampAvg; lock_ = llock; prevSym_ = lprev; lockSkip_ = llockSkip;
            unlockedSymbols_ = lunlocked; power_ = lpower; agcScale_ = lagcScale; agcCount_ = lagcCount;
            ncoCount_ = lnco;
        }
        pruneCount_ += chunk;
        if ((pruneCount_ & 4095) == 0) { pruneCount_ = 0; pruneBuf(); }
        if (steadyInit && !reacquire) {
            lbufLen = bufLen_;
            lbufEnd = bufEnd_;
        }
        if (reacquire) { steadyInit = false; if (idx >= chunkEnd) {} }
    }
    if (!out.symbols.empty()) {
        const std::size_t hn = out.symbols.size();
        if (rawN + hn > fastOut_.size()) { fastOut_.resize(rawN + hn + 1024); rawDst = fastOut_.data(); }
        std::memcpy(static_cast<void *>(rawDst + rawN), static_cast<const void *>(out.symbols.data()),
                    hn * sizeof(std::complex<float>));
        rawN += hn;
        out.symbols.clear();
    }
    out.symbolsView = fastOut_.data();
    out.symbolsViewCount = rawN;
    out.carrierOffsetHz = carrierOffsetHz();
    out.timingQuality = static_cast<float>(std::clamp(1.0 - std::fabs(period_ - sps_) / sps_ * 20.0, 0.0, 1.0));
    return out;
}

NADIR_AVX2_TARGET inline DPSKResult QpskDemod::processFastQpskAvx2(const std::complex<float>* data, std::size_t count) {
    DPSKResult out;
    if (count == 0) return out;
    if (!configured_) configure(inRate_, symbolRate_, alpha_, cBw_, tBw_);
    const double minP = periodMin_ > 0.0 ? periodMin_ : (sps_ * 0.99);
    const std::size_t maxSyms = static_cast<std::size_t>(double(count + acqLength_) / minP) + 64;
    if (fastOut_.size() < maxSyms) fastOut_.resize(maxSyms);
    std::complex<float>* rawDst = fastOut_.data();
    std::size_t rawN = 0;
    size_t idx = 0;
    const float* __restrict__ polyData = poly_.data();
    float* __restrict__ reData = bufRe_.data();
    float* __restrict__ imData = bufIm_.data();
    const double cKp = cKp_, cKi = cKi_, tKp = tKp_, tKi = tKi_;
    const double lSps = sps_;
    const double lAheadTail = aheadTail_;
    const int lHalf = half_;
    const int taps = mfTaps_;
    const double lPeriodMin = periodMin_, lPeriodMax = periodMax_;
    bool steadyInit = false;
    std::complex<float> lrot{1.0f, 0.0f}, lstep{1.0f, 0.0f};
    double lfreq = 0.0, lperiod = 1.0, lnext = 0.0, ltrigger = 0.0, lbufEnd = 0.0;
    float lampAvg = 0.0f, llock = 0.0f, lpower = 1.0f, lagcScale = 1.0f;
    int lagcCount = 8, lnco = 0;
    long long lunlocked = 0;
    std::complex<float> lprev{0.0f, 0.0f};
    size_t lbufLen = 0;
    bool reacquire = false;

    while (idx < count) {
        const size_t chunk = std::min<size_t>(count - idx, static_cast<size_t>(4096 - (pruneCount_ & 4095)));
        const size_t chunkEnd = idx + chunk;
        if (acquiring_) {
            steadyInit = false;
            reacquire = false;
            for (; idx < chunkEnd && acquiring_; ++idx) {
                const auto& x = data[idx];
                float zr = x.real(), zi = x.imag();
                power_ += 0.0005f * (zr * zr + zi * zi - power_);
                if (--agcCount_ <= 0) { agcScale_ = 1.0f / std::sqrt(std::max(power_, 1e-20f)); agcCount_ = 8; }
                zr *= agcScale_; zi *= agcScale_;
                acqBuf_.push_back({zr, zi});
                if (acqBuf_.size() < acqLength_) continue;
                acquire();
                acquiring_ = false;
                std::vector<std::complex<float>> held;
                held.swap(acqBuf_);
                int heldCount = 0;
                for (const auto& h : held) {
                    track(h.real(), h.imag(), out);
                    if ((++heldCount & 4095) == 0) pruneBuf();
                }
                if (!out.symbols.empty()) {
                    const std::size_t hn = out.symbols.size();
                    if (rawN + hn > fastOut_.size()) {
                        fastOut_.resize(rawN + hn + 1024);
                        rawDst = fastOut_.data();
                    }
                    std::memcpy(static_cast<void *>(rawDst + rawN), static_cast<const void *>(out.symbols.data()),
                                hn * sizeof(std::complex<float>));
                    rawN += hn;
                    out.symbols.clear();
                }
            }
        }
        const long chunkBase = acquiring_ ? 0L : static_cast<long>(base_);
        if (!acquiring_ && !steadyInit) {
            lrot = rot_; lstep = step_;
            lfreq = freq_; lperiod = period_; lnext = next_; ltrigger = sampleTrigger_; lbufEnd = bufEnd_;
            lampAvg = ampAvg_; llock = lock_; lpower = power_; lagcScale = agcScale_;
            lagcCount = agcCount_; lnco = ncoCount_; lunlocked = unlockedSymbols_;
            lprev = prevSym_; lbufLen = bufLen_;
            reacquire = false;
            steadyInit = true;
        }
        if (steadyInit) {
            while (idx < chunkEnd) {
                const auto& x = data[idx];
                float zr = x.real(), zi = x.imag();
                lpower += 0.0005f * (zr * zr + zi * zi - lpower);
                if (--lagcCount <= 0) { lagcScale = 1.0f / std::sqrt(std::max(lpower, 1e-20f)); lagcCount = 8; }
                zr *= lagcScale; zi *= lagcScale;
                if (lnco <= 0) {
                    rot_ = lrot; step_ = lstep; freq_ = lfreq; period_ = lperiod;
                    ncoCount_ = lnco; ampAvg_ = lampAvg; lock_ = llock;
                    if (!std::isfinite(freq_ + period_) || !std::isfinite(rot_.real()) || !std::isfinite(rot_.imag())) {
                        ncoCount_ = 0; freq_ = 0.0; phase_ = 0.0; period_ = lSps; ampAvg_ = 0.0; lock_ = 0.0;
                        rot_ = {1.0f, 0.0f}; step_ = {1.0f, 0.0f};
                        acquiring_ = true; acqBuf_.clear();
                        ++idx;
                        reacquire = true;
                        break;
                    }
                    phase_ = std::atan2(-rot_.imag(), rot_.real());
                    rot_ = {static_cast<float>(std::cos(phase_)), static_cast<float>(-std::sin(phase_))};
                    step_ = {static_cast<float>(std::cos(freq_)), static_cast<float>(-std::sin(freq_))};
                    ncoCount_ = kNcoResync;
                    lrot = rot_; lstep = step_; lnco = ncoCount_;
                }
                --lnco;
                {
                    const float rr = lrot.real(), ri = lrot.imag();
                    const float nr = zr * rr - zi * ri, ni = zr * ri + zi * rr;
                    zr = nr; zi = ni;
                    const float sr = lstep.real(), si = lstep.imag();
                    lrot = {rr * sr - ri * si, rr * si + ri * sr};
                }
                reData[lbufLen] = zr;
                imData[lbufLen] = zi;
                ++lbufLen;
                lbufEnd += 1.0;
                ++idx;
                while (ltrigger < lbufEnd) {
                    const long baseL = chunkBase;
                    float sfR, sfI, midRe, midIm;
                    {
                        const double ft = std::floor(lnext);
                        const double mu = lnext - ft;
                        const long first = static_cast<long>(ft) - baseL - lHalf;
                        const int r = static_cast<int>(mu * kPhases + 0.5);
                        const float* h = polyData + static_cast<std::size_t>(r) * taps;
                        qpskDotPairAvx2(reData + first, imData + first, h, taps, sfR, sfI);
                    }
                    {
                        const double tmid = lnext - 0.5 * lperiod;
                        const double ft = std::floor(tmid);
                        const double mu = tmid - ft;
                        const long first = static_cast<long>(ft) - baseL - lHalf;
                        const int r = static_cast<int>(mu * kPhases + 0.5);
                        const float* h = polyData + static_cast<std::size_t>(r) * taps;
                        qpskDotPairAvx2(reData + first, imData + first, h, taps, midRe, midIm);
                    }
                    const float amp = 0.5f * (std::fabs(sfR) + std::fabs(sfI));
                    lampAvg = std::max(lampAvg <= 0.0f ? amp : lampAvg + 0.001f * (amp - lampAvg), 1e-9f);
                    const float invAmp = 1.0f / lampAvg;
                    const float a2inv = std::min(invAmp * invAmp, 1e12f);
                    const float et = std::clamp((midRe * (lprev.real() - sfR) + midIm * (lprev.imag() - sfI)) * a2inv, -1.0f, 1.0f);
                    const float ec = std::clamp((sfI * (sfR >= 0.0f ? 1.0f : -1.0f) - sfR * (sfI >= 0.0f ? 1.0f : -1.0f)) * invAmp, -1.0f, 1.0f);
                    {
                        const float invPeriod = 1.0f / static_cast<float>(lperiod);
                        const double df = cKi * double(ec * invPeriod), dp = cKp * double(ec);
                        lfreq += df;
                        {
                            const float cs = static_cast<float>(1.0 - 0.5 * df * df), sn = static_cast<float>(-df);
                            lstep = {lstep.real() * cs - lstep.imag() * sn, lstep.real() * sn + lstep.imag() * cs};
                        }
                        {
                            const float cs = static_cast<float>(1.0 - 0.5 * dp * dp), sn = static_cast<float>(-dp);
                            lrot = {lrot.real() * cs - lrot.imag() * sn, lrot.real() * sn + lrot.imag() * cs};
                        }
                    }
                    lperiod = std::clamp(lperiod + tKi * double(et), lPeriodMin, lPeriodMax);
                    lnext += lperiod + tKp * double(et) * lperiod;
                    ltrigger = lnext + lAheadTail;
                    lprev = {sfR, sfI};
                    rawDst[rawN++] = {sfR * invAmp, sfI * invAmp};
                    const float aa = sfR * sfR, bb = sfI * sfI, e2 = aa + bb;
                    if (e2 > 0.0f) {
                        const float d = aa - bb, x2 = 2.0f * sfR * sfI;
                        llock += (1.0f / 4000.0f) * (-(d * d - x2 * x2) / (e2 * e2) - llock);
                    }
                    lunlocked = llock < 0.03f ? lunlocked + 1 : 0;
                    if (lunlocked > 3000000) {
                        acquiring_ = true;
                        acqBuf_.clear();
                        lunlocked = 0;
                        reacquire = true;
                        break;
                    }
                }
                if (reacquire) break;
            }
        }
        if (steadyInit) {
            rot_ = lrot; step_ = lstep; freq_ = lfreq; period_ = lperiod; next_ = lnext;
            sampleTrigger_ = ltrigger; bufEnd_ = lbufEnd; bufLen_ = lbufLen;
            ampAvg_ = lampAvg; lock_ = llock; prevSym_ = lprev;
            unlockedSymbols_ = lunlocked; power_ = lpower; agcScale_ = lagcScale; agcCount_ = lagcCount;
            ncoCount_ = lnco;
        }
        pruneCount_ += chunk;
        if ((pruneCount_ & 4095) == 0) { pruneCount_ = 0; pruneBuf(); }
        if (steadyInit && !reacquire) {
            lbufLen = bufLen_;
            lbufEnd = bufEnd_;
        }
        if (reacquire) { steadyInit = false; }
    }
    if (!out.symbols.empty()) {
        const std::size_t hn = out.symbols.size();
        if (rawN + hn > fastOut_.size()) { fastOut_.resize(rawN + hn + 1024); rawDst = fastOut_.data(); }
        std::memcpy(static_cast<void *>(rawDst + rawN), static_cast<const void *>(out.symbols.data()),
                    hn * sizeof(std::complex<float>));
        rawN += hn;
        out.symbols.clear();
    }
    out.symbolsView = fastOut_.data();
    out.symbolsViewCount = rawN;
    out.carrierOffsetHz = carrierOffsetHz();
    out.timingQuality = static_cast<float>(std::clamp(1.0 - std::fabs(period_ - sps_) / sps_ * 20.0, 0.0, 1.0));
    return out;
}

NADIR_AVX2_TARGET inline DPSKResult QpskDemod::processFastOqpskAvx2(const std::complex<float>* data, std::size_t count) {
    switch (mfTaps_) {
    case 14: return processFastOqpskAvx2T<14>(data, count);
    case 16: return processFastOqpskAvx2T<16>(data, count);
    case 18: return processFastOqpskAvx2T<18>(data, count);
    case 20: return processFastOqpskAvx2T<20>(data, count);
    case 22: return processFastOqpskAvx2T<22>(data, count);
    case 24: return processFastOqpskAvx2T<24>(data, count);
    case 26: return processFastOqpskAvx2T<26>(data, count);
    case 30: return processFastOqpskAvx2T<30>(data, count);
    case 32: return processFastOqpskAvx2T<32>(data, count);
    case 34: return processFastOqpskAvx2T<34>(data, count);
    default: return processFastOqpskAvx2T<24>(data, count);
    }
}
#endif


inline DPSKResult differentialDpsk660k(const std::vector<std::complex<float>>& iq,
                                 float sampleRate, float bitRate, int polarity,
                                 uint8_t* nrzmLastBit) {
    DPSKResult out;
    if (iq.empty()) return out;

    PskDemod demod(sampleRate, bitRate);
    out = demod.process(iq);
    if (out.symbols.empty()) return out;

    const uint8_t prevStart = nrzmLastBit ? *nrzmLastBit : 0u;
    uint8_t prev = prevStart;
    out.bits.reserve(out.symbols.size());
    for (std::size_t i = 0; i < out.symbols.size(); ++i) {
        uint8_t hard = out.symbols[i].real() < 0.0f ? 1u : 0u;
        if (polarity) hard ^= 1u;
        out.bits.push_back(static_cast<uint8_t>(hard ^ prev));
        prev = hard;
    }
    if (nrzmLastBit) *nrzmLastBit = prev;
    return out;
}

}
