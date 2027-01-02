#include "Spectral.h"

namespace steq
{

namespace
{
    constexpr float kKnee = 6.0f;
    constexpr int kDesignPoints = 384;   // log grid the band delta is evaluated on (then interpolated per bin)

    float mapAmount (float over) noexcept
    {
        const float t = over <= -0.5f * kKnee ? 0.0f
                      : (over < 0.5f * kKnee ? (over + 0.5f * kKnee) * (over + 0.5f * kKnee) / (2.0f * kKnee) : over);
        return 1.0f - std::exp (-t / 8.0f);
    }

    /** The same without branches or calls, for loops over bins. */
    inline float quickAmount (float over) noexcept
    {
        constexpr float half = 0.5f * kKnee;
        const float bend = (over + half) * (over + half) * (1.0f / (2.0f * kKnee));
        const float t = over <= -half ? 0.0f : (over < half ? bend : over);
        return 1.0f - st::dsp::quickExp (-t * 0.125f);
    }

    inline st::dsp::Float4 quickAmount4 (st::dsp::Float4 over) noexcept
    {
        using namespace st::dsp;
        const Float4 half = four (0.5f * kKnee), zero = four (0.0f);
        const Float4 u = over + half;
        const Float4 bend = (u * u) * four (1.0f / (2.0f * kKnee));
        const Float4 below = ifLarger (over, -half, bend, zero);
        const Float4 t = ifLarger (over, half, over, below);
        return four (1.0f) - quickExp (t * four (-0.125f));
    }
}

int SpectralDynamics::fftOrderFor (int resolution, double sr) noexcept
{
    const int rate = juce::jmax (1, (int) juce::nextPowerOfTwo (juce::roundToInt (sr / 48000.0)));
    int o = 10 + juce::jlimit (0, 2, resolution);   // Low 1024, Medium 2048, High (and above) 4096 at 44.1 / 48 kHz
    for (int r = rate; r > 1; r >>= 1) ++o;
    return juce::jmin (o, 14);
}

void SpectralDynamics::prepare (double sr, int fftOrder, int channels, int phase, int maxBlock)
{
    framePhase = phase;
    sampleRate = sr > 0.0 ? sr : 48000.0;
    order = fftOrder;
    numCh = juce::jlimit (1, 2, channels);
    stft.prepare (fftOrder, numCh, 4, 2 * kMaxBands);
    extracted.setSize (2 * kMaxBands, maxBlock);
    extracted.clear();
    bins = stft.getNumBins();
    binWidth = (float) (sampleRate / stft.getFftSize());
    const double hopSec = (double) stft.getHopSize() / sampleRate;
    avgCoeff = (float) (1.0 - std::exp (-hopSec / 2.5));

    binHz.resize ((size_t) bins);
    binLog2Hz.resize ((size_t) bins);
    binLogIdx.resize ((size_t) bins);
    binLogFrac.resize ((size_t) bins);
    designFreqs.resize ((size_t) kDesignPoints);
    const double lo = 5.0, hi = juce::jmax (lo * 2.0, sampleRate * 0.5);
    const double step = std::log (hi / lo) / (kDesignPoints - 1);
    for (int i = 0; i < kDesignPoints; ++i) designFreqs[(size_t) i] = lo * std::exp (step * i);
    for (int k = 0; k < bins; ++k)
    {
        const double hz = k * sampleRate / stft.getFftSize();
        binHz[(size_t) k] = (float) hz;
        binLog2Hz[(size_t) k] = std::log2 (juce::jmax (binWidth, (float) hz));
        const double f = juce::jmax (lo, hz);
        const double x = std::log (f / lo) / step;
        const int idx = juce::jlimit (0, kDesignPoints - 2, (int) x);
        binLogIdx[(size_t) k] = idx;
        binLogFrac[(size_t) k] = (float) juce::jlimit (0.0, 1.0, x - idx);
    }
    for (auto& p : power) p.assign ((size_t) bins, 0.0f);
    for (auto& g : gainDb) g.assign ((size_t) bins, 0.0f);
    smooth.assign ((size_t) bins, 0.0f);
    for (auto& b : bands)
    {
        b.delta.assign ((size_t) bins, 0.0f);
        b.absDelta.assign ((size_t) bins, 0.0f);
        b.region.assign ((size_t) bins, 0.0f);
        b.offset.assign ((size_t) bins, 0.0f);
        b.coefF.assign ((size_t) (bins + 4), 0.0f);
        b.omcF.assign ((size_t) (bins + 4), 1.0f);
        b.fwdPF.assign ((size_t) (bins + 4), 0.0f);
        b.bwdPF.assign ((size_t) (bins + 4), 0.0f);
        b.env.assign ((size_t) bins, -100.0f);
        b.curveDirty = b.detectorDirty = b.timingDirty = true;
    }
    for (int i = 0; i < kGrid; ++i)
        gridBin[(size_t) i] = juce::jlimit (0, bins - 1, juce::roundToInt (gridFrequency (i) * (double) stft.getFftSize() / sampleRate));
    reset();
}

void SpectralDynamics::reset() noexcept
{
    if (! stft.isPrepared()) return;
    stft.reset (framePhase);
    for (auto& b : bands)
    {
        std::fill (b.env.begin(), b.env.end(), -100.0f);
        b.avgDb = -60.0f;
    }
}

void SpectralDynamics::setBand (int index, const BandParams& p, float gainScale) noexcept
{
    auto& b = bands[(size_t) index];
    if (! (p == b.params) || ! juce::exactlyEqual (gainScale, b.scale))
    {
        const auto& o = b.params;
        using juce::exactlyEqual;
        if (o.shape != p.shape || ! exactlyEqual (o.freq, p.freq) || ! exactlyEqual (o.gain, p.gain)
            || ! exactlyEqual (o.q, p.q) || o.slope != p.slope || o.gainQ != p.gainQ
            || ! exactlyEqual (o.dynRange, p.dynRange) || ! exactlyEqual (gainScale, b.scale))
            b.curveDirty = true;
        if (! exactlyEqual (o.freq, p.freq) || o.specTilt != p.specTilt || ! exactlyEqual (o.specDensity, p.specDensity)
            || o.trigger != p.trigger || ! exactlyEqual (o.trigLo, p.trigLo) || ! exactlyEqual (o.trigHi, p.trigHi))
            b.detectorDirty = true;
        if (! exactlyEqual (o.attackMs, p.attackMs) || ! exactlyEqual (o.releaseMs, p.releaseMs))
            b.timingDirty = true;
        b.params = p;
        b.scale = gainScale;
    }
    b.on = p.spectral && p.detects() && p.isActive();
    if (const bool extracts = b.on && p.followsDynamics(); extracts != b.extracts) { b.extracts = extracts; b.curveDirty = true; }
}

void SpectralDynamics::design (Band& b) noexcept
{
    const auto& p = b.params;
    if (b.curveDirty)
    {
        const auto a0 = st::dsp::eq::designAnalog (makeSpec (p, b.scale, 0.0f));
        const auto a1 = st::dsp::eq::designAnalog (makeSpec (p, b.scale, p.dynRange));

        std::array<float, kDesignPoints> grid {};
        for (int i = 0; i < kDesignPoints; ++i)
        {
            const double f = designFreqs[(size_t) i];
            grid[(size_t) i] = (float) (a1.magnitudeDb (f) - a0.magnitudeDb (f));
        }

        b.maxDelta = 0.0f;
        for (int k = 0; k < bins; ++k)
        {
            const int i = binLogIdx[(size_t) k];
            const float t = binLogFrac[(size_t) k];
            const float d = grid[(size_t) i] + t * (grid[(size_t) i + 1] - grid[(size_t) i]);
            const float ad = std::abs (d);
            b.delta[(size_t) k] = d;
            b.absDelta[(size_t) k] = ad;
            b.maxDelta = juce::jmax (b.maxDelta, ad);
        }
        const float floor = juce::jmax (0.02f, b.maxDelta * 0.01f);
        b.k0 = bins; b.k1 = -1;
        for (int k = 1; k < bins; ++k)
            if (b.absDelta[(size_t) k] > floor) { b.k0 = juce::jmin (b.k0, k); b.k1 = k; }
        b.d0 = b.k0; b.d1 = b.k1;

        if (b.extracts)
        {
            const float f0 = juce::jmax (1.0f, p.freq), q = juce::jmax (0.3f, effectiveQ (p, p.gain));
            const int middle = juce::jlimit (1, bins - 2, juce::roundToInt (f0 / binWidth));
            b.r0 = bins; b.r1 = -1;
            for (int k = 1; k < bins - 1; ++k)   // (the part of the signal ToneStage's filters take)
            {
                const float x = binHz[(size_t) k] / f0, bend = q * (x - 1.0f / x);
                float r = 1.0f;
                switch (p.shape)
                {
                    case Shape::bell:                             r = 1.0f / std::sqrt (1.0f + bend * bend); break;
                    case Shape::lowShelf:                         r = 1.0f / std::sqrt (1.0f + x * x * x * x); break;
                    case Shape::highShelf: case Shape::tiltShelf: r = 1.0f / std::sqrt (1.0f + 1.0f / (x * x * x * x)); break;
                    case Shape::flatTilt: case Shape::lowCut: case Shape::highCut: case Shape::notch: case Shape::bandPass: case Shape::allPass: break;
                }
                if (r < 0.03f && k != middle) { b.region[(size_t) k] = 0.0f; continue; }
                b.region[(size_t) k] = r;
                b.r0 = juce::jmin (b.r0, k);
                b.r1 = k;
            }
            b.d0 = juce::jmin (b.d0, b.r0);
            b.d1 = juce::jmax (b.d1, b.r1);
        }
        const auto& weight = b.k1 >= b.k0 ? b.absDelta : b.region;
        b.weightSum = 0.0f;
        for (int k = b.d0; k <= b.d1; ++k)
            b.weightSum += weight[(size_t) k];
        b.curveDirty = false;
    }

    if (b.detectorDirty)
    {
        const float wOct = (1.0f / 3.0f) * std::pow (1.0f - juce::jlimit (0.0f, 100.0f, p.specDensity) * 0.01f, 1.5f);
        const float log2Ref = std::log2 (juce::jmax (20.0f, p.freq));
        const float tauScale = wOct * 0.6931f / binWidth;
        if (p.specTilt)
            for (int k = 0; k < bins; ++k) b.offset[(size_t) k] = 3.0f * (binLog2Hz[(size_t) k] - log2Ref);
        else
            std::fill (b.offset.begin(), b.offset.end(), 0.0f);

        for (int k = 0; k < bins; ++k)
        {
            const float f = juce::jmax (binWidth, binHz[(size_t) k]);
            const float tau = juce::jmax (0.25f, tauScale * f);
            const double c = (double) st::dsp::quickExp (-1.0f / tau);
            b.coefF[(size_t) k] = (float) c;
            b.omcF[(size_t) k] = (float) (1.0 - c);
        }
        for (int k = 0; k + 3 < bins; k += 4)
        {
            const double c0 = (double) b.coefF[(size_t) k],     c1 = (double) b.coefF[(size_t) (k + 1)];
            const double c2 = (double) b.coefF[(size_t) (k + 2)], c3 = (double) b.coefF[(size_t) (k + 3)];
            b.fwdPF[(size_t) k]       = (float) c0;
            b.fwdPF[(size_t) (k + 1)] = (float) (c1 * c0);
            b.fwdPF[(size_t) (k + 2)] = (float) (c2 * c1 * c0);
            b.fwdPF[(size_t) (k + 3)] = (float) (c3 * c2 * c1 * c0);
            b.bwdPF[(size_t) (k + 3)] = (float) c3;
            b.bwdPF[(size_t) (k + 2)] = (float) (c2 * c3);
            b.bwdPF[(size_t) (k + 1)] = (float) (c1 * c2 * c3);
            b.bwdPF[(size_t) k]       = (float) (c0 * c1 * c2 * c3);
        }

        b.t0 = 0; b.t1 = -1;
        if (p.trigger == Trigger::free)
        {
            b.t0 = juce::jlimit (1, bins - 1, (int) (juce::jmin (p.trigLo, p.trigHi) / binWidth));
            b.t1 = juce::jlimit (1, bins - 1, (int) std::ceil (juce::jmax (p.trigLo, p.trigHi) / binWidth));
        }
        b.detectorDirty = false;
    }

    if (b.timingDirty)
    {
        const double hopSec = (double) stft.getHopSize() / sampleRate;
        b.att = (float) (1.0 - std::exp (-hopSec / juce::jmax (1.0e-4, p.attackMs * 0.001)));
        b.rel = (float) (1.0 - std::exp (-hopSec / juce::jmax (1.0e-3, p.releaseMs * 0.001)));
        b.timingDirty = false;
    }
}

const float* SpectralDynamics::detectorPower (int source, Placement place) noexcept
{
    using namespace st::dsp;
    const int idx = source * 5 + (int) place;
    auto& out = power[(size_t) idx];
    if (powerReady[(size_t) idx]) return out.data();

    const bool same = source == 0 && numCh < 2;
    const int half = bins - 1;   // N / 2 (multiple of 4)
    const float norm = stft.getSineNormalisation() * stft.getSineNormalisation();
    const Float4 vNorm = four (norm);
    float* o = out.data();

    auto getCh = [&] (int channel, const float*& re, const float*& im) noexcept
    {
        stft.getSideSplit (source * 2 + (same ? 0 : channel), re, im);
    };

    const auto one = [&] (int channel) noexcept
    {
        const float* re = nullptr;
        const float* im = nullptr;
        getCh (channel, re, im);
        for (int k = 0; k < half; k += 4)
        {
            const Float4 vr = load4 (re + k), vi = load4 (im + k);
            store4 (o + k, (vr * vr + vi * vi) * vNorm);
        }
        o[0] = re[0] * re[0] * norm;
        o[half] = im[0] * im[0] * norm;
    };
    const auto both = [&] (float sign) noexcept
    {
        const float* lr = nullptr; const float* li = nullptr;
        const float* rr = nullptr; const float* ri = nullptr;
        getCh (0, lr, li);
        getCh (1, rr, ri);
        const float qNorm = 0.25f * norm;
        const Float4 vSign = four (sign), vQNorm = four (qNorm);
        for (int k = 0; k < half; k += 4)
        {
            const Float4 re = load4 (lr + k) + vSign * load4 (rr + k);
            const Float4 im = load4 (li + k) + vSign * load4 (ri + k);
            store4 (o + k, (re * re + im * im) * vQNorm);
        }
        const float dc = lr[0] + sign * rr[0], nyq = li[0] + sign * ri[0];
        o[0] = dc * dc * qNorm;
        o[half] = nyq * nyq * qNorm;
    };
    switch (place)
    {
        case Placement::stereo:
        {
            if (same) { one (0); break; }
            const float* lr = nullptr; const float* li = nullptr;
            const float* rr = nullptr; const float* ri = nullptr;
            getCh (0, lr, li);
            getCh (1, rr, ri);
            for (int k = 0; k < half; k += 4)
            {
                const Float4 vr0 = load4 (lr + k), vi0 = load4 (li + k);
                const Float4 vr1 = load4 (rr + k), vi1 = load4 (ri + k);
                store4 (o + k, larger (vr0 * vr0 + vi0 * vi0, vr1 * vr1 + vi1 * vi1) * vNorm);
            }
            const float dc0 = lr[0] * lr[0], dc1 = rr[0] * rr[0];
            const float nq0 = li[0] * li[0], nq1 = ri[0] * ri[0];
            o[0] = (dc0 > dc1 ? dc0 : dc1) * norm;
            o[half] = (nq0 > nq1 ? nq0 : nq1) * norm;
            break;
        }
        case Placement::left:  one (0); break;
        case Placement::right: one (1); break;
        case Placement::mid:   both (1.0f); break;
        case Placement::side:  both (-1.0f); break;
    }
    powerReady[(size_t) idx] = true;
    return out.data();
}

void SpectralDynamics::process (float* const* io, int nc, const float* const* dry, const float* const* sc,
                                bool bypassGains, int n, bool dryMatchesMain) noexcept
{
    if (! stft.isPrepared()) return;
    bypass = bypassGains;
    haveSc = sc != nullptr;
    const float* side[4] = { dry[0], dry[1], sc != nullptr ? sc[0] : nullptr, sc != nullptr ? sc[1] : nullptr };
    stft.processSplit (io, nc, side, 4, n, dryMatchesMain, [this] (st::dsp::StftProcessor&) { frame(); }, extracted.getArrayOfWritePointers());

    for (int b = 0; b < kMaxBands; ++b)
    {
        auto& band = bands[(size_t) b];
        if (! band.on && band.wasOn)
        {
            band.wasOn = false;
            meters[(size_t) b].dynDb.store (0.0f, std::memory_order_relaxed);
            meters[(size_t) b].amount.store (0.0f, std::memory_order_relaxed);
            for (auto& a : amount[(size_t) b]) a.store (0.0f, std::memory_order_relaxed);
        }
    }
}

void SpectralDynamics::frame() noexcept
{
    for (auto& b : bands) b.opened = false;
    detectAndApply();
    extract();
}

void SpectralDynamics::extract() noexcept
{
    const float* const Lre = stft.getSplitRe (0);
    const float* const Lim = stft.getSplitIm (0);
    const float* const Rre = numCh > 1 ? stft.getSplitRe (1) : Lre;
    const float* const Rim = numCh > 1 ? stft.getSplitIm (1) : Lim;
    for (int bi = 0; bi < kMaxBands; ++bi)
    {
        const auto& b = bands[(size_t) bi];
        if (! b.opened) continue;
        float *re = nullptr, *im = nullptr;
        stft.getExtraSplit (2 * bi, re, im);
        auto take = [&] (float l, float r)
        {
            for (int k = b.r0; k <= b.r1; ++k)
            {
                const float a = re[k];
                re[k] = a * (l * Lre[k] + r * Rre[k]);
                im[k] = a * (l * Lim[k] + r * Rim[k]);
            }
        };
        switch (numCh < 2 ? Placement::left : b.params.place)
        {
            case Placement::stereo:
            {
                float *re2 = nullptr, *im2 = nullptr;
                stft.getExtraSplit (2 * bi + 1, re2, im2);
                for (int k = b.r0; k <= b.r1; ++k)
                {
                    re2[k] = re[k] * Rre[k];
                    im2[k] = re[k] * Rim[k];
                }
                take (1.0f, 0.0f);
                break;
            }
            case Placement::left:  take (1.0f, 0.0f); break;
            case Placement::right: take (0.0f, 1.0f); break;
            case Placement::mid:   take (0.5f, 0.5f); break;
            case Placement::side:  take (0.5f, -0.5f); break;
        }
    }
}

void SpectralDynamics::detectAndApply() noexcept
{
    using namespace st::dsp;
    powerReady.fill (false);
    std::array<bool, 5> placeNonZero {};
    std::array<int, 5> nzLo, nzHi;
    for (int p = 0; p < 5; ++p) { gainLo[(size_t) p] = bins; gainHi[(size_t) p] = -1; nzLo[(size_t) p] = bins; nzHi[(size_t) p] = -1; }

    int activeCount = 0;
    for (int bi = 0; bi < kMaxBands; ++bi)
        if (bands[(size_t) bi].on) ++activeCount;

    const int half = bins - 1;
    float* Lre = stft.getSplitRe (0);
    float* Lim = stft.getSplitIm (0);
    float* Rre = numCh > 1 ? stft.getSplitRe (1) : nullptr;
    float* Rim = numCh > 1 ? stft.getSplitIm (1) : nullptr;

    for (int bi = 0; bi < kMaxBands; ++bi)
    {
        auto& b = bands[(size_t) bi];
        if (! b.on) continue;
        if (b.curveDirty || b.detectorDirty || b.timingDirty) design (b);
        if (! b.wasOn) { std::fill (b.env.begin(), b.env.end(), -100.0f); b.wasOn = true; }
        if (b.d1 < b.d0) continue;

        const auto& p = b.params;
        const auto place = numCh < 2 && p.place != Placement::stereo ? Placement::stereo : p.place;
        const float* pw = detectorPower (p.sidechain && haveSc ? 1 : 0, place);

        // region to detect over (band region, or the free trigger range), with smoothing margin
        const bool free = p.trigger == Trigger::free && b.t1 >= b.t0;
        const int d0 = free ? b.t0 : b.d0, d1 = free ? b.t1 : b.d1;
        const int margin = 8;
        const int s0 = juce::jmax (1, d0 - margin), s1 = juce::jmin (bins - 1, d1 + margin);

        // frequency smoothing (forward + backward one-pole across bins): 4-bin Float4 SIMD block recurrence
        // (zero float<->double converts, 1 FMA latency per 4 bins, SIMD store4)
        const float* coefF = b.coefF.data();
        const float* omcF = b.omcF.data();
        const float* fwdPF = b.fwdPF.data();
        const float* bwdPF = b.bwdPF.data();
        float* sm = smooth.data();
        const int kStart = juce::jmin (s1 + 1, (s0 + 3) & ~3);
        const int kEnd   = juce::jmax (kStart, (s1 + 1) & ~3);
        float y = pw[s0];
        for (int k = s0; k < kStart; ++k)
        {
            y = std::fma (coefF[k], y, omcF[k] * pw[k]);
            sm[k] = y;
        }
        for (int k = kStart; k < kEnd; k += 4)
        {
            const Float4 ox = load4 (omcF + k) * load4 (pw + k);
            const float u0 = lane (ox, 0);
            const float u1 = std::fma (coefF[k + 1], u0, lane (ox, 1));
            const float u2 = std::fma (coefF[k + 2], u1, lane (ox, 2));
            const float u3 = std::fma (coefF[k + 3], u2, lane (ox, 3));
            alignas (16) const float uArr[4] = { u0, u1, u2, u3 };
            const Float4 yv = load4 (fwdPF + k) * four (y) + load4 (uArr);
            store4 (sm + k, yv);
            y = lane (yv, 3);
        }
        for (int k = kEnd; k <= s1; ++k)
        {
            y = std::fma (coefF[k], y, omcF[k] * pw[k]);
            sm[k] = y;
        }
        y = sm[s1];
        for (int k = s1; k >= kEnd; --k)
        {
            y = std::fma (coefF[k], y, omcF[k] * sm[k]);
            sm[k] = y;
        }
        for (int k = kEnd - 4; k >= kStart; k -= 4)
        {
            const Float4 ox = load4 (omcF + k) * load4 (sm + k);
            const float u3 = lane (ox, 3);
            const float u2 = std::fma (coefF[k + 2], u3, lane (ox, 2));
            const float u1 = std::fma (coefF[k + 1], u2, lane (ox, 1));
            const float u0 = std::fma (coefF[k],     u1, lane (ox, 0));
            alignas (16) const float uArr[4] = { u0, u1, u2, u3 };
            const Float4 yv = load4 (bwdPF + k) * four (y) + load4 (uArr);
            store4 (sm + k, yv);
            y = lane (yv, 0);
        }
        for (int k = kStart - 1; k >= s0; --k)
        {
            y = std::fma (coefF[k], y, omcF[k] * sm[k]);
            sm[k] = y;
        }

        // Fused dB + tilt + envelope + weighted sum + levelMax in a single pass over [d0..d1].
        float levelMax = -100.0f, weightSum = 0.0f, weighted = 0.0f;
        const float* offset = b.offset.data();
        const bool tilted = p.specTilt;
        float* env = b.env.data();
        const float* delta = b.delta.data();
        const float att = b.att, rel = b.rel;
        constexpr float toDb = 4.3429448190325183f;   // 10 / ln 10 (power -> dB)
        const Float4 vAtt = four (att), vRel = four (rel), vEps = four (1.0e-12f), vToDb = four (toDb), vMin = four (-100.0f);
        if (free)
        {
            Float4 vMax = vMin, vSum = four (0.0f);
            int k = d0;
            for (; k + 4 <= d1 + 1; k += 4)
            {
                Float4 lv = vToDb * quickLog (load4 (sm + k) + vEps);
                if (tilted) lv = lv + load4 (offset + k);
                const Float4 e0 = load4 (env + k);
                const Float4 e = e0 + ifLarger (lv, e0, vAtt, vRel) * (lv - e0);
                store4 (env + k, e);
                vMax = larger (vMax, e);
                vSum += larger (e, vMin);
            }
            levelMax = largest (vMax);
            weighted = sum (vSum);
            for (; k <= d1; ++k)
            {
                const float lv = toDb * quickLog (sm[k] + 1.0e-12f) + (tilted ? offset[k] : 0.0f);
                const float e0 = env[k];
                const float e = e0 + (lv > e0 ? att : rel) * (lv - e0);
                env[k] = e;
                levelMax = juce::jmax (levelMax, e);
                weighted += juce::jmax (-100.0f, e);
            }
            weightSum = (float) (d1 - d0 + 1);
        }
        else
        {
            const bool byDelta = b.k1 >= b.k0;
            const float* absD = byDelta ? b.absDelta.data() : b.region.data();
            const float halfMax = byDelta ? 0.5f * b.maxDelta : 0.5f;
            const Float4 vHalfMax = four (halfMax);
            Float4 vSum = four (0.0f), vMax = vMin;
            int k = d0;
            for (; k + 4 <= d1 + 1; k += 4)
            {
                Float4 lv = vToDb * quickLog (load4 (sm + k) + vEps);
                if (tilted) lv = lv + load4 (offset + k);
                const Float4 e0 = load4 (env + k);
                const Float4 e = e0 + ifLarger (lv, e0, vAtt, vRel) * (lv - e0);
                store4 (env + k, e);
                const Float4 w = load4 (absD + k);
                vSum += w * larger (e, vMin);
                vMax = larger (vMax, ifLarger (w, vHalfMax, e, vMin));
            }
            weighted = sum (vSum);
            levelMax = largest (vMax);
            for (; k <= d1; ++k)
            {
                const float lv = toDb * quickLog (sm[k] + 1.0e-12f) + (tilted ? offset[k] : 0.0f);
                const float e0 = env[k];
                const float e = e0 + (lv > e0 ? att : rel) * (lv - e0);
                env[k] = e;
                const float w = absD[k];
                weighted += w * juce::jmax (-100.0f, e);
                if (e > levelMax && w > halfMax) levelMax = e;
            }
            weightSum = b.weightSum;
        }

        // auto threshold: long-term average band level + 6 dB
        const float mean = weightSum > 0.0f ? weighted / weightSum : -100.0f;
        if (mean > -90.0f) b.avgDb += avgCoeff * (mean - b.avgDb);
        const float thr = p.dynAuto ? juce::jlimit (-80.0f, 0.0f, b.avgDb + 6.0f) : p.dynThresh;

        const float freeAmount = free ? mapAmount (levelMax - thr) : 0.0f;
        float peak = 0.0f;
        bool bandAny = false;
        if (b.extracts && (free ? levelMax : *std::max_element (env + b.r0, env + b.r1 + 1)) - thr > -0.5f * kKnee)
        {
            b.opened = true;
            float *open = nullptr, *unused = nullptr;
            stft.getExtraSplit (2 * bi, open, unused);
            const float* region = b.region.data();
            for (int k = b.r0; k <= b.r1; ++k)
                open[k] = (free ? freeAmount : quickAmount (env[k] - thr)) * (bypass ? 1.0f : region[k]);   // (a solo is the region already)
        }

        // Single-band stereo fused fast path: compute gain and scale L/R spectra directly (skips gainDb zero/write/read).
        if (activeCount == 1 && ! b.extracts && ! bypass && ! free && place == Placement::stereo && Rre != nullptr)
        {
            const Float4 vThr = four (thr), vZero = four (0.0f);
            Float4 vMax = vZero, vMinP = vZero;
            const int hiEnd = juce::jmin (b.k1, half - 1);
            int k = b.k0;
            for (; k + 4 <= hiEnd + 1; k += 4)
            {
                const Float4 over = load4 (env + k) - vThr;
                if (largest (over) <= -0.5f * kKnee) continue;
                bandAny = true;
                const Float4 gd = quickAmount4 (over) * load4 (delta + k);
                vMax = larger (vMax, gd);
                vMinP = smaller (vMinP, gd);
                const Float4 gv = quickDbToGain (gd);
                store4 (Lre + k, load4 (Lre + k) * gv);
                store4 (Lim + k, load4 (Lim + k) * gv);
                store4 (Rre + k, load4 (Rre + k) * gv);
                store4 (Rim + k, load4 (Rim + k) * gv);
            }
            const float hiP = largest (vMax);
            const float loP = juce::jmin (juce::jmin (lane (vMinP, 0), lane (vMinP, 1)), juce::jmin (lane (vMinP, 2), lane (vMinP, 3)));
            peak = std::abs (loP) > std::abs (hiP) ? loP : hiP;
            for (; k <= hiEnd; ++k)
            {
                const float over = env[k] - thr;
                if (over <= -0.5f * kKnee) continue;
                bandAny = true;
                const float gd = quickAmount (over) * delta[k];
                if (std::abs (gd) > std::abs (peak)) peak = gd;
                const float gv = quickDbToGain (gd);
                Lre[k] *= gv; Lim[k] *= gv;
                Rre[k] *= gv; Rim[k] *= gv;
            }
            if (b.k1 == half)
            {
                const float over = env[half] - thr;
                if (over > -0.5f * kKnee)
                {
                    bandAny = true;
                    const float gd = quickAmount (over) * delta[half];
                    if (std::abs (gd) > std::abs (peak)) peak = gd;
                    const float gv = quickDbToGain (gd);
                    Lim[0] *= gv; Rim[0] *= gv;
                }
            }

            auto& m = meters[(size_t) bi];
            m.dynDb.store (peak, std::memory_order_relaxed);
            m.levelDb.store (levelMax, std::memory_order_relaxed);
            m.thresholdDb.store (thr, std::memory_order_relaxed);
            m.amount.store (mapAmount (levelMax - thr), std::memory_order_relaxed);
            for (int i = 0; i < kGrid; ++i)
            {
                const int gk = gridBin[(size_t) i];
                const float val = (bandAny && gk >= b.k0 && gk <= b.k1) ? quickAmount (env[gk] - thr) : 0.0f;
                amount[(size_t) bi][(size_t) i].store (val, std::memory_order_relaxed);
            }
            return;
        }

        auto& g = gainDb[(size_t) place];
        auto& lo = gainLo[(size_t) place];
        auto& hi = gainHi[(size_t) place];
        if (lo > hi) { std::fill (g.begin(), g.end(), 0.0f); }
        lo = juce::jmin (lo, b.k0);
        hi = juce::jmax (hi, b.k1);

        float* gain = g.data();
        if (free)
        {
            if (freeAmount > 0.0f)
            {
                bandAny = true;
                placeNonZero[(size_t) place] = true;
                nzLo[(size_t) place] = juce::jmin (nzLo[(size_t) place], b.k0);
                nzHi[(size_t) place] = juce::jmax (nzHi[(size_t) place], b.k1);
                const Float4 vA = four (freeAmount);
                Float4 vMax = four (0.0f), vMinP = four (0.0f);
                int k = b.k0;
                for (; k + 4 <= b.k1 + 1; k += 4)
                {
                    const Float4 gd = vA * load4 (delta + k);
                    store4 (gain + k, load4 (gain + k) + gd);
                    vMax = larger (vMax, gd);
                    vMinP = smaller (vMinP, gd);
                }
                const float hiP = largest (vMax);
                const float loP = juce::jmin (juce::jmin (lane (vMinP, 0), lane (vMinP, 1)), juce::jmin (lane (vMinP, 2), lane (vMinP, 3)));
                peak = std::abs (loP) > std::abs (hiP) ? loP : hiP;
                for (; k <= b.k1; ++k)
                {
                    const float gd = freeAmount * delta[k];
                    gain[k] += gd;
                    if (std::abs (gd) > std::abs (peak)) peak = gd;
                }
            }
        }
        else
        {
            const Float4 vThr = four (thr), vZero = four (0.0f);
            Float4 vMax = vZero, vMinP = vZero;
            int bLo = bins, bHi = -1;
            int k = b.k0;
            for (; k + 4 <= b.k1 + 1; k += 4)
            {
                const Float4 over = load4 (env + k) - vThr;
                if (largest (over) <= -0.5f * kKnee) continue;
                bandAny = true;
                if (bLo == bins) bLo = k;
                bHi = k + 3;
                const Float4 gd = quickAmount4 (over) * load4 (delta + k);
                store4 (gain + k, load4 (gain + k) + gd);
                vMax = larger (vMax, gd);
                vMinP = smaller (vMinP, gd);
            }
            const float hiP = largest (vMax);
            const float loP = juce::jmin (juce::jmin (lane (vMinP, 0), lane (vMinP, 1)), juce::jmin (lane (vMinP, 2), lane (vMinP, 3)));
            peak = std::abs (loP) > std::abs (hiP) ? loP : hiP;
            for (; k <= b.k1; ++k)
            {
                const float over = env[k] - thr;
                if (over <= -0.5f * kKnee) continue;
                bandAny = true;
                if (bLo == bins) bLo = k;
                bHi = k;
                const float gd = quickAmount (over) * delta[k];
                gain[k] += gd;
                if (std::abs (gd) > std::abs (peak)) peak = gd;
            }
            if (bandAny)
            {
                placeNonZero[(size_t) place] = true;
                nzLo[(size_t) place] = juce::jmin (nzLo[(size_t) place], bLo);
                nzHi[(size_t) place] = juce::jmax (nzHi[(size_t) place], juce::jmin (bHi, b.k1));
            }
        }

        auto& m = meters[(size_t) bi];
        m.dynDb.store (peak, std::memory_order_relaxed);
        m.levelDb.store (levelMax, std::memory_order_relaxed);
        m.thresholdDb.store (thr, std::memory_order_relaxed);
        m.amount.store (mapAmount (levelMax - thr), std::memory_order_relaxed);
        for (int i = 0; i < kGrid; ++i)
        {
            const int gk = gridBin[(size_t) i];
            const float val = ((bandAny || b.opened) && gk >= b.d0 && gk <= b.d1) ? (free ? freeAmount : quickAmount (env[gk] - thr)) : 0.0f;
            amount[(size_t) bi][(size_t) i].store (val, std::memory_order_relaxed);
        }
    }

    if (bypass) return;

    // Apply directly on packed split-complex spectra using tight non-zero bin bounds [nzLo..nzHi].
    for (int p = 0; p < 5; ++p) { gainLo[(size_t) p] = nzLo[(size_t) p]; gainHi[(size_t) p] = nzHi[(size_t) p]; }
    const auto has = [&] (int p) { return placeNonZero[(size_t) p] && gainLo[(size_t) p] <= gainHi[(size_t) p]; };

    const int st = (int) Placement::stereo, pl = (int) Placement::left, pr = (int) Placement::right;
    const bool hasSt = has (st), hasL = has (pl), hasR = has (pr);
    if (hasSt || hasL || hasR)
    {
        auto applyStereoCh = [&] (int pA, int pB, float* re, float* im) noexcept
        {
            const bool aOn = pA >= 0 && has (pA);
            const bool bOn = pB >= 0 && has (pB);
            if (! aOn && ! bOn) return;
            const int lo = aOn && bOn ? juce::jmin (gainLo[(size_t) pA], gainLo[(size_t) pB]) : (aOn ? gainLo[(size_t) pA] : gainLo[(size_t) pB]);
            const int hi = aOn && bOn ? juce::jmax (gainHi[(size_t) pA], gainHi[(size_t) pB]) : (aOn ? gainHi[(size_t) pA] : gainHi[(size_t) pB]);
            const float* srcA = aOn ? gainDb[(size_t) pA].data() : nullptr;
            const float* srcB = bOn ? gainDb[(size_t) pB].data() : nullptr;
            const int hiEnd = juce::jmin (hi, half - 1);
            int k = lo;
            if (aOn && bOn)
            {
                for (; k + 4 <= hiEnd + 1; k += 4)
                {
                    const Float4 db = load4 (srcA + k) + load4 (srcB + k);
                    if (largest (magnitude (db)) == 0.0f) continue;
                    const Float4 gv = quickDbToGain (db);
                    store4 (re + k, load4 (re + k) * gv);
                    store4 (im + k, load4 (im + k) * gv);
                }
                for (; k <= hiEnd; ++k)
                {
                    const float db = srcA[k] + srcB[k];
                    if (db != 0.0f) { const float gv = quickDbToGain (db); re[k] *= gv; im[k] *= gv; }
                }
                if (hi == half)
                {
                    const float db = srcA[half] + srcB[half];
                    if (db != 0.0f) im[0] *= quickDbToGain (db);
                }
            }
            else
            {
                const float* src = aOn ? srcA : srcB;
                for (; k + 4 <= hiEnd + 1; k += 4)
                {
                    const Float4 db = load4 (src + k);
                    if (largest (magnitude (db)) == 0.0f) continue;
                    const Float4 gv = quickDbToGain (db);
                    store4 (re + k, load4 (re + k) * gv);
                    store4 (im + k, load4 (im + k) * gv);
                }
                for (; k <= hiEnd; ++k)
                {
                    const float db = src[k];
                    if (db != 0.0f) { const float gv = quickDbToGain (db); re[k] *= gv; im[k] *= gv; }
                }
                if (hi == half && src[half] != 0.0f)
                    im[0] *= quickDbToGain (src[half]);
            }
        };

        if (hasSt && ! hasL && ! hasR && Rre != nullptr)
        {
            // Stereo-only fast path: compute quickDbToGain ONCE and scale both L and R in the same pass!
            const float* src = gainDb[(size_t) st].data();
            const int lo = gainLo[(size_t) st], hi = gainHi[(size_t) st];
            const int hiEnd = juce::jmin (hi, half - 1);
            int k = lo;
            for (; k + 4 <= hiEnd + 1; k += 4)
            {
                const Float4 db = load4 (src + k);
                if (largest (magnitude (db)) == 0.0f) continue;
                const Float4 gv = quickDbToGain (db);
                store4 (Lre + k, load4 (Lre + k) * gv);
                store4 (Lim + k, load4 (Lim + k) * gv);
                store4 (Rre + k, load4 (Rre + k) * gv);
                store4 (Rim + k, load4 (Rim + k) * gv);
            }
            for (; k <= hiEnd; ++k)
            {
                const float db = src[k];
                if (db != 0.0f)
                {
                    const float gv = quickDbToGain (db);
                    Lre[k] *= gv; Lim[k] *= gv;
                    Rre[k] *= gv; Rim[k] *= gv;
                }
            }
            if (hi == half && src[half] != 0.0f)
            {
                const float gv = quickDbToGain (src[half]);
                Lim[0] *= gv; Rim[0] *= gv;
            }
        }
        else
        {
            applyStereoCh (st, pl, Lre, Lim);
            if (Rre != nullptr) applyStereoCh (st, pr, Rre, Rim);
        }
    }

    const int pm = (int) Placement::mid, ps = (int) Placement::side;
    const bool hasM = has (pm), hasS = has (ps);
    if (Rre != nullptr && (hasM || hasS))
    {
        const int lo2 = hasM && hasS ? juce::jmin (gainLo[(size_t) pm], gainLo[(size_t) ps]) : (hasM ? gainLo[(size_t) pm] : gainLo[(size_t) ps]);
        const int hi2 = hasM && hasS ? juce::jmax (gainHi[(size_t) pm], gainHi[(size_t) ps]) : (hasM ? gainHi[(size_t) pm] : gainHi[(size_t) ps]);
        const float* gm = hasM ? gainDb[(size_t) pm].data() : nullptr;
        const float* gs = hasS ? gainDb[(size_t) ps].data() : nullptr;
        const Float4 vHalf = four (0.5f), vOne = four (1.0f);
        const int hi2End = juce::jmin (hi2, half - 1);
        int k = lo2;
        for (; k + 4 <= hi2End + 1; k += 4)
        {
            const Float4 dbM = hasM ? load4 (gm + k) : four (0.0f);
            const Float4 dbS = hasS ? load4 (gs + k) : four (0.0f);
            if (largest (larger (magnitude (dbM), magnitude (dbS))) == 0.0f) continue;
            const Float4 va = hasM ? quickDbToGain (dbM) : vOne;
            const Float4 vb = hasS ? quickDbToGain (dbS) : vOne;
            const Float4 c1 = vHalf * (va + vb), c2 = vHalf * (va - vb);
            const Float4 lr = load4 (Lre + k), rr = load4 (Rre + k);
            const Float4 li = load4 (Lim + k), ri = load4 (Rim + k);
            store4 (Lre + k, c1 * lr + c2 * rr);
            store4 (Rre + k, c2 * lr + c1 * rr);
            store4 (Lim + k, c1 * li + c2 * ri);
            store4 (Rim + k, c2 * li + c1 * ri);
        }
        for (; k <= hi2End; ++k)
        {
            const float dm = hasM ? gm[k] : 0.0f, ds = hasS ? gs[k] : 0.0f;
            if (dm == 0.0f && ds == 0.0f) continue;
            const float a0 = hasM ? quickDbToGain (dm) : 1.0f, b0 = hasS ? quickDbToGain (ds) : 1.0f;
            const float c1 = 0.5f * (a0 + b0), c2 = 0.5f * (a0 - b0);
            const float lr = Lre[k], rr = Rre[k], li = Lim[k], ri = Rim[k];
            Lre[k] = c1 * lr + c2 * rr; Rre[k] = c2 * lr + c1 * rr;
            Lim[k] = c1 * li + c2 * ri; Rim[k] = c2 * li + c1 * ri;
        }
        if (hi2 == half)
        {
            const float dm = hasM ? gm[half] : 0.0f, ds = hasS ? gs[half] : 0.0f;
            if (dm != 0.0f || ds != 0.0f)
            {
                const float a0 = hasM ? quickDbToGain (dm) : 1.0f, b0 = hasS ? quickDbToGain (ds) : 1.0f;
                const float c1 = 0.5f * (a0 + b0), c2 = 0.5f * (a0 - b0);
                const float li = Lim[0], ri = Rim[0];
                Lim[0] = c1 * li + c2 * ri; Rim[0] = c2 * li + c1 * ri;
            }
        }
    }
}

} // namespace steq
