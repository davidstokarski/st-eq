#include "Tone.h"

namespace steq
{

using namespace st::dsp;
using Kind = analog::Colour::Kind;

namespace
{
    Kind kindOf (Saturation s) noexcept
    {
        switch (s)
        {
            case Saturation::tube:  return Kind::tube;
            case Saturation::tape:  return Kind::tape;
            case Saturation::diode: return Kind::diode;
            case Saturation::off:
            case Saturation::solidState: break;
        }
        return Kind::solid;
    }

    /** The gain in front of a part. Where each starts is its own, so that the same drive is about as dense with all of them:
        tape gives way early, the diodes late. */
    float gainFor (Saturation s, float drive) noexcept
    {
        const float start = s == Saturation::tape ? -3.0f : s == Saturation::diode ? 2.0f : 0.0f;
        return dbToGain (start + ToneStage::kMaxDriveDb * drive);
    }

    /** The one or two channels a band works on. */
    int split (Placement place, const float* const* in, int numCh, float* const* out, int n) noexcept
    {
        if (place == Placement::stereo || numCh < 2)
        {
            for (int c = 0; c < numCh; ++c) std::copy (in[c], in[c] + n, out[c]);
            return numCh;
        }
        switch (place)
        {
            case Placement::left:  std::copy (in[0], in[0] + n, out[0]); break;
            case Placement::right: std::copy (in[1], in[1] + n, out[0]); break;
            case Placement::mid:   for (int i = 0; i < n; ++i) out[0][i] = 0.5f * (in[0][i] + in[1][i]); break;
            case Placement::side:  for (int i = 0; i < n; ++i) out[0][i] = 0.5f * (in[0][i] - in[1][i]); break;
            case Placement::stereo: break;
        }
        return 1;
    }

    /** Adds a change of those channels to left and right. */
    void addBack (Placement place, const float* const* change, int numCh, float* const* sum, int n) noexcept
    {
        auto add = [n] (float* to, const float* x) { juce::FloatVectorOperations::add (to, x, n); };
        if (numCh < 2) { add (sum[0], change[0]); return; }
        switch (place)
        {
            case Placement::stereo: add (sum[0], change[0]); add (sum[1], change[1]); break;
            case Placement::left:   add (sum[0], change[0]); break;
            case Placement::right:  add (sum[1], change[0]); break;
            case Placement::mid:    add (sum[0], change[0]); add (sum[1], change[0]); break;
            case Placement::side:   add (sum[0], change[0]); juce::FloatVectorOperations::subtract (sum[1], change[0], n); break;
        }
    }
}

int ToneStage::factorIndexFor (ProcMode mode, double sampleRate) noexcept
{
    return mode == ProcMode::zeroLatency || sampleRate > 100000.0 ? 0 : sampleRate > 50000.0 ? 1 : 2;
}

void ToneStage::prepare (double sampleRate, int maxBlock, int channels, int index, int spectralLatency)
{
    fs = sampleRate;
    numCh = channels;
    factorIndex = index;
    spectralLate = spectralLatency;
    oversampler.prepare (fs, maxBlock, numCh, factorIndex);
    oversampler.setFactorIndex (factorIndex);
    latency = oversampler.getLatencySamples();
    delay.prepare (2, latency);
    delay.setDelay (latency);
    amountDelay.prepare (spectralLate > 0 ? kMaxBands : 1, spectralLate);
    amountDelay.setDelay (spectralLate);
    dcBlocker.prepare (fs, 2, 4.0);
    amounts.setSize (kMaxBands, maxBlock);
    sumLow.setSize (2, maxBlock);
    sumHigh.setSize (2, maxBlock << factorIndex);

    restLength = 0;
    gateStep = (float) (1.0 / (0.01 * fs));
    whole = glideFor (kSubBlock);
    const int piece = juce::jmax (4, juce::roundToInt (fs / 3000.0));
    auto within = [this, piece] (double seconds) { return (float) (1.0 - std::exp (-piece / (seconds * fs))); };
    matchPiece = piece << factorIndex;
    matchLevel = within (0.01);
    matchLong = within (0.4);
    matchUp = within (0.0005);
    matchDown = within (0.003);
    for (auto& v : voices)
    {
        v.shaper.prepare (fs);
        for (auto& p : v.parts) p.prepare (fs * (1 << factorIndex));
        for (auto& p : v.quiet) p.prepare (fs * (1 << factorIndex));
        v.up.reset();
        if (spectralLate > 0 && factorIndex > 0)
        {
            v.up = std::make_unique<Oversampler>();
            v.up->prepare (fs, maxBlock, numCh, factorIndex);
            v.up->setFactorIndex (factorIndex);
        }
    }
    reset();
}

float ToneStage::glideFor (int n) const noexcept { return (float) (1.0 - std::exp (-n / (0.01 * fs))); }

void ToneStage::reset() noexcept
{
    oversampler.reset();
    delay.reset();
    amountDelay.reset();
    dcBlocker.reset();
    amounts.clear();
    tail = 0;
    starting = true;
    for (auto& v : voices)
    {
        v.shape = {};
        v.colour = {};
        v.lastAmount = v.heldAmount = 0.0f;
        if (v.up != nullptr) v.up->reset();
    }
}

void ToneStage::setBand (int band, const BandParams& p, bool extracted) noexcept
{
    auto& v = voices[(size_t) band];
    v.wanted = {};
    if (p.isActive() && p.hasTone())
        switch (p.shape)
        {
            case Shape::bell:                                v.wanted.region = Region::band; break;
            case Shape::lowShelf:                            v.wanted.region = Region::low; break;
            case Shape::highShelf: case Shape::tiltShelf:    v.wanted.region = Region::high; break;
            case Shape::flatTilt:                            v.wanted.region = Region::whole; break;
            case Shape::lowCut: case Shape::highCut: case Shape::notch: case Shape::bandPass: case Shape::allPass: break;
        }
    if (numCh < 2 && p.place == Placement::side) v.wanted.region = Region::none;
    v.wanted.place = p.place;
    if (v.wanted.region == Region::none) return;   // the sound fades with the settings it has
    v.wanted.saturation = p.tone.saturation;
    v.wanted.extracted = extracted;
    v.wanted.follows = p.followsDynamics() && ! extracted;
    v.tone = p.tone;
    v.freq = p.freq;
    v.q = p.shape == Shape::bell ? juce::jmax (0.3f, effectiveQ (p, p.gain)) : 0.7071f;
}

void ToneStage::setAmount (int band, int pos, int n, float amount) noexcept
{
    auto& last = voices[(size_t) band].lastAmount;
    float* to = amounts.getWritePointer (band, pos);
    const float step = (amount - last) / (float) n;
    for (int i = 0; i < n; ++i) to[i] = last + step * (float) (i + 1);
    last = amount;
}

//==============================================================================
void ToneStage::Filter::design (double hz, double q, double rate, bool gliding) noexcept
{
    const auto d = SvfCoeffs::design (SvfMode::lowPass, rate, hz, q);
    goal = { d.a1, d.a2, d.a3, d.k };
    if (! gliding) c = goal;
}

void ToneStage::Filter::run (Region region, const float* const* in, float* const* out, float* const* beside, int channels, int n) noexcept
{
    const bool stereo = channels > 1, moving = c != goal;
    std::array<double, 4> step {};
    if (moving) for (size_t i = 0; i < 4; ++i) step[i] = (goal[i] - c[i]) / n;
    Double2 a1 = pair (c[0]), a2 = pair (c[1]), a3 = pair (c[2]), k = pair (c[3]);
    const Double2 d1 = pair (step[0]), d2 = pair (step[1]), d3 = pair (step[2]), dk = pair (step[3]), two = pair (2.0);
    auto loop = [&] (auto pick)
    {
        for (int i = 0; i < n; ++i)
        {
            if (moving) { a1 += d1; a2 += d2; a3 += d3; k += dk; }
            const Double2 x = pair (in[0][i], stereo ? in[1][i] : 0.0f), v3 = x - s2;
            const Double2 v1 = a1 * s1 + a2 * v3, v2 = s2 + a2 * s1 + a3 * v3;
            s1 = two * v1 - s1;
            s2 = two * v2 - s2;
            const Double2 b = k * v1, y = pick (x, b, v2);
            out[0][i] = (float) first (y);
            if (stereo) out[1][i] = (float) second (y);
            if (beside != nullptr)
            {
                beside[0][i] = (float) first (b);
                if (stereo) beside[1][i] = (float) second (b);
            }
        }
    };
    if (region == Region::band)     loop ([] (Double2, Double2 b, Double2) { return b; });
    else if (region == Region::low) loop ([] (Double2, Double2, Double2 low) { return low; });
    else                            loop ([] (Double2 x, Double2 b, Double2 low) { return x - b - low; });
    c = goal;
}

//==============================================================================
template <typename Start>
float ToneStage::moveGate (Part& part, const Setup& wanted, bool on, int wait, int n, Start&& start) noexcept
{
    if (! part.runs() && on)
    {
        part.now = wanted;
        part.gate = starting ? 1.0f : 0.0f;   // right after a reset nothing has been heard yet that could click
        part.wait = starting ? 0 : wait;
        start();
    }
    part.open = on && part.now == wanted;
    const float from = part.gate, way = gateStep * (float) n;
    if (part.open && part.wait > 0) { part.wait -= n; return from; }
    part.gate = part.open ? juce::jmin (1.0f, from + way) : juce::jmax (0.0f, from - way);
    return from;
}

/** Transient and sustain for a sub-block. open: how far they count, per sample. gains: what they come to. */
void ToneStage::runShape (Voice& v, const float* const* y, const float* const* extracted, const float* open, float* gains, int pos, int n) noexcept
{
    const auto& now = v.shape.now;
    float in[2][kSubBlock], r[2][kSubBlock], beside[2][kSubBlock], level[kSubBlock];
    float* const pin[2] = { in[0], in[1] };
    float* const pr[2] = { r[0], r[1] };
    float* const pb[2] = { beside[0], beside[1] };
    const bool shelf = (now.region == Region::low || now.region == Region::high) && ! now.extracted;
    const int nc = split (now.place, y, numCh, now.region == Region::whole ? pr : pin, n);
    if (now.region != Region::whole) v.shapeFilter.run (now.region, pin, pr, shelf ? pb : nullptr, nc, n);

    for (int i = 0; i < n; ++i) level[i] = nc > 1 ? juce::jmax (std::abs (r[0][i]), std::abs (r[1][i])) : std::abs (r[0][i]);
    v.shaper.process (level, n, v.transient, v.sustain, open, gains);

    // a spectral band moves its loud bins, but finds the attack in the sound itself: the bins only know it to within a frame
    if (now.extracted)
        for (int c = 0; c < nc; ++c) std::copy (extracted[c] + pos, extracted[c] + pos + n, r[c]);
    for (int c = 0; c < nc; ++c)
        for (int i = 0; i < n; ++i) r[c][i] *= gains[i] - 1.0f;
    if (shelf)
        for (int i = 0; i < n; ++i)
        {
            const float h = std::sqrt (gains[i]) - 1.0f;
            for (int c = 0; c < nc; ++c) r[c][i] += h * beside[c][i];
        }
    float* const sum[2] = { sumLow.getWritePointer (0, pos), sumLow.getWritePointer (1, pos) };
    addBack (now.place, pr, numCh, sum, n);
}

void ToneStage::matchLevels (LevelMatch& match, float* const* driven, const float* const* still, int nc, float most, int n) const noexcept
{
    static constexpr float ramp[] { 1.0f, 2.0f, 3.0f, 4.0f };
    for (int pos = 0; pos < n;)
    {
        if (match.left == 0) match.left = matchPiece;
        const int k = juce::jmin (n - pos, match.left);
        for (int c = 0; c < nc; ++c)
        {
            float* h = driven[c] + pos;
            const float* q = still[c] + pos;
            const float g = match.gain, step = match.step;
            Float4 in4 = four (0.0f), out4 = in4, mean4 = in4, made4 = in4, madeMean4 = in4, g4 = four (g) + four (step) * load4 (ramp);
            int i = 0;
            for (; i + 4 <= k; i += 4)
            {
                const Float4 x = load4 (q + i), y = load4 (h + i), made = g4 * y;
                in4 += x * x;
                out4 += y * y;
                mean4 += y;
                made4 += made * made;
                madeMean4 += made;
                store4 (h + i, made - x);
                g4 += four (4.0f * step);
            }
            float in = sum (in4), out = sum (out4), mean = sum (mean4), made = sum (made4), madeMean = sum (madeMean4);
            for (; i < k; ++i)
            {
                const float y = (g + step * (float) (i + 1)) * h[i];
                in += q[i] * q[i];
                out += h[i] * h[i];
                mean += h[i];
                made += y * y;
                madeMean += y;
                h[i] = y - q[i];
            }
            match.sumIn += in;
            match.sumOut[(size_t) c] += out;
            match.sumMean[(size_t) c] += mean;
            match.sumMade[(size_t) c] += made;
            match.sumMadeMean[(size_t) c] += madeMean;
        }
        match.gain += match.step * (float) k;
        pos += k;
        if ((match.left -= k) > 0) continue;

        // a piece is over: what is louder than +40 dBFS (or endless) is no sound to go by
        const float share = 1.0f / (float) matchPiece;
        if ((match.sumIn + match.sumOut[0] + match.sumOut[1]) * share < 1.0e4f)
        {
            auto add = [this, share] (LevelMatch::Recent& r, float x) { x *= share; for (auto& v : r) x = v += matchLevel * (x - v); };
            add (match.in, match.sumIn);
            for (size_t c = 0; c < 2; ++c) { add (match.out[c], match.sumOut[c]); add (match.mean[c], match.sumMean[c]); }
            match.longIn += matchLong * (match.sumIn * share - match.longIn);
            for (size_t c = 0; c < 2; ++c)
            {
                match.longOut[c] += matchLong * (match.sumMade[c] * share / (match.trim * match.trim) - match.longOut[c]);
                match.longMean[c] += matchLong * (match.sumMadeMean[c] * share / match.trim - match.longMean[c]);
            }
            const bool quieter = match.in[0] < 0.5f * match.in[2];
            if (quieter || match.in[0] > 2.0f * match.in[2])       // (a low note's own waves come to less)
            {
                if (quieter)                                       // a loud part's mean would be more than all of a quiet one
                    for (size_t c = 0; c < 2; ++c)
                        for (auto& m : match.mean[c]) m *= std::sqrt (juce::jmin (1.0f, match.out[c][0] / (match.out[c][2] + 1.0e-20f)));
                for (auto* r : { &match.in, &match.out[0], &match.out[1] }) r->fill ((*r)[0]);
            }
        }
        float out = 0.0f, longOut = 0.0f;
        for (size_t c = 0; c < 2; ++c)
        {
            out += juce::jmax (0.0f, match.out[c][2] - match.mean[c][2] * match.mean[c][2]);      // (an uneven curve's direct current is no loudness)
            longOut += juce::jmax (0.0f, match.longOut[c] - match.longMean[c] * match.longMean[c]);
        }
        constexpr float nothing = 1.0e-9f;
        float goal = juce::jlimit (1.0f, juce::jmax (1.0f, most), std::sqrt ((match.in[2] + nothing) / (out + nothing)));
        const float off = juce::jlimit (0.7f, 1.4f, std::sqrt ((match.longIn + nothing) / (longOut + nothing)));
        match.trim = 1.0f + (off - 1.0f) * (1.0f - 1.0f / goal);                                  // (where there is little gain, little can be off)
        goal *= match.trim;
        match.step = (goal > match.gain ? matchUp : matchDown) * (goal - match.gain) * share;
        match.sumIn = 0.0f;
        match.sumOut = match.sumMean = match.sumMade = match.sumMadeMean = {};
    }
}

/** Saturation for a sub-block, at the oversampled rate. in: y, or the extracted signal. open: how far it counts, per sample at
    the host's rate, gains included. */
void ToneStage::runColour (Voice& v, const float* const* in, const float* open, float drive0, int pos, int n) noexcept
{
    constexpr int most = kSubBlock * 4;
    const auto& now = v.colour.now;
    const int f = 1 << factorIndex, m = n * f;
    float hot[2][most], still[2][most], gain[most];
    float* const ph[2] = { hot[0], hot[1] };
    float* const ps[2] = { still[0], still[1] };
    const bool filtered = ! now.extracted && now.region != Region::whole;
    int nc = 0;
    if (now.extracted)
    {
        nc = now.place == Placement::stereo ? numCh : 1;
        for (int c = 0; c < nc; ++c) std::copy (in[c], in[c] + m, still[c]);
    }
    else nc = split (now.place, in, numCh, filtered ? ph : ps, m);
    if (filtered) v.colourFilter.run (now.region, ph, ps, nullptr, nc, m);

    // driven, and the same without a curve
    const float g0 = gainFor (now.saturation, drive0), g1 = juce::exactlyEqual (drive0, v.drive) ? g0 : gainFor (now.saturation, v.drive);
    const float gs = (g1 - g0) / (float) m;
    for (int i = 0; i < m; ++i) gain[i] = g0 + gs * (float) (i + 1);
    const auto kind = kindOf (now.saturation);
    for (int c = 0; c < nc; ++c)
    {
        juce::FloatVectorOperations::multiply (hot[c], still[c], gain, m);
        v.parts[(size_t) c].process (kind, hot[c], m);
        v.quiet[(size_t) c].process (kind, still[c], m);
        for (int i = 0; i < m; ++i) hot[c][i] /= gain[i];
    }
    matchLevels (v.match, ph, ps, nc, g1, m);
    for (int c = 0; c < nc; ++c)
        for (int i = 0; i < m; ++i) hot[c][i] *= open[i >> factorIndex];
    float* const sum[2] = { sumHigh.getWritePointer (0, pos * f), sumHigh.getWritePointer (1, pos * f) };
    addBack (now.place, ph, numCh, sum, m);
}

void ToneStage::runVoice (Voice& v, const float* amount, const float* const* y, const float* const* high, const float* const* extracted, int solo, int n) noexcept
{
    auto setup = v.wanted;
    const bool wanted = setup.region != Region::none && solo != kNone;
    if (solo >= 0) setup.region = Region::whole;
    auto shaped = setup;
    shaped.saturation = Saturation::off;
    const bool shapes = wanted && v.tone.shapes(), saturates = wanted && v.tone.saturates();
    const int f = 1 << factorIndex;
    const float* loud[2] = { extracted != nullptr ? extracted[0] : nullptr, extracted != nullptr ? extracted[1] : nullptr };
    if (v.up != nullptr && ((saturates && setup.extracted) || (v.colour.runs() && v.colour.now.extracted)))
    {
        const auto up = v.up->processUp (juce::dsp::AudioBlock<const float> (extracted, (size_t) numCh, (size_t) n));
        for (int c = 0; c < numCh; ++c) loud[c] = up.getChannelPointer ((size_t) c);
    }

    for (int pos = 0; pos < n; pos += kSubBlock)
    {
        const int k = juce::jmin ((int) kSubBlock, n - pos);
        const float logFreq = std::log2 (v.freq), logQ = std::log2 (v.q);
        const bool moves = ! (juce::exactlyEqual (logFreq, v.logFreq) && juce::exactlyEqual (logQ, v.logQ));
        float drive0 = v.drive;
        const float glide = k == kSubBlock ? whole : rest;
        auto go = [glide] (float& x, float to) noexcept { x = std::abs (to - x) < 1.0e-4f ? to : x + glide * (to - x); };
        if (! v.shape.runs() && ! v.colour.runs())
        {
            v.logFreq = logFreq;
            v.logQ = logQ;
            v.transient = v.tone.transient;
            v.sustain = v.tone.sustain;
            v.drive = drive0 = v.tone.drive;
        }
        else
        {
            go (v.logFreq, logFreq);
            go (v.logQ, logQ);
            go (v.transient, v.tone.transient);
            go (v.sustain, v.tone.sustain);
            go (v.drive, v.tone.drive);
        }
        const double hz = std::exp2 (v.logFreq), q = std::exp2 (v.logQ);
        float open[kSubBlock], gains[kSubBlock];
        auto fill = [&] (float from, float to, bool follows, float scale)
        {
            const float step = (to - from) / (float) k;
            for (int i = 0; i < k; ++i) open[i] = (from + step * (float) (i + 1)) * scale * (follows ? amount[pos + i] : 1.0f);
        };

        const float shape0 = moveGate (v.shape, shaped, shapes, 0, k, [&]
        {
            v.shapeFilter.reset();
            v.shapeFilter.design (hz, q, fs, false);
            if (starting) v.shaper.reset(); else v.shaper.join();
            v.shaper.setFrequency ((float) hz);
        });
        const bool shaping = v.shape.runs() || shape0 > 0.0f;
        if (shaping)
        {
            if (moves) { v.shapeFilter.design (hz, q, fs, true); v.shaper.setFrequency ((float) hz); }
            const float* const in[2] = { y[0] + pos, y[1] + pos };
            fill (shape0, v.shape.gate, v.shape.now.follows, 1.0f);
            runShape (v, in, extracted, open, gains, pos, k);
        }

        const float colour0 = moveGate (v.colour, setup, saturates, latency, k, [&]
        {
            v.colourFilter.reset();
            v.colourFilter.design (hz, q, fs * f, false);
            for (auto& p : v.parts) p.reset (kindOf (setup.saturation));
            for (auto& p : v.quiet) p.reset();
            v.match = {};
        });
        if (v.colour.runs() || colour0 > 0.0f)
        {
            if (moves) v.colourFilter.design (hz, q, fs * f, true);
            const float* const* from = v.colour.now.extracted ? loud : high;
            const float* const in[2] = { from[0] + pos * f, from[1] + pos * f };
            fill (colour0, v.colour.gate, v.colour.now.follows, juce::jmin (1.0f, 10.0f * v.drive));   // no drive is nothing at all
            if (shaping) juce::FloatVectorOperations::multiply (open, gains, k);
            runColour (v, in, open, drive0, pos, k);
        }
    }
}

bool ToneStage::process (float* const* io, int nc, const float* const* extracted, int solo, int n) noexcept
{
    bool shaping = false, colouring = false, following = false;
    if (const int last = n % kSubBlock; last != 0 && last != restLength) { rest = glideFor (last); restLength = last; }
    for (size_t b = 0; b < voices.size(); ++b)
    {
        auto& v = voices[b];
        v.runs = v.shape.runs() || v.colour.runs();
        if (v.wanted.region != Region::none && solo != kNone && (solo < 0 || solo == (int) b))
            v.runs = v.runs || v.tone.shapes() || v.tone.saturates();
        shaping = shaping || v.runs;
        colouring = colouring || (v.runs && (v.tone.saturates() || v.colour.runs()));
        // what the dynamics say; a band that no longer listens to them fades out where they were
        float* amount = amounts.getWritePointer ((int) b);
        if (v.wanted.follows)
        {
            following = true;
            if (spectralLate > 0) amountDelay.processChannel ((int) b, amount, n);
            v.heldAmount = amount[n - 1];
        }
        else if (v.runs) std::fill (amount, amount + n, v.heldAmount);
    }
    if (following && spectralLate > 0) amountDelay.advance (n);
    if (colouring) tail = (int) (0.4 * fs);

    juce::dsp::AudioBlock<float> up;
    if (tail > 0) up = oversampler.processUp (juce::dsp::AudioBlock<const float> (io, (size_t) nc, (size_t) n));
    if (shaping)
    {
        sumLow.clear (0, n);
        sumHigh.clear (0, n << factorIndex);
        const float* const y[2] = { io[0], io[nc > 1 ? 1 : 0] };
        const float* const high[2] = { colouring ? up.getChannelPointer (0) : nullptr, colouring ? up.getChannelPointer (nc > 1 ? 1 : 0) : nullptr };
        for (size_t b = 0; b < voices.size(); ++b)
            if (auto& v = voices[b]; v.runs)
                runVoice (v, amounts.getReadPointer ((int) b), y, high, extracted != nullptr ? extracted + 2 * b : nullptr, solo == (int) b ? solo : solo < 0 ? -1 : (int) kNone, n);
        for (int c = 0; c < nc; ++c) juce::FloatVectorOperations::add (io[c], sumLow.getReadPointer (c), n);
    }
    starting = false;

    if (latency > 0)
    {
        for (int c = 0; c < nc; ++c) delay.processChannel (c, io[c], n);
        delay.advance (n);
    }
    if (tail > 0)
    {
        for (int c = 0; c < nc; ++c)
            if (shaping) std::copy_n (sumHigh.getReadPointer (c), n << factorIndex, up.getChannelPointer ((size_t) c));
            else         std::fill_n (up.getChannelPointer ((size_t) c), n << factorIndex, 0.0f);
        float* const down[2] = { sumLow.getWritePointer (0), sumLow.getWritePointer (1) };
        juce::dsp::AudioBlock<float> out (down, (size_t) nc, (size_t) n);
        oversampler.processDown (out);
        if (nc > 1) dcBlocker.process (down[0], down[1], n);
        else        dcBlocker.process (down[0], n, 0);
        for (int c = 0; c < nc; ++c) juce::FloatVectorOperations::add (io[c], down[c], n);
        tail = juce::jmax (0, tail - n);
        if (tail == 0) { oversampler.reset(); dcBlocker.reset(); }   // (the next one starts from silence)
    }
    return shaping || tail > 0 || latency > 0;
}

} // namespace steq
