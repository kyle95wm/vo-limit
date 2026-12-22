#pragma once

// VOLimit engine:
//
//   input -> match gain (0 to +6 dB) -> true-peak limiter -> output
//
// The limiter's threshold and ceiling are the same number, so nothing is ever
// pushed up to meet the ceiling. The matcher compares the K-weighted loudness of
// the input with that of the output and puts back what limiting took away. Its
// gain sits *before* the limiter, so it can never lift a peak over the ceiling.
//
// Everything here is allocation-free after prepare() and runs on the audio thread.

#include <juce_core/juce_core.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace volimit
{
inline double powToDb (double p) noexcept { return 10.0 * std::log10 (std::max (p, 1.0e-30)); }
inline float dbToGain (float db) noexcept { return std::pow (10.0f, db / 20.0f); }
inline float gainToDb (float g) noexcept { return 20.0f * std::log10 (std::max (g, 1.0e-30f)); }
inline double lufsToPow (double lufs) noexcept { return std::pow (10.0, (lufs + 0.691) / 10.0); }

constexpr int kMaxChannels = 2;
constexpr float kCeilingMinDb = -24.0f, kCeilingMaxDb = 0.0f, kCeilingDefaultDb = -6.0f;
constexpr float kCeilingMarginDb = 0.12f;    // internal safety: covers even noise right up to Nyquist
constexpr float kMatchMaxDb = 6.0f;


// ITU-R BS.1770 K-weighting: high shelf + high pass. Coefficients by the
// libebur128 formulation (exact at 48 kHz, adapted to other sample rates).
struct Biquad
{
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;

    void reset() noexcept { z1 = z2 = 0; }

    double process (double x) noexcept
    {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

struct KWeighting
{
    Biquad shelf, hp;

    void prepare (double sr) noexcept
    {
        {
            const double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196;
            const double K = std::tan (juce::MathConstants<double>::pi * f0 / sr);
            const double Vh = std::pow (10.0, G / 20.0), Vb = std::pow (Vh, 0.4996667741545416);
            const double a0 = 1.0 + K / Q + K * K;
            shelf.b0 = (Vh + Vb * K / Q + K * K) / a0;
            shelf.b1 = 2.0 * (K * K - Vh) / a0;
            shelf.b2 = (Vh - Vb * K / Q + K * K) / a0;
            shelf.a1 = 2.0 * (K * K - 1.0) / a0;
            shelf.a2 = (1.0 - K / Q + K * K) / a0;
        }
        {
            const double f0 = 38.13547087602444, Q = 0.5003270373238773;
            const double K = std::tan (juce::MathConstants<double>::pi * f0 / sr);
            const double a0 = 1.0 + K / Q + K * K;
            hp.b0 = 1.0; hp.b1 = -2.0; hp.b2 = 1.0;
            hp.a1 = 2.0 * (K * K - 1.0) / a0;
            hp.a2 = (1.0 - K / Q + K * K) / a0;
        }
        reset();
    }
    void reset() noexcept { shelf.reset(); hp.reset(); }
    double process (double x) noexcept { return hp.process (shelf.process (x)); }
};

// -----------------------------------------------------------------------------
// Windowed-sinc interpolator for true-peak detection.
// Push one sample at a time; it reports the largest |value| on [n0, n0 + 1), L
// points per sample, where n0 lags the newest sample by `delay` (= Taps / 2).
// Phase 0 is the sample itself, so the result is never below the sample peak.
// -----------------------------------------------------------------------------
template <int L, int Taps>
class TruePeakInterpolator
{
public:
    static constexpr int delay = Taps / 2;

    TruePeakInterpolator()
    {
        // tap i covers sample n0 + (i - (Taps/2 - 1)), i.e. offsets -(Taps/2-1) .. Taps/2
        const double beta = 4.0;
        const double i0b = bessel0 (beta);
        for (int p = 0; p < L; ++p)
            for (int i = 0; i < Taps; ++i)
            {
                const double off = (double) (i - (Taps / 2 - 1));
                const double t = (double) p / L - off;            // distance from that sample
                const double sinc = std::abs (t) < 1.0e-12 ? 1.0 : std::sin (juce::MathConstants<double>::pi * t) / (juce::MathConstants<double>::pi * t);
                const double r = t / (Taps / 2.0);
                const double w = std::abs (r) >= 1.0 ? 0.0 : bessel0 (beta * std::sqrt (1.0 - r * r)) / i0b;
                coef[(size_t) i][(size_t) p] = (float) (sinc * w);
            }
        reset();
    }

    void reset() noexcept { hist.fill (0.0f); pos = 0; }

    // Pushes the newest sample. Returns max |x(t)| for t in [n0, n0 + 1).
    float push (float x) noexcept
    {
        hist[(size_t) pos] = x;
        hist[(size_t) (pos + Taps)] = x;   // mirrored so a window never wraps
        pos = (pos + 1) % Taps;
        const float* w = &hist[(size_t) pos];
        float acc[(size_t) L] {};
        for (int i = 0; i < Taps; ++i)          // all phases together, so the compiler can vectorise it
            for (int p = 0; p < L; ++p)
                acc[p] += coef[(size_t) i][(size_t) p] * w[i];
        float peak = 0.0f;
        for (float a : acc)
            peak = std::max (peak, std::abs (a));
        return peak;
    }

    // The sample at n0 (the one the last push() result starts at).
    float delayedSample() const noexcept { return hist[(size_t) (pos + Taps / 2 - 1)]; }

private:
    static double bessel0 (double x) noexcept
    {
        double sum = 1.0, term = 1.0;
        for (int k = 1; k < 30; ++k)
        {
            term *= (x / (2.0 * k)) * (x / (2.0 * k));
            sum += term;
        }
        return sum;
    }

    std::array<std::array<float, (size_t) L>, (size_t) Taps> coef {};   // [tap][phase]
    std::array<float, (size_t) Taps * 2> hist {};
    int pos = 0;
};

// -----------------------------------------------------------------------------
// Channel-linked true-peak brickwall limiter with a variable ceiling.
// Gain: min-hold over the lookahead window, automatic release, then a box filter
// of the same length, so the gain has fully ramped down before a peak arrives.
//
// Automatic release: the gain recovers quickly, but only as far as a slow
// average of the recent reduction. A single peak barely moves that average, so
// it's over at once; sustained limiting pulls it down, so the gain then
// recovers slowly instead of fluttering between syllables.
// -----------------------------------------------------------------------------
class TruePeakLimiter
{
public:
    using Interp = TruePeakInterpolator<8, 96>;   // long, so peaks right up to Nyquist count

    void prepare (double sr, int numChannels)
    {
        channels = std::min (numChannels, kMaxChannels);
        window = std::max (2, (int) std::round (0.0018 * sr));
        auto coefFor = [sr] (double seconds) { return std::exp (-1.0 / (seconds * sr)); };
        fastRelease = coefFor (0.050);
        slowAttack  = coefFor (0.300);
        slowRelease = coefFor (0.700);
        required.assign ((size_t) window, 1.0f);
        smoothed.assign ((size_t) window, 1.0);
        ceilings.assign ((size_t) window, 1.0f);
        for (auto& d : delay) d.assign ((size_t) window, 0.0f);
        reset();
    }

    void reset() noexcept
    {
        for (auto& i : interp) i.reset();
        std::fill (required.begin(), required.end(), 1.0f);
        std::fill (smoothed.begin(), smoothed.end(), 1.0);
        std::fill (ceilings.begin(), ceilings.end(), 1.0f);
        for (auto& d : delay) std::fill (d.begin(), d.end(), 0.0f);
        pos = 0; releaseGain = slowGain = 1.0; gainOut = lowest = 1.0f; boxSum = (double) window; prevInterval = 0.0f;
    }

    int getLatency() const noexcept { return Interp::delay + window - 1; }

    void processFrame (float* frame, int numCh, float ceiling) noexcept
    {
        numCh = std::min (numCh, channels);
        float interval = 0.0f;
        float x0[kMaxChannels] {};
        for (int ch = 0; ch < numCh; ++ch)
        {
            interval = std::max (interval, interp[ch].push (frame[ch]));
            x0[ch] = interp[ch].delayedSample();
        }
        const float peak = std::max (interval, prevInterval);  // inter-sample peaks either side of x0
        prevInterval = interval;

        const float need = peak > ceiling ? ceiling / peak : 1.0f;
        const float leaving = required[(size_t) pos];
        required[(size_t) pos] = need;
        ceilings[(size_t) pos] = ceiling;

        // Lowest gain needed in the window; only searched when the lowest one leaves it.
        if (need <= lowest)
            lowest = need;
        else if (leaving <= lowest)
            lowest = *std::min_element (required.begin(), required.end());
        const double held = lowest;

        slowGain = held + (held < slowGain ? slowAttack : slowRelease) * (slowGain - held);
        if (slowGain > 0.99999) slowGain = 1.0;

        const double target = std::min (held, slowGain);
        if (held < releaseGain)        releaseGain = held;
        else if (target > releaseGain) releaseGain = target + fastRelease * (releaseGain - target);
        if (releaseGain > 0.99999)    releaseGain = held;    // fully recovered: exactly unity again

        boxSum += releaseGain - smoothed[(size_t) pos];
        smoothed[(size_t) pos] = releaseGain;
        gainOut = std::min (1.0f, (float) (boxSum / (double) window));

        const int readPos = (pos + 1) % window;
        const float limit = ceilings[(size_t) readPos];       // the ceiling this sample was limited to
        for (int ch = 0; ch < numCh; ++ch)
        {
            auto& d = delay[(size_t) ch];
            d[(size_t) pos] = x0[ch];
            frame[ch] = juce::jlimit (-limit, limit, d[(size_t) readPos] * gainOut); // safety only
        }
        pos = readPos;
    }

    float getReductionDb() const noexcept { return std::max (0.0f, -gainToDb (gainOut)); }

private:
    Interp interp[kMaxChannels];
    int channels = 2, window = 2, pos = 0;
    // double: slow releases stall short of unity in single precision
    double fastRelease = 0.0, slowAttack = 0.0, slowRelease = 0.0;
    double releaseGain = 1.0, slowGain = 1.0, boxSum = 2.0;
    float gainOut = 1.0f, prevInterval = 0.0f, lowest = 1.0f;
    std::vector<float> required, ceilings;
    std::vector<double> smoothed;
    std::vector<float> delay[kMaxChannels];
};

// -----------------------------------------------------------------------------
// Finds the gain that makes the output as loud as the input.
//
// Input and output are compared over the *same* 400 ms K-weighted blocks (every
// 100 ms), gated on the input (-70 LUFS absolute, -10 LU relative to the running
// mean) so pauses don't count. Each block nudges the gain by its power
// difference relative to the mean power, so the gain settles where the average
// output power equals the average input power: the same thing a LUFS meter
// compares. Nudges start large (2 s time constant) and shrink to a 20 s one, so
// it settles quickly and then doesn't follow the voice line by line.
// -----------------------------------------------------------------------------
class LoudnessMatcher
{
public:
    void prepare (double sr)
    {
        hopLength = std::max (1, (int) std::round (0.1 * sr));
        for (auto& k : inK)  k.prepare (sr);
        for (auto& k : outK) k.prepare (sr);
        clearBlocks();
    }

    // Clears the filters and the block being measured, not what was learned.
    void clearBlocks() noexcept
    {
        for (auto& k : inK)  k.reset();
        for (auto& k : outK) k.reset();
        inHops.fill (0.0); outHops.fill (0.0);
        inAcc = outAcc = 0.0; count = 0; hop = 0; validHops = 0;
    }

    void setLearnedDb (float db) noexcept
    {
        learnedDb = juce::jlimit (0.0, (double) kMatchMaxDb, (double) db);
        heardSeconds = learnedDb > 0.0 ? 10.0 : 0.0;
        meanPow = 0.0; meanCount = 0.0;
    }

    float getLearnedDb() const noexcept { return (float) learnedDb; }

    // The ceiling moved: keep the gain as the starting point, but learn fast again.
    void relearn() noexcept { heardSeconds = 0.0; }

    // `in` must be aligned with `out`. While !learning the gain is frozen.
    void push (const float* in, const float* out, int numCh, bool learning) noexcept
    {
        for (int ch = 0; ch < numCh; ++ch)
        {
            const double a = inK[ch].process (in[ch]), b = outK[ch].process (out[ch]);
            inAcc += a * a;
            outAcc += b * b;
        }
        if (++count < hopLength) return;

        inHops[(size_t) hop] = inAcc / hopLength;
        outHops[(size_t) hop] = outAcc / hopLength;
        hop = (hop + 1) % 4;
        inAcc = outAcc = 0.0; count = 0;
        validHops = learning ? std::min (validHops + 1, 4) : 0;
        if (validHops == 4) block();
    }

private:
    void block() noexcept
    {
        double pin = 0.0, pout = 0.0;
        for (int i = 0; i < 4; ++i) { pin += 0.25 * inHops[(size_t) i]; pout += 0.25 * outHops[(size_t) i]; }
        if (pin < absGate) return;

        meanCount = std::min (meanCount + 1.0, 300.0);        // exact average, then ~30 s
        meanPow += (pin - meanPow) / meanCount;
        if (pin < 0.1 * meanPow) return;

        heardSeconds = std::min (heardSeconds + 0.1, 60.0);
        const double tau = juce::jlimit (2.0, 20.0, 0.5 * heardSeconds);
        const double errorDb = juce::jlimit (-6.0, 6.0, 4.343 * (pin - pout) / meanPow);
        learnedDb = juce::jlimit (0.0, (double) kMatchMaxDb, learnedDb + kStep * errorDb * 0.1 / tau);
    }

    // Raising the gain by 1 dB raises a limited output by only about half of that.
    static constexpr double kStep = 2.0;
    const double absGate = lufsToPow (-70.0);
    KWeighting inK[kMaxChannels], outK[kMaxChannels];
    std::array<double, 4> inHops {}, outHops {};
    int hopLength = 4800, count = 0, hop = 0, validHops = 0;
    double inAcc = 0.0, outAcc = 0.0, learnedDb = 0.0, heardSeconds = 0.0, meanPow = 0.0, meanCount = 0.0;
};
} // namespace volimit
