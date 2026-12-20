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

void Engine::prepare (double sr, int maxBlockSize, int numChannels, ProcMode mode, int resolution, bool spectralOn)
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
    setMode (mode, resolution, spectralOn);
    reset();
}

bool Engine::needsModeChange (ProcMode mode, int resolution, bool spectralOn) const noexcept
{
    if (config.mode != mode) return true;
    if (mode == ProcMode::linearPhase && PhaseConfig::make (mode, resolution, sampleRate).firLength != config.firLength) return true;
    if (spectralOn != spectral.isPrepared()) return true;
    return spectralOn && SpectralDynamics::fftOrderFor (resolution, sampleRate) != spectral.getFftOrder();
}

void Engine::setMode (ProcMode mode, int resolution, bool spectralOn)
{
    config = PhaseConfig::make (mode, resolution, sampleRate);
    if (spectralOn) spectral.prepare (sampleRate, SpectralDynamics::fftOrderFor (resolution, sampleRate), numCh);
    else            spectral.release();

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
        b.designDirty = true;
        b.params = p;
    }
    b.active = p.isActive();
    b.dynamic = b.active && p.isDynamic();
    b.spectral = b.dynamic && p.isSpectral() && spectral.isPrepared();
    if (spectral.isPrepared()) spectral.setBand (index, p, global.gainScale);
}

void Engine::setGlobal (const GlobalSettings& g) noexcept
{
    if (! juce::exactlyEqual (g.gainScale, global.gainScale))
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

void Engine::runDetector (int index, const float* const* src, int numSrc, int n) noexcept
{
    auto& b = bands[(size_t) index];
    if (b.detectorDirty) updateDetector (b);

    const float* L = src[0];
    const float* R = numSrc > 1 ? src[1] : src[0];
    float x[kSubBlock], y[kSubBlock];
    const bool both = b.params.place == Placement::stereo;
    switch (b.params.place)
    {
        case Placement::stereo: std::copy (L, L + n, x); std::copy (R, R + n, y); break;
        case Placement::left:   std::copy (L, L + n, x); break;
        case Placement::right:  std::copy (R, R + n, x); break;
        case Placement::mid:    for (int i = 0; i < n; ++i) x[i] = 0.5f * (L[i] + R[i]); break;
        case Placement::side:   for (int i = 0; i < n; ++i) x[i] = 0.5f * (L[i] - R[i]); break;
    }
    for (int k = 0; k < 2; ++k)
        if (k == 0 ? b.det0 : b.det1)
        {
            if (both) b.detector[(size_t) k].process (x, y, n);
            else      b.detector[(size_t) k].process (x, n, 0);
        }
    if (both) for (int i = 0; i < n; ++i) x[i] = juce::jmax (std::abs (x[i]), std::abs (y[i]));
    else      for (int i = 0; i < n; ++i) x[i] = std::abs (x[i]);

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
        b.avgDb += (float) (1.0 - std::exp (-(double) n / (sampleRate * 2.5))) * (level - b.avgDb);

    const float thr = b.params.dynAuto ? juce::jlimit (-80.0f, 0.0f, b.avgDb + 4.0f) : b.params.dynThresh;
    const float over = level - thr;
    constexpr float knee = 6.0f;
    const float t = over <= -0.5f * knee ? 0.0f : (over < 0.5f * knee ? (over + 0.5f * knee) * (over + 0.5f * knee) / (2.0f * knee) : over);
    const float amount = 1.0f - std::exp (-t / 8.0f);
    b.dynDb = b.params.dynRange * amount;

    auto& m = meters[(size_t) index];
    m.dynDb.store (b.dynDb, std::memory_order_relaxed);
    m.levelDb.store (level, std::memory_order_relaxed);
    m.thresholdDb.store (thr, std::memory_order_relaxed);
}

void Engine::updateBandDesign (Band& b, bool glide) noexcept
{
    const float dyn = b.dynamic && ! b.spectral ? b.dynDb : 0.0f;
    // natural phase: analog-matched cuts (their error stays bounded, so the correction FIR can make them analog)
    const auto style = config.mode == ProcMode::naturalPhase ? eq::CutStyle::matched : eq::CutStyle::bilinear;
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
            for (int i = 0; i < n; ++i) encodeMidSide (io[0][i], io[1][i], m[i], s[i]);
            if (b.params.place == Placement::mid) cascade.process (0, m, n);
            else                                  cascade.process (1, s, n);
            for (int i = 0; i < n; ++i) decodeMidSide (m[i], s[i], io[0][i], io[1][i]);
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
    float d = b.depthNow;
    for (int i = 0; i < n; ++i)
    {
        d = d < target ? juce::jmin (target, d + depthStep) : juce::jmax (target, d - depthStep);
        depth[i] = d;
    }
    b.depthNow = d;
    for (int i = 0; i < n; ++i)
    {
        dl[i] = io[0][i] - in[0][i];
        dr[i] = io[1][i] - in[1][i];
        mid[i] = 0.5f * (dl[i] + dr[i]);
        side[i] = 0.5f * (dl[i] - dr[i]);
    }

    // early reflections of the boost's mid part (always read, so tails fade out when it turns into a cut). Every tap is
    // longer than a sub-block, so writing it first and reading all taps afterwards changes nothing.
    const int size = roomMask + 1;
    float* rb = b.roomBuf.data();
    float lp = b.roomLp;
    for (int i = 0; i < n; ++i)
    {
        lp += roomLpCoeff * ((boost ? mid[i] : 0.0f) - lp);
        rb[(b.roomPos + i) & roomMask] = lp;
    }
    b.roomLp = lp;
    for (const auto& t : roomTaps)
    {
        const int at = (b.roomPos - t.delay) & roomMask, first = juce::jmin (n, size - at);
        const float gl = t.gl, gr = t.gr;
        const float* v = rb + at;
        for (int i = 0; i < first; ++i) { erL[i] += gl * v[i]; erR[i] += gr * v[i]; }
        v = rb - first;
        for (int i = first; i < n; ++i) { erL[i] += gl * v[i]; erR[i] += gr * v[i]; }
    }
    b.roomPos = (b.roomPos + n) & roomMask;

    if (boost)
    {
        // decorrelated copy of the mid change, into the side (cancels in mono); the allpasses are longer than a sub-block too
        float x[kSubBlock];
        std::copy (mid, mid + n, x);
        for (size_t k = 0; k < 3; ++k)
        {
            auto& buf = b.apBuf[k];
            int& pos = b.apPos[k];
            for (int done = 0; done < n;)
            {
                const int run = juce::jmin (n - done, (int) buf.size() - pos);
                float* line = buf.data() + pos;
                float* y = x + done;
                for (int i = 0; i < run; ++i)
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
        for (int i = 0; i < n; ++i)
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
    else
    {
        // the cut leaves the centre: its mid part fades with depth, the side part stays
        for (int i = 0; i < n; ++i)
        {
            const float dd = depth[i], m = mid[i], s = side[i];
            const float outL = in[0][i] + (1.0f - dd) * m + s;
            const float outR = in[1][i] + (1.0f - dd) * m - s;
            io[0][i] = outL + dd * room * erL[i];
            io[1][i] = outR + dd * room * erR[i];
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
    for (int c = 0; c < 2; ++c)
    {
        dry.copyFrom (c, 0, io[juce::jmin (c, nc - 1)], n);
        if (! delayed) continue;
        dryDelayed.copyFrom (c, 0, dry, c, 0, n);
        dryDelay.processChannel (c, dryDelayed.getWritePointer (c), n);
    }
    if (delayed) dryDelay.advance (n);
    if (haveSc)
    {
        for (int c = 0; c < 2; ++c)
        {
            scDelayed.copyFrom (c, 0, sc[juce::jmin (c, numSc - 1)], n);
            if (delayed) scDelay.processChannel (c, scDelayed.getWritePointer (c), n);
        }
        if (delayed) scDelay.advance (n);
    }
    auto& late = delayed ? dryDelayed : dry;

    const float* dryPtr[2] = { (linear ? late : dry).getReadPointer (0), (linear ? late : dry).getReadPointer (1) };
    const float* scPtr[2] = { nullptr, nullptr };
    if (haveSc)
    {
        scPtr[0] = linear ? scDelayed.getReadPointer (0) : sc[0];
        scPtr[1] = linear ? scDelayed.getReadPointer (1) : sc[juce::jmin (1, numSc - 1)];
    }

    if (linear)
        convolver.process (io, nc, n);

    // One band after the other over the whole block: they are in series, and detectors listen to the dry input.
    float* both[2] = { io[0], nc > 1 ? io[1] : io[0] };
    for (int bi = 0; bi < kMaxBands; ++bi)
    {
        auto& b = bands[(size_t) bi];
        if (! b.params.used) { b.wasActive = false; continue; }
        if (nc > 1 && b.params.place == Placement::stereo && isSettled (b))
        {
            if (! linear) b.filter.process (both[0], both[1], n);
            b.wasDynamic = b.dynamic;
            b.wasIir = false;
            continue;
        }
        runBand (bi, both, dryPtr, scPtr, haveSc, n);
    }

    if (config.mode == ProcMode::naturalPhase)
        convolver.process (io, nc, n);

    const bool soloing = soloBand >= 0 && soloBand < kMaxBands && bands[(size_t) soloBand].params.used;
    if (soloing) processSolo (io, n);
    else         lastSoloBand = -2;

    if (spectral.isPrepared())
    {
        const float* d[2] = { late.getReadPointer (0), late.getReadPointer (1) };
        const float* s[2] = { scDelayed.getReadPointer (0), scDelayed.getReadPointer (1) };
        spectral.process (io, nc, d, haveSc ? s : nullptr, soloing, n);
    }

    applyCharacter (io, n);

    // Output: gain (+ auto gain), balance (left / right, or mid / side), polarity.
    autoGainSmoothed += 0.2f * (autoGainDb.load (std::memory_order_relaxed) - autoGainSmoothed);
    const float db = global.outGainDb + (global.autoGain ? autoGainSmoothed : 0.0f);
    if (! juce::exactlyEqual (db, outputDb)) { outputDb = db; outputGain = dbToGain (db); }
    const float g = outputGain * (global.phaseInvert ? -1.0f : 1.0f);
    gainL.setTarget (g * (global.pan > 0.0f ? 1.0f - global.pan : 1.0f));   // left, or mid
    gainR.setTarget (g * (global.pan < 0.0f ? 1.0f + global.pan : 1.0f));   // right, or side
    float* x = io[0];
    float* y = nc > 1 ? io[1] : nullptr;
    const bool midSide = nc > 1 && global.panMidSide;
    if (gainL.isSmoothing() || gainR.isSmoothing())
    {
        for (int i = 0; i < n; ++i)
        {
            const float a = gainL.getNext(), b = gainR.getNext();
            if (midSide)
            {
                const float m = 0.5f * (x[i] + y[i]) * a;
                const float s = 0.5f * (x[i] - y[i]) * b;
                x[i] = m + s;
                y[i] = m - s;
            }
            else
            {
                x[i] *= a;
                if (y != nullptr) y[i] *= b;
            }
        }
    }
    else
    {
        const float a = gainL.getCurrent(), b = gainR.getCurrent();
        if (midSide)
            for (int i = 0; i < n; ++i)
            {
                const float m = 0.5f * (x[i] + y[i]) * a;
                const float s = 0.5f * (x[i] - y[i]) * b;
                x[i] = m + s;
                y[i] = m - s;
            }
        else
        {
            for (int i = 0; i < n; ++i) x[i] *= a;
            if (y != nullptr) for (int i = 0; i < n; ++i) y[i] *= b;
        }
    }

    // Soft bypass, latency compensated (the delay line always runs so switching is click-free).
    const bool waits = getLatencySamples() > 0;
    bypassMix.setTarget (global.bypass ? 1.0f : 0.0f);
    const bool bypassing = bypassMix.isSmoothing() || global.bypass;
    if (waits || bypassing)
        for (int c = 0; c < 2; ++c)
        {
            bypassBuf.copyFrom (c, 0, dry, c, 0, n);
            if (waits) bypassDelay.processChannel (c, bypassBuf.getWritePointer (c), n);
        }
    if (waits) bypassDelay.advance (n);
    if (bypassing)
    {
        for (int i = 0; i < n; ++i)
        {
            const float m = bypassMix.getNext();
            for (int c = 0; c < nc; ++c)
                io[c][i] += m * (bypassBuf.getSample (c, i) - io[c][i]);
        }
    }
}

bool Engine::isSettled (const Band& b) const noexcept
{
    const bool detects = b.dynamic && ! b.spectral;
    if (! b.active || ! b.wasActive || detects || b.params.hasDepth() || (b.wasDynamic && ! b.dynamic) || ! juce::exactlyEqual (b.dynDb, 0.0f)) return false;
    if (config.mode == ProcMode::linearPhase) return true;   // the FIR does it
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
            const bool useSc = b.params.sidechain && haveSc;
            const float* src[2] = { (useSc ? scPtr[0] : dryPtr[0]) + pos, (useSc ? scPtr[1] : dryPtr[1]) + pos };
            runDetector (bi, src, 2, k);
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
    for (int c = 0; c < nc; ++c)
    {
        float* d = io[c];
        juce::FloatVectorOperations::copy (d, (useSc ? scDelayed : config.latency > 0 ? dryDelayed : dry).getReadPointer (c), n);
        if (soloHasA) soloFilterA.process (c, d, n);
        if (soloHasB) soloFilterB.process (c, d, n);
    }
    soloFilterA.advance();
    soloFilterB.advance();
}

void Engine::applyCharacter (float* const* io, int n) noexcept
{
    if (global.character == Character::clean) return;

    const bool warm = global.character == Character::warm;
    const float d = warm ? 1.1f : 0.8f;
    const float bias = warm ? 0.12f : 0.0f;
    const float tb = std::tanh (d * bias);
    const float norm = 1.0f / (d * (1.0f - tb * tb));
    const int nc = juce::jmin (numCh, 2);

    for (int c = 0; c < nc; ++c)
    {
        float* x = io[c];
        for (int i = 0; i < n; ++i)
            x[i] = (quickTanh (d * (x[i] + bias)) - tb) * norm;
    }
    if (warm)
    {
        if (nc > 1) dcBlocker.process (io[0], io[1], n);
        else        dcBlocker.process (io[0], n, 0);
    }
}

} // namespace steq
