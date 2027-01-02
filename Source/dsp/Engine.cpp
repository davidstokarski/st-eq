#include "Engine.h"

namespace steq
{

using namespace st::dsp;

PhaseConfig PhaseConfig::make (ProcMode mode, int resolution, double sr)
{
    PhaseConfig c;
    c.mode = mode;
    c.sampleRate = sr;
    const int rate = juce::jmax (1, (int) juce::nextPowerOfTwo (juce::roundToInt (sr / 48000.0)));

    switch (mode)
    {
        case ProcMode::zeroLatency:
            break;

        case ProcMode::naturalPhase:
            c.firDelay = 64 * rate;
            c.firLength = 2 * c.firDelay;
            c.fftSize = 4 * c.firDelay;
            c.partition = c.firDelay;
            c.latency = c.firDelay;
            break;

        case ProcMode::linearPhase:
        {
            static constexpr int taps[] = { 4096, 8192, 16384, 32768, 65536 };
            c.firLength = taps[juce::jlimit (0, 4, resolution)] * rate;
            c.firDelay = c.firLength / 2;
            c.fftSize = c.firLength;
            c.partition = juce::jlimit (128, 2048, c.firLength / 32);
            c.latency = c.firDelay;
            break;
        }
    }
    return c;
}

Engine::Engine() = default;

void Engine::prepare (double sr, int maxBlockSize, int numChannels, ProcMode mode, int resolution, bool spectralOn, bool saturated)
{
    sampleRate = sr > 0.0 ? sr : 48000.0;
    maxBlock = juce::jmax (1, maxBlockSize);
    numCh = juce::jlimit (1, 2, numChannels);

    dry.setSize (2, maxBlock, false, true, true);
    dryDelayed.setSize (2, maxBlock, false, true, true);
    scDelayed.setSize (2, maxBlock, false, true, true);
    soloBuf.setSize (2, maxBlock, false, true, true);
    bypassBuf.setSize (2, maxBlock, false, true, true);
    bypassMix.prepare (sampleRate, 30.0);
    bypassMix.setCurrentAndTarget (0.0f);
    ms.setSize (2, juce::jmax ((int) kSubBlock, maxBlock), false, true, true);

    // depth: early reflections between 5 and 31 ms (alternating sides), damped above ~7 kHz; short allpasses
    // (1.7 / 3.1 / 4.3 ms, slightly different per band so neighbouring bands don't fuse) decorrelate the side
    static constexpr float tapMs[6] = { 5.3f, 8.9f, 13.1f, 17.6f, 23.4f, 31.2f };
    static constexpr float tapL[6] = { 0.42f, 0.10f, 0.30f, 0.07f, 0.20f, 0.08f };
    static constexpr float tapR[6] = { 0.12f, 0.38f, 0.08f, 0.27f, 0.10f, 0.16f };
    const int roomLen = (int) juce::nextPowerOfTwo ((int) std::ceil (0.034 * sampleRate) + kSubBlock + 2);
    roomMask = roomLen - 1;
    for (size_t i = 0; i < 6; ++i)
        roomTaps[i] = { juce::jmax (1, juce::roundToInt (tapMs[i] * 0.001 * sampleRate)), tapL[i], tapR[i] };
    roomLpCoeff = (float) (1.0 - std::exp (-2.0 * juce::MathConstants<double>::pi * 7000.0 / sampleRate));
    depthStep = (float) (1.0 / (0.03 * sampleRate));   // 30 ms ramps
    avgCoeff32 = (float) (1.0 - std::exp (-32.0 / (sampleRate * 2.5)));
    for (size_t bi = 0; bi < bands.size(); ++bi)
    {
        auto& b = bands[bi];
        b.roomBuf.assign ((size_t) roomLen, 0.0f);
        static constexpr float apMs[3] = { 1.7f, 3.1f, 4.3f };
        for (size_t k = 0; k < 3; ++k)
            b.apBuf[k].assign ((size_t) juce::jmax (1, juce::roundToInt (apMs[k] * (1.0f + 0.037f * (float) bi) * 0.001 * sampleRate)), 0.0f);
    }

    for (auto& b : bands)
    {
        for (auto& d : b.detector) d.prepare (2);
        b.designDirty = b.detectorDirty = true;
    }

    dcBlocker.prepare (sampleRate, 2, 4.0);
    gainL.prepare (sampleRate, 20.0);
    gainR.prepare (sampleRate, 20.0);
    gainL.setCurrentAndTarget (1.0f);
    gainR.setCurrentAndTarget (1.0f);

    spectral.release();
    setMode (mode, resolution, spectralOn, saturated);
    reset();
}

bool Engine::needsModeChange (ProcMode mode, int resolution, bool spectralOn, bool saturated) const noexcept
{
    if (config.mode != mode) return true;
    if (mode == ProcMode::linearPhase && PhaseConfig::make (mode, resolution, sampleRate).firLength != config.firLength) return true;
    if (spectralOn != spectral.isPrepared()) return true;
    if ((saturated ? ToneStage::factorIndexFor (mode, sampleRate) : 0) != tone.getFactorIndex()) return true;
    return spectralOn && SpectralDynamics::fftOrderFor (resolution, sampleRate) != spectral.getFftOrder();
}

void Engine::setMode (ProcMode mode, int resolution, bool spectralOn, bool saturated)
{
    config = PhaseConfig::make (mode, resolution, sampleRate);
    // Earlier versions had the convolver add its partition of latency. The spectral frames start that much sooner,
    // so they still fall on the same stretches of the music and saved sessions sound as they did.
    const int lostLatency = mode == ProcMode::zeroLatency ? 0 : config.partition;
    if (spectralOn) spectral.prepare (sampleRate, SpectralDynamics::fftOrderFor (resolution, sampleRate), numCh, lostLatency, maxBlock);
    else            spectral.release();
    tone.prepare (sampleRate, maxBlock, numCh, saturated ? ToneStage::factorIndexFor (mode, sampleRate) : 0, spectral.getLatencySamples());

    if (mode != ProcMode::zeroLatency)
        convolver.prepare (config.partition, config.firLength, numCh, 4, PartitionedConvolver::Timing::immediate);

    const int delay = juce::jmax (1, config.latency);
    dryDelay.prepare (2, delay);
    dryDelay.setDelay (config.latency);
    scDelay.prepare (2, delay);
    scDelay.setDelay (config.latency);

    for (auto& b : bands) { b.designDirty = true; b.delta.reset(); b.deltaDyn = 1.0e9f; }

    // soft bypass: the dry signal delayed by the full latency
    bypassDelay.prepare (2, juce::jmax (1, getLatencySamples()));
    bypassDelay.setDelay (getLatencySamples());
}

void Engine::reset()
{
    for (auto& b : bands)
    {
        b.filter.reset();
        b.delta.reset();
        for (auto& d : b.detector) d.reset();
        b.env = 0.0f;
        b.dynDb = 0.0f;
        b.avgDb = -40.0f;
        std::fill (b.roomBuf.begin(), b.roomBuf.end(), 0.0f);
        for (auto& a : b.apBuf) std::fill (a.begin(), a.end(), 0.0f);
        b.apPos = {};
        b.roomPos = 0;
        b.roomLp = 0.0f;
        b.depthNow = b.params.depth * 0.01f;
    }
    if (convolver.isPrepared()) convolver.reset();
    spectral.reset();
    tone.reset();
    dryDelay.reset();
    scDelay.reset();
    bypassDelay.reset();
    soloFilterA.reset();
    soloFilterB.reset();
    dcBlocker.reset();
}

//==============================================================================
void Engine::setBand (int index, const BandParams& p) noexcept
{
    auto& b = bands[(size_t) index];
    if (! (p == b.params))
    {
        const auto& o = b.params;
        using juce::exactlyEqual;
        if (o.shape != p.shape || ! exactlyEqual (o.freq, p.freq) || ! exactlyEqual (o.q, p.q) || o.gainQ != p.gainQ || ! exactlyEqual (o.gain, p.gain)
            || o.trigger != p.trigger || ! exactlyEqual (o.trigLo, p.trigLo) || ! exactlyEqual (o.trigHi, p.trigHi)
            || ! exactlyEqual (o.attackMs, p.attackMs) || ! exactlyEqual (o.releaseMs, p.releaseMs))
            b.detectorDirty = true;
        auto sameFilter = o;
        sameFilter.tone = p.tone;
        if (! (sameFilter == p)) b.designDirty = true;
        b.params = p;
    }
    b.active = p.isActive();
    b.dynamic = b.active && p.isDynamic();
    b.spectral = b.active && p.detects() && p.spectral && spectral.isPrepared();
    b.toneOnly = b.active && ! b.dynamic && p.followsDynamics() && ! b.spectral;
    tone.setBand (index, p, b.spectral && p.followsDynamics());
    if (spectral.isPrepared()) spectral.setBand (index, p, global.gainScale);
}

void Engine::setGlobal (const GlobalSettings& g) noexcept
{
    if (! juce::exactlyEqual (g.gainScale, global.gainScale) || g.analogCuts != global.analogCuts)
        for (auto& b : bands) b.designDirty = true;
    global = g;
}

void Engine::updateDetector (Band& b) noexcept
{
    const auto& p = b.params;
    b.det0 = b.det1 = false;

    if (p.trigger == Trigger::free)
    {
        b.detector[0].setParameters (BiquadType::highPass, sampleRate, juce::jmin (p.trigLo, p.trigHi), 0.7071);
        b.detector[1].setParameters (BiquadType::lowPass, sampleRate, juce::jmax (p.trigLo, p.trigHi), 0.7071);
        b.det0 = b.det1 = true;
    }
    else
    {
        switch (p.shape)
        {
            case Shape::lowShelf: case Shape::lowCut:
                b.detector[0].setParameters (BiquadType::lowPass, sampleRate, p.freq, 0.7071); b.det0 = true; break;
            case Shape::highShelf: case Shape::highCut: case Shape::tiltShelf:
                b.detector[0].setParameters (BiquadType::highPass, sampleRate, p.freq, 0.7071); b.det0 = true; break;
            case Shape::flatTilt:
                break;
            case Shape::bell: case Shape::notch: case Shape::bandPass: case Shape::allPass:
                b.detector[0].setParameters (BiquadType::bandPass, sampleRate, p.freq, juce::jmax (0.3f, effectiveQ (p, p.gain))); b.det0 = true; break;
        }
    }

    b.attCoeff = onePoleCoeff (p.attackMs, sampleRate);
    b.relCoeff = onePoleCoeff (p.releaseMs, sampleRate);
    b.detectorDirty = false;
}

void Engine::detect (int index, const float* const* dryPtr, const float* const* scPtr, bool haveSc, int pos, int n) noexcept
{
    const bool useSc = bands[(size_t) index].params.sidechain && haveSc;
    const float* src[2] = { (useSc ? scPtr[0] : dryPtr[0]) + pos, (useSc ? scPtr[1] : dryPtr[1]) + pos };
    runDetector (index, src, 2, n);
    if (tone.wantsAmount (index)) tone.setAmount (index, pos, n, bands[(size_t) index].amount);
}

void Engine::runDetector (int index, const float* const* src, int numSrc, int n) noexcept
{
    auto& b = bands[(size_t) index];
    if (b.detectorDirty) updateDetector (b);

    const float* L = src[0];
    const float* R = numSrc > 1 ? src[1] : src[0];
    float x[kSubBlock], y[kSubBlock];
    const bool both = b.params.place == Placement::stereo;
    const bool hasDet = b.det0 || b.det1;
    const float* px = x;
    const float* py = y;
    switch (b.params.place)
    {
        case Placement::stereo:
            if (hasDet) { std::copy (L, L + n, x); std::copy (R, R + n, y); }
            else        { px = L; py = R; }
            break;
        case Placement::left:
            if (hasDet) std::copy (L, L + n, x);
            else        px = L;
            break;
        case Placement::right:
            if (hasDet) std::copy (R, R + n, x);
            else        px = R;
            break;
        case Placement::mid:
        {
            const Float4 half = four (0.5f);
            int i = 0;
            for (; i + 4 <= n; i += 4) store4 (x + i, (load4 (L + i) + load4 (R + i)) * half);
            for (; i < n; ++i) x[i] = 0.5f * (L[i] + R[i]);
            break;
        }
        case Placement::side:
        {
            const Float4 half = four (0.5f);
            int i = 0;
            for (; i + 4 <= n; i += 4) store4 (x + i, (load4 (L + i) - load4 (R + i)) * half);
            for (; i < n; ++i) x[i] = 0.5f * (L[i] - R[i]);
            break;
        }
    }
    if (b.det0)
    {
        if (both) b.detector[0].process (x, y, n);
        else      b.detector[0].process (x, n, 0);
    }
    if (b.det1)
    {
        if (both) b.detector[1].process (x, y, n);
        else      b.detector[1].process (x, n, 0);
    }
    if (both)
    {
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, larger (magnitude (load4 (px + i)), magnitude (load4 (py + i))));
        for (; i < n; ++i) x[i] = juce::jmax (std::abs (px[i]), std::abs (py[i]));
    }
    else
    {
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, magnitude (load4 (px + i)));
        for (; i < n; ++i) x[i] = std::abs (px[i]);
    }

    float env = b.env;
    const float att = b.attCoeff, rel = b.relCoeff;
    for (int i = 0; i < n; ++i)
    {
        const float a = x[i];
        env += (a > env ? att : rel) * (a - env);
    }
    b.env = env < 1.0e-12f ? 0.0f : env;

    const float level = gainToDb (b.env, -100.0f);
    if (level > -70.0f)
    {
        const float ac = n == kSubBlock ? avgCoeff32 : (float) (1.0 - std::exp (-(double) n / (sampleRate * 2.5)));
        b.avgDb += ac * (level - b.avgDb);
    }

    const float thr = b.params.dynAuto ? juce::jlimit (-80.0f, 0.0f, b.avgDb + 4.0f) : b.params.dynThresh;
    const float over = level - thr;
    constexpr float knee = 6.0f;
    const float t = over <= -0.5f * knee ? 0.0f : (over < 0.5f * knee ? (over + 0.5f * knee) * (over + 0.5f * knee) * (1.0f / (2.0f * knee)) : over);
    const float amount = t > 0.0f ? (1.0f - std::exp (-t * 0.125f)) : 0.0f;
    b.amount = amount;
    b.dynDb = b.params.dynRange * amount;

    auto& m = meters[(size_t) index];
    m.dynDb.store (b.dynDb, std::memory_order_relaxed);
    m.amount.store (amount, std::memory_order_relaxed);
    m.levelDb.store (level, std::memory_order_relaxed);
    m.thresholdDb.store (thr, std::memory_order_relaxed);
}

void Engine::updateBandDesign (Band& b, bool glide) noexcept
{
    const float dyn = b.dynamic && ! b.spectral ? b.dynDb : 0.0f;
    // natural phase: analog-matched cuts (their error stays bounded, so the correction FIR can make them analog)
    const auto style = config.mode == ProcMode::naturalPhase ? eq::CutStyle::matched : global.analogCuts ? eq::CutStyle::analog : eq::CutStyle::bilinear;
    b.filter.setDesign (eq::designDigital (makeSpec (b.params, global.gainScale, dyn), sampleRate, style), glide);
    b.designedDyn = dyn;
    b.designDirty = false;
}

void Engine::applyBand (Band& b, EqCascade& cascade, float* const* io, int n) noexcept
{
    const bool stereo = numCh > 1;
    switch (b.params.place)
    {
        case Placement::stereo:
            if (stereo) cascade.process (io[0], io[1], n);
            else        cascade.process (0, io[0], n);
            break;
        case Placement::left:
            cascade.process (0, io[0], n);
            break;
        case Placement::right:
            cascade.process (stereo ? 1 : 0, io[stereo ? 1 : 0], n);
            break;
        case Placement::mid:
        case Placement::side:
        {
            if (! stereo)
            {
                if (b.params.place == Placement::mid) cascade.process (0, io[0], n);
                break;
            }
            float* m = ms.getWritePointer (0);
            float* s = ms.getWritePointer (1);
            jassert (n <= ms.getNumSamples());
            const Float4 half = four (0.5f);
            int i = 0;
            for (; i + 4 <= n; i += 4)
            {
                const Float4 lv = load4 (io[0] + i), rv = load4 (io[1] + i);
                store4 (m + i, (lv + rv) * half);
                store4 (s + i, (lv - rv) * half);
            }
            for (; i < n; ++i) encodeMidSide (io[0][i], io[1][i], m[i], s[i]);
            if (b.params.place == Placement::mid) cascade.process (0, m, n);
            else                                  cascade.process (1, s, n);
            i = 0;
            for (; i + 4 <= n; i += 4)
            {
                const Float4 mv = load4 (m + i), sv = load4 (s + i);
                store4 (io[0] + i, mv + sv);
                store4 (io[1] + i, mv - sv);
            }
            for (; i < n; ++i) decodeMidSide (m[i], s[i], io[0][i], io[1][i]);
            break;
        }
    }
    cascade.advance();
}

void Engine::applyBandWithDepth (Band& b, int index, float* const* io, int n) noexcept
{
    const float target = b.params.depth * 0.01f;
    if (numCh < 2 || (target <= 0.0f && b.depthNow <= 0.0f))
    {
        b.depthNow = 0.0f;
        applyBand (b, b.filter, io, n);
        return;
    }
    juce::ignoreUnused (index);

    float in[2][kSubBlock];
    std::copy (io[0], io[0] + n, in[0]);
    std::copy (io[1], io[1] + n, in[1]);
    applyBand (b, b.filter, io, n);

    // boost or cut: by the band's gain right now (cut, notch, band pass and all pass shapes count as cuts)
    const auto& p = b.params;
    const bool boost = st::dsp::eq::hasGain (p.shape) && (p.gain + (b.dynamic && ! b.spectral ? b.dynDb : 0.0f)) * global.gainScale > 0.0f;

    constexpr float direct = 0.6f, width = 0.42f, room = 0.6f, apG = 0.5f;
    float depth[kSubBlock], dl[kSubBlock], dr[kSubBlock], mid[kSubBlock], side[kSubBlock], erL[kSubBlock] {}, erR[kSubBlock] {};
    const bool steadyDepth = juce::exactlyEqual (b.depthNow, target);
    if (! steadyDepth)
    {
        float d = b.depthNow;
        for (int i = 0; i < n; ++i)
        {
            d = d < target ? juce::jmin (target, d + depthStep) : juce::jmax (target, d - depthStep);
            depth[i] = d;
        }
        b.depthNow = d;
    }
    {
        const Float4 half = four (0.5f);
        int i = 0;
        for (; i + 4 <= n; i += 4)
        {
            const Float4 l = load4 (io[0] + i) - load4 (in[0] + i);
            const Float4 r = load4 (io[1] + i) - load4 (in[1] + i);
            store4 (dl + i, l);
            store4 (dr + i, r);
            store4 (mid + i, (l + r) * half);
            store4 (side + i, (l - r) * half);
        }
        for (; i < n; ++i)
        {
            dl[i] = io[0][i] - in[0][i];
            dr[i] = io[1][i] - in[1][i];
            mid[i] = 0.5f * (dl[i] + dr[i]);
            side[i] = 0.5f * (dl[i] - dr[i]);
        }
    }

    // early reflections of the boost's mid part (always read, so tails fade out when it turns into a cut). Every tap is
    // longer than a sub-block, so writing it first and reading all taps afterwards changes nothing.
    const int size = roomMask + 1;
    float* rb = b.roomBuf.data();
    float lp = b.roomLp;
    if (boost)
        for (int i = 0; i < n; ++i)
        {
            lp += roomLpCoeff * (mid[i] - lp);
            rb[(b.roomPos + i) & roomMask] = lp;
        }
    else
    {
        const float keep = 1.0f - roomLpCoeff;
        for (int i = 0; i < n; ++i)
        {
            lp *= keep;
            rb[(b.roomPos + i) & roomMask] = lp;
        }
    }
    b.roomLp = lp;
    for (const auto& t : roomTaps)
    {
        const int at = (b.roomPos - t.delay) & roomMask, first = juce::jmin (n, size - at);
        const float gl = t.gl, gr = t.gr;
        const Float4 vgl = four (gl), vgr = four (gr);
        const float* v = rb + at;
        int i = 0;
        for (; i + 4 <= first; i += 4)
        {
            const Float4 vv = load4 (v + i);
            store4 (erL + i, load4 (erL + i) + vgl * vv);
            store4 (erR + i, load4 (erR + i) + vgr * vv);
        }
        for (; i < first; ++i) { erL[i] += gl * v[i]; erR[i] += gr * v[i]; }
        if (first < n)
        {
            const float* v2 = rb;
            int j = first;
            for (; j + 4 <= n; j += 4)
            {
                const Float4 vv = load4 (v2 + (j - first));
                store4 (erL + j, load4 (erL + j) + vgl * vv);
                store4 (erR + j, load4 (erR + j) + vgr * vv);
            }
            for (; j < n; ++j) { erL[j] += gl * v2[j - first]; erR[j] += gr * v2[j - first]; }
        }
    }
    b.roomPos = (b.roomPos + n) & roomMask;

    if (boost)
    {
        // decorrelated copy of the mid change, into the side (cancels in mono); the allpasses are longer than a sub-block too
        float x[kSubBlock];
        std::copy (mid, mid + n, x);
        const Float4 vapG = four (apG);
        for (size_t k = 0; k < 3; ++k)
        {
            auto& buf = b.apBuf[k];
            int& pos = b.apPos[k];
            for (int done = 0; done < n;)
            {
                const int run = juce::jmin (n - done, (int) buf.size() - pos);
                float* line = buf.data() + pos;
                float* y = x + done;
                int i = 0;
                for (; i + 4 <= run; i += 4)
                {
                    const Float4 delayed = load4 (line + i);
                    const Float4 v = load4 (y + i) + vapG * delayed;
                    store4 (line + i, v);
                    store4 (y + i, delayed - vapG * v);
                }
                for (; i < run; ++i)
                {
                    const float delayed = line[i];
                    const float v = y[i] + apG * delayed;
                    line[i] = v;
                    y[i] = delayed - apG * v;
                }
                done += run;
                pos = pos + run < (int) buf.size() ? pos + run : 0;
            }
        }
        const Float4 vDirect = four (direct), vWidth = four (width), vRoom = four (room), vOne = four (1.0f);
        if (steadyDepth)
        {
            const float dd = target, om = 1.0f - dd, drg = dd * room;
            const Float4 vdd = four (dd), vom = four (om), vdrg = four (drg);
            int i = 0;
            for (; i + 4 <= n; i += 4)
            {
                const Float4 m = load4 (mid + i), s = load4 (side + i), wx = vWidth * load4 (x + i);
                const Float4 dm = vDirect * m, sw = s + wx;
                const Float4 sL = dm + sw, sR = dm - sw;
                store4 (io[0] + i, load4 (in[0] + i) + vom * load4 (dl + i) + vdd * sL + vdrg * load4 (erL + i));
                store4 (io[1] + i, load4 (in[1] + i) + vom * load4 (dr + i) + vdd * sR + vdrg * load4 (erR + i));
            }
            for (; i < n; ++i)
            {
                const float m = mid[i], s = side[i];
                const float sL = direct * m + s + width * x[i];
                const float sR = direct * m - s - width * x[i];
                io[0][i] = in[0][i] + om * dl[i] + dd * sL + drg * erL[i];
                io[1][i] = in[1][i] + om * dr[i] + dd * sR + drg * erR[i];
            }
        }
        else
        {
            int i = 0;
            for (; i + 4 <= n; i += 4)
            {
                const Float4 dd = load4 (depth + i), om = vOne - dd, m = load4 (mid + i), s = load4 (side + i);
                const Float4 dm = vDirect * m, sw = s + vWidth * load4 (x + i);
                const Float4 sL = dm + sw, sR = dm - sw;
                const Float4 drg = dd * vRoom;
                store4 (io[0] + i, load4 (in[0] + i) + om * load4 (dl + i) + dd * sL + drg * load4 (erL + i));
                store4 (io[1] + i, load4 (in[1] + i) + om * load4 (dr + i) + dd * sR + drg * load4 (erR + i));
            }
            for (; i < n; ++i)
            {
                const float dd = depth[i], m = mid[i], s = side[i];
                const float sL = direct * m + s + width * x[i];
                const float sR = direct * m - s - width * x[i];
                const float outL = in[0][i] + (1.0f - dd) * dl[i] + dd * sL;
                const float outR = in[1][i] + (1.0f - dd) * dr[i] + dd * sR;
                io[0][i] = outL + dd * room * erL[i];
                io[1][i] = outR + dd * room * erR[i];
            }
        }
    }
    else
    {
        // the cut leaves the centre: its mid part fades with depth, the side part stays
        const Float4 vRoom = four (room), vOne = four (1.0f);
        if (steadyDepth)
        {
            const float dd = target, om = 1.0f - dd, drg = dd * room;
            const Float4 vom = four (om), vdrg = four (drg);
            int i = 0;
            for (; i + 4 <= n; i += 4)
            {
                const Float4 omM = vom * load4 (mid + i), s = load4 (side + i);
                store4 (io[0] + i, load4 (in[0] + i) + omM + s + vdrg * load4 (erL + i));
                store4 (io[1] + i, load4 (in[1] + i) + omM - s + vdrg * load4 (erR + i));
            }
            for (; i < n; ++i)
            {
                const float omM = om * mid[i], s = side[i];
                io[0][i] = in[0][i] + omM + s + drg * erL[i];
                io[1][i] = in[1][i] + omM - s + drg * erR[i];
            }
        }
        else
        {
            int i = 0;
            for (; i + 4 <= n; i += 4)
            {
                const Float4 dd = load4 (depth + i), omM = (vOne - dd) * load4 (mid + i), s = load4 (side + i);
                const Float4 drg = dd * vRoom;
                store4 (io[0] + i, load4 (in[0] + i) + omM + s + drg * load4 (erL + i));
                store4 (io[1] + i, load4 (in[1] + i) + omM - s + drg * load4 (erR + i));
            }
            for (; i < n; ++i)
            {
                const float dd = depth[i], m = mid[i], s = side[i];
                const float outL = in[0][i] + (1.0f - dd) * m + s;
                const float outR = in[1][i] + (1.0f - dd) * m - s;
                io[0][i] = outL + dd * room * erL[i];
                io[1][i] = outR + dd * room * erR[i];
            }
        }
    }
}

//==============================================================================
void Engine::process (float* const* io, int numChannels, const float* const* sc, int numSc, int n) noexcept
{
    const int nc = juce::jmin (numChannels, numCh, 2);
    if (nc <= 0 || n <= 0) return;
    n = juce::jmin (n, maxBlock);

    // The dry input (for detectors, solo and bypass) and its latency-delayed copy. The delay lines run all the time, so
    // that nothing clicks when something starts to listen; without latency there is nothing to keep.
    const bool haveSc = sc != nullptr && numSc > 0;
    const bool linear = config.mode == ProcMode::linearPhase, delayed = config.latency > 0;
    const bool spectralOn = spectral.isPrepared();
    const bool soloing = soloBand >= 0 && soloBand < kMaxBands && bands[(size_t) soloBand].params.used;
    bypassMix.setTarget (global.bypass ? 1.0f : 0.0f);
    const bool bypassing = bypassMix.isSmoothing() || global.bypass;

    bool anyDetects = false;
    for (int bi = 0; bi < kMaxBands; ++bi)
    {
        const auto& b = bands[(size_t) bi];
        if (b.params.used && ((b.dynamic && ! b.spectral) || b.toneOnly)) { anyDetects = true; break; }
    }

    const bool later = getLatencySamples() > config.latency;   // stages after the EQ come later than `late`
    const bool needRawDry = later || (! delayed && (soloing || bypassing)) || (! linear && anyDetects);
    const bool needDry = delayed || needRawDry;
    if (needDry)
    {
        for (int c = 0; c < nc; ++c)
        {
            if (needRawDry) dry.copyFrom (c, 0, io[c], n);
            if (! delayed) continue;
            dryDelayed.copyFrom (c, 0, io[c], n);
            dryDelay.processChannel (c, dryDelayed.getWritePointer (c), n);
        }
        if (delayed) dryDelay.advance (n);
    }
    const bool needScDelayed = haveSc && (delayed || spectralOn || (soloing && soloTrigger && bands[(size_t) soloBand].params.sidechain));
    if (needScDelayed)
    {
        for (int c = 0; c < 2; ++c)
        {
            scDelayed.copyFrom (c, 0, sc[juce::jmin (c, numSc - 1)], n);
            if (delayed) scDelay.processChannel (c, scDelayed.getWritePointer (c), n);
        }
        if (delayed) scDelay.advance (n);
    }
    auto& late = delayed ? dryDelayed : dry;

    const float* dryPtr[2] = { (linear ? late : dry).getReadPointer (0), (linear ? late : dry).getReadPointer (nc > 1 ? 1 : 0) };
    const float* scPtr[2] = { nullptr, nullptr };
    if (haveSc)
    {
        scPtr[0] = linear ? scDelayed.getReadPointer (0) : sc[0];
        scPtr[1] = linear ? scDelayed.getReadPointer (1) : sc[juce::jmin (1, numSc - 1)];
    }

    bool audioModified = false;
    if (linear)
    {
        convolver.process (io, nc, n);
        audioModified = true;
    }

    // Detectors that only open a tone. Their bands' filters are at rest and stay with the others below.
    for (int bi = 0; bi < kMaxBands; ++bi)
        if (auto& b = bands[(size_t) bi]; b.toneOnly)
        {
            for (int pos = 0; pos < n; pos += kSubBlock) detect (bi, dryPtr, scPtr, haveSc, pos, juce::jmin ((int) kSubBlock, n - pos));
            b.dynDb = 0.0f;
        }

    // One band after the other over the whole block: they are in series, and detectors listen to the dry input.
    float* both[2] = { io[0], nc > 1 ? io[1] : io[0] };
    for (int bi = 0; bi < kMaxBands; ++bi)
    {
        auto& b = bands[(size_t) bi];
        if (! b.params.used) { b.wasActive = false; continue; }
        if (isSettled (b))
        {
            if (linear)
            {
                b.wasDynamic = b.dynamic;
                b.wasIir = false;
                continue;
            }
            if (nc == 1)
            {
                // Mono: collect ALL consecutive settled bands into one mono TDF cascade!
                constexpr int kMaxChainSecs = kMaxBands * eq::kMaxSections;
                EqCascade::MonoSection secs[kMaxChainSecs];
                int scCnt = 0;
                for (;;)
                {
                    auto& bs = bands[(size_t) bi];
                    bs.wasDynamic = bs.dynamic;
                    bs.wasIir = false;
                    if (bs.params.place != Placement::side)
                        scCnt += bs.filter.collectMonoSections (0, secs + scCnt, kMaxChainSecs - scCnt);
                    int next = bi + 1;
                    while (next < kMaxBands && ! bands[(size_t) next].params.used)
                    {
                        bands[(size_t) next].wasActive = false;
                        ++next;
                    }
                    if (next < kMaxBands && isSettled (bands[(size_t) next])) bi = next;
                    else { bi = next - 1; break; }
                }
                if (scCnt > 0)
                {
                    int k = 0;
                    for (; k + 4 <= scCnt; k += 4)
                    {
                        const BlockSectionPlan* ps[4] = { secs[k].plan, secs[k + 1].plan, secs[k + 2].plan, secs[k + 3].plan };
                        double* s1[4] = { secs[k].s1, secs[k + 1].s1, secs[k + 2].s1, secs[k + 3].s1 };
                        double* s2[4] = { secs[k].s2, secs[k + 1].s2, secs[k + 2].s2, secs[k + 3].s2 };
                        BlockSectionPlan::processMonoTdfCascade<4> (ps, s1, s2, both[0], n);
                    }
                    if (scCnt - k == 3)
                    {
                        const BlockSectionPlan* ps[3] = { secs[k].plan, secs[k + 1].plan, secs[k + 2].plan };
                        double* s1[3] = { secs[k].s1, secs[k + 1].s1, secs[k + 2].s1 };
                        double* s2[3] = { secs[k].s2, secs[k + 1].s2, secs[k + 2].s2 };
                        BlockSectionPlan::processMonoTdfCascade<3> (ps, s1, s2, both[0], n);
                    }
                    else if (scCnt - k == 2)
                    {
                        const BlockSectionPlan* ps[2] = { secs[k].plan, secs[k + 1].plan };
                        double* s1[2] = { secs[k].s1, secs[k + 1].s1 };
                        double* s2[2] = { secs[k].s2, secs[k + 1].s2 };
                        BlockSectionPlan::processMonoTdfCascade<2> (ps, s1, s2, both[0], n);
                    }
                    else if (scCnt - k == 1)
                        secs[k].plan->processMono (*secs[k].s1, *secs[k].s2, both[0], n);
                    audioModified = true;
                }
                continue;
            }

            // Stereo settled span: batch consecutive bands of the same domain (Stereo, L/R, or M/S) without
            // reordering across domain boundaries (preserves exact float32 precision even under -99 dBFS cuts!).
            constexpr int kMaxChainSecs = kMaxBands * eq::kMaxSections;
            auto runStereoTile = [] (const EqCascade::StereoSection* secs, Double2* st1, Double2* st2, int count, Double2* tile, int m) noexcept
            {
                int s = 0;
                for (; s + 4 <= count; s += 4)
                {
                    const BlockSectionPlan* ps[4] = { secs[s].plan, secs[s + 1].plan, secs[s + 2].plan, secs[s + 3].plan };
                    Double2* s1p[4] = { &st1[s], &st1[s + 1], &st1[s + 2], &st1[s + 3] };
                    Double2* s2p[4] = { &st2[s], &st2[s + 1], &st2[s + 2], &st2[s + 3] };
                    BlockSectionPlan::processDouble2TdfCascade<4> (ps, s1p, s2p, tile, m);
                }
                if (count - s == 3)
                {
                    const BlockSectionPlan* ps[3] = { secs[s].plan, secs[s + 1].plan, secs[s + 2].plan };
                    Double2* s1p[3] = { &st1[s], &st1[s + 1], &st1[s + 2] };
                    Double2* s2p[3] = { &st2[s], &st2[s + 1], &st2[s + 2] };
                    BlockSectionPlan::processDouble2TdfCascade<3> (ps, s1p, s2p, tile, m);
                }
                else if (count - s == 2)
                {
                    const BlockSectionPlan* ps[2] = { secs[s].plan, secs[s + 1].plan };
                    Double2* s1p[2] = { &st1[s], &st1[s + 1] };
                    Double2* s2p[2] = { &st2[s], &st2[s + 1] };
                    BlockSectionPlan::processDouble2TdfCascade<2> (ps, s1p, s2p, tile, m);
                }
                else if (count - s == 1)
                {
                    secs[s].plan->processDouble2 (st1[s], st2[s], tile, m);
                }
            };
            auto runPairTile = [] (const EqCascade::MonoSection* secsA, int nA, const EqCascade::MonoSection* secsB, int nB, Double2* tile, int m) noexcept
            {
                const int pairs = juce::jmin (nA, nB);
                int k = 0;
                for (; k + 3 <= pairs; k += 3)
                {
                    const BlockSectionPlan* pL[3] = { secsA[k].plan, secsA[k + 1].plan, secsA[k + 2].plan };
                    const BlockSectionPlan* pR[3] = { secsB[k].plan, secsB[k + 1].plan, secsB[k + 2].plan };
                    double* s1L[3] = { secsA[k].s1, secsA[k + 1].s1, secsA[k + 2].s1 };
                    double* s2L[3] = { secsA[k].s2, secsA[k + 1].s2, secsA[k + 2].s2 };
                    double* s1R[3] = { secsB[k].s1, secsB[k + 1].s1, secsB[k + 2].s1 };
                    double* s2R[3] = { secsB[k].s2, secsB[k + 1].s2, secsB[k + 2].s2 };
                    BlockSectionPlan::processDouble2TdfPair<3> (pL, s1L, s2L, pR, s1R, s2R, tile, m);
                }
                if (pairs - k == 2)
                {
                    const BlockSectionPlan* pL[2] = { secsA[k].plan, secsA[k + 1].plan };
                    const BlockSectionPlan* pR[2] = { secsB[k].plan, secsB[k + 1].plan };
                    double* s1L[2] = { secsA[k].s1, secsA[k + 1].s1 };
                    double* s2L[2] = { secsA[k].s2, secsA[k + 1].s2 };
                    double* s1R[2] = { secsB[k].s1, secsB[k + 1].s1 };
                    double* s2R[2] = { secsB[k].s2, secsB[k + 1].s2 };
                    BlockSectionPlan::processDouble2TdfPair<2> (pL, s1L, s2L, pR, s1R, s2R, tile, m);
                }
                else if (pairs - k == 1)
                {
                    BlockSectionPlan::processDouble2Pair (*secsA[k].plan, *secsA[k].s1, *secsA[k].s2,
                                                          *secsB[k].plan, *secsB[k].s1, *secsB[k].s2, tile, m);
                }
            };
            auto runMonoTail = [] (const EqCascade::MonoSection* secs, int start, int end, float* dst, int len) noexcept
            {
                int k = start;
                for (; k + 4 <= end; k += 4)
                {
                    const BlockSectionPlan* ps[4] = { secs[k].plan, secs[k + 1].plan, secs[k + 2].plan, secs[k + 3].plan };
                    double* s1[4] = { secs[k].s1, secs[k + 1].s1, secs[k + 2].s1, secs[k + 3].s1 };
                    double* s2[4] = { secs[k].s2, secs[k + 1].s2, secs[k + 2].s2, secs[k + 3].s2 };
                    BlockSectionPlan::processMonoTdfCascade<4> (ps, s1, s2, dst, len);
                }
                if (end - k == 3)
                {
                    const BlockSectionPlan* ps[3] = { secs[k].plan, secs[k + 1].plan, secs[k + 2].plan };
                    double* s1[3] = { secs[k].s1, secs[k + 1].s1, secs[k + 2].s1 };
                    double* s2[3] = { secs[k].s2, secs[k + 1].s2, secs[k + 2].s2 };
                    BlockSectionPlan::processMonoTdfCascade<3> (ps, s1, s2, dst, len);
                }
                else if (end - k == 2)
                {
                    const BlockSectionPlan* ps[2] = { secs[k].plan, secs[k + 1].plan };
                    double* s1[2] = { secs[k].s1, secs[k + 1].s1 };
                    double* s2[2] = { secs[k].s2, secs[k + 1].s2 };
                    BlockSectionPlan::processMonoTdfCascade<2> (ps, s1, s2, dst, len);
                }
                else if (end - k == 1)
                    secs[k].plan->processMono (*secs[k].s1, *secs[k].s2, dst, len);
            };

            const auto pl0 = b.params.place;
            if (pl0 == Placement::stereo)
            {
                EqCascade::StereoSection stSecs[kMaxChainSecs];
                int stCount = 0;
                for (;;)
                {
                    auto& bs = bands[(size_t) bi];
                    bs.wasDynamic = bs.dynamic;
                    bs.wasIir = false;
                    stCount += bs.filter.collectStereoSections (stSecs + stCount, kMaxChainSecs - stCount);
                    int next = bi + 1;
                    while (next < kMaxBands && ! bands[(size_t) next].params.used)
                    {
                        bands[(size_t) next].wasActive = false;
                        ++next;
                    }
                    if (next < kMaxBands && isSettled (bands[(size_t) next]) && bands[(size_t) next].params.place == Placement::stereo) bi = next;
                    else { bi = next - 1; break; }
                }
                if (stCount == 1)
                {
                    auto& s0 = stSecs[0];
                    s0.plan->processStereo (*s0.s1L, *s0.s2L, *s0.s1R, *s0.s2R, both[0], both[1], n);
                    audioModified = true;
                }
                else if (stCount > 1)
                {
                    constexpr int kTile = 64;
                    Double2 tile[kTile];
                    Double2 st1[kMaxChainSecs], st2[kMaxChainSecs];
                    for (int s = 0; s < stCount; ++s)
                    {
                        st1[s] = pair (*stSecs[s].s1L, *stSecs[s].s1R);
                        st2[s] = pair (*stSecs[s].s2L, *stSecs[s].s2R);
                    }
                    for (int off = 0; off < n; off += kTile)
                    {
                        const int m = juce::jmin (kTile, n - off);
                        int i = 0;
                        for (; i + 4 <= m; i += 4)
                        {
                            Double2 l01, l23, r01, r23;
                            widen (load4 (both[0] + off + i), l01, l23);
                            widen (load4 (both[1] + off + i), r01, r23);
                            tile[i]     = zipLow (l01, r01);
                            tile[i + 1] = zipHigh (l01, r01);
                            tile[i + 2] = zipLow (l23, r23);
                            tile[i + 3] = zipHigh (l23, r23);
                        }
                        for (; i < m; ++i) tile[i] = pair ((double) both[0][off + i], (double) both[1][off + i]);
                        runStereoTile (stSecs, st1, st2, stCount, tile, m);
                        i = 0;
                        for (; i + 4 <= m; i += 4)
                        {
                            store4 (both[0] + off + i, narrow (zipLow (tile[i], tile[i + 1]), zipLow (tile[i + 2], tile[i + 3])));
                            store4 (both[1] + off + i, narrow (zipHigh (tile[i], tile[i + 1]), zipHigh (tile[i + 2], tile[i + 3])));
                        }
                        for (; i < m; ++i)
                        {
                            both[0][off + i] = (float) first (tile[i]);
                            both[1][off + i] = (float) second (tile[i]);
                        }
                    }
                    for (int s = 0; s < stCount; ++s)
                    {
                        *stSecs[s].s1L = flushDenormal (first (st1[s]));  *stSecs[s].s2L = flushDenormal (first (st2[s]));
                        *stSecs[s].s1R = flushDenormal (second (st1[s])); *stSecs[s].s2R = flushDenormal (second (st2[s]));
                    }
                    audioModified = true;
                }
                continue;
            }
            const bool isLR = (pl0 == Placement::left || pl0 == Placement::right);
            EqCascade::MonoSection secsA[kMaxChainSecs], secsB[kMaxChainSecs];
            int nA = 0, nB = 0;
            for (;;)
            {
                auto& bm = bands[(size_t) bi];
                bm.wasDynamic = bm.dynamic;
                bm.wasIir = false;
                const auto plm = bm.params.place;
                if (plm == Placement::left || plm == Placement::mid)
                    nA += bm.filter.collectMonoSections (0, secsA + nA, kMaxChainSecs - nA);
                else
                    nB += bm.filter.collectMonoSections (1, secsB + nB, kMaxChainSecs - nB);
                int next = bi + 1;
                while (next < kMaxBands && ! bands[(size_t) next].params.used)
                {
                    bands[(size_t) next].wasActive = false;
                    ++next;
                }
                if (next < kMaxBands && isSettled (bands[(size_t) next]))
                {
                    const auto np = bands[(size_t) next].params.place;
                    if (isLR ? (np == Placement::left || np == Placement::right) : (np == Placement::mid || np == Placement::side))
                    {
                        bi = next;
                        continue;
                    }
                }
                bi = next - 1;
                break;
            }
            if (nA > 0 || nB > 0)
            {
                audioModified = true;
                const int pairs = juce::jmin (nA, nB);
                if (isLR)
                {
                    if (pairs > 0)
                    {
                        constexpr int kTile = 64;
                        Double2 tile[kTile];
                        for (int off = 0; off < n; off += kTile)
                        {
                            const int m = juce::jmin (kTile, n - off);
                            int i = 0;
                            for (; i + 4 <= m; i += 4)
                            {
                                Double2 l01, l23, r01, r23;
                                widen (load4 (both[0] + off + i), l01, l23);
                                widen (load4 (both[1] + off + i), r01, r23);
                                tile[i]     = zipLow (l01, r01);
                                tile[i + 1] = zipHigh (l01, r01);
                                tile[i + 2] = zipLow (l23, r23);
                                tile[i + 3] = zipHigh (l23, r23);
                            }
                            for (; i < m; ++i) tile[i] = pair ((double) both[0][off + i], (double) both[1][off + i]);
                            runPairTile (secsA, nA, secsB, nB, tile, m);
                            i = 0;
                            for (; i + 4 <= m; i += 4)
                            {
                                store4 (both[0] + off + i, narrow (zipLow (tile[i], tile[i + 1]), zipLow (tile[i + 2], tile[i + 3])));
                                store4 (both[1] + off + i, narrow (zipHigh (tile[i], tile[i + 1]), zipHigh (tile[i + 2], tile[i + 3])));
                            }
                            for (; i < m; ++i)
                            {
                                both[0][off + i] = (float) first (tile[i]);
                                both[1][off + i] = (float) second (tile[i]);
                            }
                        }
                    }
                    if (pairs < nA) runMonoTail (secsA, pairs, nA, both[0], n);
                    if (pairs < nB) runMonoTail (secsB, pairs, nB, both[1], n);
                }
                else
                {
                    if (nA == nB)
                    {
                        constexpr int kTile = 64;
                        Double2 tile[kTile];
                        const Float4 vHalf = four (0.5f);
                        for (int off = 0; off < n; off += kTile)
                        {
                            const int m = juce::jmin (kTile, n - off);
                            int i = 0;
                            for (; i + 4 <= m; i += 4)
                            {
                                const Float4 lv = load4 (both[0] + off + i), rv = load4 (both[1] + off + i);
                                Double2 m01, m23, s01, s23;
                                widen ((lv + rv) * vHalf, m01, m23);
                                widen ((lv - rv) * vHalf, s01, s23);
                                tile[i]     = zipLow (m01, s01);
                                tile[i + 1] = zipHigh (m01, s01);
                                tile[i + 2] = zipLow (m23, s23);
                                tile[i + 3] = zipHigh (m23, s23);
                            }
                            for (; i < m; ++i)
                                tile[i] = pair ((double) (0.5f * (both[0][off + i] + both[1][off + i])),
                                                (double) (0.5f * (both[0][off + i] - both[1][off + i])));
                            runPairTile (secsA, nA, secsB, nB, tile, m);
                            i = 0;
                            for (; i + 4 <= m; i += 4)
                            {
                                const Float4 mv = narrow (zipLow  (tile[i], tile[i + 1]), zipLow  (tile[i + 2], tile[i + 3]));
                                const Float4 sv = narrow (zipHigh (tile[i], tile[i + 1]), zipHigh (tile[i + 2], tile[i + 3]));
                                store4 (both[0] + off + i, mv + sv);
                                store4 (both[1] + off + i, mv - sv);
                            }
                            for (; i < m; ++i)
                            {
                                const float mv = (float) first (tile[i]), sv = (float) second (tile[i]);
                                both[0][off + i] = mv + sv;
                                both[1][off + i] = mv - sv;
                            }
                        }
                    }
                    else
                    {
                        float* mp = ms.getWritePointer (0);
                        float* sp = ms.getWritePointer (1);
                        const Float4 vHalf = four (0.5f);
                        if (pairs > 0)
                        {
                            constexpr int kTile = 64;
                            Double2 tile[kTile];
                            for (int off = 0; off < n; off += kTile)
                            {
                                const int m = juce::jmin (kTile, n - off);
                                int i = 0;
                                for (; i + 4 <= m; i += 4)
                                {
                                    const Float4 lv = load4 (both[0] + off + i), rv = load4 (both[1] + off + i);
                                    Double2 m01, m23, s01, s23;
                                    widen ((lv + rv) * vHalf, m01, m23);
                                    widen ((lv - rv) * vHalf, s01, s23);
                                    tile[i]     = zipLow (m01, s01);
                                    tile[i + 1] = zipHigh (m01, s01);
                                    tile[i + 2] = zipLow (m23, s23);
                                    tile[i + 3] = zipHigh (m23, s23);
                                }
                                for (; i < m; ++i)
                                    tile[i] = pair ((double) (0.5f * (both[0][off + i] + both[1][off + i])),
                                                    (double) (0.5f * (both[0][off + i] - both[1][off + i])));
                                runPairTile (secsA, nA, secsB, nB, tile, m);
                                i = 0;
                                for (; i + 4 <= m; i += 4)
                                {
                                    store4 (mp + off + i, narrow (zipLow  (tile[i], tile[i + 1]), zipLow  (tile[i + 2], tile[i + 3])));
                                    store4 (sp + off + i, narrow (zipHigh (tile[i], tile[i + 1]), zipHigh (tile[i + 2], tile[i + 3])));
                                }
                                for (; i < m; ++i) { mp[off + i] = (float) first (tile[i]); sp[off + i] = (float) second (tile[i]); }
                            }
                        }
                        else
                        {
                            int i = 0;
                            for (; i + 4 <= n; i += 4)
                            {
                                const Float4 lv = load4 (both[0] + i), rv = load4 (both[1] + i);
                                store4 (mp + i, (lv + rv) * vHalf);
                                store4 (sp + i, (lv - rv) * vHalf);
                            }
                            for (; i < n; ++i) encodeMidSide (both[0][i], both[1][i], mp[i], sp[i]);
                        }
                        if (pairs < nA) runMonoTail (secsA, pairs, nA, mp, n);
                        if (pairs < nB) runMonoTail (secsB, pairs, nB, sp, n);
                        int i = 0;
                        for (; i + 4 <= n; i += 4)
                        {
                            const Float4 mv = load4 (mp + i), sv = load4 (sp + i);
                            store4 (both[0] + i, mv + sv);
                            store4 (both[1] + i, mv - sv);
                        }
                        for (; i < n; ++i) decodeMidSide (mp[i], sp[i], both[0][i], both[1][i]);
                    }
                }
            }
            continue;
        }
        runBand (bi, both, dryPtr, scPtr, haveSc, n);
        if (b.active) audioModified = true;
    }

    if (config.mode == ProcMode::naturalPhase)
    {
        convolver.process (io, nc, n);
        audioModified = true;
    }

    if (soloing) { processSolo (io, n); audioModified = true; }
    else         lastSoloBand = -2;

    if (spectralOn)
    {
        const float* d[2] = { late.getReadPointer (0), late.getReadPointer (nc > 1 ? 1 : 0) };
        const float* s[2] = { scDelayed.getReadPointer (0), scDelayed.getReadPointer (1) };
        spectral.process (io, nc, d, haveSc ? s : nullptr, soloing, n, ! audioModified && ! delayed);
    }

    if (tone.process (io, nc, spectralOn ? spectral.getExtracted() : nullptr, soloing ? (soloTrigger ? (int) ToneStage::kNone : soloBand) : -1, n))
        audioModified = true;

    applyCharacter (io, n);

    // Output: gain (+ auto gain), balance (left / right, or mid / side), polarity.
    const float targetAg = autoGainDb.load (std::memory_order_relaxed);
    const bool agMoving = ! juce::exactlyEqual (targetAg, autoGainSmoothed);
    const bool midSide = nc > 1 && global.panMidSide;
    auto applyOutputChunk = [&] (float* x, float* y, int len) noexcept
    {
        if (agMoving) autoGainSmoothed += 0.2f * (targetAg - autoGainSmoothed);
        const float db = global.outGainDb + (global.autoGain ? autoGainSmoothed : 0.0f);
        if (! juce::exactlyEqual (db, outputDb)) { outputDb = db; outputGain = dbToGain (db); }
        const float g = outputGain * (global.phaseInvert ? -1.0f : 1.0f);
        gainL.setTarget (g * (global.pan > 0.0f ? 1.0f - global.pan : 1.0f));   // left, or mid
        gainR.setTarget (g * (global.pan < 0.0f ? 1.0f + global.pan : 1.0f));   // right, or side
        if (gainL.isSmoothing() || gainR.isSmoothing())
        {
            if (midSide)
                for (int i = 0; i < len; ++i)
                {
                    const float a = gainL.getNext(), b = gainR.getNext();
                    const float m = 0.5f * (x[i] + y[i]) * a;
                    const float s = 0.5f * (x[i] - y[i]) * b;
                    x[i] = m + s;
                    y[i] = m - s;
                }
            else if (y != nullptr)
                for (int i = 0; i < len; ++i)
                {
                    x[i] *= gainL.getNext();
                    y[i] *= gainR.getNext();
                }
            else
                for (int i = 0; i < len; ++i)
                {
                    x[i] *= gainL.getNext();
                    (void) gainR.getNext();
                }
        }
        else
        {
            const float a = gainL.getCurrent(), b = gainR.getCurrent();
            if (midSide)
            {
                if (! (juce::exactlyEqual (a, 1.0f) && juce::exactlyEqual (b, 1.0f)))
                {
                    const Float4 half = four (0.5f), va = four (a), vb = four (b);
                    int i = 0;
                    for (; i + 4 <= len; i += 4)
                    {
                        const Float4 lx = load4 (x + i), ly = load4 (y + i);
                        const Float4 m = half * (lx + ly) * va;
                        const Float4 s = half * (lx - ly) * vb;
                        store4 (x + i, m + s);
                        store4 (y + i, m - s);
                    }
                    for (; i < len; ++i)
                    {
                        const float m = 0.5f * (x[i] + y[i]) * a;
                        const float s = 0.5f * (x[i] - y[i]) * b;
                        x[i] = m + s;
                        y[i] = m - s;
                    }
                }
            }
            else
            {
                if (! juce::exactlyEqual (a, 1.0f))
                {
                    const Float4 va = four (a);
                    int i = 0;
                    for (; i + 4 <= len; i += 4) store4 (x + i, load4 (x + i) * va);
                    for (; i < len; ++i) x[i] *= a;
                }
                if (y != nullptr && ! juce::exactlyEqual (b, 1.0f))
                {
                    const Float4 vb = four (b);
                    int i = 0;
                    for (; i + 4 <= len; i += 4) store4 (y + i, load4 (y + i) * vb);
                    for (; i < len; ++i) y[i] *= b;
                }
            }
        }
    };
    if (agMoving && global.autoGain && n > 64)
    {
        for (int pos = 0; pos < n; pos += 64)
            applyOutputChunk (io[0] + pos, nc > 1 ? io[1] + pos : nullptr, juce::jmin (64, n - pos));
    }
    else
    {
        if (agMoving && n > 64)
            for (int rem = n - 64; rem > 0; rem -= 64)
                autoGainSmoothed += 0.2f * (targetAg - autoGainSmoothed);
        applyOutputChunk (io[0], nc > 1 ? io[1] : nullptr, n);
    }

    // Soft bypass, latency compensated (without a later stage, bypassDelay has the exact same latency as dryDelay).
    if (later)
    {
        for (int c = 0; c < nc; ++c)
        {
            bypassBuf.copyFrom (c, 0, dry, c, 0, n);
            bypassDelay.processChannel (c, bypassBuf.getWritePointer (c), n);
        }
        bypassDelay.advance (n);
    }
    if (bypassing)
    {
        const auto& src = later ? bypassBuf : late;
        if (bypassMix.isSmoothing())
        {
            for (int i = 0; i < n; ++i)
            {
                const float m = bypassMix.getNext();
                for (int c = 0; c < nc; ++c)
                    io[c][i] += m * (src.getReadPointer (c)[i] - io[c][i]);
            }
        }
        else
        {
            const float m = bypassMix.getCurrent();
            if (juce::exactlyEqual (m, 1.0f))
                for (int c = 0; c < nc; ++c)
                    juce::FloatVectorOperations::copy (io[c], src.getReadPointer (c), n);
            else if (! juce::exactlyEqual (m, 0.0f))
            {
                const Float4 vm = four (m);
                for (int c = 0; c < nc; ++c)
                {
                    float* dst = io[c];
                    const float* s = src.getReadPointer (c);
                    int i = 0;
                    for (; i + 4 <= n; i += 4)
                    {
                        const Float4 d = load4 (dst + i);
                        store4 (dst + i, d + vm * (load4 (s + i) - d));
                    }
                    for (; i < n; ++i) dst[i] += m * (s[i] - dst[i]);
                }
            }
        }
    }
}

bool Engine::isSettled (const Band& b) const noexcept
{
    const bool detects = b.dynamic && ! b.spectral;
    if (! b.active || ! b.wasActive || detects || b.params.hasDepth() || (b.wasDynamic && ! b.dynamic) || ! juce::exactlyEqual (b.dynDb, 0.0f)) return false;
    if (config.mode == ProcMode::linearPhase) return ! (b.depthNow > 0.0f);   // the FIR does it
    return ! b.designDirty && ! b.filter.isGliding() && ! (b.depthNow > 0.0f) && juce::exactlyEqual (b.designedDyn, 0.0f);
}

/** One band over a block: in sub-blocks where something moves, in one go where nothing does. */
void Engine::runBand (int bi, float* const* io, const float* const* dryPtr, const float* const* scPtr, bool haveSc, int n) noexcept
{
    auto& b = bands[(size_t) bi];
    const bool linear = config.mode == ProcMode::linearPhase;
    const bool detects = b.dynamic && ! b.spectral, depth = b.params.hasDepth();

    for (int pos = 0; pos < n;)
    {
        const int k = isSettled (b) ? n - pos : juce::jmin (kSubBlock, n - pos);
        float* sub[2] = { io[0] + pos, io[1] + pos };

        if (detects)
        {
            detect (bi, dryPtr, scPtr, haveSc, pos, k);
        }
        else if (! juce::exactlyEqual (b.dynDb, 0.0f) || b.wasDynamic)
        {
            b.dynDb = 0.0f;
            meters[(size_t) bi].dynDb.store (0.0f, std::memory_order_relaxed);
        }
        b.wasDynamic = b.dynamic;
        pos += k;

        if (! b.active) { b.wasActive = false; continue; }

        if (! linear)
        {
            if (! b.wasActive) { b.filter.reset(); updateBandDesign (b, false); }
            else if (b.designDirty || (b.dynamic && std::abs (b.dynDb - b.designedDyn) > 0.05f)) updateBandDesign (b, true);   // 0.05 dB steps, glided
            applyBandWithDepth (b, bi, sub, k);
        }
        else if (depth)
        {
            // linear phase: depth bands are IIR bands (the FIR leaves them out)
            if (! b.wasActive || ! b.wasIir) { b.filter.reset(); updateBandDesign (b, false); }
            else if (b.designDirty || (b.dynamic && std::abs (b.dynDb - b.designedDyn) > 0.05f)) updateBandDesign (b, true);
            applyBandWithDepth (b, bi, sub, k);
            b.wasIir = true;
            b.wasActive = true;
            continue;
        }
        else if (detects)
        {
            if (std::abs (b.dynDb - b.deltaDyn) > 0.05f || b.designDirty)
            {
                BandParams d = b.params;
                d.gain = 0.0f;
                b.delta.setDesign (eq::designDigital (makeSpec (d, global.gainScale, b.dynDb), sampleRate), b.wasActive);
                b.deltaDyn = b.dynDb;
                b.designDirty = false;
            }
            applyBand (b, b.delta, sub, k);
        }
        b.wasIir = false;
        b.wasActive = true;
    }
}

void Engine::processSolo (float* const* io, int n) noexcept
{
    const auto& b = bands[(size_t) soloBand];
    const auto& p = b.params;

    if (soloBand != lastSoloBand || soloTrigger != lastSoloTrigger || ! (p == soloParams))
    {
        soloHasA = soloHasB = false;
        eq::Digital da, db;
        auto spec = [] (Shape s, float f, float q) { EqBandSpec e; e.shape = s; e.freq = f; e.q = q; e.order = 2; return e; };

        if (soloTrigger && p.trigger == Trigger::free)
        {
            da = eq::designDigital (spec (Shape::lowCut, juce::jmin (p.trigLo, p.trigHi), 0.7071f), sampleRate);
            db = eq::designDigital (spec (Shape::highCut, juce::jmax (p.trigLo, p.trigHi), 0.7071f), sampleRate);
            soloHasA = soloHasB = true;
        }
        else
        {
            switch (p.shape)
            {
                case Shape::lowShelf: case Shape::lowCut:
                    da = eq::designDigital (spec (Shape::highCut, p.freq, 0.7071f), sampleRate); soloHasA = true; break;
                case Shape::highShelf: case Shape::highCut: case Shape::tiltShelf:
                    da = eq::designDigital (spec (Shape::lowCut, p.freq, 0.7071f), sampleRate); soloHasA = true; break;
                case Shape::flatTilt:
                    break;
                case Shape::bell: case Shape::notch: case Shape::bandPass: case Shape::allPass:
                    da = eq::designDigital (spec (Shape::bandPass, p.freq, juce::jmax (0.4f, effectiveQ (p, p.gain))), sampleRate); soloHasA = true; break;
            }
        }

        const bool fresh = soloBand != lastSoloBand || soloTrigger != lastSoloTrigger;
        if (soloHasA) soloFilterA.setDesign (da, ! fresh);
        if (soloHasB) soloFilterB.setDesign (db, ! fresh);
        if (fresh) { soloFilterA.reset(); soloFilterB.reset(); }
        lastSoloBand = soloBand;
        lastSoloTrigger = soloTrigger;
        soloParams = p;
    }

    const bool useSc = soloTrigger && p.sidechain;
    const int nc = juce::jmin (numCh, 2);
    const auto& srcBuf = useSc ? scDelayed : (config.latency > 0 ? dryDelayed : dry);
    for (int c = 0; c < nc; ++c)
        juce::FloatVectorOperations::copy (io[c], srcBuf.getReadPointer (c), n);
    if (nc > 1)
    {
        if (soloHasA) soloFilterA.process (io[0], io[1], n);
        if (soloHasB) soloFilterB.process (io[0], io[1], n);
    }
    else
    {
        if (soloHasA) soloFilterA.process (0, io[0], n);
        if (soloHasB) soloFilterB.process (0, io[0], n);
    }
    soloFilterA.advance();
    soloFilterB.advance();
}

void Engine::applyCharacter (float* const* io, int n) noexcept
{
    if (global.character == Character::clean) return;

    const bool warm = global.character == Character::warm;
    static const float kWarmTb = std::tanh (1.1f * 0.12f);
    static const float kWarmNorm = 1.0f / (1.1f * (1.0f - kWarmTb * kWarmTb));
    const int nc = juce::jmin (numCh, 2);

    if (warm)
    {
        constexpr float d = 1.1f, bias = 0.12f;
        const float tb = kWarmTb, norm = kWarmNorm;
        const Float4 vd = four (d), vbias = four (bias), vtb = four (tb), vnorm = four (norm);
        for (int c = 0; c < nc; ++c)
        {
            float* x = io[c];
            int i = 0;
            for (; i + 4 <= n; i += 4)
                store4 (x + i, (quickTanh (vd * (load4 (x + i) + vbias)) - vtb) * vnorm);
            for (; i < n; ++i)
                x[i] = (quickTanh (d * (x[i] + bias)) - tb) * norm;
        }
        if (nc > 1) dcBlocker.process (io[0], io[1], n);
        else        dcBlocker.process (io[0], n, 0);
    }
    else
    {
        constexpr float d = 0.8f, norm = 1.25f;
        const Float4 vd = four (d), vnorm = four (norm);
        for (int c = 0; c < nc; ++c)
        {
            float* x = io[c];
            int i = 0;
            for (; i + 4 <= n; i += 4)
                store4 (x + i, quickTanh (vd * load4 (x + i)) * vnorm);
            for (; i < n; ++i)
                x[i] = quickTanh (d * x[i]) * norm;
        }
    }
}

} // namespace steq
