// Whole-plugin tests (response per processing mode, latency, dynamics, stress, state, CPU) and editor snapshots.
#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <st_shell/testing/st_cards.h>
#include <st_shell/testing/st_gestures.h>
#include <st_shell/testing/st_load.h>
#include <st_shell/testing/st_test_app.h>
#include <st_shell/testing/st_window.h>
#if JUCE_MAC
 #include <AudioToolbox/AudioToolbox.h>
 #include <objc/message.h>
 #include <objc/runtime.h>
 #pragma clang diagnostic ignored "-Wnullable-to-nonnull-conversion"   // AudioToolbox C API in tests
#endif

using namespace steq;

namespace
{
/** Paint times are wall-clock limits for a real computer. GitHub's shared machines have no GPU and busy neighbours, so
    there the limit only catches something badly wrong. */
double paintTimeSlack() { return juce::SystemStats::getEnvironmentVariable ("CI", {}).isNotEmpty() ? 3.0 : 1.0; }

// Instances live on the heap in these tests: several of them on the stack are too much for the 1 MB a Windows program has.
int failures = 0, checks = 0;
void check (bool ok, const juce::String& what)
{
    ++checks;
    if (! ok) { ++failures; std::cout << "FAIL: " << what << "\n"; }
}

double toDb (double m) { return 20.0 * std::log10 (std::max (1.0e-12, m)); }

void setParam (StEqProcessor& p, const juce::String& id, float plain)
{
    auto& prm = p.param (id);
    prm.setValueNotifyingHost (prm.convertTo0to1 (plain));
}

void clearBands (StEqProcessor& p)
{
    for (int b = 0; b < kMaxBands; ++b) p.removeBand (b);
}

void setMode (StEqProcessor& p, ProcMode m, int res = 1)
{
    setParam (p, ids::mode, (float) (int) m);
    setParam (p, ids::resolution, (float) res);
    p.applyModeChange();
}

/** Impulse response of the processor (channel 0 and 1), `len` samples. */
std::array<std::vector<float>, 2> impulse (StEqProcessor& p, int len, int block = 512, bool rightImpulse = false)
{
    p.refreshFirNow();
    p.getEngine().reset();
    std::array<std::vector<float>, 2> out { std::vector<float> ((size_t) len), std::vector<float> ((size_t) len) };
    juce::AudioBuffer<float> buf (2, block);
    juce::MidiBuffer midi;
    // settle parameter smoothing / designs with silence first
    for (int i = 0; i < 8; ++i) { buf.clear(); p.processBlock (buf, midi); }
    p.getEngine().reset();
    for (int pos = 0; pos < len; pos += block)
    {
        buf.clear();
        if (pos == 0) buf.setSample (rightImpulse ? 1 : 0, 0, 1.0f);
        p.processBlock (buf, midi);
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < block && pos + i < len; ++i) out[(size_t) c][(size_t) (pos + i)] = buf.getSample (c, i);
    }
    return out;
}

/** Magnitude (dB) of an impulse response at hz via direct DFT. */
double magAt (const std::vector<float>& h, double hz, double fs)
{
    std::complex<double> s;
    const double w = juce::MathConstants<double>::twoPi * hz / fs;
    for (size_t n = 0; n < h.size(); ++n) s += (double) h[n] * std::polar (1.0, -w * (double) n);
    return toDb (std::abs (s));
}

double analogDb (StEqProcessor& p, double hz, Placement channelOf = Placement::stereo)
{
    double db = 0.0;
    const float scale = p.refs.readGainScale();
    for (int b = 0; b < kMaxBands; ++b)
    {
        const auto bp = p.getBand (b);
        if (! bp.isActive()) continue;
        if (bp.place != Placement::stereo && bp.place != channelOf) continue;
        db += st::dsp::eq::designAnalog (makeSpec (bp, scale)).magnitudeDb (hz);
    }
    return db;
}

float runNoise (StEqProcessor& p, int blocks, int blockSize, bool& finite, float amp = 0.25f)
{
    juce::AudioBuffer<float> buf (2, blockSize);
    juce::Random rng (1);
    juce::MidiBuffer midi;
    float peak = 0.0f;
    for (int b = 0; b < blocks; ++b)
    {
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < blockSize; ++i)
                buf.setSample (c, i, (rng.nextFloat() * 2.0f - 1.0f) * amp + 0.3f * std::sin ((float) (b * blockSize + i) * 0.05f));
        p.processBlock (buf, midi);
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < blockSize; ++i)
            {
                const float v = buf.getSample (c, i);
                if (! std::isfinite (v)) finite = false;
                peak = juce::jmax (peak, std::abs (v));
            }
    }
    return peak;
}

/** Steady-state output level (dB) of a sine at hz with input level inDb. */
double sineGainDb (StEqProcessor& p, double hz, double inDb, double fs = 48000.0, int seconds = 2)
{
    juce::AudioBuffer<float> buf (2, 512);
    juce::MidiBuffer midi;
    const float a = (float) juce::Decibels::decibelsToGain (inDb);
    double phase = 0.0, peak = 0.0;
    const int total = (int) (seconds * fs);
    for (int pos = 0; pos < total; pos += 512)
    {
        for (int i = 0; i < 512; ++i)
        {
            const float v = a * (float) std::sin (phase);
            phase += juce::MathConstants<double>::twoPi * hz / fs;
            buf.setSample (0, i, v); buf.setSample (1, i, v);
        }
        p.processBlock (buf, midi);
        if (pos > total - (int) (0.25 * fs))
            for (int i = 0; i < 512; ++i) peak = std::max (peak, (double) std::abs (buf.getSample (0, i)));
    }
    return toDb (peak) - inDb;
}

/** Output level (dB re input) of two simultaneous sines, measured by DFT over the last half second. */
std::pair<double, double> twoToneGainDb (StEqProcessor& p, double f1, double db1, double f2, double db2, double fs = 48000.0, int seconds = 3)
{
    juce::AudioBuffer<float> buf (2, 512);
    juce::MidiBuffer midi;
    const double a1 = juce::Decibels::decibelsToGain (db1), a2 = juce::Decibels::decibelsToGain (db2);
    const int total = (int) (seconds * fs), measureFrom = total - (int) (0.5 * fs);
    std::complex<double> s1, s2;
    int count = 0;
    for (int pos = 0; pos < total; pos += 512)
    {
        for (int i = 0; i < 512; ++i)
        {
            const double t = (pos + i) / fs;
            const float v = (float) (a1 * std::sin (juce::MathConstants<double>::twoPi * f1 * t) + a2 * std::sin (juce::MathConstants<double>::twoPi * f2 * t));
            buf.setSample (0, i, v); buf.setSample (1, i, v);
        }
        p.processBlock (buf, midi);
        for (int i = 0; i < 512 && pos >= measureFrom; ++i)
        {
            const double t = (pos + i) / fs, v = buf.getSample (0, i);
            s1 += v * std::polar (1.0, -juce::MathConstants<double>::twoPi * f1 * t);
            s2 += v * std::polar (1.0, -juce::MathConstants<double>::twoPi * f2 * t);
            ++count;
        }
    }
    return { toDb (2.0 * std::abs (s1) / count) - db1, toDb (2.0 * std::abs (s2) / count) - db2 };
}
} // namespace

//==============================================================================
static void testResponses (StEqProcessor& p)
{
    std::cout << "Responses per processing mode\n";
    const double fs = 48000.0;
    clearBands (p);
    p.addBand (Shape::lowCut, 40.0f, 0.0f, 0.71f, 3);
    p.addBand (Shape::bell, 250.0f, -6.0f, 1.5f);
    p.addBand (Shape::bell, 3000.0f, 5.0f, 0.8f);
    p.addBand (Shape::highShelf, 9000.0f, 4.0f, 0.71f);
    p.addBand (Shape::bell, 16000.0f, 6.0f, 0.7f);

    const double freqs[] = { 30, 60, 120, 250, 500, 1000, 2000, 3000, 5000, 8000, 12000, 15000, 17000, 19000 };

    struct M { ProcMode mode; const char* name; double tol; double tolHigh; };
    for (auto m : { M { ProcMode::zeroLatency, "Zero Latency", 0.75, 1.0 },
                    M { ProcMode::naturalPhase, "Natural Phase", 0.3, 0.6 },
                    M { ProcMode::linearPhase, "Linear Phase", 0.3, 0.3 } })
    {
        setMode (p, m.mode, 2);   // linear phase: High resolution
        const int lat = p.getLatencySamples();
        const int len = juce::nextPowerOfTwo (lat + 16384);
        auto h = impulse (p, len);
        double worst = 0.0;
        for (double f : freqs)
        {
            const double err = std::abs (magAt (h[0], f, fs) - analogDb (p, f));
            const double tol = f > 14000.0 ? m.tolHigh : m.tol;
            worst = std::max (worst, err);
            check (err < tol, juce::String (m.name) + " response at " + juce::String (f) + " Hz err " + juce::String (err, 3) + " dB");
        }
        // latency: the impulse response's energy is centred at the reported latency (linear phase) /
        // starts at it (natural phase: minimum-phase-like response after the FIR delay)
        int peakIdx = 0;
        for (int i = 0; i < len; ++i) if (std::abs (h[0][(size_t) i]) > std::abs (h[0][(size_t) peakIdx])) peakIdx = i;
        double pre = 0.0, total = 0.0;
        for (int i = 0; i < len; ++i) total += (double) h[0][(size_t) i] * h[0][(size_t) i];
        for (int i = 0; i < juce::jmax (0, lat - 8); ++i) pre += (double) h[0][(size_t) i] * h[0][(size_t) i];
        pre /= juce::jmax (1.0e-12, total);
        if (m.mode == ProcMode::linearPhase)
            check (std::abs (peakIdx - lat) <= 1, "linear phase peak at latency (" + juce::String (peakIdx) + " vs " + juce::String (lat) + ")");
        else if (m.mode == ProcMode::naturalPhase)
            check (pre < 1.0e-3, "natural phase: nothing before latency (" + juce::String (pre, 6) + ")");
        else
            check (lat == 0 && peakIdx < 4, "zero latency");
        // linear phase: symmetric impulse response around the latency
        if (m.mode == ProcMode::linearPhase)
        {
            double asym = 0.0, energy = 0.0;
            for (int i = 1; i < 2000; ++i)
            {
                asym += std::abs (h[0][(size_t) (lat + i)] - h[0][(size_t) (lat - i)]);
                energy += std::abs (h[0][(size_t) (lat + i)]);
            }
            check (asym < 1.0e-3 * juce::jmax (1.0, energy), "linear phase symmetric (" + juce::String (asym, 6) + ")");
        }
        std::cout << "  " << m.name << ": latency " << lat << ", worst |measured - analog| " << juce::String (worst, 3) << " dB\n";
    }

    // Mid/side + left/right placement in linear phase uses the 2x2 FIR matrix
    clearBands (p);
    p.addBand (Shape::bell, 1000.0f, 6.0f, 1.0f, 1, Placement::mid);
    p.addBand (Shape::bell, 4000.0f, -6.0f, 1.0f, 1, Placement::side);
    p.addBand (Shape::bell, 300.0f, 4.0f, 1.0f, 1, Placement::left);
    for (auto mode : { ProcMode::zeroLatency, ProcMode::linearPhase })
    {
        setMode (p, mode, 0);
        const int lat = p.getLatencySamples();
        auto hl = impulse (p, juce::nextPowerOfTwo (lat + 16384), 512, false);
        auto hr = impulse (p, juce::nextPowerOfTwo (lat + 16384), 512, true);
        // mid = (L+R)/2 input -> mid output: (hl[0] + hr[0] + hl[1] + hr[1]) / 2 ... check mid gain at 1 kHz on a mid signal
        std::vector<float> midOut (hl[0].size());
        std::vector<float> sideOut (hl[0].size());
        for (size_t i = 0; i < midOut.size(); ++i)
        {
            // input L=R=1 (mid): out L = hl0 + hr0, out R = hl1 + hr1 ; mid out = average
            midOut[i] = 0.5f * (hl[0][i] + hr[0][i] + hl[1][i] + hr[1][i]);
            sideOut[i] = 0.5f * ((hl[0][i] - hr[0][i]) - (hl[1][i] - hr[1][i]));
        }
        const double midDb = magAt (midOut, 1000.0, fs);
        const double sideDb = magAt (sideOut, 4000.0, fs);
        check (std::abs (midDb - 6.0) < 0.6, juce::String ((int) mode) + " mid band +6 at 1k on mid (" + juce::String (midDb, 2) + ")");
        check (std::abs (sideDb + 6.0) < 0.6, juce::String ((int) mode) + " side band -6 at 4k on side (" + juce::String (sideDb, 2) + ")");
    }
    setMode (p, ProcMode::zeroLatency);
}

static void testDynamics (StEqProcessor& p)
{
    std::cout << "Dynamic EQ\n";
    clearBands (p);
    const int b = p.addBand (Shape::bell, 1000.0f, 0.0f, 1.0f);
    setParam (p, ids::band (b, "dyn_range"), -9.0f);
    setParam (p, ids::band (b, "dyn_auto"), 0.0f);
    setParam (p, ids::band (b, "dyn_thresh"), -30.0f);

    for (auto mode : { ProcMode::zeroLatency, ProcMode::linearPhase })
    {
        setMode (p, mode, 0);
        p.refreshFirNow();
        const double loud = sineGainDb (p, 1000.0, -6.0);
        const double quiet = sineGainDb (p, 1000.0, -50.0);
        const double off = sineGainDb (p, 200.0, -6.0);
        check (loud < -6.0 && loud > -9.5, juce::String ((int) mode) + " loud sine compressed (" + juce::String (loud, 2) + " dB)");
        check (std::abs (quiet) < 0.3, juce::String ((int) mode) + " quiet sine untouched (" + juce::String (quiet, 2) + " dB)");
        check (std::abs (off) < 1.5, juce::String ((int) mode) + " off-band loud sine nearly untouched (" + juce::String (off, 2) + " dB)");
        std::cout << "  mode " << (int) mode << ": loud " << juce::String (loud, 2) << " dB, quiet " << juce::String (quiet, 2) << " dB, off-band " << juce::String (off, 2) << " dB\n";
    }
    setMode (p, ProcMode::zeroLatency);
}

static void testSpectral (StEqProcessor& p)
{
    std::cout << "Spectral dynamics\n";
    clearBands (p);
    setMode (p, ProcMode::zeroLatency);
    const int b = p.addBand (Shape::bell, 2000.0f, 0.0f, 0.5f);
    setParam (p, ids::band (b, "dyn_range"), -12.0f);
    setParam (p, ids::band (b, "dyn_auto"), 0.0f);
    setParam (p, ids::band (b, "dyn_thresh"), -30.0f);

    // Regular dynamic band: a loud tone pulls the whole band down, the quiet neighbour too.
    auto regular = twoToneGainDb (p, 2500.0, -6.0, 1400.0, -50.0);

    setParam (p, ids::band (b, "spectral"), 1.0f);
    p.applyModeChange();
    check (p.getEngine().isSpectralActive() && p.getLatencySamples() == 2048, "spectral stage adds its FFT size of latency (" + juce::String (p.getLatencySamples()) + ")");
    auto spectral = twoToneGainDb (p, 2500.0, -6.0, 1400.0, -50.0);
    std::cout << "  regular: loud " << juce::String (regular.first, 2) << " dB, quiet neighbour " << juce::String (regular.second, 2)
              << " dB | spectral: loud " << juce::String (spectral.first, 2) << " dB, quiet neighbour " << juce::String (spectral.second, 2) << " dB\n";
    check (spectral.first < -5.0, "spectral: loud tone compressed (" + juce::String (spectral.first, 2) + ")");
    check (std::abs (spectral.second) < 1.0, "spectral: quiet tone in the same band untouched (" + juce::String (spectral.second, 2) + ")");
    check (regular.second < -4.0, "regular dynamics pull the quiet tone down too (" + juce::String (regular.second, 2) + ")");

    // Below threshold: transparent (output = input delayed by the latency).
    {
        juce::AudioBuffer<float> buf (2, 512);
        juce::MidiBuffer midi;
        juce::Random rng (9);
        std::vector<float> in, out;
        p.getEngine().reset();
        for (int blk = 0; blk < 40; ++blk)
        {
            for (int i = 0; i < 512; ++i) { const float v = (rng.nextFloat() * 2.0f - 1.0f) * 0.003f; buf.setSample (0, i, v); buf.setSample (1, i, v); in.push_back (v); }
            p.processBlock (buf, midi);
            for (int i = 0; i < 512; ++i) out.push_back (buf.getSample (0, i));
        }
        const int lat = p.getLatencySamples();
        double err = 0.0;
        for (size_t i = (size_t) lat + 4096; i < out.size(); ++i) err = std::max (err, (double) std::abs (out[i] - in[i - (size_t) lat]));
        check (err < 2.0e-5, "spectral: transparent below threshold (" + juce::String (err, 8) + ")");
    }

    // Linear phase + spectral: latencies add up.
    setMode (p, ProcMode::linearPhase, 1);
    check (p.getLatencySamples() == p.getEngine().getPhaseConfig().latency + 2048, "linear phase + spectral latency");
    p.refreshFirNow();
    auto lp = twoToneGainDb (p, 2500.0, -6.0, 1400.0, -50.0);
    check (lp.first < -5.0 && std::abs (lp.second) < 1.0, "linear phase spectral (" + juce::String (lp.first, 2) + " / " + juce::String (lp.second, 2) + ")");

    // Switching spectral off removes the stage and its latency.
    setParam (p, ids::band (b, "spectral"), 0.0f);
    setMode (p, ProcMode::zeroLatency);
    check (! p.getEngine().isSpectralActive() && p.getLatencySamples() == 0, "spectral off: no latency");
    clearBands (p);
}

/** Deep check: random single bands of every shape (cuts / shelves up to 0.42 fs, all common slopes, Q 0.4..2.5)
    in every processing mode at 44.1 and 48 kHz, measured from the real processor against the analog target. */
static void testResponseSweep (StEqProcessor& p)
{
    std::cout << "Response sweep (random bands, all modes, 44.1 / 48 kHz)\n";
    juce::Random rng (2026);
    const Shape shapes[] = { Shape::bell, Shape::lowShelf, Shape::highShelf, Shape::lowCut, Shape::highCut, Shape::tiltShelf, Shape::bandPass };
    struct M { ProcMode mode; const char* name; double tolLow, tolHigh; };
    for (double fs : { 44100.0, 48000.0 })
    {
        p.prepareToPlay (fs, 512);
        for (auto m : { M { ProcMode::zeroLatency, "ZL", 0.75, 1.4 }, M { ProcMode::naturalPhase, "NP", 0.5, 0.6 }, M { ProcMode::linearPhase, "LP", 0.6, 0.6 } })
        {
            setMode (p, m.mode, 1);
            double worst = 0.0;
            juce::String worstWhat;
            for (int trial = 0; trial < 24; ++trial)
            {
                clearBands (p);
                const auto shape = shapes[(size_t) rng.nextInt (7)];
                const float f = 30.0f * std::pow ((float) (0.42 * fs) / 30.0f, rng.nextFloat());
                const float g = rng.nextFloat() * 24.0f - 12.0f;
                const float q = 0.4f * std::pow (2.5f / 0.4f, rng.nextFloat());
                const int slope = rng.nextInt (7);   // 6..48 dB/oct
                p.addBand (shape, f, g, q, slope);
                const int lat = p.getLatencySamples();
                auto h = impulse (p, juce::nextPowerOfTwo (lat + 16384));
                for (int k = 0; k < 48; ++k)
                {
                    const double hz = 40.0 * std::pow (0.45 * fs / 40.0, k / 47.0);
                    const double ana = analogDb (p, hz);
                    if (ana < -12.0) continue;
                    // zero latency cuts follow the analog curve up to 20 kHz, only the skirt of a low cut far up falls away
                    // faster, never above it
                    if (m.mode == ProcMode::zeroLatency && shape == Shape::highCut && hz > 20000.0) continue;
                    const bool zlCut = m.mode == ProcMode::zeroLatency && (shape == Shape::highCut || shape == Shape::lowCut);
                    const bool pastCorner = shape == Shape::lowCut && f > 5000.0f && hz < f;
                    const double dig = magAt (h[0], hz, fs);
                    const double err = zlCut && pastCorner ? juce::jmax (0.0, dig - ana) : std::abs (dig - ana);
                    // linear phase below 150 Hz: FIR length limits sharp low resonances at Medium resolution
                    // (cuts with a corner high up bend the knee a little: 2 dB there)
                    const double tol = zlCut && f > 0.15 * fs ? 2.0
                                     : hz > 0.2 * fs ? m.tolHigh : (m.mode == ProcMode::linearPhase && hz < 150.0 ? 1.2 : m.tolLow);
                    if (err / tol > worst)
                    {
                        worst = err / tol;
                        worstWhat = shapeNames[(int) shape] + " " + juce::String (f, 0) + " Hz q " + juce::String (q, 2) + " slope " + juce::String (slope)
                                  + " gain " + juce::String (g, 1) + " at " + juce::String (hz, 0) + " Hz: " + juce::String (err, 2) + " dB";
                    }
                }
            }
            check (worst < 1.0, juce::String (m.name) + " @" + juce::String (fs, 0) + ": random bands match analog (worst " + worstWhat + ")");
            std::cout << "  " << m.name << " @" << fs << ": worst " << worstWhat << "\n";
        }
    }
    p.prepareToPlay (48000.0, 512);
    setMode (p, ProcMode::zeroLatency);
    clearBands (p);
}

/** Deep check: sweeping parameters while audio plays must not click (design changes glide, even when the
    near-Nyquist correction section comes and goes). Detects jumps by the output's second difference. */
static void testAutomationClicks (StEqProcessor& p)
{
    std::cout << "Automation (no clicks while sweeping)\n";
    struct Case { const char* what; Shape shape; float sineHz, gain, q; int slope; float f0, f1; bool dynamic; bool analogCuts = true; };
    const Case cases[] = {
        { "high cut 24 dB/oct Q1 swept 21k..9k", Shape::highCut, 12000.0f, 0.0f, 1.0f, 3, 21000.0f, 9000.0f, false },
        { "high cut 48 dB/oct swept 20k..2k", Shape::highCut, 3000.0f, 0.0f, 0.71f, 6, 20000.0f, 2000.0f, false },
        { "high cut 96 dB/oct swept 30k..2k", Shape::highCut, 3000.0f, 0.0f, 0.71f, 8, 30000.0f, 2000.0f, false },
        { "low cut 96 dB/oct swept 20..2k", Shape::lowCut, 3000.0f, 0.0f, 0.71f, 8, 20.0f, 2000.0f, false },
        { "earlier high cut 24 dB/oct Q1 swept 21k..9k", Shape::highCut, 12000.0f, 0.0f, 1.0f, 3, 21000.0f, 9000.0f, false, false },
        { "earlier high cut 48 dB/oct swept 20k..2k", Shape::highCut, 3000.0f, 0.0f, 0.71f, 6, 20000.0f, 2000.0f, false, false },
        { "high shelf +9 dB swept 19k..6k", Shape::highShelf, 10000.0f, 9.0f, 0.71f, 1, 19000.0f, 6000.0f, false },
        { "bell +12 dB Q2 swept 19k..5k", Shape::bell, 9000.0f, 12.0f, 2.0f, 1, 19000.0f, 5000.0f, false },
        { "dynamic bell 16k", Shape::bell, 15000.0f, 0.0f, 1.5f, 1, 16000.0f, 16000.0f, true },
        { "bell 24 dB/oct +12 dB Q2 swept 19k..5k", Shape::bell, 9000.0f, 12.0f, 2.0f, 3, 19000.0f, 5000.0f, false },
        { "bell 96 dB/oct +12 dB Q2 swept 19k..5k", Shape::bell, 9000.0f, 12.0f, 2.0f, 8, 19000.0f, 5000.0f, false },
        { "bell 96 dB/oct -18 dB Q1 swept 100..4k", Shape::bell, 3000.0f, -18.0f, 1.0f, 8, 100.0f, 4000.0f, false },
        { "dynamic bell 96 dB/oct 3k", Shape::bell, 2500.0f, 0.0f, 1.5f, 8, 3000.0f, 3000.0f, true },
        { "dynamic bell 96 dB/oct 16k", Shape::bell, 15000.0f, 0.0f, 1.5f, 8, 16000.0f, 16000.0f, true },
    };
    for (double fs : { 44100.0, 48000.0 })
    {
        p.prepareToPlay (fs, 512);
        setMode (p, ProcMode::zeroLatency);
        for (const auto& c : cases)
        {
            clearBands (p);
            setParam (p, ids::analogCuts, c.analogCuts ? 1.0f : 0.0f);
            const int b = p.addBand (c.shape, c.f0, c.gain, c.q, c.slope);
            if (c.dynamic) { setParam (p, ids::band (b, "dyn_range"), -12.0f); setParam (p, ids::band (b, "dyn_auto"), 0.0f); setParam (p, ids::band (b, "dyn_thresh"), -40.0f); }
            juce::AudioBuffer<float> buf (2, 64);
            juce::MidiBuffer midi;
            double phase = 0.0, worst = 0.0, prev1 = 0.0, prev2 = 0.0;
            bool finite = true;
            float level = 0.02f;
            const int blocks = (int) (2.0 * fs / 64);
            for (int blk = 0; blk < blocks; ++blk)
            {
                const float t = (float) blk / (float) blocks;   // there and back
                const float u = t < 0.5f ? t * 2.0f : 2.0f - t * 2.0f;
                if (! c.dynamic) setParam (p, ids::band (b, "freq"), c.f0 * std::pow (c.f1 / c.f0, u));
                // the dynamic case pulses the level so the band keeps moving (within a block: a step would be a click of its own)
                const float amp = c.dynamic ? (((blk / 100) % 2) ? 0.5f : 0.02f) : 0.25f, from = c.dynamic ? level : amp;
                level = amp;
                for (int i = 0; i < 64; ++i)
                {
                    const float v = (from + (amp - from) * (float) (i + 1) / 64.0f) * (float) std::sin (phase);
                    phase += juce::MathConstants<double>::twoPi * c.sineHz / fs;
                    buf.setSample (0, i, v); buf.setSample (1, i, v);
                }
                p.processBlock (buf, midi);
                for (int i = 0; i < 64; ++i)
                {
                    const double y = buf.getSample (0, i);
                    finite &= std::isfinite (y);
                    // second difference, relative to what a clean sine of this frequency can do
                    if (blk > 20) worst = std::max (worst, std::abs (y - 2.0 * prev1 + prev2));
                    prev2 = prev1; prev1 = y;
                }
            }
            // a sine of amplitude A at f has |2nd difference| <= A (2 pi f / fs)^2 (x gain); allow 4x that plus margin
            const double w = juce::MathConstants<double>::twoPi * c.sineHz / fs;
            const double limit = 4.0 * 0.5 * juce::Decibels::decibelsToGain (std::max (0.0f, c.gain)) * w * w + 0.02;
            check (finite && worst < limit, juce::String (c.what) + " @" + juce::String (fs, 0) + ": no clicks (2nd diff " + juce::String (worst, 4) + ", limit " + juce::String (limit, 4) + ")");
        }
    }
    // another slope while a sine plays, as a click on the slope control does it: what is left far above the sine stays far down
    // (a high cut from 96 to 12 dB/oct once popped at +19 dB)
    p.prepareToPlay (48000.0, 512);
    struct SlopeCase { const char* what; Shape shape; float gain; bool dynamic, analogCuts; ProcMode mode; };
    const SlopeCase slopeCases[] = {
        { "low cut", Shape::lowCut, 0.0f, false, true, ProcMode::zeroLatency },
        { "high cut", Shape::highCut, 0.0f, false, true, ProcMode::zeroLatency },
        { "earlier high cut", Shape::highCut, 0.0f, false, false, ProcMode::zeroLatency },
        { "low shelf +12 dB", Shape::lowShelf, 12.0f, false, true, ProcMode::zeroLatency },
        { "high shelf -12 dB", Shape::highShelf, -12.0f, false, true, ProcMode::zeroLatency },
        { "bell +12 dB", Shape::bell, 12.0f, false, true, ProcMode::zeroLatency },
        { "dynamic bell -12 dB", Shape::bell, 0.0f, true, true, ProcMode::zeroLatency },
        { "dynamic low shelf -12 dB, Linear Phase", Shape::lowShelf, 0.0f, true, true, ProcMode::linearPhase },
        { "high cut, Natural Phase", Shape::highCut, 0.0f, false, true, ProcMode::naturalPhase },
    };
    const int slopes[] = { 8, 1, 8, 3, 2, 3, 0, 6, 5, 7, 1, 2 };   // 96, 12, 96, 24, 18, 24, 6, 48, 36, 72, 12, 18 dB/oct
    for (const auto& c : slopeCases)
    {
        clearBands (p);
        setParam (p, ids::analogCuts, c.analogCuts ? 1.0f : 0.0f);
        setMode (p, c.mode);
        const int b = p.addBand (c.shape, 400.0f, c.gain, 0.7071f, slopes[0]);
        if (c.dynamic) { setParam (p, ids::band (b, "dyn_range"), -12.0f); setParam (p, ids::band (b, "dyn_auto"), 0.0f); setParam (p, ids::band (b, "dyn_thresh"), -40.0f); }
        st::dsp::EqCascade high;
        st::dsp::EqBandSpec above;
        above.shape = Shape::lowCut; above.freq = 5000.0; above.order = 16;
        high.setDesign (st::dsp::eq::designDigital (above, 48000.0), false);
        juce::AudioBuffer<float> buf (2, 64);
        juce::MidiBuffer midi;
        float worst = 0.0f;
        int from = slopes[0], to = slopes[0], worstFrom = 0, worstTo = 0;
        const int each = 150, blocks = each * (int) std::size (slopes);   // 0.2 s
        for (int blk = 0; blk < blocks; ++blk)
        {
            if (blk > 0 && blk % each == 0) { from = to; to = slopes[blk / each]; p.setBandSlope (b, to); }
            for (int i = 0; i < 64; ++i)
            {
                const float v = 0.5f * (float) std::sin (juce::MathConstants<double>::twoPi * 400.0 * (blk * 64 + i) / 48000.0);
                buf.setSample (0, i, v); buf.setSample (1, i, v);
            }
            p.processBlock (buf, midi);
            high.process (0, buf.getWritePointer (0), 64);
            high.advance();
            const float left = std::isfinite (buf.getSample (0, 63)) ? buf.getMagnitude (0, 0, 64) : 1.0e9f;
            if (blk >= each / 2 && left > worst) { worst = left; worstFrom = from; worstTo = to; }
        }
        const float level = juce::Decibels::gainToDecibels (worst, -200.0f);
        std::cout << "  " << c.what << ", other slopes: " << juce::String (level, 1) << " dB above 5 kHz (slope " << worstFrom << " to " << worstTo << ")\n";
        // Natural Phase: its correction FIR changes over within 64 samples, that is what is left there
        check (level < (c.mode == ProcMode::naturalPhase ? -60.0f : -90.0f), juce::String (c.what) + ": another slope doesn't pop (" + juce::String (level, 1) + " dB above 5 kHz)");
    }
    setMode (p, ProcMode::zeroLatency);
    setParam (p, ids::analogCuts, 1.0f);
    p.prepareToPlay (48000.0, 512);
    clearBands (p);
}

namespace
{
/** Mid and side output levels (dB re the input amplitude) of a sine at hz fed in the mid (L = R) or the side
    (L = -R), measured by DFT over the last half second. */
std::pair<double, double> midSideGainDb (StEqProcessor& p, double hz, bool sideInput, double fs = 48000.0, int seconds = 2)
{
    juce::AudioBuffer<float> buf (2, 512);
    juce::MidiBuffer midi;
    const int total = (int) (seconds * fs), measureFrom = total - (int) (0.5 * fs);
    std::complex<double> sm, ss;
    int count = 0;
    const double a = 0.25;
    for (int pos = 0; pos < total; pos += 512)
    {
        for (int i = 0; i < 512; ++i)
        {
            const float v = (float) (a * std::sin (juce::MathConstants<double>::twoPi * hz * (pos + i) / fs));
            buf.setSample (0, i, v);
            buf.setSample (1, i, sideInput ? -v : v);
        }
        p.processBlock (buf, midi);
        for (int i = 0; i < 512 && pos >= measureFrom; ++i)
        {
            const double t = (pos + i) / fs;
            const double m = 0.5 * (buf.getSample (0, i) + buf.getSample (1, i)), s = 0.5 * (buf.getSample (0, i) - buf.getSample (1, i));
            const auto e = std::polar (1.0, -juce::MathConstants<double>::twoPi * hz * t);
            sm += m * e;
            ss += s * e;
            ++count;
        }
    }
    return { toDb (2.0 * std::abs (sm) / count / a), toDb (2.0 * std::abs (ss) / count / a) };
}
}

/** 3D mode: depth moves a boost back (width + reflections) and a cut out of the centre, only while 3D mode is on,
    in every processing mode, without clicks; the parameters survive a state round trip. */
static void testDepth (StEqProcessor& p)
{
    std::cout << "3D mode (depth)\n";
    p.prepareToPlay (48000.0, 512);
    setMode (p, ProcMode::zeroLatency);
    clearBands (p);
    setParam (p, ids::mode3d, 0.0f);

    // 3D mode off: depth does nothing (bit for bit)
    int b = p.addBand (Shape::bell, 1000.0f, 9.0f, 1.0f);
    auto h0 = impulse (p, 4096);
    setParam (p, ids::band (b, "depth"), 100.0f);
    auto h1 = impulse (p, 4096);
    float diff = 0.0f;
    for (int c = 0; c < 2; ++c)
        for (size_t i = 0; i < h0[0].size(); ++i) diff = juce::jmax (diff, std::abs (h0[(size_t) c][i] - h1[(size_t) c][i]));
    check (diff == 0.0f, "3D mode off: depth has no effect");
    check (p.getBand (b).depth == 0.0f, "3D mode off: effective depth reads 0");

    // 3D mode on with depth 0: the same EQ
    setParam (p, ids::mode3d, 1.0f);
    setParam (p, ids::band (b, "depth"), 0.0f);
    auto h2 = impulse (p, 4096);
    diff = 0.0f;
    for (int c = 0; c < 2; ++c)
        for (size_t i = 0; i < h0[0].size(); ++i) diff = juce::jmax (diff, std::abs (h0[(size_t) c][i] - h2[(size_t) c][i]));
    check (diff < 1.0e-6f, "3D mode on, depth 0: same as a plain EQ");

    // a boost moved back: the mono input gains side (width) in the band, less direct mid boost
    const auto flat = midSideGainDb (p, 1000.0, false);
    setParam (p, ids::band (b, "depth"), 100.0f);
    p.getEngine().reset();
    const auto deep = midSideGainDb (p, 1000.0, false);
    const auto outside = midSideGainDb (p, 100.0, false);
    std::cout << "  boost +9 dB @1k, mono in: depth 0 mid " << juce::String (flat.first, 2) << " side " << juce::String (flat.second, 1)
              << " | depth 100 mid " << juce::String (deep.first, 2) << " side " << juce::String (deep.second, 1) << " dB\n";
    check (flat.second < -80.0 && std::abs (flat.first - 9.0) < 0.3, "depth 0: plain +9 dB boost, no side");
    check (deep.second > -14.0, "depth 100: the boost gets wide (side " + juce::String (deep.second, 1) + " dB)");
    check (deep.first > 0.0 && deep.first < flat.first, "depth 100: less direct mid boost than at depth 0");
    check (std::abs (outside.first) < 0.5 && outside.second < -20.0, "depth 100: well outside the band (100 Hz) almost nothing changes (mid "
           + juce::String (outside.first, 2) + ", side " + juce::String (outside.second, 1) + " dB)");

    // a cut moved back: the centre is untouched at 100, the sides keep the cut
    clearBands (p);
    b = p.addBand (Shape::bell, 1000.0f, -12.0f, 1.0f);
    setParam (p, ids::band (b, "depth"), 100.0f);
    p.getEngine().reset();
    const auto midIn = midSideGainDb (p, 1000.0, false);
    const auto sideIn = midSideGainDb (p, 1000.0, true);
    check (std::abs (midIn.first) < 0.3, "depth 100 cut: centre untouched (" + juce::String (midIn.first, 2) + " dB)");
    check (std::abs (sideIn.second + 12.0) < 0.5, "depth 100 cut: sides cut (" + juce::String (sideIn.second, 2) + " dB)");
    setParam (p, ids::band (b, "depth"), 50.0f);
    p.getEngine().reset();
    const auto half = midSideGainDb (p, 1000.0, false);
    check (half.first < -1.0 && half.first > -11.0, "depth 50 cut: part of the centre cut (" + juce::String (half.first, 2) + " dB)");

    // natural and linear phase: the same (linear phase runs depth bands as IIR bands, left out of the FIR)
    for (auto mode : { ProcMode::naturalPhase, ProcMode::linearPhase })
    {
        setMode (p, mode);
        setParam (p, ids::band (b, "depth"), 100.0f);
        p.refreshFirNow();
        p.getEngine().reset();
        const int lat = p.getLatencySamples();
        const auto mi = midSideGainDb (p, 1000.0, false);
        const auto si = midSideGainDb (p, 1000.0, true);
        const juce::String name = mode == ProcMode::naturalPhase ? "NP" : "LP";
        check (std::abs (mi.first) < 0.5 && std::abs (si.second + 12.0) < 0.6,
               name + ": depth 100 cut leaves the centre, cuts the sides (" + juce::String (mi.first, 2) + " / " + juce::String (si.second, 2) + " dB)");
        setParam (p, ids::band (b, "depth"), 0.0f);
        p.refreshFirNow();
        p.getEngine().reset();
        const auto m0 = midSideGainDb (p, 1000.0, false);
        check (std::abs (m0.first + 12.0) < 0.5, name + ": depth 0 cut is a normal cut (" + juce::String (m0.first, 2) + " dB)");
        check (p.getLatencySamples() == lat, name + ": depth doesn't change the latency");
    }
    setMode (p, ProcMode::zeroLatency);

    // sweeping depth (and a boost turning into a cut) doesn't click
    clearBands (p);
    b = p.addBand (Shape::bell, 2000.0f, 9.0f, 1.0f);
    {
        juce::AudioBuffer<float> buf (2, 64);
        juce::MidiBuffer midi;
        double phase = 0.0, worst = 0.0, prev1 = 0.0, prev2 = 0.0;
        bool finite = true;
        const int blocks = (int) (2.0 * 48000.0 / 64);
        for (int blk = 0; blk < blocks; ++blk)
        {
            const float t = (float) blk / (float) blocks;
            setParam (p, ids::band (b, "depth"), 100.0f * (t < 0.5f ? t * 2.0f : 2.0f - t * 2.0f));
            if (blk == blocks / 3) setParam (p, ids::band (b, "depth"), 100.0f);   // a jump: ramps
            for (int i = 0; i < 64; ++i)
            {
                const float v = 0.25f * (float) std::sin (phase);
                phase += juce::MathConstants<double>::twoPi * 2000.0 / 48000.0;
                buf.setSample (0, i, v); buf.setSample (1, i, v);
            }
            p.processBlock (buf, midi);
            for (int i = 0; i < 64; ++i)
            {
                const double y = buf.getSample (0, i);
                finite &= std::isfinite (y);
                if (blk > 20) worst = std::max (worst, std::abs (y - 2.0 * prev1 + prev2));
                prev2 = prev1; prev1 = y;
            }
        }
        const double w = juce::MathConstants<double>::twoPi * 2000.0 / 48000.0;
        const double limit = 4.0 * 0.25 * juce::Decibels::decibelsToGain (9.0) * 2.0 * w * w + 0.02;
        check (finite && worst < limit, "depth sweep: no clicks (2nd diff " + juce::String (worst, 4) + ", limit " + juce::String (limit, 4) + ")");
    }

    // stress: every band deep, random shapes, all modes
    {
        juce::Random rng (77);
        bool finite = true;
        float peak = 0.0f;
        for (auto mode : { ProcMode::zeroLatency, ProcMode::naturalPhase, ProcMode::linearPhase })
        {
            setMode (p, mode);
            clearBands (p);
            for (int k = 0; k < kMaxBands; ++k)
            {
                const int nb = p.addBand ((Shape) rng.nextInt (10), 20.0f * std::pow (1000.0f, rng.nextFloat()), rng.nextFloat() * 36.0f - 18.0f, 0.3f + rng.nextFloat() * 4.0f, rng.nextInt (10));
                setParam (p, ids::band (nb, "depth"), rng.nextFloat() * 100.0f);
            }
            p.refreshFirNow();
            peak = juce::jmax (peak, runNoise (p, 200, 512, finite));
        }
        check (finite && peak < 200.0f, "24 deep bands, all modes: finite (peak " + juce::String (peak, 2) + ")");
    }
    setMode (p, ProcMode::zeroLatency);

    // state round trip
    clearBands (p);
    b = p.addBand (Shape::bell, 500.0f, 4.0f, 1.0f);
    setParam (p, ids::band (b, "depth"), 63.0f);
    juce::MemoryBlock state;
    p.getStateInformation (state);
    setParam (p, ids::mode3d, 0.0f);
    setParam (p, ids::band (b, "depth"), 0.0f);
    p.setStateInformation (state.getData(), (int) state.getSize());
    check (p.refs.is3D() && std::abs (p.getBand (b).depth - 63.0f) < 0.01f, "3D mode and depth survive a state round trip");

    setParam (p, ids::mode3d, 0.0f);
    clearBands (p);
}

/** Bypass is the user's: presets and A/B leave it as it is, a session brings it back. */
static void testBypassKept()
{
    std::cout << "Bypass stays with presets and A/B\n";
    auto proc = std::make_unique<StEqProcessor>();
    auto& p = *proc;
    for (bool on : { true, false })
    {
        const juce::String what = on ? "on" : "off";
        // a user preset and the other slot have it the other way round
        p.presets.loadPreset (0);
        setParam (p, ids::bypass, on ? 0.0f : 1.0f);
        check (! p.presets.isModified(), "bypass does not modify a preset");
        p.ab.copyActiveToOther();
        p.addBand (Shape::bell, 1000.0f, 3.0f, 1.0f);
        juce::XmlElement preset ("STPreset");
        preset.addChildElement (p.apvts.copyState().createXml().release());
        const juce::TemporaryFile file (juce::String (".stpreset"));
        check (preset.writeTo (file.getFile()), "a user preset is saved");
        setParam (p, ids::bypass, on ? 1.0f : 0.0f);
        p.presets.loadPreset (1);
        check (p.refs.bypass.getBool() == on && p.getNumUsedBands() != 1, "bypass stays " + what + " with a factory preset");
        check (p.presets.loadPresetFile (file.getFile()) && p.refs.bypass.getBool() == on && p.getNumUsedBands() == 1, "... and with a user preset");
        for (int i = 0; i < 2; ++i) { p.ab.toggle(); check (p.refs.bypass.getBool() == on, "bypass stays " + what + " with A / B"); }
        juce::MemoryBlock session;
        p.getStateInformation (session);
        auto other = std::make_unique<StEqProcessor>();
        other->setStateInformation (session.getData(), (int) session.getSize());
        check (other->refs.bypass.getBool() == on, "a session brings bypass back: " + what);
    }
}

/** Deep check: state round trip of the newer parameters (spectral, bypass, pan mode, multiview-related none). */
static void testStateNewParams (StEqProcessor& p)
{
    std::cout << "State round trip (spectral, bypass, pan mode)\n";
    clearBands (p);
    const int b = p.addBand (Shape::bell, 2500.0f, 0.0f, 0.6f);
    setParam (p, ids::band (b, "dyn_range"), -7.0f);
    setParam (p, ids::band (b, "spectral"), 1.0f);
    setParam (p, ids::band (b, "spec_density"), 72.0f);
    setParam (p, ids::band (b, "spec_tilt"), 0.0f);
    setParam (p, ids::bypass, 1.0f);
    setParam (p, ids::panMode, 1.0f);
    juce::MemoryBlock state;
    p.getStateInformation (state);
    const auto owner2 = std::make_unique<StEqProcessor>();
    auto& p2 = *owner2;
    p2.setStateInformation (state.getData(), (int) state.getSize());
    const auto bp = p2.getBand (b);
    check (bp.spectral && std::abs (bp.specDensity - 72.0f) < 0.1f && ! bp.specTilt && std::abs (bp.dynRange + 7.0f) < 0.01f
           && p2.refs.bypass.getBool() && p2.refs.panMode.getInt() == 1, "spectral / bypass / pan mode survive save + load");
    p2.setPlayConfigDetails (2, 2, 48000.0, 512);
    p2.prepareToPlay (48000.0, 512);
    check (p2.getEngine().isSpectralActive() && p2.getLatencySamples() == 2048, "restored spectral band prepares the spectral stage and latency");
    setParam (p, ids::bypass, 0.0f);
    setParam (p, ids::panMode, 0.0f);
    clearBands (p);
}

static void testStress (StEqProcessor& p)
{
    std::cout << "Stress\n";
    bool finite = true;
    juce::Random rng (3);
    for (int mode = 0; mode < 3; ++mode)
    {
        setMode (p, (ProcMode) mode, mode == 2 ? 0 : 1);
        for (int round = 0; round < 6; ++round)
        {
            clearBands (p);
            for (int b = 0; b < kMaxBands; ++b)
            {
                const auto shape = (Shape) ((b + round) % 10);
                const int slot = p.addBand (shape, 20.0f * std::pow (1000.0f, rng.nextFloat()), rng.nextFloat() * 36.0f - 18.0f,
                                            0.1f * std::pow (100.0f, rng.nextFloat()), (b * 3 + round) % 10, (Placement) ((b + round) % 5));
                if (b % 3 == 0) setParam (p, ids::band (slot, "dyn_range"), rng.nextFloat() * 24.0f - 12.0f);
                if (b % 5 == 0) setParam (p, ids::band (slot, "gq"), 1.0f);
                if (b % 7 == 0 && round % 2 == 1) setParam (p, ids::band (slot, "spectral"), 1.0f);
            }
            setParam (p, ids::character, (float) (round % 3));
            setParam (p, ids::gainScale, round % 2 ? 150.0f : 60.0f);
            p.applyModeChange();   // spectral bands come and go: (re)prepare the spectral stage
            p.refreshFirNow();
            const float peak = runNoise (p, 30, 512, finite, 0.2f);
            check (peak < 200.0f, "bounded mode " + juce::String (mode) + " round " + juce::String (round) + " peak " + juce::String (peak));
        }
        check (p.getLatencySamples() == p.getEngine().getLatencySamples(), "latency reported mode " + juce::String (mode));
    }
    check (finite, "all output finite");
    setParam (p, ids::character, 0.0f);
    setParam (p, ids::gainScale, 100.0f);

    // odd block sizes + sample rates
    for (double sr : { 44100.0, 96000.0 })
        for (int bs : { 1, 7, 63, 64, 65, 333, 2048 })
        {
            p.prepareToPlay (sr, bs);
            const float peak = runNoise (p, 8, bs, finite);
            check (finite && peak < 200.0f, "block size " + juce::String (bs) + " @" + juce::String (sr));
        }
    p.prepareToPlay (48000.0, 512);

    // solo
    clearBands (p);
    p.addBand (Shape::bell, 1000.0f, 3.0f, 1.0f);
    p.soloBand = 0;
    const double atBand = sineGainDb (p, 1000.0, -12.0, 48000.0, 1);
    const double offBand = sineGainDb (p, 100.0, -12.0, 48000.0, 1);
    p.soloBand = -1;
    check (std::abs (atBand) < 1.0 && offBand < -12.0, "solo passes the band region only (" + juce::String (atBand, 1) + " / " + juce::String (offBand, 1) + ")");
}

static void testState (StEqProcessor& p)
{
    std::cout << "State / band management\n";
    clearBands (p);
    const int a = p.addBand (Shape::bell, 500.0f, 4.0f, 2.0f);
    const int b = p.addBand (Shape::highCut, 9000.0f, 0.0f, 0.71f, 3);
    check (a == 0 && b == 1 && p.getNumUsedBands() == 2, "addBand fills slots");
    p.removeBand (a);
    check (p.getNumUsedBands() == 1 && ! p.getBand (0).used, "removeBand");
    const int c = p.addBand (Shape::notch, 60.0f, 0.0f, 10.0f);
    check (c == 0 && std::abs (p.getBand (0).gain) < 1.0e-6f, "re-added slot starts clean");

    const auto text = p.bandsToText ({ 0, 1 });
    const auto pasted = p.pasteBands (text);
    check (pasted.size() == 2 && p.getNumUsedBands() == 4 && p.getBand (pasted[1]).shape == Shape::highCut, "copy / paste bands");

    juce::MemoryBlock state;
    setParam (p, ids::band (1, "freq"), 7777.0f);
    p.getStateInformation (state);
    const auto owner2 = std::make_unique<StEqProcessor>();
    auto& p2 = *owner2;
    p2.setStateInformation (state.getData(), (int) state.getSize());
    check (std::abs (p2.getBand (1).freq - 7777.0f) < 1.0f && p2.getNumUsedBands() == 4, "state round trip");

    int loaded = 0;
    for (int i = 0; i < (int) p.presets.getPresets().size(); ++i)
    {
        p.presets.loadPreset (i);
        bool finite = true;
        p.refreshFirNow();
        const float peak = runNoise (p, 4, 512, finite);
        check (finite && peak < 50.0f, "preset " + p.presets.getPresets()[(size_t) i].name);
        ++loaded;
    }
    std::cout << "  " << loaded << " presets processed\n";
    p.presets.loadPreset (0);
}

static void testCpu (StEqProcessor& p)
{
    std::cout << "CPU\n";
    auto measure = [&p] (const char* what)
    {
        bool finite = true;
        const int blocks = 300;
        runNoise (p, 20, 512, finite);
        const auto t0 = juce::Time::getMillisecondCounterHiRes();
        runNoise (p, blocks, 512, finite);
        const auto ms = juce::Time::getMillisecondCounterHiRes() - t0;
        std::cout << "  " << what << ": " << juce::String (100.0 * ms / (blocks * 512 / 48.0), 2) << "% of one core\n";
    };

    clearBands (p);
    for (int b = 0; b < 12; ++b) p.addBand ((Shape) (b % 5), 40.0f * std::pow (1.6f, (float) b), (b % 2 ? 4.0f : -3.0f), 1.0f, 3);
    setMode (p, ProcMode::zeroLatency); measure ("12 bands, Zero Latency");
    for (int b = 0; b < 12; b += 2) setParam (p, ids::band (b, "dyn_range"), -6.0f);
    measure ("12 bands (6 dynamic), Zero Latency");
    setMode (p, ProcMode::naturalPhase); measure ("12 bands (6 dynamic), Natural Phase");
    setMode (p, ProcMode::linearPhase, 1); measure ("12 bands (6 dynamic), Linear Phase Medium");
    setMode (p, ProcMode::linearPhase, 4); measure ("12 bands (6 dynamic), Linear Phase Maximum");
    for (int b = 12; b < 24; ++b) p.addBand (Shape::bell, 30.0f * std::pow (1.5f, (float) (b - 12)), 2.0f, 2.0f, 1, Placement::mid);
    measure ("24 bands incl. mid, Linear Phase Maximum (matrix)");
    setMode (p, ProcMode::zeroLatency);
}


//==============================================================================
namespace
{
struct MouseSim
{
    juce::Component& c;
    juce::Point<float> down;

    juce::MouseEvent ev (juce::Point<float> pos, juce::ModifierKeys mods, int clicks = 1, bool dragged = false)
    {
        auto src = juce::Desktop::getInstance().getMainMouseSource();
        const auto now = juce::Time::getCurrentTime();
        return juce::MouseEvent (src, pos, mods, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, &c, &c, now, down, now, clicks, dragged);
    }
    void click (juce::Point<float> p, juce::ModifierKeys mods = {})
    {
        down = p;
        const auto m = mods.withFlags (juce::ModifierKeys::leftButtonModifier);
        c.mouseDown (ev (p, m));
        c.mouseUp (ev (p, mods));
    }
    void doubleClick (juce::Point<float> p, juce::ModifierKeys mods = {})
    {
        click (p, mods);
        c.mouseDoubleClick (ev (p, mods, 2));
    }
    void drag (juce::Point<float> from, juce::Point<float> to, juce::ModifierKeys mods = {}, int steps = 8)
    {
        down = from;
        const auto m = mods.withFlags (juce::ModifierKeys::leftButtonModifier);
        c.mouseMove (ev (from, mods));
        c.mouseDown (ev (from, m));
        for (int i = 1; i <= steps; ++i)
            c.mouseDrag (ev (from + (to - from) * ((float) i / (float) steps), m, 1, true));
        c.mouseUp (ev (to, mods, 1, true));
    }
    void wheel (juce::Point<float> p, float dy, juce::ModifierKeys mods = {}, int notches = 1)
    {
        juce::MouseWheelDetails w { 0.0f, dy, false, false, false };
        c.mouseMove (ev (p, mods));
        for (int i = 0; i < notches; ++i) c.mouseWheelMove (ev (p, mods), w);
    }
};

float hzToX (EqDisplay& d, float hz) { return d.xForHz (hz); }

// ---- native menus: read instead of opened; the entry `pick` is chosen
juce::String pick;
juce::StringArray offered;
#if JUCE_MAC
template <typename R, typename... A> R send (id o, const char* s, A... a) { return reinterpret_cast<R (*) (id, SEL, A...)> (objc_msgSend) (o, sel_registerName (s), a...); }
BOOL popUp (id menu, SEL, id, CGPoint, id)
{
    const long n = send<long> (menu, "numberOfItems");
    for (long i = 0; i < n; ++i)
    {
        id item = send<id> (menu, "itemAtIndex:", i);
        const auto title = juce::String::fromUTF8 (send<const char*> (send<id> (item, "title"), "UTF8String"));
        if (title.isNotEmpty()) offered.add (title);
        if (title.isNotEmpty() && title == pick) send<void> (send<id> (item, "target"), "itemChosen:", item);
    }
    return YES;
}
/** What the press offers; the entry `choose` is taken. */
juce::StringArray menuOf (const std::function<void()>& press, const juce::String& choose = {})
{
    static const bool caught = [] { auto m = class_getInstanceMethod ((Class) objc_getClass ("NSMenu"), sel_registerName ("popUpMenuPositioningItem:atLocation:inView:")); return m != nullptr && method_setImplementation (m, reinterpret_cast<IMP> (&popUp)) != nullptr; }();
    if (! caught) return {};
    offered.clear();
    pick = choose;
    press();
    for (int i = 0; i < 10; ++i) st::pumpMessages (0.01);
    return offered;
}
#endif
}

static void testInteraction (StEqProcessor& p)
{
    std::cout << "Display interaction\n";
    clearBands (p);
    p.presets.loadPreset (0);
    p.uiState.setProperty ("selection", "", nullptr);
    p.uiState.setProperty ("range", 2, nullptr);
    std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
    ed->setSize (StEqEditor::designWidth, StEqEditor::designHeight);
    auto& e = *dynamic_cast<StEqEditor*> (ed.get());
    auto& d = e.getDisplay();
    d.setDisplayRange (2);
    d.syncFromParameters();
    MouseSim m { d, {} };
    using MK = juce::ModifierKeys;

    // double-click creates a bell where you click
    m.doubleClick ({ hzToX (d, 1000.0f), d.yForDb (6.0f) });
    check (p.getNumUsedBands() == 1, "double-click creates a band");
    auto b0 = p.getBand (0);
    check (b0.shape == Shape::bell && std::abs (std::log2 (b0.freq / 1000.0f)) < 0.05f && std::abs (b0.gain - 6.0f) < 0.4f,
           "new bell at 1 kHz / +6 dB (" + juce::String (b0.freq, 1) + " Hz, " + juce::String (b0.gain, 2) + " dB)");
    check (d.getSelection().size() == 1 && d.getPrimary() == 0, "new band is selected");
    check (e.getBandPanel() != nullptr && e.getBandPanel()->getBand() == 0, "band island shows the new band");
    {
        // regression: the curve of a band created by a mouse action must be drawn right away
        juce::Image img (juce::Image::ARGB, d.getWidth(), d.getHeight(), true);
        { juce::Graphics g (img); d.paintEntireComponent (g, true); }
        const float yCurve = d.getCurveY (1000.0f);
        check (std::abs (yCurve - d.yForDb (6.0f)) < 3.0f, "new band's curve is drawn immediately (" + juce::String (d.dbForY (yCurve), 2) + " dB at 1 kHz)");
    }

    // drag the dot: +1 octave, down to +3 dB
    d.syncFromParameters();
    const auto dot = d.dotPosition (0);
    const float octPx = hzToX (d, 2000.0f) - hzToX (d, 1000.0f);
    m.drag (dot, { dot.x + octPx, d.yForDb (3.0f) });
    b0 = p.getBand (0);
    check (std::abs (std::log2 (b0.freq / 2000.0f)) < 0.05f && std::abs (b0.gain - 3.0f) < 0.3f,
           "drag moves frequency and gain (" + juce::String (b0.freq, 1) + " Hz, " + juce::String (b0.gain, 2) + " dB)");

    // shift-drag is fine
    d.syncFromParameters();
    const float before = p.getBand (0).freq;
    m.drag (d.dotPosition (0), d.dotPosition (0).translated (octPx, 0.0f), MK (MK::shiftModifier));
    const float ratio = p.getBand (0).freq / before;
    check (ratio > 1.05f && ratio < 1.3f, "shift-drag is fine (" + juce::String (ratio, 3) + "x for one octave of mouse)");

    // alt-drag locks the axis
    d.syncFromParameters();
    const float g0 = p.getBand (0).gain;
    m.drag (d.dotPosition (0), d.dotPosition (0).translated (octPx * 0.5f, 8.0f), MK (MK::altModifier));
    check (std::abs (p.getBand (0).gain - g0) < 0.01f, "alt-drag constrains to the dominant axis");

    // wheel = Q, alt + wheel = dynamic range
    d.syncFromParameters();
    const float q0 = p.getBand (0).q;
    m.wheel (d.dotPosition (0), 0.5f, {}, 10);
    check (p.getBand (0).q > q0 * 1.3f && p.getBand (0).q < q0 * 1.6f, "wheel raises Q (ten notches: " + juce::String (p.getBand (0).q / q0, 2) + "x)");
    m.wheel (d.dotPosition (0), -0.5f, MK (MK::altModifier), 10);
    check (std::abs (p.getBand (0).dynRange + 2.0f) < 0.02f, "alt + wheel makes the band dynamic, 0.2 dB a notch (" + juce::String (p.getBand (0).dynRange, 2) + " dB)");

    // dynamic range handle drag
    d.syncFromParameters();
    {
        const auto bp = p.getBand (0);
        const juce::Point<float> handle (d.dotPosition (0).x, d.yForDb (bp.gain + bp.dynRange));
        m.drag (handle, handle.translated (0.0f, d.yForDb (0.0f) - d.yForDb (3.0f)));
        check (std::abs (p.getBand (0).dynRange - (bp.dynRange - 3.0f)) < 0.4f,
               "range handle drag (" + juce::String (p.getBand (0).dynRange, 2) + " dB)");
    }

    // alt-click toggles bypass
    d.syncFromParameters();
    m.click (d.dotPosition (0), MK (MK::altModifier));
    check (p.getBand (0).bypass, "alt-click bypasses");
    d.syncFromParameters();
    m.click (d.dotPosition (0), MK (MK::altModifier));
    check (! p.getBand (0).bypass, "alt-click again re-enables");

    // drag the curve to create a band (gain follows the mouse)
    d.syncFromParameters();
    {
        const float x = hzToX (d, 150.0f);
        const juce::Point<float> onCurve (x, d.yForDb (0.0f));
        m.drag (onCurve, { x, d.yForDb (-4.0f) });
        check (p.getNumUsedBands() == 2, "dragging the curve creates a band");
        const auto nb = p.getBand (1);
        check (nb.shape == Shape::bell && std::abs (nb.gain + 4.0f) < 0.4f, "curve-drag band follows the mouse (" + juce::String (nb.gain, 2) + " dB)");
    }

    // double-click at the far left creates a low cut
    m.doubleClick ({ hzToX (d, 15.0f), d.yForDb (0.0f) });
    check (p.getNumUsedBands() == 3 && p.getBand (2).shape == Shape::lowCut, "far-left double-click makes a low cut");

    // rubber band selects, cmd-A selects all
    d.syncFromParameters();
    {
        const auto a = d.dotPosition (0), b = d.dotPosition (1);
        const juce::Rectangle<float> r (a, b);
        m.drag (r.getTopLeft().translated (-20.0f, -20.0f), r.getBottomRight().translated (20.0f, 20.0f));
        check (d.getSelection().contains (0) && d.getSelection().contains (1) && ! d.getSelection().contains (2), "rubber band selection");
    }
    d.keyPressed (juce::KeyPress ('a', MK (MK::commandModifier), 0));
    check (d.getSelection().size() == 3, "cmd-A selects all");

    // multi-band drag moves all selected bands together
    d.syncFromParameters();
    {
        const float f0 = p.getBand (0).freq, f1 = p.getBand (1).freq;
        m.drag (d.dotPosition (1), d.dotPosition (1).translated (octPx, 0.0f));
        check (std::abs (std::log2 (p.getBand (0).freq / f0) - 1.0f) < 0.06f && std::abs (std::log2 (p.getBand (1).freq / f1) - 1.0f) < 0.06f,
               "selected bands move together");
    }

    // copy / paste, delete, undo
    d.keyPressed (juce::KeyPress ('c', MK (MK::commandModifier), 0));
    d.keyPressed (juce::KeyPress ('v', MK (MK::commandModifier), 0));
    check (p.getNumUsedBands() == 6, "cmd-C / cmd-V duplicates the selection (" + juce::String (p.getNumUsedBands()) + ")");
    d.syncFromParameters();
    d.keyPressed (juce::KeyPress (juce::KeyPress::deleteKey));
    check (p.getNumUsedBands() == 3, "delete removes the selected bands (" + juce::String (p.getNumUsedBands()) + ")");
    // (undo is recorded by the APVTS flush timer, which needs a message loop: not testable in this console app)

    // EQ Sketch: draw a bump around 2 kHz
    clearBands (p);
    d.syncFromParameters();
    d.setSketchMode (true);
    {
        std::vector<juce::Point<float>> stroke;
        for (int i = 0; i <= 60; ++i)
        {
            const float hz = 100.0f * std::pow (200.0f, (float) i / 60.0f);
            const float db = 7.0f * std::exp (-std::pow (std::log2 (hz / 2000.0f) / 0.9f, 2.0f));
            stroke.push_back ({ hzToX (d, hz), d.yForDb (db) });
        }
        m.down = stroke.front();
        d.mouseDown (m.ev (stroke.front(), MK (MK::leftButtonModifier)));
        for (auto& pt : stroke) d.mouseDrag (m.ev (pt, MK (MK::leftButtonModifier), 1, true));
        d.mouseUp (m.ev (stroke.back(), {}, 1, true));

        double worst = 0.0;
        for (float hz : { 300.0f, 1000.0f, 2000.0f, 4000.0f, 10000.0f })
        {
            double db = 0.0;
            for (int b = 0; b < kMaxBands; ++b)
                if (p.getBand (b).isActive()) db += st::dsp::eq::designAnalog (makeSpec (p.getBand (b), 1.0f)).magnitudeDb (hz);
            const double want = 7.0 * std::exp (-std::pow (std::log2 (hz / 2000.0) / 0.9, 2.0));
            worst = std::max (worst, std::abs (db - want));
        }
        check (p.getNumUsedBands() >= 1 && ! d.isSketchMode(), "sketch creates bands and exits sketch mode");
        check (worst < 1.0, "sketched curve matches the stroke (worst " + juce::String (worst, 2) + " dB, " + juce::String (p.getNumUsedBands()) + " bands)");
    }

    // value entry: double-click a dot, type a note name
    clearBands (p);
    d.syncFromParameters();
    m.doubleClick ({ hzToX (d, 500.0f), d.yForDb (3.0f) });
    d.syncFromParameters();
    m.doubleClick (d.dotPosition (0));
    if (auto* te = dynamic_cast<juce::TextEditor*> (d.getChildComponent (d.getNumChildComponents() - 1)))
    {
        te->setText ("A4");
        te->onReturnKey();
        check (std::abs (p.getBand (0).freq - 440.0f) < 0.5f, "typing a note name sets the frequency (" + juce::String (p.getBand (0).freq, 1) + ")");
        check (formatFrequency (978.503f) == "979 Hz" && formatFrequency (62.53f) == "62.5 Hz" && formatFrequency (1234.0f) == "1.23 kHz", "a frequency is shown without needless decimals: " + formatFrequency (978.503f));
    }
    else check (false, "double-click on a dot opens value entry");

    // progressive EQ Sketch: bands appear while drawing; the stroke ends up as bands matching it
    clearBands (p);
    d.syncFromParameters();
    d.setSketchMode (true);
    {
        const MK lb (MK::leftButtonModifier);
        auto at = [&] (float hz, float db) { return juce::Point<float> (hzToX (d, hz), d.yForDb (db)); };
        m.down = at (100.0f, 0.0f);
        d.mouseDown (m.ev (m.down, lb));
        for (int i = 1; i <= 40; ++i)
        {
            const float hz = 100.0f * std::pow (100.0f, (float) i / 40.0f);
            const float db = 6.0f * std::exp (-std::pow (std::log2 (hz / 1000.0f) / 0.7f, 2.0f));
            d.mouseDrag (m.ev (at (hz, db), lb, 1, true));
            if (i == 30) juce::Thread::sleep (130);
        }
        check (p.getNumUsedBands() > 0, "sketch: bands appear while drawing");
        d.mouseUp (m.ev (at (10000.0f, 0.0f), {}, 1, true));
        d.syncFromParameters();
        const float at1k = d.dbForY (d.getCurveY (1000.0f));
        check (! d.isSketchMode() && std::abs (at1k - 6.0f) < 1.5f, "sketch: drawn bump becomes the curve (" + juce::String (at1k, 2) + " dB at 1 kHz)");
    }

    // automatic EQ scale: fits the bands (6..30 dB), grows while dragging past the edge, shrinks after
    clearBands (p);
    d.setAutoRange();
    {
        auto settle = [&] { d.syncFromParameters(); for (int i = 0; i < 90; ++i) d.advanceRange (1.0 / 30.0); return d.getDisplayRangeDb(); };
        const int rb = p.addBand (Shape::bell, 1000.0f, 2.0f, 1.0f);
        check (std::abs (settle() - 6.0f) < 0.05f, "auto range: small gains -> 6 dB (" + juce::String (d.getDisplayRangeDb(), 2) + ")");
        p.setBandValue (rb, "gain", 10.0f);
        const float r10 = settle();
        check (r10 > 10.5f && r10 < 13.0f, "auto range: +10 dB node fits with headroom (" + juce::String (r10, 2) + ")");
        p.setBandValue (rb, "gain", 29.0f);
        check (std::abs (settle() - 30.0f) < 0.05f, "auto range caps at 30 dB");
        p.setBandValue (rb, "gain", 2.0f);
        check (std::abs (settle() - 6.0f) < 0.05f, "auto range shrinks back to 6 dB");
        const int cut = p.addBand (Shape::lowCut, 80.0f, 0.0f, 0.71f, 6);
        check (std::abs (settle() - 6.0f) < 0.05f, "auto range ignores a cut filter's slope");
        {
            // a low cut passes the top: no phantom high cut at Nyquist (curve flat up to the display's end)
            float worstTop = 0.0f;
            for (float hz : { 15000.0f, 21000.0f, 22500.0f, 25000.0f, 29000.0f })
                worstTop = juce::jmax (worstTop, std::abs (d.dbForY (d.getCurveY (hz))));
            check (worstTop < 0.3f, "low cut: curve stays flat past Nyquist (off by " + juce::String (worstTop, 2) + " dB)");
        }
        p.removeBand (cut);

        // drag the node up past the top of the scale: the scale grows during the drag (never shrinks mid-drag)
        p.setBandValue (rb, "gain", 2.5f);
        settle();
        d.select (rb);
        const MK lb (MK::leftButtonModifier);
        auto pos = d.dotPosition (rb);
        m.down = pos;
        d.mouseMove (m.ev (pos, {}));
        d.mouseDown (m.ev (pos, lb));
        float maxRange = d.getDisplayRangeDb();
        bool shrankMidDrag = false;
        for (int i = 1; i <= 40; ++i)
        {
            pos.y -= 4.0f;
            d.mouseDrag (m.ev (pos, lb, 1, true));
            d.syncFromParameters();
            for (int k = 0; k < 3; ++k) d.advanceRange (1.0 / 60.0);
            maxRange = juce::jmax (maxRange, d.getDisplayRangeDb());
        }
        for (int i = 1; i <= 10; ++i)   // back down a little: still dragging, the scale holds
        {
            const float rangeBefore = d.getDisplayRangeDb();
            pos.y += 6.0f;
            d.mouseDrag (m.ev (pos, lb, 1, true));
            d.syncFromParameters();
            d.advanceRange (1.0 / 30.0);
            shrankMidDrag |= d.getDisplayRangeDb() < rangeBefore - 0.01f;
        }
        d.mouseUp (m.ev (pos, {}, 1, true));
        const float dragged = p.getBand (rb).gain;
        check (maxRange > 7.0f && dragged > 5.5f, "dragging past the edge grows the scale (" + juce::String (maxRange, 2) + " dB, node at " + juce::String (dragged, 2) + " dB)");
        check (! shrankMidDrag, "the scale doesn't shrink during a drag");
        p.setBandValue (rb, "gain", 1.0f);
        check (std::abs (settle() - 6.0f) < 0.05f, "after the drag the scale shrinks to fit again");
    }
    d.setDisplayRange (2);

    // parameter display: hover the dot, then use its values and buttons
    clearBands (p);
    d.syncFromParameters();
    m.doubleClick ({ hzToX (d, 1000.0f), d.yForDb (4.0f) });
    d.syncFromParameters();
    {
        auto hover = [&] { d.mouseMove (m.ev (d.dotPosition (0), {})); for (int i = 0; i < 60; ++i) d.advanceFrame (1.0 / 60.0); };
        hover();
        const auto gainBox = d.getReadoutPart (0, "gain");
        check (! gainBox.isEmpty(), "parameter display has a gain value");
        const float gain0 = p.getBand (0).gain;
        d.mouseMove (m.ev (gainBox.getCentre(), {}));   // crossing onto the display keeps it
        m.drag (gainBox.getCentre(), gainBox.getCentre().translated (0.0f, -20.0f));
        check (std::abs (p.getBand (0).gain - (gain0 + 2.0f)) < 0.3f, "dragging the gain value up (" + juce::String (p.getBand (0).gain, 2) + " dB)");

        check (std::abs (std::log2 (p.getBand (0).freq / 1000.0f)) < 0.05f, "a committed value entry is not applied again by the next click");
        hover();
        const auto solo = d.getReadoutPart (0, "solo");
        d.mouseMove (m.ev (solo.getCentre(), {}));
        m.down = solo.getCentre();
        d.mouseDown (m.ev (solo.getCentre(), MK (MK::leftButtonModifier)));
        check (p.soloBand.load() == 0, "holding the headphones solos the band");
        d.mouseDrag (m.ev (solo.getCentre().translated (hzToX (d, 2000.0f) - hzToX (d, 1000.0f), 0.0f), MK (MK::leftButtonModifier), 1, true));
        check (std::abs (std::log2 (p.getBand (0).freq / 2000.0f)) < 0.08f, "dragging while soloing moves the band (" + juce::String (p.getBand (0).freq, 0) + " Hz)");
        d.mouseUp (m.ev (solo.getCentre(), {}, 1, true));
        check (p.soloBand.load() == -1, "releasing ends the solo");

        hover();
        const auto byp = d.getReadoutPart (0, "bypass");
        d.mouseMove (m.ev (byp.getCentre(), {}));
        m.click (byp.getCentre());
        check (p.getBand (0).bypass, "bypass button in the parameter display");

        hover();
        const auto rm = d.getReadoutPart (0, "remove");
        d.mouseMove (m.ev (rm.getCentre(), {}));
        m.click (rm.getCentre());
        check (p.getNumUsedBands() == 0, "delete button in the parameter display");
    }

    ed.reset();
    clearBands (p);
}

/** The island and its adaptive frequency scale: which view it picks, what its gestures change, and that looking at
    things (opening the dynamics section, switching views) never changes the sound. */
static void testIsland (StEqProcessor& p)
{
    std::cout << "Band island and frequency scale\n";
    using Scale = st::FrequencyScale;
    using View = Scale::View;
    using MK = juce::ModifierKeys;
    const MK lb (MK::leftButtonModifier), lbShift (MK::leftButtonModifier | MK::shiftModifier);
    clearBands (p);
    p.presets.loadPreset (0);
    p.uiState.setProperty ("piano", false, nullptr);
    p.uiState.setProperty ("dynExpanded", false, nullptr);
    const int b = p.addBand (Shape::bell, 1000.0f, 3.0f, 1.0f), other = p.addBand (Shape::bell, 5000.0f, 2.0f, 2.0f);
    p.uiState.setProperty ("selection", juce::String (b), nullptr);
    p.uiState.setProperty ("primary", b, nullptr);
    // the scale's settings are this user's: the standard direction for these checks, and theirs again afterwards
    struct KeepScaleSettings
    {
        StEqEditor::ScaleSettings was = StEqEditor::getScaleSettings();
        ~KeepScaleSettings() { StEqEditor::setScaleSettings (was); }
    } keepScaleSettings;
    {
        auto start = keepScaleSettings.was;
        start.direction = Scale::Direction::standard;
        StEqEditor::setScaleSettings (start);
    }
    // ---- double-click types, Cmd-click resets, on every control that holds a number
    {
        std::unique_ptr<juce::AudioProcessorEditor> gestureEditor (p.createEditor());
        gestureEditor->setSize (StEqEditor::designWidth, StEqEditor::designHeight);
        const int tried = st::testing::checkGestures (*gestureEditor, [] (bool ok, const juce::String& what) { if (! ok) check (false, what); });
        check (tried > 2, "gestures: " + juce::String (tried) + " knobs and values type on double-click and reset on Cmd-click");
    }
    std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
    ed->setSize (StEqEditor::designWidth, StEqEditor::designHeight);
    auto& e = *dynamic_cast<StEqEditor*> (ed.get());
    auto& d = e.getDisplay();
    d.syncFromParameters();
    auto scale = [&]() -> Scale&
    {
        auto& s = e.getBandPanel()->getScale();
        s.setPreference (Scale::Preference::automatic);   // whatever this user's setting is
        s.setSettleOnPeaks (false);
        return s;
    };

    juce::AudioBuffer<float> buf (2, 800);
    juce::MidiBuffer midi;
    juce::Random rng (3);
    auto frames = [&] (int n, std::function<void (int)> each = {})
    {
        for (int i = 0; i < n; ++i)
        {
            for (int k = 0; k < 800; ++k) { const float v = (rng.nextFloat() - 0.5f) * 0.4f; buf.setSample (0, k, v); buf.setSample (1, k, v); }
            p.processBlock (buf, midi);
            if (each) each (i);
            d.advanceFrame (1.0 / 60.0);
        }
    };
    frames (30);
    check (scale().getView() == View::range, "scale: range view at rest");

    // slow drag -> fine, faster -> spectrum, left alone -> back to the range
    {
        auto& s = scale();
        MouseSim m { s, {} };
        auto at = s.getMarkerPosition().translated (-70.0f, 18.0f);
        s.mouseDown (m.ev (at, lb));
        frames (30, [&] (int) { at.x -= 0.4f; s.mouseDrag (m.ev (at, lb, 1, true)); });
        check (s.getView() == View::fine, "scale: a slow drag opens the fine view");
        const float f = p.getBand (b).freq;
        check (f > 1010.0f && f < 1200.0f, "scale: pulling the ruler left raises the frequency (" + juce::String (f, 1) + " Hz)");
        frames (30, [&] (int) { at.x -= 6.0f; s.mouseDrag (m.ev (at, lb, 1, true)); });
        check (s.getView() == View::spectrum, "scale: sweeping shows the spectrum");
        frames (180);
        check (s.getView() == View::fine, "scale: held still, it settles into the fine view and stays there");
        s.mouseUp (m.ev (at, {}, 1, true));
        frames (90);
        check (s.getView() == View::range, "scale: back to the range view when left alone");
    }

    // the bracket's grips set Q
    {
        auto& s = scale();
        MouseSim m { s, {} };
        const float q0 = p.getBand (b).q, f0 = p.getBand (b).freq;
        const auto grip = s.getGripPosition (1);
        m.drag (grip, grip.translated (20.0f, 0.0f));
        const float wide = p.getBand (b).q;
        check (wide < q0 * 0.85f, "scale: pulling a grip out widens the band (Q " + juce::String (q0, 2) + " -> " + juce::String (wide, 2) + ")");
        frames (20);
        check (s.getView() == View::range, "scale: Q edits keep the range view");
        const float want = s.getGripPosition (-1).x + 12.0f;
        m.drag (s.getGripPosition (-1), s.getGripPosition (-1).translated (12.0f, 0.0f));
        frames (40);
        check (std::abs (s.getGripPosition (-1).x - want) < 2.0f, "scale: the grip stays under the pointer");
        check (std::abs (p.getBand (b).freq - f0) < 0.01f, "scale: a grip never moves the frequency");
        const auto g2 = s.getGripPosition (1);
        s.mouseDown (m.ev (g2, MK (MK::leftButtonModifier | MK::altModifier)));
        s.mouseUp (m.ev (g2, {}));
        check (std::abs (p.getBand (b).q - 1.0f) < 0.01f, "scale: Alt-click on a grip resets Q");
        p.setBandValue (b, "shape", (float) (int) Shape::lowShelf);
        p.setBandValue (b, "q", 2.0f);
        frames (20);
        const auto g3 = s.getGripPosition (1);
        s.mouseDown (m.ev (g3, MK (MK::leftButtonModifier | MK::altModifier)));
        s.mouseUp (m.ev (g3, {}));
        check (std::abs (p.getBand (b).q - 0.70711f) < 1.0e-3f, "scale: ... to the flat Q of a shelf (" + juce::String (p.getBand (b).q, 3) + ")");
        p.setBandShape (b, Shape::bell);
        frames (20);
        for (float q : { 0.025f, 0.3f, 1.0f, 7.0f, 40.0f })
            check (std::abs (Scale::qForHalfWidth (Scale::halfWidthOctaves (q)) / q - 1.0f) < 1.0e-3f, "scale: bracket width <-> Q " + juce::String (q, 3));
    }

    // wheel = frequency; notes snap, Shift lands between
    {
        auto& s = scale();
        MouseSim m { s, {} };
        const auto at = s.getMarkerPosition().translated (-60.0f, 18.0f);
        p.setBandValue (b, "freq", 1000.0f);
        frames (60);
        const float qBefore = p.getBand (b).q;
        m.wheel (at, 0.25f);
        check (p.getBand (b).freq > 1010.0f && juce::exactlyEqual (p.getBand (b).q, qBefore), "scale: scrolling up raises the frequency only (" + juce::String (p.getBand (b).freq, 1) + " Hz)");
        d.setPiano (true);
        frames (40);
        check (s.hasNotes(), "notes: the island follows the display's setting");
        m.drag (at, at.translated (-33.0f, 0.0f));
        const float midi1 = 69.0f + 12.0f * std::log2 (p.getBand (b).freq / 440.0f);
        check (std::abs (midi1 - std::round (midi1)) < 0.01f, "notes: the ruler snaps to semitones (" + juce::String (p.getBand (b).freq, 2) + " Hz)");
        const float before = p.getBand (b).freq;
        m.drag (at, at.translated (-9.0f, 0.0f), lbShift);
        const float midi2 = 69.0f + 12.0f * std::log2 (p.getBand (b).freq / 440.0f);
        check (std::abs (midi2 - std::round (midi2)) > 0.02f && p.getBand (b).freq > before, "notes: Shift lands between them");
        d.setPiano (false);
        frames (90);
    }

    // the scale's settings (direction, view, settling) are one set for every ST EQ. Changed in one of them (from its
    // settings menu), or by an ST EQ in another process, they apply at once to the islands already open in all of them
    {
        const auto owner2 = std::make_unique<StEqProcessor>();
        auto& p2 = *owner2;
        p2.setPlayConfigDetails (2, 2, 48000.0, 512);
        p2.prepareToPlay (48000.0, 512);
        const int b2 = p2.addBand (Shape::bell, 1000.0f, 3.0f, 1.0f);
        p2.uiState.setProperty ("selection", juce::String (b2), nullptr);
        p2.uiState.setProperty ("primary", b2, nullptr);
        std::unique_ptr<juce::AudioProcessorEditor> ed2 (p2.createEditor());
        ed2->setSize (StEqEditor::designWidth, StEqEditor::designHeight);
        auto* panel2 = dynamic_cast<StEqEditor*> (ed2.get())->getBandPanel();
        check (panel2 != nullptr, "direction: a second ST EQ shows its island");
        if (panel2 != nullptr)
        {
            auto& s2 = panel2->getScale();
            s2.setSettleOnPeaks (false);
            MouseSim m2 { s2, {} };
            const auto at2 = s2.getMarkerPosition().translated (-60.0f, 18.0f);
            auto moved = [&] (std::function<void()> gesture)   // the second band's frequency after a gesture from 1 kHz
            {
                p2.setBandValue (b2, "freq", 1000.0f);
                gesture();
                return p2.getBand (b2).freq;
            };
            auto dragBy = [&] (float dx) { return moved ([&] { m2.drag (at2, at2.translated (dx, 0.0f)); }); };
            auto scrollUp = [&] { return moved ([&] { m2.wheel (at2, 0.25f); }); };
            check (dragBy (-30.0f) > 1100.0f && dragBy (30.0f) < 900.0f, "direction: standard, dragging the ruler left raises the frequency, right lowers it");
            check (scrollUp() > 1010.0f, "direction: standard, scrolling up raises it");

            // the two items in the Frequency Scale submenu of the settings menu
            const juce::String standardItem = "Drag Left / Scroll Up for Higher", reversedItem = "Drag Right / Scroll Down for Higher";
            auto item = [] (StEqEditor& editor, const juce::String& text)
            {
                std::optional<juce::PopupMenu::Item> found;
                const auto menu = editor.getSettingsItems();
                for (juce::PopupMenu::MenuItemIterator it (menu, true); it.next();)
                    if (it.getItem().text == text) found = it.getItem();
                return found;
            };
            auto& e2 = *dynamic_cast<StEqEditor*> (ed2.get());
            const auto standard1 = item (e, standardItem), reversed1 = item (e, reversedItem);
            check (standard1 && reversed1 && standard1->isTicked && ! reversed1->isTicked && reversed1->action,
                   "direction: settings > Frequency Scale offers both directions, standard ticked");
            if (reversed1 && reversed1->action) reversed1->action();   // picked in the first ST EQ
            check (StEqEditor::scaleDirection() == Scale::Direction::reversed, "direction: kept as the user's setting");
            const auto reversed2 = item (e2, reversedItem);
            check (reversed2 && reversed2->isTicked, "direction: the second ST EQ's menu shows it too");
            float f = dragBy (30.0f);
            check (f > 1100.0f, "direction: reversed in one ST EQ, dragging another's open ruler right raises it (" + juce::String (f, 0) + " Hz)");
            f = dragBy (-30.0f);
            check (f < 900.0f, "direction: ... and left lowers it (" + juce::String (f, 0) + " Hz)");
            f = scrollUp();
            check (f < 990.0f, "direction: ... and scrolling up lowers it (" + juce::String (f, 0) + " Hz)");
            const float qBefore = p2.getBand (b2).q;
            m2.wheel (s2.getGripPosition (1), 0.25f);
            check (p2.getBand (b2).q > qBefore, "direction: the Q grips keep their own direction (scrolling up narrows)");

            auto& s = scale();
            MouseSim m { s, {} };
            const auto at = s.getMarkerPosition().translated (-60.0f, 18.0f);
            p.setBandValue (b, "freq", 1000.0f);
            frames (60);
            m.drag (at, at.translated (30.0f, 0.0f));
            f = p.getBand (b).freq;
            check (f > 1100.0f, "direction: the first ST EQ's open island follows too (" + juce::String (f, 0) + " Hz)");

            if (const auto standard2 = item (e2, standardItem); standard2 && standard2->action) standard2->action();   // picked in the second one
            check (StEqEditor::scaleDirection() == Scale::Direction::standard && dragBy (-30.0f) > 1100.0f && scrollUp() > 1010.0f,
                   "direction: back to standard from the second ST EQ, at once");

            // the view and settling onto peaks, picked in the first ST EQ: the second one's open island follows
            auto pickIn = [&] (StEqEditor& editor, const juce::String& text)
            {
                const auto it = item (editor, text);
                if (it && it->action) it->action();
            };
            pickIn (e, "Always Spectrum");
            check (s2.getPreference() == Scale::Preference::spectrum, "scale settings: Always Spectrum in one ST EQ holds the other's open island there");
            pickIn (e, "Always Fine");
            check (s2.getPreference() == Scale::Preference::fine, "scale settings: ... Always Fine too");
            check (e.getBandPanel()->getScale().getPreference() == Scale::Preference::fine, "scale settings: ... and the first one's own island");
            const bool settled = s2.settlesOnPeaks();
            pickIn (e, "Settle onto Peaks");
            const auto settleItem2 = item (e2, "Settle onto Peaks");
            check (s2.settlesOnPeaks() == ! settled && settleItem2 && settleItem2->isTicked == ! settled, "scale settings: ... and Settle onto Peaks");
            pickIn (e2, "Settle onto Peaks");
            check (s2.settlesOnPeaks() == settled && e.getBandPanel()->getScale().settlesOnPeaks() == settled,
                   "scale settings: switched back in the second ST EQ, both islands follow");

            // an ST EQ in another process (hosts that run each plug-in on its own) writes the shared file: the open
            // islands here follow at the next look at the file (every half second; done now)
            {
                juce::PropertiesFile::Options o;   // the shared settings file, as st::userSettings opens it
                o.applicationName = "settings";
                o.folderName = st::kCompanyName;
                o.filenameSuffix = "settings";
                o.osxLibrarySubFolder = "Application Support";
                juce::PropertiesFile elsewhere (o);
                juce::Thread::sleep (20);   // a modification time after this process's own last write
                elsewhere.setValue ("eqScaleView", 1);   // Always Range and Q
                elsewhere.saveIfNeeded();
                st::userSettings::checkForChanges();
                check (s2.getPreference() == Scale::Preference::range && e.getBandPanel()->getScale().getPreference() == Scale::Preference::range,
                       "scale settings: a change from another process reaches the open islands");
                juce::Thread::sleep (20);
                elsewhere.setValue ("eqScaleReversed", true);
                elsewhere.saveIfNeeded();
                check (dragBy (30.0f) > 1100.0f, "direction: ... the direction too, from the next drag");
                elsewhere.setValue ("eqScaleReversed", false);
                elsewhere.saveIfNeeded();
            }
        }
        ed2.reset();
        p.setBandValue (b, "freq", 1000.0f);
        frames (60);
    }

    // automation doesn't switch views; a fixed preference does
    {
        auto& s = scale();
        frames (60, [&] (int i) { p.setBandValue (b, "freq", 500.0f * std::exp2 ((float) i / 20.0f)); });
        check (s.getView() == View::range, "scale: automation leaves the view alone");
        s.setPreference (Scale::Preference::spectrum);
        frames (5);
        check (s.getView() == View::spectrum, "scale: the Spectrum preference holds that view");
        s.setPreference (Scale::Preference::automatic);
        frames (5);
        check (s.getView() == View::range, "scale: automatic again");
        p.setBandValue (b, "freq", 1000.0f);
    }

    // dragging the dot in the display drives the scale too
    {
        auto& s = scale();
        frames (60);
        MouseSim m { d, {} };
        auto at = d.dotPosition (b);
        d.mouseMove (m.ev (at, {}));
        d.mouseDown (m.ev (at, lb));
        frames (30, [&] (int) { at.x += 6.0f; d.mouseDrag (m.ev (at, lb, 1, true)); });
        check (s.getView() == View::spectrum, "scale: sweeping the dot shows the spectrum");
        d.mouseUp (m.ev (at, {}, 1, true));
        d.mouseExit (m.ev (at, {}));
        frames (130);
        check (s.getView() == View::range, "scale: ... and the range view returns");
    }

    // looking never changes the sound: state before / after opening the dynamics section and every view
    {
        auto values = [&] { juce::Array<float> v; for (auto* q : p.getParameters()) v.add (q->getValue()); return v; };
        const auto before = values();
        auto* panel = e.getBandPanel();
        const int closed = panel->getPreferredWidth();
        panel->setSection (BandPanel::Section::dynamics);
        frames (60);
        check (panel->getSection() == BandPanel::Section::dynamics && panel->getPreferredWidth() > closed + 40, "island: the dynamics section opens on any band with gain");
        for (int i = 0; i < 4; ++i) { panel->getScale().setPreference ((Scale::Preference) i); frames (10); }
        panel->getScale().setPreference (Scale::Preference::automatic);
        panel->setSection (BandPanel::Section::none);
        frames (60);
        check (panel->getPreferredWidth() == closed, "island: and closes again");
        check (before == values(), "island: none of that touches a parameter");
        p.setBandValue (b, "shape", (float) (int) Shape::lowCut);
        frames (2);
        panel->setSection (BandPanel::Section::dynamics);
        check (panel->getSection() == BandPanel::Section::none, "island: no dynamics section for shapes without gain");
        p.setBandValue (b, "shape", (float) (int) Shape::bell);
        frames (2);
    }

    // listening: latched, carried to the next band, released with the island
    {
        e.getBandPanel()->setListening (true);
        check (p.soloBand.load() == b && ! p.soloTrigger.load(), "island: listening solos the band");
        e.getBandPanel()->onNext();
        frames (60);
        check (e.getBandPanel()->getBand() == other && p.soloBand.load() == other, "island: stepping on keeps listening, to the new band");
        d.select (-1);
        frames (60);
        check (p.soloBand.load() == -1, "island: listening ends when the island goes away");
        d.select (b);
        e.getBandPanel()->setListening (true);
        ed.reset();
        check (p.soloBand.load() == -1, "island: ... and when the window closes");
    }
    clearBands (p);
}

/** 3D mode in the display: views, dots in 3D / Top, depth by the floor handle and by Top-view drags, new bands
    in the Top view, the island's depth knob, the multiview strip following the instance, painting. */
static void testDisplay3D (StEqProcessor& p)
{
    std::cout << "3D mode display\n";
    using View = EqDisplay::View;
    clearBands (p);
    p.presets.loadPreset (0);
    setParam (p, ids::mode3d, 0.0f);
    const int b = p.addBand (Shape::bell, 1000.0f, 6.0f, 1.0f);
    setParam (p, ids::band (b, "depth"), 50.0f);
    p.uiState.setProperty ("selection", juce::String (b), nullptr);
    p.uiState.setProperty ("primary", b, nullptr);
    p.uiState.setProperty ("view3d", 0, nullptr);

    std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
    ed->setSize (StEqEditor::designWidth, StEqEditor::designHeight);
    auto& e = *dynamic_cast<StEqEditor*> (ed.get());
    auto& d = e.getDisplay();
    d.setDisplayRange (2);
    d.syncFromParameters();
    MouseSim m { d, {} };

    check (d.getView() == View::front, "3D mode off: front view");

    setParam (p, ids::mode3d, 1.0f);
    d.syncFromParameters();
    check (d.getView() == View::threeD, "3D mode on: 3D view");
    const float range = d.getDisplayRangeDb();
    check (d.dotPosition (b).getDistanceFrom (d.project (1000.0f, 6.0f, 0.5f)) < 0.5f, "3D: the dot sits at its frequency, gain and depth");
    check (d.project (1000.0f, 0.0f, 1.0f).y < d.project (1000.0f, 0.0f, 0.0f).y
           && std::abs (d.project (20000.0f, 0.0f, 1.0f).x - d.project (20.0f, 0.0f, 1.0f).x) < std::abs (d.project (20000.0f, 0.0f, 0.0f).x - d.project (20.0f, 0.0f, 0.0f).x),
           "3D: the back is higher and narrower (perspective)");

    // drag the floor handle to the back
    m.drag (d.depthHandle (b), d.project (1000.0f, -range, 1.0f));
    check (p.getBand (b).depth > 95.0f, "3D: dragging the floor handle back sets depth 100 (" + juce::String (p.getBand (b).depth, 1) + ")");
    d.syncFromParameters();
    m.drag (d.depthHandle (b), d.project (1000.0f, -range, 0.25f));
    check (std::abs (p.getBand (b).depth - 25.0f) < 3.0f, "3D: ... and forward to 25 (" + juce::String (p.getBand (b).depth, 1) + ")");

    // dragging the dot in 3D: frequency and gain at the band's depth
    d.syncFromParameters();
    const float w = p.getBand (b).depth * 0.01f;
    m.drag (d.dotPosition (b), d.project (2000.0f, 3.0f, w));
    auto bp = p.getBand (b);
    check (std::abs (std::log2 (bp.freq / 2000.0f)) < 0.06f && std::abs (bp.gain - 3.0f) < 0.4f && std::abs (bp.depth - 25.0f) < 3.0f,
           "3D: dragging the dot moves frequency / gain (" + juce::String (bp.freq, 0) + " Hz, " + juce::String (bp.gain, 2) + " dB)");

    // view buttons
    m.click (d.getViewButton (View::top).getCentre());
    check (d.getView() == View::top, "view button: Top");
    d.syncFromParameters();
    const auto dot = d.dotPosition (b);
    m.drag (dot, dot.translated (0.0f, -60.0f));
    bp = p.getBand (b);
    check (bp.depth > 35.0f && std::abs (std::log2 (bp.freq / 2000.0f)) < 0.06f && std::abs (bp.gain - 3.0f) < 0.01f,
           "Top: dragging up moves the band back, gain unchanged (depth " + juce::String (bp.depth, 1) + ")");
    // double-click in the Top view: a band at that frequency and depth
    d.syncFromParameters();
    const int before = p.getNumUsedBands();
    m.doubleClick ({ d.xForHz (300.0f), d.dotPosition (b).y });
    int nb = -1;
    for (int k = 0; k < kMaxBands; ++k) if (k != b && p.getBand (k).used) nb = k;
    check (p.getNumUsedBands() == before + 1 && nb >= 0 && std::abs (p.getBand (nb).depth - p.getBand (b).depth) < 3.0f
           && std::abs (std::log2 (p.getBand (nb).freq / 300.0f)) < 0.1f,
           "Top: double-click adds a band at that frequency and depth");

    // painting every view
    for (auto v : { View::threeD, View::top, View::front })
    {
        d.setView (v);
        juce::Image img (juce::Image::ARGB, d.getWidth(), d.getHeight(), true);
        juce::Graphics g (img);
        d.paintEntireComponent (g, true);
    }
    check (true, "all views paint");

    // 3D analyser waterfall: fills with recent spectra while audio plays; repaints stay cheap
    {
        d.setView (View::threeD);
        juce::AudioBuffer<float> buf (2, 800);
        juce::MidiBuffer midi;
        juce::Random rng (7);
        for (int k = 0; k < 60; ++k)
        {
            for (int i = 0; i < 800; ++i) { const float v = (rng.nextFloat() - 0.5f) * 0.5f; buf.setSample (0, i, v); buf.setSample (1, i, v); }
            p.processBlock (buf, midi);
            d.advanceFrame (1.0 / 30.0);
        }
        juce::Image im (juce::Image::ARGB, d.getWidth() * 2, d.getHeight() * 2, true);
        constexpr int frames = 20;
        const auto t0 = juce::Time::getMillisecondCounterHiRes();
        for (int i = 0; i < frames; ++i) { juce::Graphics g (im); g.addTransform (juce::AffineTransform::scale (2.0f)); d.paintEntireComponent (g, true); }
        const double ms = (juce::Time::getMillisecondCounterHiRes() - t0) / frames;
        std::cout << "   3D view with waterfall: " << juce::String (ms, 2) << " ms\n";
        check (ms < 12.0 * paintTimeSlack(), "3D view with the analyser waterfall paints within a frame (" + juce::String (ms, 2) + " ms)");

        // the stored picture of floor, walls and grid looks like the drawn one (first frame after a camera move)
        const float yaw = d.getCameraYaw(), pitch = d.getCameraPitch();
        d.setCameraAngles (yaw + 0.1f, pitch);
        auto shot = [&d]
        {
            juce::Image s (juce::Image::ARGB, d.getWidth() * 2, d.getHeight() * 2, true);   // the renderer the editor uses
            juce::Graphics g (s);
            g.fillAll (st::Theme::get().bg1);
            g.addTransform (juce::AffineTransform::scale (2.0f));
            d.paintEntireComponent (g, true);
            return s;
        };
        const auto drawn = shot(), stored = shot(), again = shot();
        int worst = 0;
        {
            const juce::Image::BitmapData a (drawn, juce::Image::BitmapData::readOnly), c (stored, juce::Image::BitmapData::readOnly),
                                          e (again, juce::Image::BitmapData::readOnly);
            for (int y = 0; y < a.height; ++y)
                for (int x = 0; x < a.width * a.pixelStride; ++x)
                    worst = juce::jmax (worst, std::abs (a.getLinePointer (y)[x] - c.getLinePointer (y)[x]),
                                        std::abs (a.getLinePointer (y)[x] - e.getLinePointer (y)[x]));
        }
        std::cout << "   3D view, stored picture against drawn: at most " << worst << " / 255 apart\n";
        check (worst <= 4, "3D view: the stored floor and grid look like the drawn ones (" + juce::String (worst) + ")");
        d.setCameraAngles (yaw, pitch);
    }
    m.click (d.getViewButton (View::threeD).getCentre());
    check (d.getView() == View::threeD, "view button: 3D");

    // Top view: the waterfall shows there too, painted cheaply
    {
        d.setView (View::top);
        for (int k = 0; k < 40; ++k) d.advanceFrame (1.0 / 30.0);
        juce::Image im (juce::Image::ARGB, d.getWidth() * 2, d.getHeight() * 2, true);
        constexpr int frames = 20;
        const auto t0 = juce::Time::getMillisecondCounterHiRes();
        for (int i = 0; i < frames; ++i) { juce::Graphics g (im); g.addTransform (juce::AffineTransform::scale (2.0f)); d.paintEntireComponent (g, true); }
        const double ms = (juce::Time::getMillisecondCounterHiRes() - t0) / frames;
        std::cout << "   Top view with waterfall: " << juce::String (ms, 2) << " ms\n";
        check (ms < 12.0 * paintTimeSlack(), "Top view with the analyser waterfall paints within a frame (" + juce::String (ms, 2) + " ms)");
        d.setView (View::threeD);
    }

    // the axis gizmo: drag to orbit the camera (stored per instance), double-click resets; the view stays framed
    {
        d.syncFromParameters();
        const float yaw0 = d.getCameraYaw(), pitch0 = d.getCameraPitch();
        const auto before = d.project (1000.0f, 0.0f, 0.5f);
        const auto gz = d.getGizmoCentre();
        m.drag (gz, gz.translated (60.0f, 40.0f));
        check (d.getCameraYaw() > yaw0 + 0.2f && d.getCameraPitch() > pitch0 + 0.15f, "gizmo: drag turns and tilts the camera ("
               + juce::String (d.getCameraYaw(), 2) + ", " + juce::String (d.getCameraPitch(), 2) + ")");
        check (d.project (1000.0f, 0.0f, 0.5f).getDistanceFrom (before) > 3.0f
               && std::abs ((double) (p.uiState.getProperty ("camYaw")) - d.getCameraYaw()) < 1.0e-4, "gizmo: the view moves, angles kept in the instance");
        m.drag (gz, gz.translated (-2000.0f, 2000.0f));
        check (d.getCameraYaw() >= -0.76f && d.getCameraPitch() <= 1.31f, "gizmo: angles stay in range");
        // at extreme angles everything is still inside the plot and dragging stays exact
        for (auto ang : { std::pair<float, float> { -0.75f, 1.3f }, { 0.75f, 0.0f }, { 0.75f, 1.3f }, { -0.75f, 0.0f } })
        {
            d.setCameraAngles (ang.first, ang.second);
            d.syncFromParameters();
            bool inside = true;
            for (float hz : { 10.0f, 30000.0f }) for (float db : { -range, range }) for (float w : { 0.0f, 1.0f })
                inside &= d.getLocalBounds().toFloat().contains (d.project (hz, db, w));
            const float w = p.getBand (b).depth * 0.01f;
            m.drag (d.dotPosition (b), d.project (700.0f, -1.0f, w));
            auto q = p.getBand (b);
            const bool exact = std::abs (std::log2 (q.freq / 700.0f)) < 0.06f && std::abs (q.gain + 1.0f) < 0.4f;
            d.syncFromParameters();
            m.drag (d.depthHandle (b), d.project (700.0f, -range, 0.8f));
            const bool depthOk = std::abs (p.getBand (b).depth - 80.0f) < 4.0f;
            check (inside && exact && depthOk, "camera " + juce::String (ang.first, 2) + " / " + juce::String (ang.second, 2)
                   + ": box in view, dot and floor-handle drags exact (" + juce::String (q.freq, 0) + " Hz " + juce::String (q.gain, 2)
                   + " dB, depth " + juce::String (p.getBand (b).depth, 1) + ")" + (inside ? "" : " [box outside]") + (exact ? "" : " [dot]") + (depthOk ? "" : " [depth]"));
            d.syncFromParameters();
            juce::Image img (juce::Image::ARGB, d.getWidth(), d.getHeight(), true);
            juce::Graphics g (img);
            d.paintEntireComponent (g, true);
        }
        d.mouseDoubleClick (m.ev (d.getGizmoCentre(), {}, 2));
        check (std::abs (d.getCameraYaw() - EqDisplay::defaultYaw) < 1.0e-4f && std::abs (d.getCameraPitch() - EqDisplay::defaultPitch) < 1.0e-4f,
               "gizmo: double-click resets the camera");
        setParam (p, ids::band (b, "depth"), 25.0f);
        p.setBandValue (b, "freq", 2000.0f);
        p.setBandValue (b, "gain", 3.0f);
        d.syncFromParameters();
    }

    // island depth knob: there in 3D mode, gone without it
    {
        e.getDisplay().setSelection ({ b }, b);
        auto depthShown = [&]
        {
            for (int i = 0; i < 40; ++i) e.getBandPanel()->advance (1.0 / 60.0);
            for (auto* c : e.getBandPanel()->getChildren())
                if (auto* k = dynamic_cast<st::Knob*> (c); k != nullptr && k->getParameter().paramID.endsWith ("_depth")) return k->isVisible();
            return false;
        };
        check (depthShown(), "island: depth knob in 3D mode");
        setParam (p, ids::mode3d, 0.0f);
        check (! depthShown(), "island: no depth knob without 3D mode");
        setParam (p, ids::mode3d, 1.0f);
    }

    // 3D off: front again
    setParam (p, ids::mode3d, 0.0f);
    d.syncFromParameters();
    check (d.getView() == View::front && d.dotPosition (b).getDistanceFrom ({ d.xForHz (p.getBand (b).freq), d.yForDb (p.getBand (b).gain) }) < 0.5f,
           "3D mode off: back to the front view");
    ed.reset();
    clearBands (p);
}

/** 3D mode defaults (on, Front view) and that presets / A/B leave it alone (it's the instance's setting). */
static void testMode3dDefaults()
{
    std::cout << "3D mode defaults and presets\n";
    auto qOwner = std::make_unique<StEqProcessor>();
    auto& q = *qOwner;
    q.setPlayConfigDetails (2, 2, 48000.0, 512);
    q.prepareToPlay (48000.0, 512);
    check (q.refs.is3D(), "3D mode is on by default");
    {
        std::unique_ptr<juce::AudioProcessorEditor> ed (q.createEditor());
        ed->setSize (StEqEditor::designWidth, StEqEditor::designHeight);
        auto& d = dynamic_cast<StEqEditor*> (ed.get())->getDisplay();
        check (d.getView() == EqDisplay::View::front, "a new instance opens in the Front view");
    }
    setParam (q, ids::mode3d, 0.0f);
    q.presets.loadPreset (1);
    check (! q.refs.is3D(), "loading a preset keeps 3D mode off");
    setParam (q, ids::mode3d, 1.0f);
    check (q.refs.is3D() && ! q.presets.isModified(), "switching 3D mode doesn't mark the preset as changed");
    q.presets.loadPreset (2);
    check (q.refs.is3D(), "loading a preset keeps 3D mode on");
    q.ab.select (1);
    setParam (q, ids::mode3d, 0.0f);
    q.ab.select (0);
    check (! q.refs.is3D(), "A/B switching leaves 3D mode alone");
    // a session saved with 3D off comes back off (the setting is in the session, just not in presets)
    juce::MemoryBlock mb;
    q.getStateInformation (mb);
    auto rOwner = std::make_unique<StEqProcessor>();
    auto& r = *rOwner;
    r.setStateInformation (mb.getData(), (int) mb.getSize());
    check (! r.refs.is3D(), "session restore keeps 3D mode off");
}

static void testInstancesAndOutput (StEqProcessor& p)
{
    std::cout << "Typed values\n";
    {
        auto& gain = p.param (ids::band (0, "gain"));
        auto& freq = p.param (ids::band (0, "freq"));
        auto plain = [] (juce::RangedAudioParameter& prm, const char* text) { return prm.convertFrom0to1 (prm.getValueForText (text)); };
        check (std::abs (plain (gain, "2x") - 6.02f) < 0.05f, "gain '2x' = +6 dB");
        check (std::abs (plain (gain, "50%") + 6.02f) < 0.05f, "gain '50%' = -6 dB");
        check (std::abs (plain (gain, "-3.5 dB") + 3.5f) < 0.02f, "gain '-3.5 dB'");
        check (std::abs (plain (freq, "A4") - 440.0f) < 0.5f, "freq 'A4' = 440 Hz");
        check (std::abs (plain (freq, "C#3+13") - 140.0f) < 1.5f, "freq 'C#3+13' (" + juce::String (plain (freq, "C#3+13"), 1) + ")");
        check (std::abs (plain (freq, "1.5k") - 1500.0f) < 1.0f, "freq '1.5k'");
        auto& q = p.param (ids::band (0, "q"));
        check (std::abs (plain (q, "1,5") - 1.5f) < 0.01f && std::abs (plain (q, "0.7") - 0.7f) < 0.01f && std::abs (plain (gain, "-3,5") + 3.5f) < 0.02f
               && std::abs (plain (freq, "1,5 kHz") - 1500.0f) < 1.0f && std::abs (plain (freq, "1,200 Hz") - 1200.0f) < 1.0f, "typed values take a decimal comma");
        check (st::Knob::doubleClickEntersValue(), "ST EQ knobs: double-click types a value");
    }

    std::cout << "Instances / bypass / output\n";
    auto& reg = st::InstanceRegistry::get();
    const int before = reg.getNumInstances();
    check (before >= 1 && reg.getInstances().contains (&p), "processor registered");

    std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
    auto* e = dynamic_cast<StEqEditor*> (ed.get());
    {
        auto other = std::make_unique<StEqProcessor>();
        other->setPlayConfigDetails (2, 2, 48000.0, 512);
        other->prepareToPlay (48000.0, 512);
        juce::AudioProcessor::TrackProperties tp;
        tp.name = "Bass";
        tp.colourARGB = 0xff3080ff;
        other->updateTrackProperties (tp);
        reg.flush();
        check (reg.getNumInstances() == before + 1 && other->getInstanceLabel() == "Bass", "second instance registered with its track name");
        check (e->getInstanceHub().getOthers().size() == 1, "hub sees the other instance");

        // other instance plays something: its spectrum is readable without consuming its own analyser feed
        other->addBand (Shape::bell, 200.0f, 6.0f, 1.0f);
        bool finite = true;
        runNoise (*other, 40, 512, finite);
        e->openInstances();
        e->getInstanceHub().update (0.5, e->getDisplay().getSpectrum (1), true);
        const auto& lv = e->getInstanceHub().getOthers()[0]->spectrum->getLevelsDb();
        const float loudest = *std::max_element (lv.begin(), lv.end());
        check (loudest > -80.0f, "remote spectrum read (" + juce::String (loudest, 1) + " dB)");

        // multiview: a row per track, a module per plug-in, each editable
        auto* mv = e->getMultiView();
        check (mv != nullptr && mv->getNumRows() == 2 && mv->getNumModules() == 2, "multiview: a row per track");
        check (mv != nullptr && mv->getParentComponent() != nullptr && mv->getBounds() == mv->getParentComponent()->getLocalBounds(),
               "multiview covers the whole plugin window");
        auto* strip = mv != nullptr ? dynamic_cast<EqStrip*> (mv->getModuleComponent (other->getInstanceUid())) : nullptr;
        check (strip != nullptr && strip->getMode() != st::CardView::Mode::open, "a closed EQ card for the other instance");
        if (strip != nullptr)
        {
            // edit the other track from here: open its card, a double-click in the picture creates a band there
            mv->openCard (other->getInstanceUid(), false);
            check (strip->getMode() == st::CardView::Mode::open && strip->getNumKnobs() == 3, "opened: Freq, Gain and Q");
            MouseSim ms { *strip, {} };
            const int before2 = other->getNumUsedBands();
            ms.doubleClick (strip->getPointFor (3000.0f, 5.0f, strip->pictureArea()));
            check (other->getNumUsedBands() == before2 + 1 && p.getNumUsedBands() == 0, "editing a card edits that track only");
            st::testing::checkCard (*other, [] (bool ok, const juce::String& what) { check (ok, what); });
            check (! p.refs.bypass.getBool(), "and only bypasses that track");
        }

        // a second plug-in on the same track joins that row
        auto sameTrack = std::make_unique<StEqProcessor>();
        sameTrack->updateTrackProperties (tp);
        reg.flush();
        check (mv->getNumRows() == 2 && mv->getNumModules() == 3, "same track: one row, modules side by side");
        sameTrack.reset();
        check (mv->getNumModules() == 2, "removed module dropped synchronously");

        mv->openCard (other->getInstanceUid());
        juce::Image wimg (juce::Image::ARGB, mv->getWidth(), mv->getHeight(), true);
        for (int i = 0; i < 40; ++i) { mv->tick (0.02); juce::Graphics g (wimg); mv->paintEntireComponent (g, true); }

        // destroy the other instance while the multiview shows it: its module goes first, no crash
        other.reset();
        check (e->getInstanceHub().getOthers().empty() && mv->getNumRows() == 1, "removed instance's row dropped synchronously");
        { juce::Graphics g (wimg); mv->paintEntireComponent (g, true); }
    }
    {
        // the header's multiview button (left of the gear, like the other ST plug-ins) opens and closes it
        std::function<juce::Button* (juce::Component&)> findButton = [&findButton] (juce::Component& c) -> juce::Button*
        {
            for (auto* child : c.getChildren())
            {
                if (auto* b = dynamic_cast<juce::Button*> (child); b != nullptr && b->getTooltip().startsWith ("Multiview")) return b;
                if (auto* found = findButton (*child)) return found;
            }
            return nullptr;
        };
        auto* mvButton = findButton (*ed);
        check (mvButton != nullptr && mvButton->isVisible(), "header has the multiview button");
        if (mvButton != nullptr && mvButton->onClick)
        {
            if (e->getMultiView() != nullptr) e->openInstances();   // (toggle) make sure it starts closed
            if (e->getMultiView() != nullptr) mvButton->onClick();
            mvButton->onClick();
            check (e->getMultiView() != nullptr, "header multiview button opens the multiview");
            mvButton->onClick();
            check (e->getMultiView() == nullptr, "pressing it again closes it");
        }
    }
    e->openOutput();
    {
        const bool was = e->areTooltipsEnabled();
        e->setTooltipsEnabled (false);
        check (! e->areTooltipsEnabled(), "tooltips can be switched off");
        e->setTooltipsEnabled (true);
        check (e->areTooltipsEnabled(), "tooltips can be switched on");
        e->setTooltipsEnabled (was);
    }
    ed.reset();

    // global bypass: output = input delayed by the latency (linear phase), even with bands
    clearBands (p);
    p.addBand (Shape::bell, 1000.0f, 9.0f, 1.0f);
    setMode (p, ProcMode::linearPhase, 0);
    p.refreshFirNow();
    setParam (p, ids::bypass, 1.0f);
    {
        juce::AudioBuffer<float> buf (2, 512);
        juce::MidiBuffer midi;
        juce::Random rng (4);
        std::vector<float> in, out;
        p.getEngine().reset();
        for (int blk = 0; blk < 40; ++blk)
        {
            for (int i = 0; i < 512; ++i) { const float v = rng.nextFloat() - 0.5f; buf.setSample (0, i, v); buf.setSample (1, i, v); in.push_back (v); }
            p.processBlock (buf, midi);
            for (int i = 0; i < 512; ++i) out.push_back (buf.getSample (0, i));
        }
        const int lat = p.getLatencySamples();
        double err = 0.0;
        for (size_t i = (size_t) lat + 4096; i < out.size(); ++i) err = std::max (err, (double) std::abs (out[i] - in[i - (size_t) lat]));
        check (err < 1.0e-6, "global bypass = latency-compensated dry (" + juce::String (err, 8) + ")");
    }
    setParam (p, ids::bypass, 0.0f);
    setMode (p, ProcMode::zeroLatency);

    // mid / side pan: full "right" in M/S mode removes the mid (a centred signal goes silent)
    clearBands (p);
    setParam (p, ids::panMode, 1.0f);
    setParam (p, ids::outPan, 100.0f);
    const double centred = sineGainDb (p, 1000.0, -12.0, 48000.0, 1);
    check (centred < -60.0, "M/S pan removes the mid (" + juce::String (centred, 1) + " dB)");
    setParam (p, ids::outPan, 0.0f);
    setParam (p, ids::panMode, 0.0f);
}

#if JUCE_MAC
/** Loads the installed ST Sat AU into this process (a different binary, its own JUCE) and checks that ST EQ's
    multiview shows it on the same track row as ST EQ (EQ leftmost), renders it and drives it remotely. */
static void testCrossPlugin (StEqProcessor& p)
{
    std::cout << "Cross-plugin multiview (ST Sat AU in this process)\n";
    AudioComponentDescription desc {};
    desc.componentType = kAudioUnitType_Effect;
    desc.componentSubType = 'Stst';
    desc.componentManufacturer = 'StAu';
    AudioComponent comp = AudioComponentFindNext (nullptr, &desc);
    check (comp != nullptr, "ST Sat AU is installed");
    if (comp == nullptr) return;
    AudioUnit au = nullptr;
    check (AudioComponentInstanceNew (comp, &au) == noErr && au != nullptr, "ST Sat AU instantiated in-process");
    if (au == nullptr) return;

    auto& reg = st::InstanceRegistry::get();
    reg.flush();
    st::InstanceRegistry::Info sat;
    for (auto& i : reg.getAllInstances()) if (i.kind == "ST Sat") sat = i;
    check (sat.uid != 0 && sat.local == nullptr && sat.api != nullptr, "ST Sat (other binary) visible in the shared registry");

    // same track: the host names both (Logic sends the track name to AUs as the context name)
    CFStringRef name = CFSTR ("Vocal");
    AudioUnitSetProperty (au, kAudioUnitProperty_ContextName, kAudioUnitScope_Global, 0, &name, sizeof (name));
    juce::AudioProcessor::TrackProperties tp;
    tp.name = juce::String ("Vocal");
    p.updateTrackProperties (tp);
    reg.flush();

    std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
    ed->setSize (StEqEditor::designWidth, StEqEditor::designHeight);
    auto* e = dynamic_cast<StEqEditor*> (ed.get());
    e->openInstances();
    auto* mv = e->getMultiView();
    mv->refresh();
    int vocalRow = -1;
    for (int r = 0; r < mv->getNumRows(); ++r) if (mv->getRowKinds (r).contains ("ST Sat")) vocalRow = r;
    const auto kinds = mv->getRowKinds (vocalRow);
    check (kinds.size() == 2 && kinds[0] == "ST EQ" && kinds[1] == "ST Sat", "same track row: ST EQ leftmost, then ST Sat (" + kinds.joinIntoString (", ") + ")");
    check (mv->getModuleComponent (sat.uid) != nullptr, "ST Sat module shown (remote view)");
    {
        juce::Image img (juce::Image::ARGB, mv->getWidth(), mv->getHeight(), true);
        juce::Graphics g (img);
        mv->paintEntireComponent (g, true);
    }

    // the module rendered by ST Sat's own code
    const auto* api = sat.api;
    const uint64_t view = api->createView (sat.ctx);
    check (view != 0, "ST Sat provides a module view");
    if (view != 0)
    {
        const int H = 160, W = api->preferredWidth (view, H);
        api->setViewSize (view, W, H);
        std::vector<uint32_t> px ((size_t) (W * H), 0u);
        check (api->render (view, px.data(), W, H, W * 4, 1.0f) == 1, "remote render");
        const auto opaque = std::count_if (px.begin(), px.end(), [] (uint32_t v) { return (v >> 24) != 0; });
        check (opaque > (long) (W * H) / 2, "remote module drew its content (" + juce::String ((int) opaque) + " px)");

        // drag band 1's drive knob up through the forwarded mouse; ST Sat's parameter must follow
        AudioUnitParameterID driveId = 0;
        bool found = false;
        UInt32 size = 0;
        if (AudioUnitGetPropertyInfo (au, kAudioUnitProperty_ParameterList, kAudioUnitScope_Global, 0, &size, nullptr) == noErr && size > 0)
        {
            std::vector<AudioUnitParameterID> ids (size / sizeof (AudioUnitParameterID));
            AudioUnitGetProperty (au, kAudioUnitProperty_ParameterList, kAudioUnitScope_Global, 0, ids.data(), &size);
            for (auto id : ids)
            {
                AudioUnitParameterInfo info {};
                UInt32 isz = sizeof (info);
                if (AudioUnitGetProperty (au, kAudioUnitProperty_ParameterInfo, kAudioUnitScope_Global, id, &info, &isz) != noErr) continue;
                if (info.cfNameString != nullptr)
                {
                    const auto n = juce::String::fromCFString (info.cfNameString);
                    if ((info.flags & kAudioUnitParameterFlag_CFNameRelease) != 0) CFRelease (info.cfNameString);
                    if (n == "Band 1 Drive") { driveId = id; found = true; }
                }
            }
        }
        check (found, "ST Sat drive parameter found");
        AudioUnitParameterValue before = 0, after = 0;
        AudioUnitGetParameter (au, driveId, kAudioUnitScope_Global, 0, &before);
        // (the first of the six knobs on the right: st::CardView)
        const float x0 = (float) W - 11.0f - 5.5f * 57.0f, y0 = (float) H * 0.5f;
        api->mouse (view, st::shared::mouseMove, x0, y0, 0, 0, 0, 1);
        api->mouse (view, st::shared::mouseDown, x0, y0, st::shared::modLeft, 0, 0, 1);
        for (int i = 1; i <= 10; ++i) api->mouse (view, st::shared::mouseDrag, x0, y0 - 6.0f * (float) i, st::shared::modLeft, 0, 0, 1);
        api->mouse (view, st::shared::mouseUp, x0, y0 - 60.0f, 0, 0, 0, 1);
        AudioUnitGetParameter (au, driveId, kAudioUnitScope_Global, 0, &after);
        check (after > before + 0.1f, "dragging the remote knob changes ST Sat's drive (normalised " + juce::String (before, 2) + " -> " + juce::String (after, 2) + ")");
        api->destroyView (view);
    }

    // ST Sat goes away: its module leaves the row, nothing calls into it any more
    AudioComponentInstanceDispose (au);
    reg.flush();
    check (! reg.isAlive (sat.uid) && mv->getModuleComponent (sat.uid) == nullptr, "disposed ST Sat leaves the multiview");
    {
        juce::Image img (juce::Image::ARGB, mv->getWidth(), mv->getHeight(), true);
        juce::Graphics g (img);
        mv->paintEntireComponent (g, true);
    }
    ed.reset();
    p.updateTrackProperties ({});
}
#endif

/** Deep check: thousands of random mouse / wheel / key events on the real editor (display, band island, bottom bar,
    multiview) while audio runs and the UI repaints. Must not crash, produce NaNs or leave invalid band state. */
static void testUiMonkey (StEqProcessor& p)
{
    std::cout << "UI monkey (random interaction)\n";
    clearBands (p);
    p.addBand (Shape::bell, 1000.0f, 4.0f, 1.0f);
    p.addBand (Shape::highCut, 15000.0f, 0.0f, 0.71f, 3);
    std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
    ed->setSize (StEqEditor::designWidth, StEqEditor::designHeight);
    auto* e = dynamic_cast<StEqEditor*> (ed.get());
    const auto seedEnv = juce::SystemStats::getEnvironmentVariable ("ST_MONKEY_SEED", "77");
    juce::Random rng (seedEnv.getLargeIntValue());
    juce::AudioBuffer<float> buf (2, 256);
    juce::MidiBuffer midi;
    bool finite = true, valid = true;
    auto src = juce::Desktop::getInstance().getMainMouseSource();
    juce::Image img (juce::Image::ARGB, ed->getWidth(), ed->getHeight(), true);
    juce::Component::SafePointer<juce::Component> downTarget;
    juce::Point<float> downPos;

    auto send = [&] (int type, juce::Point<float> pos, juce::ModifierKeys mods)
    {
        auto* root = ed.get();
        auto* target = type == 1 || type == 2 ? downTarget.getComponent() : root->getComponentAt (pos.toInt());
        if (target == nullptr) return;
        const auto local = target->getLocalPoint (root, pos);
        const auto now = juce::Time::getCurrentTime();
        const juce::MouseEvent ev (src, local, mods, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, target, target, now, target->getLocalPoint (root, downPos), now, 1, type == 1);
        switch (type)
        {
            case 0: downTarget = target; downPos = pos; target->mouseDown (ev); break;
            case 1: target->mouseDrag (ev); break;
            case 2: target->mouseUp (ev); downTarget = nullptr; break;
            case 3: target->mouseMove (ev); break;
            case 4: target->mouseDoubleClick (ev); break;
            case 5: { juce::MouseWheelDetails w { 0.0f, rng.nextFloat() - 0.5f, false, false, false }; target->mouseWheelMove (ev, w); break; }
            default: break;
        }
    };

    for (int step = 0; step < 4000; ++step)
    {
        if (step == 2000) e->openInstances();   // second half: the multiview over the whole window
        if (step == 3000 && e->getMultiView() != nullptr) e->openInstances();
        const juce::Point<float> pos (rng.nextFloat() * (float) ed->getWidth(), rng.nextFloat() * (float) ed->getHeight());
        int m = 0;
        if (rng.nextInt (6) == 0) m |= juce::ModifierKeys::shiftModifier;
        if (rng.nextInt (8) == 0) m |= juce::ModifierKeys::altModifier;
        if (rng.nextInt (8) == 0) m |= juce::ModifierKeys::commandModifier;
        const juce::ModifierKeys lb (m | juce::ModifierKeys::leftButtonModifier);
        switch (rng.nextInt (7))
        {
            case 0: case 1:   // drag gesture
            {
                send (0, pos, lb);
                auto q = pos;
                for (int i = 0; i < 6; ++i) { q += juce::Point<float> (rng.nextFloat() * 40.0f - 20.0f, rng.nextFloat() * 40.0f - 20.0f); send (1, q, lb); }
                send (2, q, juce::ModifierKeys (m));
                break;
            }
            case 2: send (3, pos, juce::ModifierKeys (m)); break;
            case 3: send (0, pos, lb); send (2, pos, juce::ModifierKeys (m)); break;
            case 4: if (rng.nextInt (4) == 0) { send (0, pos, lb); send (2, pos, {}); send (4, pos, {}); } break;
            case 5: send (5, pos, juce::ModifierKeys (m)); break;
            case 6:
            {
                static const juce::KeyPress keys[] = { juce::KeyPress (juce::KeyPress::deleteKey), juce::KeyPress (juce::KeyPress::escapeKey),
                                                       juce::KeyPress ('a', juce::ModifierKeys::commandModifier, 0), juce::KeyPress ('c', juce::ModifierKeys::commandModifier, 0),
                                                       juce::KeyPress ('v', juce::ModifierKeys::commandModifier, 0), juce::KeyPress (juce::KeyPress::tabKey) };
                if (auto* d = &e->getDisplay(); d != nullptr) d->keyPressed (keys[(size_t) rng.nextInt (6)]);
                break;
            }
            default: break;
        }

        if (step % 10 == 0)
        {
            for (int c = 0; c < 2; ++c) for (int i = 0; i < 256; ++i) buf.setSample (c, i, 0.2f * (rng.nextFloat() * 2.0f - 1.0f));
            p.processBlock (buf, midi);
            for (int c = 0; c < 2; ++c) for (int i = 0; i < 256; ++i) finite &= std::isfinite (buf.getSample (c, i)) && std::abs (buf.getSample (c, i)) < 100.0f;
            e->getDisplay().syncFromParameters();
        }
        if (step % 50 == 0)
        {
            p.applyModeChange();
            juce::Graphics g (img);
            ed->paintEntireComponent (g, true);
        }
        for (int b = 0; b < kMaxBands; ++b)
        {
            const auto bp = p.getBand (b);
            valid &= ! bp.used || (bp.freq >= 10.0f && bp.freq <= 30000.0f && std::abs (bp.gain) <= 30.0f && bp.q >= 0.025f && bp.q <= 40.0f);
        }
    }
    check (finite, "UI monkey: audio stays finite and bounded");
    check (valid, "UI monkey: band parameters stay in range");
    check (p.getNumUsedBands() <= kMaxBands, "UI monkey: band count valid (" + juce::String (p.getNumUsedBands()) + ")");
    ed.reset();
    clearBands (p);
}

/** What the island's dials, the threshold, the small box and the wheel do to one band and to several: how fast, and that the box
    stays where the pointer needs it. */
static void testEditing (StEqProcessor& p)
{
    std::cout << "Editing bands: speed, the small box, several at once\n";
    using MK = juce::ModifierKeys;
    const MK shift (MK::shiftModifier), command (MK::commandModifier), alt (MK::altModifier), invert (MK::shiftModifier | MK::commandModifier);
    clearBands (p);
    p.presets.loadPreset (0);
    for (auto* key : { "selection", "primary", "winW", "winH", "scale", "range", "autoRange", "view3d" }) p.uiState.removeProperty (key, nullptr);
    setParam (p, ids::mode3d, 0.0f);
    std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
    auto& e = *dynamic_cast<StEqEditor*> (ed.get());
    auto& d = e.getDisplay();
    MouseSim m { d, {} };
    auto frames = [&] (double seconds) { for (int i = 0; i < juce::roundToInt (seconds * 60.0); ++i) d.advanceFrame (1.0 / 60.0); };
    auto near = [] (float a, float b, float by = 0.05f) { return std::abs (a - b) < by; };
    auto band = [&p] (int b) { return p.getBand (b); };
    auto point = [&] (juce::Point<float> at) { d.mouseMove (m.ev (at, {})); };

    // three bells with a range and a threshold each
    auto reset = [&] (const juce::Array<int>& selected)
    {
        d.closeReadout();
        clearBands (p);
        for (int b = 0; b < 3; ++b)
        {
            p.addBand (Shape::bell, 200.0f * std::pow (5.0f, (float) b), 4.0f - 3.0f * (float) b, 1.0f);
            p.setBandValue (b, "dyn_range", -2.0f - (float) b);
            p.setBandValue (b, "dyn_auto", 0.0f);
            p.setBandValue (b, "dyn_thresh", -20.0f - 10.0f * (float) b);
        }
        p.uiState.setProperty ("dynExpanded", true, nullptr);
        d.syncFromParameters();
        d.setSelection ({}, -1);
        d.setSelection (selected, selected.isEmpty() ? -1 : 1);
        frames (1.0);
    };
    auto knob = [&] (const juce::String& suffix)
    {
        st::Knob* found = nullptr;
        for (auto* c : e.getBandPanel()->getChildren())
            if (auto* k = dynamic_cast<st::Knob*> (c); k != nullptr && k->getParameter().paramID == ids::band (1, suffix)) found = k;
        return found;
    };

    // ---- a new dynamic band starts small, and its range can be taken at any scale
    reset ({});
    clearBands (p);
    d.syncFromParameters();
    m.doubleClick ({ hzToX (d, 1000.0f), d.yForDb (3.0f) }, alt);
    check (near (band (0).dynRange, -1.0f, 0.001f) && ! band (0).spectral, "a new dynamic band has a range of -1 dB");
    m.doubleClick ({ hzToX (d, 6000.0f), d.yForDb (3.0f) }, MK (MK::altModifier | MK::shiftModifier));
    check (near (band (1).dynRange, -1.0f, 0.001f) && band (1).spectral, "a new spectral band, too");
    check (near (p.param (ids::band (0, "dyn_range")).getDefaultValue(), 0.5f, 1.0e-6f), "the parameter's default is still 0 dB");
    for (int range : { 0, 3 })
    {
        p.setBandValue (0, "dyn_range", -1.0f);
        d.setDisplayRange (range);
        d.setSelection ({ 0 }, 0);
        frames (1.0);
        const auto handle = d.dotPosition (0).translated (0.0f, juce::jmax (18.0f, d.yForDb (2.0f) - d.yForDb (3.0f)));
        m.drag (handle, handle.translated (0.0f, d.yForDb (0.0f) - d.yForDb (2.0f)));
        check (near (band (0).dynRange, -3.0f, 0.1f) && near (band (0).gain, 3.0f, 0.3f), "a range of 1 dB can be dragged at " + juce::String ((int) EqDisplay::displayRanges[range]) + " dB (" + juce::String (band (0).dynRange, 2) + ")");
    }
    d.setAutoRange();

    // ---- threshold: relative, slow, from where it is
    reset ({ 1 });
    {
        auto& meter = e.getBandPanel()->getThresholdMeter();
        MouseSim t { meter, {} };
        const auto at = meter.getLocalBounds().toFloat().getCentre();
        for (auto press : { at, at.withY (2.0f) }) t.click (press);
        check (near (band (1).dynThresh, -30.0f, 0.001f), "a press on the threshold changes nothing");
        t.drag (at, at.translated (0.0f, -40.0f));
        check (near (band (1).dynThresh, -25.0f), "40 px are 5 dB (" + juce::String (band (1).dynThresh, 2) + ")");
        t.drag (at, at.translated (0.0f, 40.0f), shift);
        check (near (band (1).dynThresh, -26.0f), "with Shift 1 dB (" + juce::String (band (1).dynThresh, 2) + ")");
        t.wheel (at, 0.3f, {}, 5);
        check (near (band (1).dynThresh, -25.0f), "a notch of the wheel is 0.2 dB (" + juce::String (band (1).dynThresh, 2) + ")");
        t.click (at, command);
        check (band (1).dynAuto, "Cmd-click: automatic");
        const_cast<BandMeter&> (p.bandMeter (1)).thresholdDb = -42.0f;
        t.click (at);
        check (band (1).dynAuto, "a press alone leaves it automatic");
        t.drag (at, at.translated (0.0f, -40.0f));
        check (! band (1).dynAuto && near (band (1).dynThresh, -37.0f), "a drag goes on from the automatic threshold (" + juce::String (band (1).dynThresh, 2) + ")");
        t.doubleClick (at);
        auto* field = st::testing::openField (*e.getBandPanel());
        check (field != nullptr, "double-click types it");
        if (field != nullptr) { field->setText ("-12,5", false); field->onReturnKey(); }
        check (near (band (1).dynThresh, -12.5f, 0.01f), "typed threshold (" + juce::String (band (1).dynThresh, 2) + ")");
    }

    // ---- several bands: everything takes them along
    auto moved = [&] (const juce::String& what, const juce::String& suffix, float by, const std::function<void()>& act)
    {
        reset ({ 0, 1, 2 });
        p.addBand (Shape::bell, 9000.0f, 2.0f, 1.0f);          // not selected
        p.setBandValue (3, "dyn_range", -5.0f);
        d.syncFromParameters();
        std::array<float, 4> before {};
        auto value = [&] (int b) { auto& q = p.bandParam (b, suffix); return q.convertFrom0to1 (q.getValue()); };
        for (int b = 0; b < 4; ++b) before[(size_t) b] = value (b);
        st::pumpMessages (0.15);
        p.undoManager.clearUndoHistory();
        act();
        juce::String got;
        bool right = juce::exactlyEqual (value (3), before[3]);
        for (int b = 0; b < 3; ++b) { right = right && near (value (b) - before[(size_t) b], by, 0.06f); got << juce::String (value (b) - before[(size_t) b], 2) << " "; }
        check (right, what + " moves all selected bands by " + juce::String (by, 1) + " dB and no other (" + got.trim() + ")");
        st::pumpMessages (0.15);
        p.undoManager.undo();
        bool back = true;
        for (int b = 0; b < 3; ++b) back = back && near (value (b), before[(size_t) b], 0.02f);
        check (back && ! p.undoManager.canUndo(), what + ": one undo step");
    };
    auto dragKnob = [&] (bool ring, float px)
    {
        auto* k = knob ("gain");
        if (k == nullptr) return;
        const auto r = k->getDialBounds();
        MouseSim s { *k, {} };
        const auto at = ring ? r.getCentre().translated (0.0f, -r.getHeight() * 0.5f + 5.0f) : r.getCentre();
        s.drag (at, at.translated (0.0f, -px));
    };
    moved ("the Gain dial", "gain", 5.0f, [&] { dragKnob (false, 50.0f); });
    moved ("the Range ring", "dyn_range", 5.0f, [&] { dragKnob (true, 50.0f); });
    moved ("the wheel on the Range ring", "dyn_range", 1.0f, [&]
    {
        auto* k = knob ("gain");
        const auto r = k->getDialBounds();
        MouseSim { *k, {} }.wheel (r.getCentre().translated (0.0f, -r.getHeight() * 0.5f + 5.0f), 0.3f, {}, 5);
    });
    moved ("the threshold's slider", "dyn_thresh", 5.0f, [&]
    {
        auto& meter = e.getBandPanel()->getThresholdMeter();
        const auto at = meter.getLocalBounds().toFloat().getCentre();
        MouseSim { meter, {} }.drag (at, at.translated (0.0f, -40.0f));
    });
    moved ("the wheel on the threshold", "dyn_thresh", -1.0f, [&]
    {
        auto& meter = e.getBandPanel()->getThresholdMeter();
        MouseSim { meter, {} }.wheel (meter.getLocalBounds().toFloat().getCentre(), -0.3f, {}, 5);
    });
    moved ("a range handle", "dyn_range", -3.0f, [&]
    {
        const auto handle = d.dotPosition (2).withY (d.yForDb (band (2).gain + band (2).dynRange));
        m.drag (handle, handle.translated (0.0f, d.yForDb (0.0f) - d.yForDb (3.0f)));
    });
    moved ("Alt + wheel in the display", "dyn_range", -1.0f, [&] { m.wheel (d.dotPosition (0), -0.3f, alt, 5); });
    moved ("Cmd + wheel in the display", "gain", 1.0f, [&] { m.wheel (d.dotPosition (0), 0.3f, command, 5); });
    for (auto [part, suffix, px, by] : { std::tuple { "gain", "gain", 30.0f, 3.0f }, { "range", "dyn_range", 30.0f, 3.0f }, { "threshold", "dyn_thresh", 40.0f, 5.0f } })
    {
        moved (juce::String ("the small box's ") + part, suffix, by, [&, part = part, px = px]
        {
            point (d.dotPosition (1));
            const auto at = d.getReadoutPart (1, part).getCentre();
            m.drag (at, at.translated (0.0f, -px));
        });
        moved (juce::String ("the wheel on the small box's ") + part, suffix, 1.0f, [&, part = part]
        {
            point (d.dotPosition (1));
            m.wheel (d.getReadoutPart (1, part).getCentre(), 0.3f, {}, 5);
        });
    }
    {
        // the switches of the dynamics: as the shown band's turns, for all selected bands with a gain; "Clear dynamics" too
        auto press = [&] (const juce::String& tip)
        {
            for (auto* c : e.getBandPanel()->getChildren())
                if (auto* b = dynamic_cast<juce::Button*> (c); b != nullptr && b->getTooltip().startsWith (tip)) { b->onClick(); return; }
            for (auto* c : e.getBandPanel()->getChildren())
                if (auto* t = dynamic_cast<juce::SettableTooltipClient*> (c); t != nullptr && t->getTooltip().startsWith (tip)) { MouseSim { *c, {} }.click ({ 20.0f, 8.0f }); return; }
            check (false, "there is a control \"" + tip + "\"");
        };
        for (auto [tip, suffix] : { std::pair { "Dynamics on", "dyn_bypass" }, { "Spectral dynamics", "spectral" }, { "Spectral tilt", "spec_tilt" }, { "Trigger from", "dyn_sc" }, { "Trigger on", "dyn_trig" }, { "Automatic threshold", "dyn_auto" }, { "Clear dynamics", "dyn_range" } })
        {
            reset ({ 0, 1, 2 });
            const int other = p.addBand (Shape::bell, 9000.0f, 2.0f, 1.0f), cut = p.addBand (Shape::lowCut, 30.0f, 0.0f, 0.7f, 3);
            p.setBandValue (other, "dyn_range", -5.0f);
            d.syncFromParameters();
            d.setSelection ({ 0, 1, 2, cut }, 1);
            p.setBandValue (0, suffix, juce::String (suffix) == "dyn_range" ? -7.0f : 1.0f);       // (one of them has it already)
            frames (0.2);
            st::StateUndoManager::takeValuesOf (&p.undoManager);
            p.undoManager.clearUndoHistory();
            std::array<float, kMaxBands> before {};
            for (int b = 0; b < kMaxBands; ++b) before[(size_t) b] = p.bandParam (b, suffix).getValue();
            press (tip);
            auto& shown = p.bandParam (1, suffix);
            bool all = ! juce::exactlyEqual (shown.getValue(), before[1]), others = true, back = true;
            for (int b : { 0, 2 }) all = all && juce::exactlyEqual (p.bandParam (b, suffix).getValue(), shown.getValue());
            for (int b : { other, cut }) others = others && juce::exactlyEqual (p.bandParam (b, suffix).getValue(), before[(size_t) b]);
            check (all && others, juce::String (tip) + ": all selected bands follow the shown one, and no other");
            st::StateUndoManager::takeValuesOf (&p.undoManager);
            p.undoManager.undo();
            for (int b = 0; b < kMaxBands; ++b) back = back && std::abs (p.bandParam (b, suffix).getValue() - before[(size_t) b]) < 1.0e-5f;
            check (back && ! p.undoManager.canUndo(), juce::String (tip) + ": one undo step" + (back ? "" : " brings all back"));
        }
    }
    {
        // past the end and back in one drag: everyone has his distance again
        reset ({ 0, 1, 2 });
        auto& meter = e.getBandPanel()->getThresholdMeter();
        MouseSim t { meter, {} };
        const auto at = meter.getLocalBounds().toFloat().getCentre();
        t.down = at;
        const MK lb (MK::leftButtonModifier);
        meter.mouseDown (t.ev (at, lb));
        meter.mouseDrag (t.ev (at.translated (0.0f, -280.0f), lb, 1, true));
        check (near (band (0).dynThresh, 0.0f) && near (band (1).dynThresh, 0.0f) && near (band (2).dynThresh, -5.0f), "a threshold that is at its end waits for the others");
        meter.mouseDrag (t.ev (at, lb, 1, true));
        meter.mouseUp (t.ev (at, {}, 1, true));
        check (near (band (0).dynThresh, -20.0f) && near (band (1).dynThresh, -30.0f) && near (band (2).dynThresh, -40.0f), "... and goes back with them");

        t.click (at, command);
        check (band (0).dynAuto && band (1).dynAuto && band (2).dynAuto, "Cmd-click: all are automatic");

        // typed and reset: all the same. Automation and undo: each its own
        auto* gain = knob ("gain");
        if (gain != nullptr)
        {
            gain->showTextEntry();
            if (auto* field = st::testing::openField (*gain)) { field->setText ("2.5", false); field->onReturnKey(); }
            check (near (band (0).gain, 2.5f) && near (band (1).gain, 2.5f) && near (band (2).gain, 2.5f), "a typed gain goes to all");
            st::pumpMessages (0.1);
            setParam (p, ids::band (1, "gain"), -6.0f);
            p.setBandValue (1, "dyn_range", -9.0f);
            check (near (band (0).gain, 2.5f) && near (band (0).dynRange, -2.0f), "what the host or the display does to one band stays there");
            MouseSim { *gain, {} }.click (gain->getDialBounds().getCentre(), command);
            check (near (band (0).gain, 0.0f) && near (band (1).gain, 0.0f) && near (band (2).gain, 0.0f), "Cmd-click on the dial resets all");
        }
    }

    // ---- Shift-Cmd-click inverts the gain
    reset ({ 1 });
    {
        const int cut = p.addBand (Shape::lowCut, 40.0f, 0.0f, 1.0f, 3);
        d.syncFromParameters();
        auto click = [&] (int b) { d.syncFromParameters(); m.click (d.dotPosition (b), invert); };
        click (0);
        check (near (band (0).gain, -4.0f) && near (band (1).gain, 1.0f) && d.getSelection() == juce::Array<int> { 0 } && near (band (0).dynRange, -2.0f), "Shift-Cmd-click inverts the gain and selects the band");
        click (0);
        check (near (band (0).gain, 4.0f), "again: as it was");
        d.setSelection ({ 0, 1, 2 }, 1);
        click (2);
        check (near (band (0).gain, -4.0f) && near (band (1).gain, -1.0f) && near (band (2).gain, 2.0f) && d.getSelection().size() == 3, "on a selected band: the whole selection");
        const float q = band (cut).q;
        click (cut);
        check (near (band (cut).gain, 0.0f, 0.001f) && near (band (cut).q, q, 0.001f) && near (band (2).gain, 2.0f), "nothing to invert on a cut");
        const int used = p.getNumUsedBands();
        d.syncFromParameters();
        m.doubleClick (d.dotPosition (0), invert);
        check (st::testing::openField (d) == nullptr && p.getNumUsedBands() == used, "two quick ones open no text field and add no band");
        d.setSelection ({ 0, 1 }, 1);
        d.syncFromParameters();
        m.click (d.dotPosition (0), command);
        check (d.getSelection() == juce::Array<int> { 1 }, "Cmd-click still takes a band out of the selection");
    }

    // ---- the small box stays
    reset ({ 1 });
    {
        const MK lb (MK::leftButtonModifier);
        const juce::Point<float> away (hzToX (d, 30.0f), d.yForDb (-4.0f));
        point (d.dotPosition (1));
        const auto solo = d.getReadoutPart (1, "solo").getCentre();
        point (solo);
        setParam (p, ids::band (1, "gain"), -9.0f);      // the dot runs away, and the scale grows
        frames (1.0);
        check (d.getReadoutPart (1, "solo").getCentre().getDistanceFrom (solo) < 0.01f, "the box holds still under the pointer while its band moves");
        m.down = solo;
        d.mouseDown (m.ev (solo, lb));
        check (p.soloBand.load() == 1, "... and its headphones work");
        d.mouseDrag (m.ev (solo.translated (60.0f, 20.0f), lb, 1, true));
        frames (0.2);
        check (d.getReadoutPart (1, "solo").getCentre().getDistanceFrom (solo.translated (60.0f, 20.0f)) < 0.01f, "while listening the box goes along with the pointer");
        d.mouseUp (m.ev (solo.translated (60.0f, 20.0f), {}, 1, true));
        point (away);
        frames (3.0);
        check (d.getReadoutBand() == 1, "a selected band's box stays when the pointer goes");
        check (d.getReadoutPart (1, "freq").getY() > d.yForDb (0.0f), "... and is back beside its dot");
        d.mouseExit (m.ev (away, {}));
        frames (3.0);
        check (d.getReadoutBand() == 1, "... and when it leaves the display");
        m.click (away);
        check (d.getReadoutBand() == -1, "a press elsewhere closes it");

        d.setSelection ({ 1 }, 1);
        point (d.dotPosition (1));
        point (away);
        d.keyPressed (juce::KeyPress (juce::KeyPress::escapeKey));
        check (d.getReadoutBand() == -1, "Escape closes it");

        d.setSelection ({ 1 }, 1);
        frames (0.2);
        point (d.dotPosition (1));
        point (d.dotPosition (0));
        check (d.getReadoutBand() == 0, "another dot takes over at once");
        point (away);
        check (d.getReadoutBand() == 1, "... and the selected band's box is back as soon as it is left");
        frames (3.0);
        check (d.getReadoutBand() == 1, "... and stays");
        m.click (away);
        frames (0.2);
        point (d.dotPosition (0));
        check (d.getReadoutBand() == 0, "without a selected band a dot opens its box");
        point (away);
        frames (0.3);
        check (d.getReadoutBand() == 0, "the box of a band only pointed at waits a moment");
        frames (0.7);
        check (d.getReadoutBand() == -1, "... and goes");

        // from the range handle into the box
        const auto handle = d.dotPosition (2).withY (d.yForDb (band (2).gain + band (2).dynRange));
        point (handle);
        check (d.getReadoutBand() == 2, "the range handle opens the box, too");
        const auto bypass = d.getReadoutPart (2, "bypass").getCentre();
        point (bypass);
        m.click (bypass);
        check (band (2).bypass, "... and its buttons can be reached from there");

        // the wheel turns what it began with
        d.setSelection ({ 1 }, 1);
        point (d.dotPosition (1));
        const auto gain = d.getReadoutPart (1, "gain").getCentre();
        const float q = band (1).q, g = band (1).gain;
        point (gain);
        for (int i = 0; i < 20; ++i) { m.wheel (gain, 0.3f); frames (0.1); }
        check (near (band (1).gain, g + 4.0f) && juce::exactlyEqual (band (1).q, q), "twenty notches on the box's gain change the gain only (" + juce::String (band (1).gain - g, 2) + " dB)");
        const auto zero = d.getReadoutPart (1, "range").getCentre();
        m.drag (zero, zero.translated (0.0f, -60.0f));
        check (near (band (1).dynRange, 3.0f, 0.1f) && ! d.getReadoutPart (1, "range").isEmpty(), "the range can be dragged through zero (" + juce::String (band (1).dynRange, 2) + " dB)");
    }

    // ---- a selected band's box among other dots
    {
        auto glide = [&] (juce::Point<float> from, juce::Point<float> to, double seconds)
        {
            const int steps = juce::roundToInt (seconds * 60.0);
            for (int i = 1; i <= steps; ++i) { point (from + (to - from) * ((float) i / (float) steps)); frames (1.0 / 60.0); }
        };
        auto listens = [&] (int b)
        {
            const auto solo = d.getReadoutPart (b, "solo").getCentre();
            m.down = solo;
            d.mouseDown (m.ev (solo, MK (MK::leftButtonModifier)));
            const bool right = p.soloBand.load() == b;
            d.mouseUp (m.ev (solo, {}));
            return right;
        };
        // five bells: 1 is selected, 0 and 2 on the way to it from either side, 3 and 4 close to its dot
        auto five = [&] (const juce::Array<int>& selected)
        {
            reset ({});
            clearBands (p);
            for (auto [hz, gain] : { std::pair { 600.0f, 3.0f }, { 1000.0f, 3.0f }, { 2600.0f, 3.0f }, { 1030.0f, 2.2f }, { 1080.0f, 3.6f } }) p.addBand (Shape::bell, hz, gain, 1.0f);
            d.syncFromParameters();
            frames (1.0);
            d.setSelection (selected, selected.isEmpty() ? -1 : 1);
            point (d.dotPosition (1));
            frames (0.5);
        };
        const juce::Point<float> far (d.xForHz (60.0f), d.yForDb (1.0f)), right (d.xForHz (15000.0f), d.yForDb (1.0f));
        for (const auto& selected : { juce::Array<int> { 1 }, juce::Array<int> { 1, 0, 2 } })
            for (auto from : { far, right })
            {
                const juce::String what = "box of " + juce::String (selected.size()) + " selected, from " + (from == far ? "the left" : "the right");
                five (selected);
                check (d.getReadoutBand() == 1, what + ": open");
                const int other = from == far ? 0 : 2;
                glide (d.dotPosition (1), from, 0.3);
                frames (3.0);
                check (d.getReadoutBand() == 1, what + ": stays over the other dots and away from them");
                glide (from, d.dotPosition (other), 0.3);
                frames (1.0);
                check (d.getReadoutBand() == other, what + ": the other dot shows its own");
                glide (d.dotPosition (other), d.getReadoutPart (1, "solo").getCentre(), 0.5);
                check (d.getReadoutBand() == 1 && listens (1), what + ": past the other dot to its headphones");
                // out of the window over another dot
                glide (from, d.dotPosition (other), 0.3);
                d.mouseExit (m.ev (from, {}));
                check (d.getReadoutBand() == 1, what + ": back when the pointer leaves the display on another dot");
            }
        // from a dot to its box, across dots in between, selected or not; only resting on one of them opens that one's
        for (bool selected : { true, false })
        {
            const juce::String what = selected ? "a selected band: " : "a band only pointed at: ";
            five (selected ? juce::Array<int> { 1 } : juce::Array<int>());
            check (d.getReadoutBand() == 1, what + "its dot opens its box");
            for (int between : { 3, 4 })
            {
                glide (d.dotPosition (1), d.dotPosition (between), 0.15);
                check (d.getReadoutBand() == 1, what + "the box stays over a dot on the way to it");
                glide (d.dotPosition (between), d.getReadoutPart (1, "solo").getCentre(), 0.3);
                frames (1.0);
                check (d.getReadoutBand() == 1, what + "... and is reached");
                point (d.dotPosition (1));
            }
            check (listens (1), what + "... with its headphones");
        }
        five ({ 1 });
        glide (d.dotPosition (1), d.dotPosition (3), 0.15);
        frames (0.5);
        check (d.getReadoutBand() == 3, "resting on a dot on the way opens that one's");
        glide (d.dotPosition (3), d.getReadoutPart (1, "solo").getCentre(), 0.3);
        check (d.getReadoutBand() == 1 && listens (1), "... and from there the selected band's is still reached");
        // another band's box can be used, too, and a press in a value makes it the selected one's
        glide (d.getReadoutPart (1, "solo").getCentre(), d.dotPosition (0), 0.3);
        glide (d.dotPosition (0), d.getReadoutPart (0, "bypass").getCentre(), 0.3);
        check (d.getReadoutBand() == 0, "from another dot into its own box");
        m.click (d.getReadoutPart (0, "bypass").getCentre());
        check (band (0).bypass && d.getSelection() == juce::Array<int> { 1 }, "... whose buttons work");
        point (far);
        check (d.getReadoutBand() == 1, "... and then the selected band's is back");
        p.removeBand (1);
        d.syncFromParameters();
        check (d.getReadoutBand() == -1, "a band that goes takes its box along");
    }

    // ---- Q by dragging: 120 px are an octave, whatever the display shows
    for (int range : { 0, 3 })
    {
        reset ({ 0, 1 });
        p.addBand (Shape::notch, 9000.0f, 0.0f, 2.0f);
        p.addBand (Shape::bandPass, 60.0f, 0.0f, 2.0f);
        d.syncFromParameters();
        d.setDisplayRange (range);
        frames (1.0);
        const juce::String at = ", " + juce::String ((int) EqDisplay::displayRanges[range]) + " dB";
        for (int b : { 3, 4 })
        {
            m.drag (d.dotPosition (b), d.dotPosition (b).translated (0.0f, -60.0f));
            check (near (std::log2 (band (b).q / 2.0f), 0.5f, 0.01f), shapeNames[(int) band (b).shape] + " dragged up 60 px: half an octave of Q (" + juce::String (band (b).q, 3) + at + ")");
        }
        d.setSelection ({ 0, 1 }, 1);
        frames (1.0);
        std::array<BandParams, 3> was { band (0), band (1), band (2) };
        st::pumpMessages (0.15);
        p.undoManager.clearUndoHistory();
        m.drag (d.dotPosition (2), d.dotPosition (2).translated (30.0f, -60.0f), command);
        check (near (std::log2 (band (2).q / was[2].q), 0.5f, 0.01f), "Cmd-drag on a dot: 60 px are half an octave of Q (" + juce::String (band (2).q, 3) + at + ")");
        check (juce::exactlyEqual (band (2).gain, was[2].gain) && juce::exactlyEqual (band (2).freq, was[2].freq), "... and nothing else of it");
        check (d.getSelection() == juce::Array<int> ({ 0, 1 }) && d.getPrimary() == 1 && band (0) == was[0] && band (1) == was[1], "... nor of the selection and its bands");
        st::pumpMessages (0.15);
        p.undoManager.undo();
        check (near (band (2).q, was[2].q, 0.001f) && ! p.undoManager.canUndo(), "... one undo step");
        d.syncFromParameters();
        m.drag (d.dotPosition (0), d.dotPosition (0).translated (0.0f, 60.0f), MK (MK::commandModifier));
        check (near (std::log2 (band (0).q / was[0].q), -0.5f, 0.01f) && near (std::log2 (band (1).q / was[1].q), -0.5f, 0.01f) && near (band (2).q, was[2].q, 0.001f)
               && d.getSelection() == juce::Array<int> ({ 0, 1 }), "on a selected dot it takes the selected bands along, and they stay selected");
        // Cmd on the way: neither gain nor Q jumps
        const float g = band (2).gain, q = band (2).q;
        auto pos = d.dotPosition (2);
        m.down = pos;
        d.mouseDown (m.ev (pos, MK (MK::leftButtonModifier)));
        d.mouseDrag (m.ev (pos.translated (0.0f, -20.0f), MK (MK::leftButtonModifier), 1, true));
        const float risen = band (2).gain;
        d.mouseDrag (m.ev (pos.translated (0.0f, -21.0f), MK (MK::leftButtonModifier | MK::commandModifier), 1, true));
        d.mouseDrag (m.ev (pos.translated (0.0f, -51.0f), MK (MK::leftButtonModifier | MK::commandModifier), 1, true));
        check (risen > g && juce::exactlyEqual (band (2).gain, risen) && near (std::log2 (band (2).q / q), 31.0f / 120.0f, 0.01f), "Cmd pressed on the way: Q from there on, the gain stays");
        d.mouseDrag (m.ev (pos.translated (0.0f, -50.0f), MK (MK::leftButtonModifier), 1, true));
        check (near (band (2).gain, risen, std::abs (d.dbForY (0.0f) - d.dbForY (1.5f))), "... and released again the gain goes on from there");
        d.mouseUp (m.ev (pos, {}, 1, true));
    }
    d.setAutoRange();
    reset ({ 1 });
    for (auto [b, expected] : { std::pair { 2, juce::Array<int> { 1, 2 } }, { 1, juce::Array<int> { 2 } } })
    {
        const auto at = d.dotPosition (b);
        m.down = at;
        const auto was = d.getSelection();
        d.mouseDown (m.ev (at, MK (MK::leftButtonModifier | MK::commandModifier)));
        d.mouseDrag (m.ev (at.translated (1.0f, 1.0f), MK (MK::leftButtonModifier | MK::commandModifier), 1, true));
        check (d.getSelection() == was, "a press with Cmd changes nothing yet");
        d.mouseUp (m.ev (at, command, 1, true));
        check (d.getSelection() == expected, "... the release selects");
    }
    {
        // its band goes before the pointer has moved
        const auto at = d.dotPosition (1);
        const auto was = d.getSelection();
        m.down = at;
        d.mouseDown (m.ev (at, MK (MK::leftButtonModifier | MK::commandModifier)));
        p.removeBand (1);
        d.mouseDrag (m.ev (at.translated (0.0f, -40.0f), MK (MK::leftButtonModifier | MK::commandModifier), 1, true));
        d.mouseUp (m.ev (at, command, 1, true));
        check (d.getSelection() == was && ! band (1).used && ! d.isDraggingBands(), "a band that goes under a press with Cmd is left alone");
    }

    // ---- the handles answer like knobs
    {
        setParam (p, ids::mode3d, 1.0f);
        reset ({ 1 });
        p.setBandValue (1, "dyn_trig", (float) (int) Trigger::free);
        p.setBandValue (1, "depth", 30.0f);
        d.syncFromParameters();
        frames (1.0);
        for (auto [suffix, typed, plain] : { std::tuple { "dyn_range", "-4.5", -4.5f }, { "dyn_lo", "250", 250.0f }, { "dyn_hi", "4k", 4000.0f }, { "depth", "55", 55.0f } })
        {
            d.setView (juce::String (suffix) == "depth" ? EqDisplay::View::threeD : EqDisplay::View::front);
            auto place = [&, suffix = suffix]() -> juce::Point<float>
            {
                d.setTriggerBar (1, d.getPlotArea().getBottom() - 60.0f);      // (the editor moves it in every frame)
                const auto b = band (1);
                if (juce::String (suffix) == "depth") return d.depthHandle (1);
                if (juce::String (suffix) == "dyn_range") return d.dotPosition (1).withY (juce::jmax (d.dotPosition (1).y + 18.0f, d.yForDb (b.gain + b.dynRange)));
                return { d.xForHz (juce::String (suffix) == "dyn_lo" ? b.trigLo : b.trigHi), d.getPlotArea().getBottom() - 60.0f };
            };
            auto& q = p.bandParam (1, suffix);
            auto value = [&q] { return q.convertFrom0to1 (q.getValue()); };
            const float before = value();
            m.doubleClick (place());
            auto* field = st::testing::openField (d);
            check (field != nullptr && near (value(), before, 0.01f), q.getName (64) + ": double-click on the handle opens a field");
            if (field != nullptr) { field->setText (typed, false); field->onReturnKey(); }
            check (near (value(), plain, 0.02f * std::abs (plain)), q.getName (64) + ": typed " + typed + ": " + q.getCurrentValueAsText());
            st::pumpMessages (0.05);
            d.syncFromParameters();
            frames (1.0);
            const float now = q.getValue();
            m.wheel (place(), 0.25f, {}, 4);
            check (q.getValue() > now && near (q.getValue() - now, juce::String (suffix) == "dyn_range" ? 0.8f / 60.0f : 0.02f, 0.002f), q.getName (64) + ": four notches on the handle (" + q.getCurrentValueAsText() + ")");
            d.syncFromParameters();
            frames (1.0);
           #if JUCE_MAC
            const auto at = place();
            const auto menu = menuOf ([&] { d.mouseDown (m.ev (at, MK (MK::rightButtonModifier))); d.mouseUp (m.ev (at, {})); }, "Enter value...");
            check (menu == juce::StringArray { q.getName (64), "Enter value...", "Reset to default" }, q.getName (64) + ": right-click: " + menu.joinIntoString (", "));
            check (st::testing::openField (d) != nullptr, q.getName (64) + ": typed from the menu");
            d.grabKeyboardFocus();
            st::ValueEntry::closeAny();
            st::pumpMessages (0.05);
           #endif
            m.down = place();
            const auto reset = m.down;
            const int used = p.getNumUsedBands();
            const MK altPress (MK::leftButtonModifier | MK::altModifier);
            d.mouseDown (m.ev (reset, altPress));
            d.mouseUp (m.ev (reset, alt));
            check (near (q.getValue(), q.getDefaultValue(), 1.0e-5f), q.getName (64) + ": Alt-click resets");
            d.mouseDown (m.ev (reset, altPress, 2));
            d.mouseUp (m.ev (reset, alt, 2));
            d.mouseDoubleClick (m.ev (reset, alt, 2));
            check (p.getNumUsedBands() == used && st::testing::openField (d) == nullptr && d.getSelection() == juce::Array<int> { 1 }, "... and a second one right after it does nothing");
            p.setBandValue (1, suffix, before);
            d.syncFromParameters();
            frames (0.5);
        }
        d.setView (EqDisplay::View::front);
        setParam (p, ids::mode3d, 0.0f);
    }

    // ---- the island's tabs and the bottom bar: wheel, menus, tooltips
    {
        reset ({ 1 });
        auto& panel = *e.getBandPanel();
        ShapeButton* shape = nullptr;
        PlacementButton* placement = nullptr;
        for (auto* c : panel.getChildren())
        {
            if (auto* x = dynamic_cast<ShapeButton*> (c)) shape = x;
            if (auto* x = dynamic_cast<PlacementButton*> (c)) placement = x;
        }
        check (shape != nullptr && placement != nullptr, "the island has both tabs");
        if (shape == nullptr || placement == nullptr) return;
        MouseSim onShape { *shape, {} }, onPlace { *placement, {} }, onMeter { panel.getThresholdMeter(), {} };
        st::pumpMessages (0.15);
        p.undoManager.clearUndoHistory();
        onPlace.wheel ({ 20.0f, 10.0f }, -0.25f, {}, 3);
        check (band (1).place == Placement::mid && band (0).place == Placement::stereo, "three notches on the placement: Mid");
        st::pumpMessages (0.15);
        p.undoManager.undo();
        check (band (1).place == Placement::stereo && ! p.undoManager.canUndo(), "... one undo step");
        onPlace.wheel ({ 20.0f, 10.0f }, -0.25f, {}, 20);
        check (band (1).place == Placement::side, "... and it ends at the last entry");
        p.setBandValue (1, "shape", (float) (int) Shape::highShelf);
       #if JUCE_MAC
        auto menu = [] (MouseSim& s, const juce::String& choose) { return menuOf ([&] { s.c.mouseDown (s.ev ({ 5.0f, 8.0f }, MK (MK::rightButtonModifier))); s.c.mouseUp (s.ev ({ 5.0f, 8.0f }, {})); }, choose); };
        check (menu (onPlace, "Reset to default") == juce::StringArray { p.bandParam (1, "place").getName (64), "Reset to default" } && band (1).place == Placement::stereo, "right-click on the placement: its parameter's menu (" + offered.joinIntoString (", ") + ")");
        check (menu (onShape, "Reset to default") == juce::StringArray { p.bandParam (1, "shape").getName (64), "Reset to default" } && band (1).shape == Shape::bell, "... on the shape (" + offered.joinIntoString (", ") + ")");
        const float threshold = band (1).dynThresh;
        check (menu (onMeter, {}) == juce::StringArray { p.bandParam (1, "dyn_thresh").getName (64), "Enter value...", "Reset to default" } && near (band (1).dynThresh, threshold, 1.0e-5f) && ! band (1).dynAuto, "... on the threshold's meter, and nothing moves (" + offered.joinIntoString (", ") + ")");
        menu (onMeter, "Enter value...");
        auto* field = st::testing::openField (panel);
        check (field != nullptr, "... with a field to type it");
        if (field != nullptr) { field->setText ("-21", false); field->onReturnKey(); }
        check (near (band (1).dynThresh, -21.0f, 0.01f), "... typed");
        menu (onMeter, "Reset to default");
        check (band (1).dynAuto, "... reset to automatic");
        check (menuOf ([&] { onPlace.click ({ 5.0f, 8.0f }); }, "Left").size() == placementNames.size() && band (1).place == Placement::left, "a click still opens the placements");
       #endif
        const juce::String cmd (st::platform::kCmdKey), option (st::platform::kAltKey);
        auto tip = [&] (const juce::String& start)
        {
            for (auto* c : panel.getChildren())
                if (auto* t = dynamic_cast<juce::SettableTooltipClient*> (c); t != nullptr && t->getTooltip().startsWith (start)) return t->getTooltip();
            return juce::String();
        };
        check (tip ("Band on / off").contains (option + "-click") && tip ("Threshold:").contains (cmd + "-click"), "tooltips name the keys as this system does: " + tip ("Band on / off") + "; " + tip ("Threshold:"));

        // what changes the latency is for a deliberate click only
        juce::Array<juce::Component*> all { &e };
        int found = 0;
        for (int i = 0; i < all.size(); ++i)
        {
            all.addArray (all[i]->getChildren());
            auto* menuBox = dynamic_cast<st::Dropdown*> (all[i]);
            if (menuBox == nullptr || ! juce::StringArray { ids::mode, ids::resolution, ids::character }.contains (menuBox->getParameter().paramID)) continue;
            ++found;
            auto& q = menuBox->getParameter();
            const float was = q.getValue();
            MouseSim { *menuBox, {} }.wheel (menuBox->getLocalBounds().toFloat().getCentre(), -0.25f, {}, 1);
            check (juce::exactlyEqual (q.getValue(), was) == (q.paramID != ids::character), q.getName (64) + (q.paramID == ids::character ? " steps with the wheel" : " leaves the wheel alone"));
            q.setValueNotifyingHost (was);
        }
        check (found == 3, "three menus at the bottom");

        // why the analyser's line turns red
        for (auto* c : all)
            if (auto* b = dynamic_cast<juce::Button*> (c); b != nullptr && b->getTooltip().startsWith ("Analyzer"))
            {
                check (b->getTooltip().contains ("turns red where another ST EQ is loud"), "the analyser's tooltip explains the red line");
               #if JUCE_MAC
                check (menuOf ([b] { b->onClick(); }).contains ("Show Collisions (red: another ST EQ is loud there, too)"), "... and its menu: " + offered.joinIntoString (", "));
               #endif
                ++found;
            }
        check (found == 4, "... and the analyser's");
    }

    // ---- typing at the edges: the field can be seen, wherever the dot is; Alt-clicks in a row only bypass
    for (auto [hz, gain] : { std::pair { 11.0f, 0.0f }, { 29000.0f, 5.0f }, { 1000.0f, 30.0f }, { 25.0f, 30.0f }, { 1000.0f, -30.0f }, { 1000.0f, 3.0f } })
    {
        reset ({});
        clearBands (p);
        p.addBand (Shape::bell, hz, gain, 1.0f);
        d.syncFromParameters();
        frames (2.0);
        const auto at = d.dotPosition (0);
        const juce::String where = juce::String (hz) + " Hz, " + juce::String (gain) + " dB";
        m.click (at, alt);
        d.syncFromParameters();
        m.doubleClick (at, alt);
        check (st::testing::openField (d) == nullptr && ! band (0).bypass, "two Alt-clicks in a row, " + where + ": bypassed and back, no field");
        m.doubleClick (at);
        auto* field = st::testing::openField (d);
        check (field != nullptr && d.getPlotArea().getSmallestIntegerContainer().contains (field->getBounds()) && ! field->getBounds().toFloat().contains (at), "the field of a dot at " + where + " is inside the display: " + (field != nullptr ? field->getBounds().toString() : juce::String()));
        if (field != nullptr) field->onEscapeKey();
        st::pumpMessages (0.02);
    }

    // ---- a fixed display range is a floor: no node gets lost
    for (int range = 0; range < 4; ++range)
    {
        reset ({});
        clearBands (p);
        p.addBand (Shape::bell, 1000.0f, 1.0f, 1.0f);
        d.syncFromParameters();
        d.setDisplayRange (range);
        frames (0.5);
        const float chosen = EqDisplay::displayRanges[range];
        check (near (d.getDisplayRangeDb(), chosen, 0.01f), "a fixed range of " + juce::String ((int) chosen) + " dB is that");
        d.select (0);
        const MK lb (MK::leftButtonModifier);
        auto at = d.dotPosition (0);
        m.down = at;
        d.mouseDown (m.ev (at, lb));
        bool inside = true;
        for (int i = 0; i < 200 && band (0).gain < 29.0f; ++i)
        {
            at.y -= 6.0f;
            d.mouseDrag (m.ev (at, lb, 1, true));
            d.advanceFrame (1.0 / 60.0);
            inside = inside && d.dotPosition (0).y > d.getPlotArea().getY() + 8.0f;
        }
        d.mouseUp (m.ev (at, {}, 1, true));
        frames (1.0);
        inside = inside && d.dotPosition (0).y > d.getPlotArea().getY() + 8.0f;
        check (inside && band (0).gain > 28.0f, "... and grows with a node dragged past it (" + juce::String (band (0).gain, 1) + " dB in a range of " + juce::String (d.getDisplayRangeDb(), 1) + ")");
        m.drag (d.dotPosition (0), d.dotPosition (0).translated (0.0f, d.yForDb (0.0f) - d.yForDb (band (0).gain - 1.0f)));
        check (near (band (0).gain, 1.0f, 0.5f), "... which can still be taken");
        frames (1.5);
        check (near (d.getDisplayRangeDb(), chosen, 0.01f) && (int) p.uiState["range"] == range, "... and comes back to the choice");
    }
    {
        // the same for what else moves a node
        reset ({});
        clearBands (p);
        d.setAutoRange();
        auto fits = [&] (const juce::String& what)
        {
            d.syncFromParameters();
            frames (2.0);
            const auto dot = d.dotPosition (0);
            const auto plot = d.getPlotArea();
            check (dot.y > plot.getY() + 4.0f && dot.y < (float) e.getPanelY(), what + " stays in view (range " + juce::String (d.getDisplayRangeDb(), 1) + " dB)");
        };
        p.addBand (Shape::lowCut, 100.0f, 0.0f, 30.0f, 3);                                       fits ("a resonant cut");
        clearBands (p);
        p.addBand (Shape::bell, 1000.0f, 30.0f, 1.0f);
        setParam (p, ids::gainScale, 200.0f);                                                     fits ("30 dB at a gain scale of 200 %");
        setParam (p, ids::gainScale, 100.0f);
        p.setBandValue (0, "dyn_range", 30.0f);
        d.syncFromParameters();
        frames (2.0);
        check (d.yForDb (60.0f) > d.getPlotArea().getY(), "the end of a 30 dB range on 30 dB of gain stays in view");
        p.setBandValue (0, "gain", 5.2f);
        p.setBandValue (0, "dyn_range", 0.0f);
        d.syncFromParameters();
        frames (2.0);
        p.setBandValue (0, "gain", 1.0f);
        d.syncFromParameters();
        frames (2.0);
        check (near (d.getDisplayRangeDb(), 6.0f, 0.01f), "the automatic range always comes back to 6 dB (" + juce::String (d.getDisplayRangeDb(), 2) + ")");
    }

    // ---- notes: a new band lands on one
    clearBands (p);
    d.syncFromParameters();
    d.setPiano (true);
    m.doubleClick ({ hzToX (d, 1020.0f), d.yForDb (3.0f) });
    const float note = 69.0f + 12.0f * std::log2 (band (0).freq / 440.0f);
    check (std::abs (note - std::round (note)) < 0.01f, "with notes on, a new band is on a note (" + juce::String (band (0).freq, 2) + " Hz)");
    d.setPiano (false);

    ed.reset();
    clearBands (p);
    p.presets.loadPreset (0);
    for (auto* key : { "selection", "primary", "dynExpanded", "range", "autoRange", "piano", "winW", "winH", "scale" }) p.uiState.removeProperty (key, nullptr);
}

/** The wheel as it comes from the system: JUCE reports the resting mouse again after every event, and what is turned moves away
    from under it. All of a turn reaches what it began on. */
static void testWheel (StEqProcessor& p)
{
    std::cout << "The wheel under a resting mouse\n";
    using MK = juce::ModifierKeys;
    constexpr int shift = MK::shiftModifier, command = MK::commandModifier, alt = MK::altModifier;
    clearBands (p);
    p.presets.loadPreset (0);
    const juce::StringArray keys { "selection", "primary", "dynExpanded", "toneExpanded", "range", "autoRange", "winW", "winH", "scale", "view3d" };
    for (auto& key : keys) p.uiState.removeProperty (key, nullptr);
    setParam (p, ids::mode3d, 0.0f);
    std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
    auto& e = *dynamic_cast<StEqEditor*> (ed.get());
    auto& d = e.getDisplay();
    st::testing::Window window (ed->getWidth(), ed->getHeight());
    window.addAndMakeVisible (*ed);
    auto frames = [&] (double seconds) { for (int i = 0; i < juce::roundToInt (seconds * 60.0); ++i) d.advanceFrame (1.0 / 60.0); };
    auto near = [] (float a, float b, float by = 0.03f) { return std::abs (a - b) < by; };
    auto band = [&p] (int b) { return p.getBand (b); };
    auto norm = [&p] (int b, const char* suffix) { return p.bandParam (b, suffix).getValue(); };
    juce::Point<float> rest;                                     // in the window
    auto turn = [&] (int notches, int mods = 0, float dy = 0.25f) { st::testing::turnWheel (window, rest, notches, [&] { st::pumpMessages (0.003); d.advanceFrame (1.0 / 60.0); }, mods, dy); };
    auto point = [&] (juce::Component& c, juce::Point<float> at)
    {
        rest = window.getLocalPoint (&c, at);
        window.getPeer()->handleMouseEvent (juce::MouseInputSource::InputSourceType::mouse, rest, MK(), 0.0f, 0.0f, juce::Time::currentTimeMillis());
        frames (0.3);
    };

    // three bells with dynamics and one more on top of where the first one's dot goes; the third is selected
    auto reset = [&] (const juce::Array<int>& selected = { 2 }, bool island = true)
    {
        d.closeReadout();
        clearBands (p);
        for (auto [hz, gain] : { std::pair { 300.0f, -2.0f }, { 1000.0f, 0.0f }, { 5000.0f, 1.0f }, { 302.0f, 2.0f } })
        {
            const int b = p.addBand (Shape::bell, hz, gain, 1.0f);
            p.setBandValue (b, "dyn_range", -6.0f);
            p.setBandValue (b, "dyn_auto", 0.0f);
            p.setBandValue (b, "dyn_thresh", -40.0f);
        }
        p.uiState.setProperty ("dynExpanded", island, nullptr);
        d.syncFromParameters();
        d.setSelection ({}, -1);
        d.setSelection (selected, selected.getLast());
        frames (1.0);
        st::StateUndoManager::takeValuesOf (&p.undoManager);
        p.undoManager.clearUndoHistory();
    };
    std::vector<float> before;
    auto remember = [&] { before.clear(); for (auto* q : p.getParameters()) before.push_back (q->getValue()); };
    /** Only these have changed since remember(). */
    auto onlyChanged = [&] (const juce::StringArray& expected)
    {
        juce::StringArray got;
        const auto& all = p.getParameters();
        for (int i = 0; i < all.size(); ++i)
            if (! juce::exactlyEqual (before[(size_t) i], all[i]->getValue())) got.add (dynamic_cast<juce::AudioProcessorParameterWithID*> (all[i])->paramID);
        auto sorted = expected;
        got.sort (false);
        sorted.sort (false);
        return got == sorted ? juce::String() : " (changed: " + got.joinIntoString (" ") + ")";
    };
    /** 60 notches over `at`, in one turn and one undo step, for these parameters and no other. */
    auto stays = [&] (const juce::String& what, juce::Component& c, juce::Point<float> at, int mods, const juce::StringArray& ids, const std::function<bool()>& right, float dy = 0.25f)
    {
        remember();
        point (c, at);
        turn (60, mods, dy);
        const auto others = onlyChanged (ids);
        check (others.isEmpty(), what + ": 60 notches change nothing else" + others);
        check (right(), what + ": all of them arrive (" + juce::String (p.param (ids[0]).getCurrentValueAsText()) + ")");
        st::StateUndoManager::takeValuesOf (&p.undoManager);
        int steps = 0;
        while (p.undoManager.canUndo() && steps < 99) { p.undoManager.undo(); ++steps; }
        check (steps == 1, what + ": one undo step, not " + juce::String (steps));
    };

    for (int range : { -1, 0, 3 })                               // the scale grows with the band, or stands still
    {
        auto with = [&] (const juce::String& s) { return s + (range < 0 ? juce::String() : ", " + juce::String ((int) EqDisplay::displayRanges[range]) + " dB"); };
        if (range < 0) d.setAutoRange(); else d.setDisplayRange (range);
        reset();
        stays (with ("Cmd over the dot of a band that is not selected"), d, d.dotPosition (0), command, { "b1_gain" }, [&] { return near (band (0).gain, 10.0f); });
        reset();
        stays (with ("Shift and Cmd"), d, d.dotPosition (0), command | shift, { "b1_gain" }, [&] { return near (band (0).gain, 1.0f); });
        reset();
        stays (with ("Alt"), d, d.dotPosition (0), alt, { "b1_dyn_range" }, [&] { return near (band (0).dynRange, 6.0f); });
        reset();
        stays (with ("no modifier"), d, d.dotPosition (0), 0, { "b1_q" }, [&] { return near (norm (0, "q"), before[(size_t) p.bandParam (0, "q").getParameterIndex()] + 0.3f, 0.002f); });
        reset();
        stays (with ("both, downwards"), d, d.dotPosition (0), command | alt, { "b1_gain", "b1_dyn_range" }, [&] { return near (band (0).gain, -14.0f) && near (band (0).dynRange, 6.0f); }, -0.25f);
        reset ({ 1, 2 });
        stays (with ("Cmd over the dot of a selected band"), d, d.dotPosition (1), command, { "b2_gain", "b3_gain" }, [&] { return near (band (1).gain, 12.0f) && near (band (2).gain, 13.0f); });
        reset();
        stays (with ("a range handle"), d, d.dotPosition (0).withY (juce::jmax (d.dotPosition (0).y + 18.0f, d.yForDb (-8.0f))), 0, { "b1_dyn_range" }, [&] { return near (band (0).dynRange, 6.0f); });
    }
    d.setAutoRange();

    // another handle takes the wheel at once
    reset();
    remember();
    point (d, d.dotPosition (0));
    turn (10, command);
    rest = window.getLocalPoint (&d, d.dotPosition (1));
    turn (10, command);
    check (onlyChanged ({ "b1_gain", "b2_gain" }).isEmpty() && near (band (0).gain, 0.0f) && near (band (1).gain, 2.0f), "on another dot it turns that one from the first notch on: " + juce::String (band (0).gain) + ", " + juce::String (band (1).gain));
    remember();
    rest = window.getLocalPoint (&d, juce::Point<float> (d.xForHz (12000.0f), d.yForDb (4.0f)));
    turn (3, command);
    check (onlyChanged ({ "b3_gain" }).isEmpty() && near (band (2).gain, 1.6f), "beside them all it turns what is selected" + onlyChanged ({ "b3_gain" }));

    // a cut: a notch is a slope, with Shift it is Q
    reset();
    const int cut = p.addBand (Shape::lowCut, 60.0f, 0.0f, 0.7071f, 1);
    d.syncFromParameters();
    frames (0.5);
    st::StateUndoManager::takeValuesOf (&p.undoManager);
    p.undoManager.clearUndoHistory();
    stays ("Shift over the dot of a cut", d, d.dotPosition (cut), shift, { "b5_q" }, [&] { return norm (cut, "q") > before[(size_t) p.bandParam (cut, "q").getParameterIndex()] + 0.07f; });

    // the small box: every line of it, also where the value ends the line itself (a range of 0)
    for (auto [part, suffix, expected] : { std::tuple { "gain", "gain", 12.0f }, { "range", "dyn_range", 6.0f }, { "threshold", "dyn_thresh", -28.0f }, { "q", "q", 0.0f }, { "freq", "freq", 0.0f } })
        for (int mods : { 0, shift, command, alt })
        {
            reset ({ 1 });
            point (d, d.dotPosition (1));
            auto& q = p.bandParam (1, suffix);
            const float from = q.getValue(), goal = expected == 0.0f ? from + 60.0f * 0.005f : q.convertTo0to1 (expected);
            const float all = mods == shift ? from + 0.25f * (goal - from) : goal;
            stays (juce::String ("the small box's ") + part + (mods == shift ? " with Shift" : mods == command ? " with Cmd" : mods == alt ? " with Alt" : ""), d, d.getReadoutPart (1, part).getCentre(), mods,
                   { ids::band (1, suffix) }, [&] { return near (q.getValue(), all, 0.004f); });
        }

    // the island: its scale, its dials and rings, the meter
    auto child = [&] (const juce::String& suffix) -> st::Knob&
    {
        for (auto* c : e.getBandPanel()->getChildren())
            if (auto* k = dynamic_cast<st::Knob*> (c); k != nullptr && k->getParameter().paramID.endsWith ("_" + suffix)) return *k;
        jassertfalse;
        return *dynamic_cast<st::Knob*> (e.getBandPanel()->getChildComponent (0));
    };
    for (int side : { -1, 1 })
    {
        reset ({ 1 });
        auto& scale = e.getBandPanel()->getScale();
        stays (side < 0 ? "the left grip of Q" : "the right one", scale, scale.getGripPosition (side), 0, { "b2_q" }, [&] { return band (1).q > 30.0f; });
    }
    reset ({ 1 });
    {
        auto& scale = e.getBandPanel()->getScale();
        stays ("the ruler", scale, scale.getMarkerPosition().translated (0.0f, 12.0f), 0, { "b2_freq" }, [&] { return band (1).freq > 2000.0f; });
    }
    reset ({ 1 });
    {
        const auto r = child ("gain").getDialBounds();
        stays ("the Gain dial", child ("gain"), r.getCentre(), 0, { "b2_gain" }, [&] { return near (band (1).gain, 12.0f); });
        reset ({ 1 });
        stays ("its ring", child ("gain"), r.getCentre().translated (0.0f, -r.getHeight() * 0.5f + 5.0f), 0, { "b2_dyn_range" }, [&] { return near (band (1).dynRange, 6.0f); });
        reset ({ 1 });
        auto& meter = e.getBandPanel()->getThresholdMeter();
        stays ("the threshold's meter", meter, meter.getLocalBounds().toFloat().getCentre(), 0, { "b2_dyn_thresh" }, [&] { return near (band (1).dynThresh, -28.0f); });
    }
    // the shape: on its way down the list it passes shapes without a gain, for which the island closes its section and gets narrower
    for (float deep : { 0.0f, 1.0f })
    {
        setParam (p, ids::mode3d, deep);
        reset ({ 1 });
        auto* panel = e.getBandPanel();
        ShapeButton* tab = nullptr;
        for (auto* c : panel->getChildren()) if (auto* s = dynamic_cast<ShapeButton*> (c)) tab = s;
        if (tab == nullptr) { check (false, "the island has a shape tab"); continue; }
        remember();
        point (*tab, tab->getLocalBounds().toFloat().getCentre());
        for (int i = 0; i < 9; ++i) { turn (1, 0, -0.25f); frames (0.3); }
        const auto others = onlyChanged ({ "b2_shape", "b2_q" });      // (its Q is the same number, which other shapes store differently)
        check (band (1).shape == Shape::allPass && others.isEmpty(), "the shape's tab: nine notches are nine entries: " + shapeNames[(int) band (1).shape] + others);
        point (d, { 20.0f, 300.0f });
        frames (1.0);
        check (panel->getSection() == BandPanel::Section::none, "... and the section closes once the pointer has left it");
    }

    // the 3D and the Top view: dots and the handles of the depth
    setParam (p, ids::mode3d, 1.0f);
    for (auto view : { EqDisplay::View::threeD, EqDisplay::View::top })
    {
        const juce::String name = view == EqDisplay::View::top ? "Top view: " : "3D view: ";
        reset ({ 2 }, false);
        d.setView (view);
        frames (1.0);
        stays (name + "Cmd over a dot", d, d.dotPosition (0), command, { "b1_gain" }, [&] { return near (band (0).gain, 10.0f); });
        if (view == EqDisplay::View::top) continue;
        reset ({ 2 }, false);
        stays (name + "a depth handle", d, d.depthHandle (1), 0, { "b2_depth" }, [&] { return near (band (1).depth, 30.0f, 0.2f); });
    }
    d.setView (EqDisplay::View::front);
    setParam (p, ids::mode3d, 0.0f);

    // the strip in the multiview
    reset();
    {
        const auto owner = std::make_unique<EqDisplay> (p, true);
        auto& strip = *owner;
        strip.setBounds (0, 0, 680, 148);
        st::testing::Window small (680, 148);
        small.addAndMakeVisible (strip);
        strip.syncFromParameters();
        for (int i = 0; i < 60; ++i) strip.advanceFrame (1.0 / 60.0);
        remember();
        st::testing::turnWheel (strip, strip.dotPosition (0), 60, [&] { st::pumpMessages (0.003); strip.advanceFrame (1.0 / 60.0); }, command);
        const auto others = onlyChanged ({ "b1_gain" });
        check (others.isEmpty() && near (band (0).gain, 10.0f), "the strip: 60 notches with Cmd over a dot: " + juce::String (band (0).gain) + others);
        small.removeChildComponent (&strip);
    }

    ed.reset();
    clearBands (p);
    p.presets.loadPreset (0);
    for (auto& key : keys) p.uiState.removeProperty (key, nullptr);
}

/** A drag whose band goes, or whose window closes, in the middle of it; text fields that are only looked at; the Q of several bands. */
static void testInterrupted (StEqProcessor& p)
{
    std::cout << "Editing: interrupted, looked at\n";
    using MK = juce::ModifierKeys;
    const MK lb (MK::leftButtonModifier);
    clearBands (p);
    p.presets.loadPreset (0);
    setParam (p, ids::mode3d, 0.0f);
    auto forget = [&] { for (auto* key : { "selection", "primary", "dynExpanded", "toneExpanded", "range", "autoRange", "winW", "winH", "scale", "view3d" }) p.uiState.removeProperty (key, nullptr); };
    forget();
    std::unique_ptr<juce::AudioProcessorEditor> ed;
    auto editor = [&]() -> StEqEditor& { return *dynamic_cast<StEqEditor*> (ed.get()); };
    auto frames = [&] (double seconds = 1.0) { for (int i = 0; i < juce::roundToInt (seconds * 60.0); ++i) editor().getDisplay().advanceFrame (1.0 / 60.0); };
    auto near = [] (float a, float b, float by = 0.05f) { return std::abs (a - b) < by; };
    auto band = [&p] (int b) { return p.getBand (b); };
    auto open = [&]
    {
        ed.reset();
        clearBands (p);
        for (int b = 0; b < 3; ++b)
        {
            p.addBand (Shape::bell, 200.0f * std::pow (5.0f, (float) b), 4.123f - 3.0f * (float) b, 1.0f + (float) b);
            p.setBandValue (b, "dyn_range", -4.321f - (float) b);
        }
        p.setBandValue (1, "dyn_trig", 1.0f);
        p.uiState.setProperty ("selection", "0,1,2", nullptr);
        p.uiState.setProperty ("primary", 1, nullptr);
        p.uiState.setProperty ("dynExpanded", true, nullptr);
        ed.reset (p.createEditor());
        editor().getDisplay().syncFromParameters();
        frames();
    };
    // every gesture the host was told about, still open ones counted
    struct Gestures : juce::AudioProcessorListener
    {
        std::map<int, int> open;
        void audioProcessorParameterChanged (juce::AudioProcessor*, int, float) override {}
        void audioProcessorChanged (juce::AudioProcessor*, const ChangeDetails&) override {}
        void audioProcessorParameterChangeGestureBegin (juce::AudioProcessor*, int i) override { ++open[i]; }
        void audioProcessorParameterChangeGestureEnd (juce::AudioProcessor*, int i) override { --open[i]; }
        bool closed() const { for (auto& [i, n] : open) if (n != 0) return false; return true; }
    } gestures;
    p.addListener (&gestures);

    // ---- a text field that is opened and left, or stepped through with Tab, changes nothing
    for (auto [part, what] : { std::pair { "gain", "gain" }, { "q", "Q" }, { "range", "range" }, { "threshold", "threshold" } })
    {
        open();
        auto& d = editor().getDisplay();
        MouseSim m { d, {} };
        d.mouseMove (m.ev (d.dotPosition (1), {}));
        const std::array<BandParams, 3> before { band (0), band (1), band (2) };
        m.doubleClick (d.getReadoutPart (1, part).getCentre());
        auto* field = st::testing::openField (d);
        check (field != nullptr, juce::String ("a double-click opens the ") + what);
        if (field != nullptr) field->onFocusLost();
        bool same = true;
        for (int b = 0; b < 3; ++b) same = same && band (b) == before[(size_t) b];
        check (same, juce::String ("a ") + what + " that is only looked at stays, with all selected bands (" + juce::String (band (0).gain, 3) + " " + juce::String (band (1).gain, 3) + " " + juce::String (band (0).q, 3) + ")");
    }

    // ---- the bracket's grips on the island move the Q of all selected bands
    {
        open();
        auto& scale = editor().getBandPanel()->getScale();
        MouseSim s { scale, {} };
        const auto at = scale.getGripPosition (1);
        s.drag (at, at.translated (20.0f, 0.0f));
        check (band (1).q < 1.9f, "a grip widens its band (" + juce::String (band (1).q, 3) + ")");
        check (near (band (0).q / 1.0f, band (1).q / 2.0f, 0.02f) && near (band (2).q / 3.0f, band (1).q / 2.0f, 0.02f),
               "... and the others selected by the same ratio (" + juce::String (band (0).q, 3) + ", " + juce::String (band (2).q, 3) + ")");
        st::pumpMessages (0.1);
        p.undoManager.undo();
        check (near (band (0).q, 1.0f, 0.01f) && near (band (1).q, 2.0f, 0.01f) && near (band (2).q, 3.0f, 0.01f), "... as one undo step");
        s.wheel (scale.getGripPosition (1), 0.3f, {}, 3);
        check (std::abs (band (1).q - 2.0f) > 0.1f && near (band (0).q, band (1).q / 2.0f, 0.02f), "the wheel on a grip, too");
        setParam (p, ids::band (1, "q"), 7.0f);
        check (band (0).q < 3.0f, "... but not what the host sets meanwhile");
        frames (1.0);
        setParam (p, ids::band (1, "freq"), 1000.0f);
        const float f0 = band (0).freq;
        const auto tape = scale.getMarkerPosition().translated (90.0f, 8.0f);
        s.drag (tape, tape.translated (-60.0f, 0.0f));
        check (band (1).freq > 1010.0f && juce::exactlyEqual (band (0).freq, f0), "the scale itself moves its own band's frequency only");
        // typed and reset: the same number as shown, whatever the shape
        p.setBandShape (2, Shape::lowShelf);
        frames (0.5);
        s.doubleClick (scale.getGripPosition (1));
        auto* field = st::testing::openField (scale);
        if (field != nullptr) { field->setText ("1.5", false); field->onReturnKey(); }
        auto shown = [&] (int b) { return shownQ (band (b).shape, band (b).q); };
        check (field != nullptr && near (shown (0), 1.5f, 0.01f) && near (shown (1), 1.5f, 0.01f) && near (shown (2), 1.5f, 0.01f), "a typed Q goes to all (" + juce::String (shown (2), 2) + ")");
        st::pumpMessages (0.05);
        frames (0.5);
        s.click (scale.getGripPosition (1), MK (MK::commandModifier));
        check (near (shown (0), 1.0f, 0.01f) && near (shown (1), 1.0f, 0.01f) && near (shown (2), 1.0f, 0.01f), "... and so does a reset (" + juce::String (shown (0), 2) + " " + juce::String (shown (1), 2) + " " + juce::String (shown (2), 2) + ")");
    }

    // ---- the window closes in the middle of a drag
    struct Drag { const char* what; std::function<std::pair<juce::Component*, juce::Point<float>>()> from; };
    auto display = [&] { return &editor().getDisplay(); };
    auto inBox = [&] (const char* part)
    {
        auto& d = *display();
        d.mouseMove (MouseSim { d, {} }.ev (d.dotPosition (1), {}));
        const auto at = d.getReadoutPart (1, part).getCentre();
        d.mouseMove (MouseSim { d, {} }.ev (at, {}));
        return std::pair<juce::Component*, juce::Point<float>> { &d, at };
    };
    auto knob = [&] (const char* suffix)
    {
        for (auto* c : editor().getBandPanel()->getChildren())
            if (auto* k = dynamic_cast<st::Knob*> (c); k != nullptr && k->getParameter().paramID == ids::band (1, suffix))
                return std::pair<juce::Component*, juce::Point<float>> { k, k->getDialBounds().getCentre() };
        return std::pair<juce::Component*, juce::Point<float>> {};
    };
    const std::array<Drag, 9> drags { Drag {
        "a dot", [&] { return std::pair<juce::Component*, juce::Point<float>> { display(), display()->dotPosition (1) }; } }, {
        "a range handle", [&] { return std::pair<juce::Component*, juce::Point<float>> { display(), display()->dotPosition (1).withY (display()->yForDb (band (1).gain + band (1).dynRange)) }; } }, {
        "the trigger range", [&] { return std::pair<juce::Component*, juce::Point<float>> { display(), { display()->xForHz (band (1).trigLo), (float) (editor().getPanelY() + BandPanel::marginTop) - 12.0f } }; } }, {
        "the small box's threshold", [&] { return inBox ("threshold"); } }, {
        "the headphones", [&] { return inBox ("solo"); } }, {
        "the Gain dial", [&] { return knob ("gain"); } }, {
        "the ring around Gain", [&] { auto k = knob ("gain"); k.second.x -= 0.5f * dynamic_cast<st::Knob*> (k.first)->getDialBounds().getWidth() + 3.0f; return k; } }, {
        "the threshold meter", [&] { auto& t = editor().getBandPanel()->getThresholdMeter(); return std::pair<juce::Component*, juce::Point<float>> { &t, t.getLocalBounds().toFloat().getCentre() }; } }, {
        "a grip", [&] { auto& s = editor().getBandPanel()->getScale(); return std::pair<juce::Component*, juce::Point<float>> { &s, s.getGripPosition (1) }; } } };
    for (const auto& drag : drags)
        for (int how = 0; how < 3; ++how)        // the window closes, the band goes, all bands go
        {
            open();
            gestures.open.clear();
            const auto [c, at] = drag.from();
            juce::Component::SafePointer<juce::Component> safe (c);
            MouseSim m { *c, at };
            c->mouseDown (m.ev (at, lb));
            c->mouseDrag (m.ev (at.translated (6.0f, -6.0f), lb, 1, true));
            const juce::String when = how == 0 ? "the window closes" : how == 1 ? "its band goes" : "all bands go";
            check (! gestures.closed(), juce::String (drag.what) + ": a drag is a gesture");
            if (how == 0) ed.reset();
            else
            {
                if (how == 1) p.removeBand (1); else clearBands (p);
                frames (0.1);
                if (safe != nullptr) { safe->mouseDrag (m.ev (at.translated (12.0f, -12.0f), lb, 1, true)); frames (0.1); }
                if (safe != nullptr) safe->mouseUp (m.ev (at.translated (12.0f, -12.0f), {}, 1, true));
                frames (0.5);
                st::pumpMessages (0.02);
                check (! band (1).used, juce::String (drag.what) + ": a band that is gone stays away");
            }
            check (gestures.closed(), juce::String (drag.what) + ": when " + when + " in the middle of a drag, every gesture ends");
            check (p.soloBand.load() == -1, juce::String (drag.what) + ": ... and nothing stays soloed when " + when);
            p.soloBand = -1;
        }

    // ---- the headphones of a band that is only pointed at, and it goes: the selected one is not moved instead
    {
        open();
        auto& d = editor().getDisplay();
        MouseSim m { d, {} };
        d.setSelection ({ 1 }, 1);
        d.mouseMove (m.ev (d.dotPosition (1), {}));
        d.mouseMove (m.ev (d.dotPosition (0), {}));
        check (d.getReadoutBand() == 0, "another dot shows its box");
        gestures.open.clear();
        const auto at = d.getReadoutPart (0, "solo").getCentre();
        const auto before = band (1);
        m.down = at;
        d.mouseDown (m.ev (at, lb));
        check (p.soloBand.load() == 0 && ! gestures.closed(), "... and its headphones play it");
        p.removeBand (0);
        d.mouseDrag (m.ev (at.translated (40.0f, -20.0f), lb, 1, true));
        check (band (1) == before && p.soloBand.load() == -1 && gestures.closed(), "a band that goes while it is listened to leaves the selected one alone");
        d.mouseUp (m.ev (at.translated (40.0f, -20.0f), {}, 1, true));
        frames (0.1);
        check (d.getReadoutBand() == 1, "... whose box is back");
    }

    // ---- Escape and Cmd-A in the middle of a drag of a range handle: it goes on with its own bands
    for (const bool all : { false, true })
    {
        open();
        auto& d = editor().getDisplay();
        MouseSim m { d, {} };
        d.setSelection ({ 1 }, 1);
        frames (0.5);
        gestures.open.clear();
        const float other = band (0).dynRange, was = band (1).dynRange;
        const auto at = d.dotPosition (1).withY (d.yForDb (band (1).gain + was));
        m.down = at;
        d.mouseDown (m.ev (at, lb));
        d.mouseDrag (m.ev (at.translated (0.0f, -5.0f), lb, 1, true));
        d.keyPressed (all ? juce::KeyPress ('A', MK (MK::commandModifier), 0) : juce::KeyPress (juce::KeyPress::escapeKey));
        check (d.getSelection().size() == (all ? 3 : 0), "the key works during a drag");
        d.mouseDrag (m.ev (at.translated (0.0f, -20.0f), lb, 1, true));
        d.mouseUp (m.ev (at.translated (0.0f, -20.0f), {}, 1, true));
        check (near (band (1).dynRange - was, d.dbForY (0.0f) - d.dbForY (20.0f)) && juce::exactlyEqual (band (0).dynRange, other) && gestures.closed(), "... and the range handle goes on with its own band (" + juce::String (band (1).dynRange, 2) + ")");
    }

    // ---- what was typed counts as soon as something else is pressed, before that and as a step of its own
    {
        open();
        auto& d = editor().getDisplay();
        MouseSim m { d, {} };
        d.setSelection ({ 1 }, 1);
        p.setBandValue (1, "dyn_auto", 0.0f);
        p.setBandValue (1, "dyn_thresh", -30.0f);
        d.syncFromParameters();
        frames (0.5);
        auto start = [&] { st::StateUndoManager::takeValuesOf (&p.undoManager); p.undoManager.clearUndoHistory(); };
        auto steps = [&] { int n = 0; for (st::StateUndoManager::takeValuesOf (&p.undoManager); p.undoManager.canUndo() && n < 9; ++n) p.undoManager.undo(); d.syncFromParameters(); return n; };
        start();
        m.doubleClick (d.dotPosition (1).withY (d.yForDb (band (1).gain + band (1).dynRange)));
        if (auto* field = st::testing::openField (d)) field->setText ("-8", false);
        m.drag (d.dotPosition (1), d.dotPosition (1).translated (0.0f, 20.0f));
        check (near (band (1).dynRange, -8.0f), "a range that was typed stays when the dot is dragged next (" + juce::String (band (1).dynRange, 2) + ")");
        check (steps() == 2, "... two undo steps");
        auto& panel = *editor().getBandPanel();
        auto& meter = panel.getThresholdMeter();
        MouseSim t { meter, {} };
        const auto middle = meter.getLocalBounds().toFloat().getCentre();
        auto type = [&] { t.doubleClick (middle); if (auto* field = st::testing::openField (panel)) field->setText ("-21", false); };
        start();
        type();
        t.drag (middle, middle.translated (0.0f, -10.0f));
        check (band (1).dynThresh > -21.0f && band (1).dynThresh < -18.0f, "the threshold's meter goes on from what was typed (" + juce::String (band (1).dynThresh, 2) + ")");
        check (steps() == 2, "... two undo steps");
        type();
        t.click (middle, MK (MK::commandModifier));
        st::pumpMessages (0.05);
        check (band (1).dynAuto, "... and a reset right after typing stays");
    }

    ed.reset();
    p.removeListener (&gestures);
    clearBands (p);
    p.presets.loadPreset (0);
    forget();
}

/** The island's tone section: its page, what opens it, its controls with one and several bands, the dot's mark and the small box. */
static void testTonePage (StEqProcessor& p)
{
    std::cout << "The tone section\n";
    using Section = BandPanel::Section;
    clearBands (p);
    p.presets.loadPreset (0);
    const juce::StringArray keys { "selection", "primary", "dynExpanded", "toneExpanded" };
    for (auto& key : keys) p.uiState.removeProperty (key, nullptr);
    setParam (p, ids::mode3d, 0.0f);
    std::unique_ptr<juce::AudioProcessorEditor> ed;
    StEqEditor* e = nullptr;
    auto open = [&]
    {
        ed.reset (p.createEditor());
        e = dynamic_cast<StEqEditor*> (ed.get());
        e->getDisplay().syncFromParameters();
    };
    auto frames = [&] (double seconds = 1.0) { for (int i = 0; i < juce::roundToInt (seconds * 60.0); ++i) e->getDisplay().advanceFrame (1.0 / 60.0); };
    auto near = [] (float a, float b, float by = 0.05f) { return std::abs (a - b) < by; };
    auto tone = [&p] (int b) { return p.getBand (b).tone; };
    open();

    // three bells, a cut; the middle one in the island
    for (int b = 0; b < 3; ++b) p.addBand (Shape::bell, 200.0f * std::pow (5.0f, (float) b), 2.0f, 1.0f);
    const int cut = p.addBand (Shape::lowCut, 40.0f, 0.0f, 1.0f, 3);
    auto select = [&] (const juce::Array<int>& bands, int primary) { e->getDisplay().syncFromParameters(); e->getDisplay().setSelection (bands, primary); frames(); };
    auto button = [&] (const juce::String& tip) -> juce::Button*
    {
        for (auto* c : e->getBandPanel()->getChildren())
            if (auto* b = dynamic_cast<juce::Button*> (c); b != nullptr && b->getTooltip().startsWith (tip)) return b;
        return nullptr;
    };
    auto press = [&] (const juce::String& tip) { if (auto* b = button (tip)) b->onClick(); else check (false, "there is a button \"" + tip + "\""); frames(); };
    auto knob = [&] (const juce::String& suffix) -> st::Knob&
    {
        for (auto* c : e->getBandPanel()->getChildren())
            if (auto* k = dynamic_cast<st::Knob*> (c); k != nullptr && k->getParameter().paramID.endsWith ("_" + suffix)) return *k;
        jassertfalse;
        return *dynamic_cast<st::Knob*> (e->getBandPanel()->getChildComponent (0));
    };
    auto flavour = [&]() -> juce::Component&
    {
        for (auto* c : e->getBandPanel()->getChildren())
            if (auto* t = dynamic_cast<juce::SettableTooltipClient*> (c); t != nullptr && t->getTooltip().startsWith ("Saturation of the band's own")) return *c;
        jassertfalse;
        return *e->getBandPanel();
    };
    auto values = [&p] { juce::Array<float> v; for (auto* q : p.getParameters()) v.add (q->getValue()); return v; };

    // ---- two pages in one place: opening and changing them leaves every parameter alone
    select ({ 1 }, 1);
    {
        const auto before = values();
        auto* panel = e->getBandPanel();
        const int closed = panel->getPreferredWidth();
        press ("Tone:");
        const int wide = panel->getPreferredWidth();
        check (panel->getSection() == Section::tone && wide > closed + 40 && knob ("trans").isVisible() && flavour().isVisible() && ! knob ("dyn_attack").isVisible()
               && ! panel->getThresholdMeter().isVisible(), "the tone icon opens its page");
        check ((bool) p.uiState.getProperty ("toneExpanded") && ! (bool) p.uiState.getProperty ("dynExpanded"), "... and the window remembers it");
        press ("Dynamics settings");
        check (panel->getSection() == Section::dynamics && panel->getPreferredWidth() == wide && knob ("dyn_attack").isVisible() && ! knob ("trans").isVisible() && ! flavour().isVisible(),
               "the dynamics icon changes the page; the island keeps its size");
        check (! (bool) p.uiState.getProperty ("toneExpanded") && (bool) p.uiState.getProperty ("dynExpanded"), "... remembered as before");
        press ("Hide dynamics");
        check (panel->getSection() == Section::none && panel->getPreferredWidth() == closed, "the same icon closes it");
        check (before == values(), "none of that touches a parameter");
        press ("Tone:");
        for (auto* c : panel->getChildren())
            for (auto* o : panel->getChildren())
                if (c != o && c->isVisible() && o->isVisible() && knob ("trans").isVisible() && c->getY() > 75 && o->getY() > 75      // (under the scale)
                    && dynamic_cast<st::Knob*> (c) == nullptr && dynamic_cast<st::Knob*> (o) == nullptr)
                    check (! c->getBounds().reduced (1).intersects (o->getBounds().reduced (1)), "nothing overlaps: " + c->getBounds().toString() + " and " + o->getBounds().toString());
        select ({ 1, 2 }, 1);
        check (e->getBandPanel()->getSection() == Section::tone, "selecting more bands keeps the page");
        select ({ cut }, cut);
        e->getBandPanel()->setSection (Section::tone);
        check (e->getBandPanel()->getSection() == Section::none && ! button ("Tone:")->isEnabled(), "no tone for shapes without a gain");
    }

    // ---- what a session had open
    auto opensWith = [&] (bool dynamics, bool toneToo, Section expected, const juce::String& what)
    {
        ed.reset();
        p.uiState.setProperty ("selection", "1", nullptr);
        p.uiState.setProperty ("primary", 1, nullptr);
        p.uiState.setProperty ("dynExpanded", dynamics, nullptr);
        if (toneToo) p.uiState.setProperty ("toneExpanded", true, nullptr); else p.uiState.removeProperty ("toneExpanded", nullptr);
        open();
        check (e->getBandPanel() != nullptr && e->getBandPanel()->getSection() == expected, what);
    };
    opensWith (true, true, Section::none, "a section the band doesn't use stays closed");
    p.setBandValue (1, "dyn_range", -3.0f);
    p.setBandValue (1, "trans", 30.0f);
    opensWith (true, false, Section::dynamics, "an earlier session opens its dynamics");
    opensWith (false, true, Section::tone, "a session opens its tone");
    opensWith (true, true, Section::dynamics, "one saved by an earlier version in between, its dynamics");
    opensWith (false, false, Section::none, "and nothing if nothing was open");
    p.setBandValue (1, "dyn_range", 0.0f);
    p.setBandValue (1, "trans", 0.0f);

    // ---- the dials: all selected bands with a gain, the drive only where something saturates; one undo step each
    e->getBandPanel()->setSection (Section::tone);
    frames();
    auto drag = [&] (const juce::String& suffix, float up)
    {
        auto& k = knob (suffix);
        const auto at = k.getDialBounds().getCentre();
        st::pumpMessages (0.12);
        MouseSim { k, {} }.drag (at, at.translated (0.0f, -up));
        st::pumpMessages (0.12);
        frames (0.2);
    };
    select ({ 0, 1, 2, cut }, 1);
    e->getBandPanel()->setSection (Section::tone);
    frames();
    p.setBandValue (2, "trans", 10.0f);
    st::pumpMessages (0.12);
    p.undoManager.clearUndoHistory();
    drag ("trans", 48.0f);
    check (near (tone (0).transient, 0.2f, 0.005f) && near (tone (1).transient, 0.2f, 0.005f) && near (tone (2).transient, 0.3f, 0.005f), "48 px are 20 % of Transient, for all selected ("
           + juce::String (tone (0).transient, 3) + " " + juce::String (tone (1).transient, 3) + " " + juce::String (tone (2).transient, 3) + ")");
    check (near (tone (cut).transient, 0.0f, 0.0001f), "... but not for a cut");
    p.undoManager.undo();
    check (near (tone (0).transient, 0.0f, 0.001f) && near (tone (2).transient, 0.1f, 0.001f) && ! p.undoManager.canUndo(), "... and one undo step");
    drag ("sus", -48.0f);
    check (near (tone (0).sustain, -0.2f, 0.005f) && near (tone (2).sustain, -0.2f, 0.005f), "Sustain, too");
    frames (0.2);
    check (! knob ("sat_drive").isEnabled(), "no drive without a saturation");

    // the flavour: from the menu, for all selected (it changes the latency: not by the wheel); then the drive, except where there is none
    {
        auto& tab = flavour();
        st::pumpMessages (0.12);
        p.undoManager.clearUndoHistory();
        MouseSim { tab, {} }.wheel (tab.getLocalBounds().toFloat().getCentre(), -0.3f, {}, 2);
        check (! tone (1).saturates(), "the wheel leaves the flavour alone");
       #if JUCE_MAC
        menuOf ([&] { MouseSim { tab, {} }.click ({ 5.0f, 5.0f }); }, "Tube");
       #else
        p.undoManager.beginNewTransaction ("Saturation");      // (the menu is a window of JUCE there)
        for (int b : e->getDisplay().getSelection()) if (st::dsp::eq::hasGain (p.getBand (b).shape)) p.setBandValue (b, "sat", (float) (int) Saturation::tube);
       #endif
        frames (0.2);
        check (tone (1).saturation == Saturation::tube && tone (0).saturation == Saturation::tube && ! tone (cut).saturates(), "Tube, for all selected");
        check (knob ("sat_drive").isEnabled(), "... and the drive is there");
        st::pumpMessages (0.12);
        p.undoManager.undo();
        check (! tone (0).saturates() && ! tone (1).saturates() && ! p.undoManager.canUndo(), "... undone as one step");
        while (p.undoManager.canRedo()) p.undoManager.redo();
        p.setBandValue (2, "sat", 0.0f);
        frames (0.2);
        drag ("sat_drive", 48.0f);
        check (near (tone (1).drive, 0.5f, 0.005f) && near (tone (0).drive, 0.5f, 0.005f) && near (tone (2).drive, 0.4f, 0.0001f), "the drive moves where there is a saturation");
    }

    // ---- following: the threshold comes to this page and the small box has it, without a range
    {
        auto* panel = e->getBandPanel();
        auto& display = e->getDisplay();
        press ("Transient, sustain and saturation follow");
        check (tone (0).followsDynamics && tone (1).followsDynamics && tone (2).followsDynamics && ! tone (cut).followsDynamics, "Dynamic: for all selected");
        check (panel->getThresholdMeter().isVisible() && knob ("trans").isVisible() && button ("Dynamics settings")->getToggleState(), "... with the threshold on the tone's page");
        check (! panel->getThresholdMeter().getBounds().intersects (knob ("trans").getBounds().reduced (3)), "... beside the dials");
        MouseSim m { display, {} };
        display.mouseMove (m.ev (display.dotPosition (1), {}));
        frames (0.3);
        check (display.getReadoutPart (1, "range").isEmpty() && ! display.getReadoutPart (1, "threshold").isEmpty(), "the small box shows the threshold, and no range");
        // (the auto threshold's value comes from the sound: from a fixed one on)
        for (int b = 0; b < 3; ++b) { p.setBandValue (b, "dyn_auto", 0.0f); p.setBandValue (b, "dyn_thresh", -30.0f); }
        auto& meter = panel->getThresholdMeter();
        const auto at = meter.getLocalBounds().toFloat().getCentre();
        MouseSim { meter, {} }.drag (at, at.translated (0.0f, -40.0f));
        check (near (p.getBand (0).dynThresh, -25.0f) && near (p.getBand (1).dynThresh, -25.0f), "its slider moves the bands that follow");
        p.setBandValue (1, "dyn_bypass", 1.0f);
        frames();
        check (! meter.isVisible(), "dynamics off: a static tone has no threshold");
        p.setBandValue (1, "dyn_bypass", 0.0f);
    }

    // ---- the marks at the dots, clearing, and what stays
    {
        st::pumpMessages (0.12);
        p.undoManager.clearUndoHistory();
        const auto before = values();
        press ("Clear tone");
        bool none = true;
        for (int b = 0; b < 3; ++b)
            for (auto* suffix : { "trans", "sus", "sat", "sat_drive", "tone_dyn" }) none = none && near (p.bandParam (b, suffix).getValue(), p.bandParam (b, suffix).getDefaultValue(), 1.0e-6f);
        check (none && e->getBandPanel()->getSection() == Section::none, "Clear tone: all selected, and the page closes");
        st::pumpMessages (0.12);
        p.undoManager.undo();
        bool same = true;
        const auto after = values();
        for (int i = 0; i < before.size(); ++i) same = same && std::abs (before[i] - after[i]) < 1.0e-4f;
        check (same && ! p.undoManager.canUndo(), "... one undo step");
        frames (0.2);
        e->getBandPanel()->setSection (Section::dynamics);
        frames();
        press ("Clear dynamics");
        check (! p.getBand (1).usesDynamics() && p.getBand (1).hasTone(), "Clear dynamics: the tone stays, and follows nothing");
    }
    ed.reset();
    clearBands (p);
    p.presets.loadPreset (0);
    for (auto& key : keys) p.uiState.removeProperty (key, nullptr);
}

/** The window: the display gets what a drag adds, the island keeps its size; "Interface size" scales it all. */
static void testWindow()
{
    std::cout << "Window size\n";
    const auto pOwner = std::make_unique<StEqProcessor>();
    auto& p = *pOwner;
    p.setPlayConfigDetails (2, 2, 48000.0, 512);
    p.prepareToPlay (48000.0, 512);
    const int b = p.addBand (Shape::bell, 1000.0f, 3.0f, 1.0f);
    p.setBandValue (b, "dyn_range", -3.0f);
    const auto state = p.uiState.createCopy();
    auto open = [&] (std::function<void (juce::ValueTree&)> set = {})
    {
        p.uiState.copyPropertiesFrom (state, nullptr);
        if (set) set (p.uiState);
        p.uiState.setProperty ("selection", juce::String (b), nullptr);
        p.uiState.setProperty ("primary", b, nullptr);
        return std::unique_ptr<juce::AudioProcessorEditor> (p.createEditor());
    };
    auto size = [] (juce::Component& c) { return juce::String (c.getWidth()) + " x " + juce::String (c.getHeight()); };
    constexpr auto w = StEqEditor::windowSize;
    {
        auto ed = open();
        check (ed->getWidth() == w.width && ed->getHeight() == w.height, "a new window is " + size (*ed));
    }
    for (float s : { 1.0f, 0.75f, 1.3f })
    {
        auto ed = open ([s] (juce::ValueTree& ui) { ui.setProperty ("scale", s, nullptr); });
        check (std::abs (ed->getWidth() - juce::roundToInt (1040.0f * s)) <= 1 && std::abs (ed->getHeight() - juce::roundToInt (620.0f * s)) <= 1,
               "a session of an earlier version at " + juce::String (juce::roundToInt (s * 100.0f)) + " % opens as before (" + size (*ed) + ")");
    }

    auto ed = open();
    auto& e = *dynamic_cast<StEqEditor*> (ed.get());
    auto& d = e.getDisplay();
    juce::Point<int> island;
    for (bool dynamics : { false, true })
        for (auto [width, height] : { std::pair { w.minWidth, w.minHeight }, { 1040, 620 }, { w.width, w.height }, { 1800, 1100 }, { w.maxWidth, w.maxHeight } })
        {
            ed->setSize (width, height);
            e.getBandPanel()->setSection (dynamics ? BandPanel::Section::dynamics : BandPanel::Section::none);
            for (int i = 0; i < 90; ++i) d.advanceFrame (1.0 / 60.0);
            const auto box = e.getBandPanel()->getBounds();
            if (width == w.minWidth) island = { box.getWidth(), box.getHeight() };
            const juce::String at = " at " + size (*ed) + (dynamics ? " with the dynamics open" : "");
            check (box.getWidth() == island.x && box.getHeight() == island.y, "the island keeps its size" + at);
            check (d.getWidth() == width && box.getX() >= -BandPanel::marginX && box.getRight() <= width && box.getBottom() - BandPanel::marginBottom <= d.getBottom(), "... is inside the window" + at);
            check (d.yForDb (-d.getDisplayRangeDb()) < (float) (box.getY() + BandPanel::marginTop) - 12.0f, "... and below the EQ range" + at);
        }

    ed->setSize (1500, 900);
    const auto before = d.getBounds();
    e.setScale (1.25f);
    check (ed->getWidth() == 1875 && ed->getHeight() == 1125 && d.getBounds() == before, "another interface size scales the window and keeps what is in it (" + size (*ed) + ")");
    ed->setSize (1250, 750);
    check (d.getWidth() == 1000 && std::abs (e.getScale() - 1.25f) < 1.0e-6f, "... and dragging it then still adds room, not size");
    ed.reset();
    ed.reset (p.createEditor());
    check (ed->getWidth() == 1250 && ed->getHeight() == 750 && std::abs (dynamic_cast<StEqEditor*> (ed.get())->getScale() - 1.25f) < 1.0e-6f, "a session keeps both (" + size (*ed) + ")");

    // a host that doesn't ask how small or large it may be
    for (auto [width, height] : { std::pair { 1, 1 }, { 320, 200 }, { 700, 1400 }, { 4200, 400 }, { 900, 500 } })
        for (auto section : { BandPanel::Section::tone, BandPanel::Section::none })
        {
            auto& f = *dynamic_cast<StEqEditor*> (ed.get());
            ed->setSize (width, height);
            f.openMatch();
            if (f.getBandPanel() != nullptr) f.getBandPanel()->setSection (section);
            for (int i = 0; i < 20; ++i) f.getDisplay().advanceFrame (1.0 / 60.0);
            juce::Image img (juce::Image::ARGB, width, height, true);
            juce::Graphics g (img);
            ed->paintEntireComponent (g, true);
        }
    ed.reset();
    ed.reset (p.createEditor());
    check (ed->getWidth() >= juce::roundToInt ((float) w.minWidth * 1.25f) && ed->getHeight() >= juce::roundToInt ((float) w.minHeight * 1.25f), "after a host's odd size the next window is a usable one (" + size (*ed) + ")");
}

/** The display keeps pictures of what stands still. Whatever changes, it must look as if everything were drawn anew. */
static void testStoredPictures (StEqProcessor& p)
{
    std::cout << "Stored pictures of the display\n";
    clearBands (p);
    p.presets.loadPreset (0);
    p.uiState.setProperty ("selection", "", nullptr);
    setParam (p, ids::mode3d, 1.0f);
    p.uiState.setProperty ("view3d", (int) EqDisplay::View::front, nullptr);
    for (int b = 0; b < 4; ++b) p.addBand (b == 0 ? Shape::lowCut : Shape::bell, 60.0f * std::pow (4.0f, (float) b), b % 2 ? 4.0f : -3.0f, 1.0f, 2);
    juce::AudioBuffer<float> silence (2, 512);
    juce::MidiBuffer midi;
    for (int i = 0; i < 400; ++i) { silence.clear(); p.processBlock (silence, midi); }

    std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
    ed->setSize (StEqEditor::designWidth, StEqEditor::designHeight);
    auto& d = dynamic_cast<StEqEditor*> (ed.get())->getDisplay();
    MouseSim m { d, {} };
    auto& meter = const_cast<BandMeter&> (p.bandMeter (1));   // (nothing plays here)
    auto picture = [&d]
    {
        juce::Image img (juce::Image::ARGB, d.getWidth(), d.getHeight(), true);   // (drawn by the system, like the kept ones)
        juce::Graphics g (img);
        d.paintEntireComponent (g, true);
        return img;
    };
    auto same = [&] (const juce::String& after)
    {
        // as in a window: a picture every few frames while things move, then they stand still
        for (int i = 0; i < 72; ++i)
        {
            d.advanceFrame (1.0 / 30.0);
            if (i % 6 == 0 || i > 69) picture();
        }
        const auto kept = picture();
        d.resized();                       // drops everything that was kept
        d.advanceFrame (1.0 / 1000.0);
        const auto anew = picture();
        const juce::Image::BitmapData a (kept, juce::Image::BitmapData::readOnly), b (anew, juce::Image::BitmapData::readOnly);
        int most = 0, count = 0;
        juce::Point<int> where;
        for (int y = 0; y < a.height; ++y)
            for (int x = 0; x < a.width; ++x)
                for (int c = 0; c < 4; ++c)
                {
                    const int diff = std::abs ((int) a.getPixelPointer (x, y)[c] - (int) b.getPixelPointer (x, y)[c]);
                    if (diff > 10) ++count;
                    if (diff > most) { most = diff; where = { x, y }; }
                }
        check (count == 0, "kept pictures are up to date after: " + after + " (" + juce::String (count) + " values differ, at most by " + juce::String (most) + " at " + where.toString() + ")");
        for (int i = 0; i < 4; ++i) { d.advanceFrame (1.0 / 30.0); picture(); }   // kept again before the next change: otherwise one that goes unnoticed would not show
    };

    // the meter's peak marks come down from what played before: they stay for 1.5 s of real time and then fall by the frames
    d.advanceFrame (1.0 / 30.0);
    juce::Thread::sleep (1600);
    for (int i = 0; i < 300; ++i) d.advanceFrame (1.0 / 30.0);
    same ("opening");
    d.setSelection ({ 1 }, 1);                                             same ("selecting a band");
    setParam (p, ids::band (1, "gain"), 7.0f);                             same ("a gain");
    setParam (p, ids::band (3, "freq"), 9000.0f);                          same ("a frequency of another band");
    setParam (p, ids::band (2, "bypass"), 1.0f);                           same ("bypassing a band");
    setParam (p, ids::band (2, "bypass"), 0.0f);
    p.soloBand = 3;                                                        same ("listening to a band");
    p.soloBand = -1;                                                       same ("listening no more");
    d.mouseMove (m.ev (d.dotPosition (3), {}));                                          same ("pointing at a dot");
    d.mouseMove (m.ev ({ 200.0f, (float) d.getHeight() * 0.3f }, {}));                             same ("pointing elsewhere");
    setParam (p, ids::band (1, "dyn_range"), -6.0f);                       same ("a dynamic range");
    meter.dynDb = -3.0f;                                                  same ("a dynamic band at work");
    meter.dynDb = 0.0f;                                                    same ("a dynamic band at rest");
    setParam (p, ids::band (1, "dyn_trig"), 1.0f);
    d.setTriggerBar (1, 200.0f);                                           same ("showing the trigger range");
    setParam (p, ids::band (1, "dyn_lo"), 900.0f);                         same ("moving the trigger range");
    d.setTriggerBar (-1, 0.0f);                                            same ("hiding the trigger range");
    d.setDisplayRange (3);                                                 same ("a fixed scale");
    d.setAutoRange();                                                      same ("the automatic scale");
    const auto usual = d.getAnalyzer();
    auto settings = usual;
    settings.rangeIndex = settings.rangeIndex == 0 ? 1 : 0;
    d.setAnalyzer (settings);                                              same ("another analyser range");
    p.setBandShape (3, Shape::highCut);                                    same ("another shape");
    setParam (p, ids::analogCuts, 0.0f);                                   same ("the earlier cuts");
    setParam (p, ids::analogCuts, 1.0f);                                   same ("the analog cuts");
    p.setBandSlope (1, 8);                                                 same ("a steep bell");
    setParam (p, ids::bellSlopes, 0.0f);                                   same ("bell slopes off");
    setParam (p, ids::bellSlopes, 1.0f);                                   same ("bell slopes on");
    p.setBandSlope (1, 1);                                                 same ("the classic bell");
    setParam (p, ids::band (2, "place"), 1.0f);                            same ("a band on one channel");
    d.setPiano (true);                                                     same ("the keyboard");
    d.setPiano (false);                                                    same ("no keyboard");
    d.setView (EqDisplay::View::threeD);                                   same ("the 3D view");
    d.setCameraAngles (0.4f, 0.6f);                                        same ("turning the camera");
    d.setView (EqDisplay::View::top);                                      same ("the Top view");
    setParam (p, ids::band (1, "gain"), -5.0f);                            same ("a gain in the Top view");
    d.setView (EqDisplay::View::front);                                    same ("the front view again");
    setParam (p, ids::band (1, "trans"), 40.0f);                           same ("a tone");
    setParam (p, ids::band (1, "trans"), 0.0f);                            same ("no tone");
    p.removeBand (3);                                                      same ("removing a band");
    d.setSelection ({}, -1);                                               same ("selecting nothing");

    // the parts after this one expect the processor as they found it
    d.setAnalyzer (usual);
    ed.reset();
    clearBands (p);
    p.presets.loadPreset (0);
    for (auto* key : { "selection", "view3d", "camYaw", "camPitch" }) p.uiState.removeProperty (key, nullptr);
}

/** Low / high cuts and the Q scale (GitHub issues 4 and 5): Q 1.00 is flat for every shelf and cut, a changed shape keeps the
    number, cuts keep the analog slope up to 20 kHz at every slope, and nothing from before the choice sounds different. */
static void testCuts()
{
    std::cout << "Cuts, shelves and the Q scale\n";
    auto pOwner = std::make_unique<StEqProcessor>();
    auto& p = *pOwner;
    p.setPlayConfigDetails (2, 2, 48000.0, 512);
    p.prepareToPlay (48000.0, 512);
    auto& cuts = p.param (ids::analogCuts);
    const auto db = [] (double v) { return juce::String (v, 2); };

    // who gets the analog cuts
    check (p.refs.analogCuts.getBool() && juce::exactlyEqual (cuts.getDefaultValue(), 0.0f), "a new instance has the analog cuts; the parameter's default is off");
    check (! p.presets.isModified() && p.presets.getCurrentName() == "Init", "that doesn't mark a new instance as changed (" + p.presets.getCurrentName() + ")");
    st::pumpMessages (0.1);
    check (! p.undoManager.canUndo(), "... and leaves nothing to undo");
    p.presets.loadPreset (1);
    check (p.refs.analogCuts.getBool() && ! p.presets.isModified(), "factory presets have the analog cuts");
    p.presets.loadPreset (0);
    check (p.refs.analogCuts.getBool(), "Init has the analog cuts");
    {
        juce::MemoryBlock mb;
        p.getStateInformation (mb);
        auto xml = juce::AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize());
        auto* s = xml->getChildByName ("STATE");
        auto nowOwner = std::make_unique<StEqProcessor>();
        auto& now = *nowOwner;
        auto oldOwner = std::make_unique<StEqProcessor>();
        auto& old = *oldOwner;
        setParam (now, ids::analogCuts, 0.0f);
        now.setStateInformation (mb.getData(), (int) mb.getSize());
        check (now.refs.analogCuts.getBool(), "a session keeps the analog cuts");
        s->removeChildElement (s->getChildByAttribute ("id", ids::analogCuts), true);
        juce::MemoryBlock before;
        juce::AudioProcessor::copyXmlToBinary (*xml, before);
        old.setStateInformation (before.getData(), (int) before.getSize());
        check (! old.refs.analogCuts.getBool(), "a session from before the choice keeps the cuts it had");
        juce::MemoryBlock again;
        old.getStateInformation (again);
        auto reopenedOwner = std::make_unique<StEqProcessor>();
        auto& reopened = *reopenedOwner;
        reopened.setStateInformation (again.getData(), (int) again.getSize());
        check (! reopened.refs.analogCuts.getBool(), "... also once it is saved again");
    }

    // the high cut of issue 5: 16 kHz, the level at 20 kHz
    for (const auto& [slope, analog, bilinear] : { std::tuple { 1, -5.37, -13.53 }, std::tuple { 3, -8.43, -26.68 } })
        for (bool on : { true, false })
        {
            clearBands (p);
            setParam (p, ids::analogCuts, on ? 1.0f : 0.0f);
            p.addBand (Shape::highCut, 16000.0f, 0.0f, 0.70710678f, slope);
            const double level = magAt (impulse (p, 16384)[0], 20000.0, 48000.0);
            check (std::abs (level - (on ? analog : bilinear)) < 0.05, juce::String (on ? "analog" : "earlier") + " high cut 16 kHz, " + slopeNames[slope] + ": " + db (level) + " dB at 20 kHz");
        }
    setParam (p, ids::analogCuts, 1.0f);

    // every slope is as steep as it says, up to 96 dB/oct and the brickwall
    for (auto shape : { Shape::lowCut, Shape::highCut })
        for (int slope = 0; slope < slopeNames.size(); ++slope)
        {
            clearBands (p);
            p.addBand (shape, 2000.0f, 0.0f, 0.70710678f, slope);
            const auto h = impulse (p, 16384);
            const double octave = shape == Shape::lowCut ? 0.5 : 2.0;
            const double corner = magAt (h[0], 2000.0, 48000.0), one = magAt (h[0], 2000.0 * octave, 48000.0), pass = magAt (h[0], 2000.0 / (octave * octave), 48000.0);
            const double want = -10.0 * std::log10 (1.0 + std::pow (2.0, 2.0 * slopeToOrder (slope)));
            check (std::abs (corner + 3.01) < 0.05 && std::abs (one - want) < 0.03 * -want + 0.1 && std::abs (pass) < 0.3,
                   shapeNames[(int) shape] + " " + slopeNames[slope] + ": " + db (corner) + " dB at the corner, " + db (one) + " an octave on (" + db (want) + ")");
        }
    check (slopeNames.contains ("96 dB/oct") && p.param (ids::band (0, "slope")).getAllValueStrings().contains ("96 dB/oct"), "cuts go up to 96 dB/oct");

    // Q 1.00 as shown and typed is flat for shelves and cuts; a changed shape keeps the number
    for (auto shape : { Shape::lowShelf, Shape::highShelf, Shape::tiltShelf, Shape::lowCut, Shape::highCut })
        for (int slope : { 1, 3, 8 })
        {
            clearBands (p);
            const int b = p.addBand (Shape::bell, 1000.0f, 6.0f, 1.0f, slope);
            auto& q = p.param (ids::band (b, "q"));
            p.setBandShape (b, shape);
            const juce::String name = shapeNames[(int) shape] + " " + slopeNames[slope];
            check (p.getBand (b).shape == shape && std::abs (p.getBand (b).q - 0.70711f) < 1.0e-4f, name + ": a new bell's Q is neutral once it is a shelf or cut");
            check (q.getCurrentValueAsText().getFloatValue() == 1.0f, name + ": and still reads 1.00 (" + q.getCurrentValueAsText() + ")");
            q.setValueNotifyingHost (q.getValueForText ("1.0"));
            const auto a = st::dsp::eq::designAnalog (makeSpec (p.getBand (b), 1.0f));
            double lo = 1.0e9, hi = -1.0e9;
            for (double f = 5.0; f < 100000.0; f *= 1.05) { lo = juce::jmin (lo, a.magnitudeDb (f)); hi = juce::jmax (hi, a.magnitudeDb (f)); }
            const bool cut = shape == Shape::lowCut || shape == Shape::highCut, tilt = shape == Shape::tiltShelf;
            const double top = cut ? 0.0 : tilt ? 3.0 : 6.0, bottom = tilt ? -3.0 : 0.0;
            check (hi < top + 0.01 && (cut || lo > bottom - 0.01), name + ": no bump at Q 1.0 (" + db (hi - top) + (cut ? juce::String() : ", " + db (lo - bottom)) + " dB over / under)");
            p.setBandShape (b, Shape::bell);
            check (std::abs (p.getBand (b).q - 1.0f) < 1.0e-4f, name + ": back to a bell, the same Q");
        }
    check (std::abs (storedQ (Shape::lowCut, 1000.0f) - 40.0f) < 1.0e-3f && std::abs (storedQ (Shape::lowCut, 0.001f) - 0.025f) < 1.0e-6f, "typed Q stays in range");

    // one undo step takes back shape and Q
    {
        clearBands (p);
        const int b = p.addBand (Shape::bell, 1000.0f, 6.0f, 1.0f);
        st::pumpMessages (0.05);
        p.undoManager.beginNewTransaction ("Shape");
        p.setBandShape (b, Shape::lowShelf);
        st::pumpMessages (0.05);
        p.undoManager.undo();
        st::pumpMessages (0.05);
        check (p.getBand (b).shape == Shape::bell && std::abs (p.getBand (b).q - 1.0f) < 1.0e-4f, "undo takes a changed shape and its Q back together");
    }

    // double-clicking the display: shelves between the cuts and the bells, all of them flat
    {
        clearBands (p);
        std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
        ed->setSize (StEqEditor::designWidth, StEqEditor::designHeight);
        auto& d = dynamic_cast<StEqEditor*> (ed.get())->getDisplay();
        d.setDisplayRange (2);
        MouseSim m { d, {} };
        for (const auto& [hz, shape] : { std::pair { 15.0f, Shape::lowCut }, std::pair { 32.0f, Shape::lowShelf }, std::pair { 1000.0f, Shape::bell },
                                         std::pair { 13500.0f, Shape::highShelf }, std::pair { 20000.0f, Shape::highCut } })
        {
            clearBands (p);
            d.select (-1);
            d.syncFromParameters();
            m.doubleClick ({ hzToX (d, hz), d.yForDb (5.0f) });
            const auto b = p.getBand (0);
            check (p.getNumUsedBands() == 1 && b.shape == shape && std::abs (shownQ (b.shape, b.q) - 1.0f) < 0.001f,
                   "double-click at " + juce::String (hz, 0) + " Hz makes a flat " + shapeNames[(int) shape] + " (" + shapeNames[(int) b.shape] + ", Q " + db (shownQ (b.shape, b.q)) + ")");
        }
    }
}

/** Bell slopes (GitHub issue 5, point 4): who gets them, what a bell from before does (nothing new), and how slopes move with
    shapes, undo, copies and the island. */
static void testBellSlopes()
{
    std::cout << "Bell slopes\n";
    const auto same = [] (StEqProcessor& a, StEqProcessor& b)
    {
        const auto x = impulse (a, 4096), y = impulse (b, 4096);
        return x[0] == y[0] && x[1] == y[1];
    };
    const auto ready = [] (StEqProcessor& p) { p.setPlayConfigDetails (2, 2, 48000.0, 512); p.prepareToPlay (48000.0, 512); };
    const auto rawSlope = [] (StEqProcessor& p, int b) { return p.refs.bands[(size_t) b].slope.getInt(); };
    // a session as 0.2.8 saved it: without the parameter
    const auto older = [] (StEqProcessor& p)
    {
        juce::MemoryBlock mb, before;
        p.getStateInformation (mb);
        auto xml = juce::AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize());
        auto* s = xml->getChildByName ("STATE");
        s->removeChildElement (s->getChildByAttribute ("id", ids::bellSlopes), true);
        juce::AudioProcessor::copyXmlToBinary (*xml, before);
        return before;
    };

    auto pOwner = std::make_unique<StEqProcessor>();
    auto& p = *pOwner;
    ready (p);
    check (p.refs.bellSlopes.getBool() && juce::exactlyEqual (p.param (ids::bellSlopes).getDefaultValue(), 0.0f), "a new instance has bell slopes; the parameter's default is off");
    st::pumpMessages (0.1);
    check (! p.presets.isModified() && ! p.undoManager.canUndo(), "... which is no change of the preset and nothing to undo");
    p.presets.loadPreset (1);
    check (p.refs.bellSlopes.getBool() && ! p.presets.isModified(), "factory presets have bell slopes");
    p.presets.loadPreset (0);
    check (p.refs.bellSlopes.getBool(), "Init has bell slopes");

    // what a bell offers
    check (! st::dsp::eq::hasSlope (Shape::bell) && hasSlope (Shape::bell) && ! hasSlope (Shape::flatTilt) && slopesFor (Shape::lowCut).size() == 10, "bells have slopes here, not in the shell; cuts have all ten");
    juce::StringArray offered;
    for (int i : slopesFor (Shape::bell)) { offered.add (slopeNames[i].upToFirstOccurrenceOf (" ", false, false)); check (offeredSlope (Shape::bell, i) == i, "a bell has " + slopeNames[i]); }
    check (offered.joinIntoString (" ") == "12 24 36 48 72 96", "a bell's slopes: " + offered.joinIntoString (" "));
    for (int i = 0; i < 10; ++i)
    {
        const auto& all = slopesFor (Shape::bell);
        const int o = offeredSlope (Shape::bell, i);
        check (std::find (all.begin(), all.end(), o) != all.end() && (o <= i || i == 0) && offeredSlope (Shape::highCut, i) == i, "slope " + slopeNames[i] + " on a bell is " + slopeNames[o]);
    }

    // an older session: whatever a bell's slope holds, it sounds and reads as it did, in every mode, still or dynamic
    for (auto mode : { ProcMode::zeroLatency, ProcMode::naturalPhase, ProcMode::linearPhase })
    {
        clearBands (p);
        setMode (p, mode, 0);
        for (int b = 0; b < 4; ++b) p.addBand (Shape::bell, 100.0f * std::pow (5.0f, (float) b), b % 2 ? 9.0f : -7.0f, 0.6f + (float) b, 1);
        setParam (p, ids::band (1, "gq"), 1.0f);
        setParam (p, ids::band (2, "dyn_range"), -8.0f);
        const auto plain = older (p);
        for (int b = 0; b < 4; ++b) setParam (p, ids::band (b, "slope"), (float) (3 + 2 * b));
        const auto junk = older (p);
        auto aOwner = std::make_unique<StEqProcessor>();
        auto& a = *aOwner;
        auto bOwner = std::make_unique<StEqProcessor>();
        auto& b = *bOwner;
        ready (a); ready (b);
        a.setStateInformation (plain.getData(), (int) plain.getSize());
        b.setStateInformation (junk.getData(), (int) junk.getSize());
        ready (a); ready (b);
        const auto name = " (" + modeNames[(int) mode] + ")";
        check (! b.refs.bellSlopes.getBool() && rawSlope (b, 3) == 9 && b.getBand (3).slope == kClassicBellSlope, "an older session's bells stay the classic ones" + name);
        check (same (a, b), "... and sound the same to the bit" + name);
        bool finite = true;
        const float pa = runNoise (a, 60, 512, finite), pb = runNoise (b, 60, 512, finite);
        check (finite && juce::exactlyEqual (pa, pb), "... with music through a dynamic one, too" + name);
        check (! same (p, b), "with slopes on the same values are steep bells" + name);

        // saved again and opened again it is still an older session
        juce::MemoryBlock again;
        b.getStateInformation (again);
        auto cOwner = std::make_unique<StEqProcessor>();
        auto& c = *cOwner;
        c.setStateInformation (again.getData(), (int) again.getSize());
        check (! c.refs.bellSlopes.getBool(), "... also once it is saved again" + name);

        // its first steep bell turns slopes on, the others sound as before; one undo takes it all back
        st::pumpMessages (0.05);
        b.undoManager.beginNewTransaction ("Slope");
        b.setBandSlope (0, 3);
        st::pumpMessages (0.05);
        check (b.refs.bellSlopes.getBool() && b.getBand (0).slope == 3 && b.getBand (1).slope == 1 && b.getBand (2).slope == 1 && b.getBand (3).slope == 1,
               "the first steep bell of an older session leaves the others classic" + name);
        a.setBandSlope (0, 3);
        check (same (a, b), "... and sounds like it alone was changed" + name);
        b.undoManager.undo();
        st::pumpMessages (0.05);
        check (! b.refs.bellSlopes.getBool() && rawSlope (b, 0) == 3 && rawSlope (b, 3) == 9 && b.getBand (0).slope == 1, "one undo takes it all back" + name);
        b.setBandSlope (0, 1);
        check (! b.refs.bellSlopes.getBool(), "choosing 12 dB/oct there changes nothing" + name);
    }
    setMode (p, ProcMode::zeroLatency);

    // shapes: whatever becomes a bell is the classic one; a cut or shelf made from a steep bell keeps the slope
    for (auto shape : { Shape::lowCut, Shape::highCut, Shape::lowShelf, Shape::notch })
    {
        clearBands (p);
        const int b = p.addBand (shape, 1000.0f, 6.0f, 1.0f, 3);
        p.setBandShape (b, Shape::bell);
        check (p.getBand (b).slope == 1 && rawSlope (p, b) == 1, "24 dB/oct " + shapeNames[(int) shape] + " turned into a bell: 12 dB/oct");
        p.setBandSlope (b, 6);
        p.setBandShape (b, shape);
        check (p.getBand (b).slope == 6, "48 dB/oct bell turned into " + shapeNames[(int) shape] + " keeps it");
    }

    // copies: into an instance from before, and copied in a version where a bell's slope did nothing
    {
        clearBands (p);
        p.addBand (Shape::bell, 500.0f, 6.0f, 1.0f, 6);
        p.addBand (Shape::bell, 2000.0f, 6.0f, 1.0f, 1);
        const auto text = p.bandsToText ({ 0, 1 });
        auto qOwner = std::make_unique<StEqProcessor>();
        auto& q = *qOwner;
        ready (q);
        setParam (q, ids::bellSlopes, 0.0f);
        q.addBand (Shape::bell, 100.0f, 3.0f, 1.0f);
        setParam (q, ids::band (0, "slope"), 8.0f);
        q.pasteBands (text);
        check (q.refs.bellSlopes.getBool() && q.getBand (0).slope == 1 && q.getBand (1).slope == 6 && q.getBand (2).slope == 1, "a steep bell pasted into an older session stays steep, the bell that was there classic");
        auto rOwner = std::make_unique<StEqProcessor>();
        auto& r = *rOwner;
        ready (r);
        r.pasteBands (text.replace (" bell_slopes=\"1\"", ""));
        check (r.getNumUsedBands() == 2 && r.getBand (0).slope == 1 && rawSlope (r, 0) == 1, "a bell copied in an older version is pasted as the classic one");
        setParam (q, ids::bellSlopes, 0.0f);
        setParam (q, ids::band (0, "slope"), 8.0f);
        auto tOwner = std::make_unique<StEqProcessor>();
        auto& t = *tOwner;
        ready (t);
        t.pasteBands (q.bandsToText ({ 0 }));
        check (t.getBand (0).slope == 1, "a bell copied from an older session is pasted as it sounds");
        clearBands (p);
        const int cut = p.addBand (Shape::highCut, 5000.0f, 0.0f, 0.7071f, 9);
        const auto pasted = p.pasteBands (p.bandsToText ({ cut }));
        check (p.getBand (pasted[0]).slope == 9, "a copied cut keeps its slope");
    }

    // the island: slope and Gain-Q side by side on a bell, the wheel steps through its list
    {
        clearBands (p);
        const int b = p.addBand (Shape::bell, 1000.0f, 6.0f, 1.0f);
        p.uiState.setProperty ("selection", juce::String (b), nullptr);
        p.uiState.setProperty ("primary", b, nullptr);
        std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
        ed->setSize (StEqEditor::designWidth, StEqEditor::designHeight);
        dynamic_cast<StEqEditor*> (ed.get())->getDisplay().syncFromParameters();
        juce::Component* slope = nullptr;
        juce::Component* gainQ = nullptr;
        std::function<void (juce::Component&)> look = [&] (juce::Component& c)
        {
            if (auto* t = dynamic_cast<juce::SettableTooltipClient*> (&c))
            {
                if (t->getTooltip().startsWith ("Filter slope")) slope = &c;
                if (t->getTooltip().startsWith ("Gain-Q interaction")) gainQ = &c;
            }
            for (auto* child : c.getChildren()) look (*child);
        };
        look (*ed);
        check (slope != nullptr && gainQ != nullptr && slope->isVisible() && gainQ->isVisible() && ! slope->getBounds().intersects (gainQ->getBounds()),
               "a bell shows its slope and Gain-Q side by side");
        if (slope != nullptr)
        {
            MouseSim m { *slope, {} };
            const auto at = slope->getLocalBounds().toFloat().getCentre();
            juce::StringArray seen;
            for (int i = 0; i < 6; ++i) { m.wheel (at, -0.5f); seen.add (juce::String (p.getBand (b).slope)); }
            check (seen.joinIntoString (" ") == "3 5 6 7 8 8", "the wheel steps through a bell's slopes, to the last (" + seen.joinIntoString (" ") + ")");
            m.wheel (at, 0.5f);
            check (p.getBand (b).slope == 7, "... and back");
        }
    }
}

/** Steep bells as heard: every slope against the analog curve in every mode, Gain-Q, dynamics, spectral dynamics, depth, and what
    dynamic ones cost. */
static void testBellResponses()
{
    std::cout << "Bell slopes: responses\n";
    auto pOwner = std::make_unique<StEqProcessor>();
    auto& p = *pOwner;
    p.setPlayConfigDetails (2, 2, 48000.0, 512);
    const auto db = [] (double v) { return juce::String (v, 2); };
    struct M { ProcMode mode; double tol; };
    for (double fs : { 44100.0, 48000.0 })
    {
        p.prepareToPlay (fs, 512);
        for (auto m : { M { ProcMode::zeroLatency, 1.0 }, M { ProcMode::naturalPhase, 0.6 }, M { ProcMode::linearPhase, 0.6 } })
        {
            setMode (p, m.mode, 2);
            const int len = juce::nextPowerOfTwo (p.getLatencySamples() + 16384);
            for (int slope : slopesFor (Shape::bell))
            {
                double worst = 0.0;
                juce::String where;
                for (const auto& [f, g, q, gq] : { std::tuple { 200.0f, 9.0f, 1.0f, false }, std::tuple { 1000.0f, -12.0f, 2.5f, false }, std::tuple { 3000.0f, 6.0f, 1.0f, true },
                                                   std::tuple { 6000.0f, 12.0f, 0.7f, false }, std::tuple { 12000.0f, -6.0f, 1.5f, false } })
                {
                    clearBands (p);
                    const int b = p.addBand (Shape::bell, f, g, q, slope);
                    setParam (p, ids::band (b, "gq"), gq ? 1.0f : 0.0f);
                    const auto h = impulse (p, len);
                    for (int k = 0; k < 60; ++k)
                    {
                        const double hz = 40.0 * std::pow (juce::jmin (20000.0, 0.45 * fs) / 40.0, k / 59.0);
                        const double e = std::abs (magAt (h[0], hz, fs) - analogDb (p, hz));
                        if (e > worst) { worst = e; where = juce::String (f, 0) + " Hz " + db (g) + " dB at " + juce::String (hz, 0) + " Hz"; }
                    }
                }
                const auto name = modeNames[(int) m.mode] + " @" + juce::String (fs, 0) + ", bell " + slopeNames[slope];
                std::cout << "  " << name << ": worst " << db (worst) << " dB (" << where << ")\n";
                check (worst < m.tol, name + " follows the analog curve (worst " + db (worst) + " dB, " + where + ")");
            }
        }
    }
    p.prepareToPlay (48000.0, 512);

    // the top is flat, the sides are where the classic bell has them, and Gain-Q moves them alike
    setMode (p, ProcMode::zeroLatency);
    for (int slope : { 1, 3, 8 })
    {
        clearBands (p);
        const int b = p.addBand (Shape::bell, 1000.0f, 12.0f, 1.0f, slope);
        const double edge = 0.5 + std::sqrt (1.25);
        auto h = impulse (p, 16384);
        const double top = magAt (h[0], 1000.0, 48000.0), side = magAt (h[0], 1000.0 * edge, 48000.0), shoulder = magAt (h[0], 1250.0, 48000.0), out = magAt (h[0], 4000.0, 48000.0);
        check (std::abs (top - 12.0) < 0.05 && std::abs (side - 6.0) < 0.15, slopeNames[slope] + ": +12 dB in the middle, +6 at the edge (" + db (top) + ", " + db (side) + ")");
        const auto want = [slope] (double octaves)   // the Butterworth band shelf: (X + g) / (X + 1/g), X = (Q (f / f0 - f0 / f))^order
        {
            const double x = std::pow (octaves - 1.0 / octaves, (double) slopeToOrder (slope)), g = juce::Decibels::decibelsToGain (12.0);
            return 10.0 * std::log10 ((x + g) / (x + 1.0 / g));
        };
        check (std::abs (shoulder - want (1.25)) < 0.06 && std::abs (out - want (4.0)) < 0.06 && (slope == 1 || (shoulder > 11.3 && out < 0.1)),
               slopeNames[slope] + ": flat on top (" + db (shoulder) + " dB at 1.25 kHz, " + db (want (1.25)) + " expected), " + db (out) + " dB two octaves up");
        setParam (p, ids::band (b, "gq"), 1.0f);
        setParam (p, ids::band (b, "gain"), 6.0f);
        const double q = effectiveQ (p.getBand (b), 6.0f), narrow = 0.5 / q + std::sqrt (0.25 / (q * q) + 1.0);
        h = impulse (p, 16384);
        check (std::abs (magAt (h[0], 1000.0 * narrow, 48000.0) - 3.0) < 0.15, slopeNames[slope] + ": Gain-Q moves the edges (" + db (magAt (h[0], 1000.0 * narrow, 48000.0)) + " dB)");
    }

    // dynamics: the whole top moves, next to it nothing; the same in linear phase and per frequency
    for (auto mode : { ProcMode::zeroLatency, ProcMode::naturalPhase, ProcMode::linearPhase })
    {
        clearBands (p);
        const int b = p.addBand (Shape::bell, 1000.0f, 0.0f, 1.0f, 8);
        setParam (p, ids::band (b, "dyn_range"), -9.0f);
        setParam (p, ids::band (b, "dyn_auto"), 0.0f);
        setParam (p, ids::band (b, "dyn_thresh"), -30.0f);
        setMode (p, mode, 0);
        p.refreshFirNow();
        const auto on = twoToneGainDb (p, 1000.0, -6.0, 1400.0, -20.0), beside = twoToneGainDb (p, 1000.0, -6.0, 2300.0, -50.0);
        const double quiet = sineGainDb (p, 1000.0, -50.0);
        const auto name = modeNames[(int) mode] + ", dynamic 96 dB/oct bell: ";
        check (on.first < -6.0 && on.first > -9.5 && std::abs (on.second - on.first) < 0.6, name + "the whole top goes down (" + db (on.first) + " / " + db (on.second) + " dB)");
        check (std::abs (beside.second) < 0.3 && std::abs (quiet) < 0.1, name + "beside it, and quiet, nothing happens (" + db (beside.second) + ", " + db (quiet) + " dB)");
    }
    setMode (p, ProcMode::zeroLatency);
    {
        clearBands (p);
        const int b = p.addBand (Shape::bell, 2000.0f, 0.0f, 1.0f, 8);
        setParam (p, ids::band (b, "dyn_range"), -12.0f);
        setParam (p, ids::band (b, "dyn_auto"), 0.0f);
        setParam (p, ids::band (b, "dyn_thresh"), -30.0f);
        setParam (p, ids::band (b, "spectral"), 1.0f);
        p.applyModeChange();
        const auto in = twoToneGainDb (p, 2500.0, -6.0, 1600.0, -50.0), out = twoToneGainDb (p, 4200.0, -6.0, 1600.0, -50.0);
        check (in.first < -5.0 && std::abs (in.second) < 1.0, "spectral 96 dB/oct bell: the loud tone goes down, the quiet one stays (" + db (in.first) + " / " + db (in.second) + " dB)");
        check (std::abs (out.first) < 0.3, "... and a loud tone beside it stays (" + db (out.first) + " dB)");
        setParam (p, ids::band (b, "spectral"), 0.0f);
        p.applyModeChange();
    }

    // 3D depth: a steep cut at 100 % leaves the centre and cuts the sides, in every mode
    setParam (p, ids::mode3d, 1.0f);
    for (auto mode : { ProcMode::zeroLatency, ProcMode::linearPhase })
    {
        clearBands (p);
        const int b = p.addBand (Shape::bell, 1000.0f, -12.0f, 1.0f, 8);
        setParam (p, ids::band (b, "depth"), 100.0f);
        setMode (p, mode, 0);
        p.refreshFirNow();
        p.getEngine().reset();
        const auto mid = midSideGainDb (p, 1200.0, false), side = midSideGainDb (p, 1200.0, true);
        check (std::abs (mid.first) < 0.3 && std::abs (side.second + 12.0) < 0.5, modeNames[(int) mode] + ", steep cut at depth 100: centre " + db (mid.first) + " dB, sides " + db (side.second) + " dB");
        clearBands (p);
        const int up = p.addBand (Shape::bell, 1000.0f, 9.0f, 1.0f, 8);
        setParam (p, ids::band (up, "depth"), 100.0f);
        p.refreshFirNow();
        p.getEngine().reset();
        bool finite = true;
        const float peak = runNoise (p, 200, 512, finite);
        check (finite && peak < 4.0f, modeNames[(int) mode] + ", steep boost at depth 100 stays calm (peak " + db (peak) + ")");
    }
    setMode (p, ProcMode::zeroLatency);

    // what 12 moving 96 dB/oct bells cost, next to 12 shelves with as many biquads
    double ms[2] {};
    for (int round = 0; round < 3; ++round)
        for (int kind = 0; kind < 2; ++kind)
        {
            clearBands (p);
            for (int b = 0; b < 12; ++b)
            {
                p.addBand (kind == 0 ? Shape::bell : Shape::lowShelf, 60.0f * std::pow (1.6f, (float) b), b % 2 ? 4.0f : -3.0f, 1.0f, 8);
                setParam (p, ids::band (b, "dyn_range"), -8.0f);
                setParam (p, ids::band (b, "dyn_auto"), 0.0f);        // quick, and around the noise's level: designed anew all the time
                setParam (p, ids::band (b, "dyn_thresh"), -30.0f);
                setParam (p, ids::band (b, "dyn_attack"), 0.5f);
                setParam (p, ids::band (b, "dyn_release"), 10.0f);
            }
            bool finite = true;
            runNoise (p, 20, 512, finite);
            const auto t0 = juce::Time::getMillisecondCounterHiRes();
            runNoise (p, 200, 512, finite);
            const double t = juce::Time::getMillisecondCounterHiRes() - t0;
            ms[kind] = round == 0 ? t : juce::jmin (ms[kind], t);
            check (finite, "dynamic steep bands stay finite");
        }
    const double percent = 100.0 * ms[0] / (200 * 512 / 48.0);
    std::cout << "  12 dynamic 96 dB/oct bells: " << db (percent) << "% of one core (shelves: " << db (100.0 * ms[1] / (200 * 512 / 48.0)) << "%)\n";
    check (percent < 10.0, "12 dynamic 96 dB/oct bells cost " + db (percent) + "% of one core");
}

int runStateCompat (int& numChecks);   // StateCompat.cpp
int runToneTests (const juce::StringArray& only, int& numChecks);   // ToneTests.cpp

/** All tests, or the parts named (--only responses,display3d): parts can run side by side. */
static int runTests (const juce::StringArray& only)
{
    std::cout << std::unitbuf;   // shown up to the end even if something crashes
    juce::ScopedJuceInitialiser_GUI gui;
    auto proc = std::make_unique<StEqProcessor>();
    auto& p = *proc;
    p.setPlayConfigDetails (2, 2, 48000.0, 512);
    p.prepareToPlay (48000.0, 512);

    auto part = [&only] (const char* name) { return only.isEmpty() || only.contains (name); };
    if (part ("responses"))    testResponses (p);
    if (part ("dynamics"))     testDynamics (p);
    if (part ("spectral"))     testSpectral (p);
    if (part ("sweep"))        testResponseSweep (p);
    if (part ("automation"))   testAutomationClicks (p);
    if (part ("depth"))        testDepth (p);
    if (part ("newparams"))    testStateNewParams (p);
    if (part ("bypass"))       testBypassKept();
    if (part ("stress"))       testStress (p);
    if (part ("state"))        testState (p);
    if (part ("cpu"))          testCpu (p);
    if (part ("interaction"))  testInteraction (p);
    if (part ("editing"))      testEditing (p);
    if (part ("wheel"))        testWheel (p);
    if (part ("interrupted"))  testInterrupted (p);
    if (part ("tonepage"))     testTonePage (p);
    if (part ("window"))       testWindow();
    if (part ("island"))       testIsland (p);
    if (part ("display3d"))    testDisplay3D (p);
    if (part ("mode3d"))       testMode3dDefaults();
    if (part ("cuts"))         testCuts();
    if (part ("bellslopes"))   testBellSlopes();
    if (part ("bellresponses")) testBellResponses();
    if (part ("pictures"))     testStoredPictures (p);
    if (part ("instances"))    testInstancesAndOutput (p);
    if (part ("monkey"))       testUiMonkey (p);
    failures += runToneTests (only, checks);
    if (part ("statecompat"))  failures += runStateCompat (checks);
   #if JUCE_MAC
    if (part ("crossplugin"))  testCrossPlugin (p);
   #endif

    // UI: full-editor repaint cost at 2x (retina) with 12 bands, analyser and a selection
    if (part ("repaint"))
    {
        clearBands (p);
        for (int b = 0; b < 12; ++b) p.addBand ((Shape) (b % 6), 40.0f * std::pow (1.7f, (float) b), (b % 2 ? 4.0f : -3.0f), 1.0f, 3);
        setParam (p, ids::band (2, "dyn_range"), -6.0f);
        p.uiState.setProperty ("selection", "2,3", nullptr);
        p.uiState.setProperty ("primary", 3, nullptr);
        std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
        ed->setSize (StEqEditor::designWidth, StEqEditor::designHeight);
        juce::Image img (juce::Image::ARGB, StEqEditor::designWidth * 2, StEqEditor::designHeight * 2, true);
        auto frame = [&]
        {
            juce::Graphics g (img);
            g.addTransform (juce::AffineTransform::scale (2.0f));
            ed->paintEntireComponent (g, true);
        };
        frame();
        const auto t0 = juce::Time::getMillisecondCounterHiRes();
        constexpr int frames = 40;
        for (int i = 0; i < frames; ++i) frame();
        const double ms = (juce::Time::getMillisecondCounterHiRes() - t0) / frames;
        std::cout << "UI: full editor repaint at 2x: " << juce::String (ms, 2) << " ms per frame\n";
        if (auto* e = dynamic_cast<StEqEditor*> (ed.get()))
        {
            auto timeOne = [&] (juce::Component& c, const char* name)
            {
                juce::Image im (juce::Image::ARGB, c.getWidth() * 2, c.getHeight() * 2, true);
                const auto t1 = juce::Time::getMillisecondCounterHiRes();
                for (int i = 0; i < frames; ++i) { juce::Graphics g (im); g.addTransform (juce::AffineTransform::scale (2.0f)); c.paintEntireComponent (g, true); }
                std::cout << "   " << name << ": " << juce::String ((juce::Time::getMillisecondCounterHiRes() - t1) / frames, 2) << " ms\n";
            };
            timeOne (e->getDisplay(), "display");
            if (auto* bp = e->getBandPanel()) timeOne (*bp, "band panel");
        }
        check (ms < 16.0 * paintTimeSlack(), "full repaint fits a 60 fps frame");
        if (auto* e = dynamic_cast<StEqEditor*> (ed.get()))
        {
            // the same while music plays: analyser, its threads and the glass over it
            juce::AudioBuffer<float> buf (2, 800);
            juce::MidiBuffer midi;
            juce::Random rng (9);
            for (int k = 0; k < 60; ++k)
            {
                for (int i = 0; i < 800; ++i) { const float v = (rng.nextFloat() - 0.5f) * 0.5f; buf.setSample (0, i, v); buf.setSample (1, i, v); }
                p.processBlock (buf, midi);
                e->getDisplay().advanceFrame (1.0 / 60.0);
            }
            const auto t2 = juce::Time::getMillisecondCounterHiRes();
            for (int i = 0; i < frames; ++i) frame();
            const double live = (juce::Time::getMillisecondCounterHiRes() - t2) / frames;
            std::cout << "   with the analyser running: " << juce::String (live, 2) << " ms\n";
            check (live < 16.0 * paintTimeSlack(), "full repaint with the analyser running fits a 60 fps frame");
        }
    }

    std::cout << checks << " checks, " << (failures == 0 ? juce::String ("ALL PASSED") : juce::String (failures) + " FAILURES") << "\n";
    return failures == 0 ? 0 : 1;
}

//==============================================================================
namespace
{
/** Music-like test signal: pink-ish noise plus a few tones, so the analyser has something to show. */
void fillSignal (juce::AudioBuffer<float>& buf, int64_t& pos, juce::Random& rng, float* lp)
{
    for (int i = 0; i < buf.getNumSamples(); ++i, ++pos)
    {
        const double t = (double) pos / 48000.0;
        float v = 0.0f;
        for (int c = 0; c < 3; ++c) { lp[c] += (0.02f + 0.2f * (float) c) * ((rng.nextFloat() * 2.0f - 1.0f) - lp[c]); v += lp[c] * (0.6f / (float) (c + 1)); }
        v += 0.18f * (float) std::sin (juce::MathConstants<double>::twoPi * 110.0 * t);
        v += 0.06f * (float) std::sin (juce::MathConstants<double>::twoPi * 880.0 * t);
        v += 0.03f * (float) std::sin (juce::MathConstants<double>::twoPi * 3150.0 * t);
        buf.setSample (0, i, v * 0.3f);
        buf.setSample (1, i, v * 0.27f);
    }
}

/** Renders the editor after letting its timers run for a while (needs a running message loop). */
struct Snapshotter : juce::Timer
{
    struct Job { std::function<void()> setup; juce::String name; float scale = 1.0f; std::function<void (StEqEditor&)> afterOpen; std::function<void (StEqEditor&, int tick)> during; juce::Point<int> size {}; };
    StEqProcessor& p;
    juce::File dir;
    std::vector<Job> jobs;
    juce::String only;          // the names that hold this
    size_t index = 0;
    int ticks = 0;
    bool opened = false;
    std::unique_ptr<juce::AudioProcessorEditor> ed;
    juce::Random rng { 5 };
    int64_t pos = 0;
    float lp[3] {};

    std::function<void()> onTick;
    Snapshotter (StEqProcessor& proc, juce::File d) : p (proc), dir (d) {}

    void timerCallback() override
    {
        if (ed == nullptr)
        {
            while (index < jobs.size() && ! jobs[index].name.contains (only)) ++index;
            if (index >= jobs.size()) { stopTimer(); juce::JUCEApplicationBase::quit(); return; }
            if (jobs[index].setup) jobs[index].setup();
            p.applyModeChange();
            for (auto* key : { "scale", "winW", "winH" }) p.uiState.removeProperty (key, nullptr);      // a new window
            ed.reset (p.createEditor());
            if (const auto s = jobs[index].size; ! s.isOrigin()) ed->setSize (s.x, s.y);
            dynamic_cast<StEqEditor*> (ed.get())->setScale (jobs[index].scale);
            ticks = 0;
            opened = false;
        }

        juce::AudioBuffer<float> buf (2, 800);
        juce::MidiBuffer midi;
        fillSignal (buf, pos, rng, lp);
        p.processBlock (buf, midi);
        if (onTick) onTick();

        if (! opened && ticks > 6 && jobs[index].afterOpen)
            if (auto* e = dynamic_cast<StEqEditor*> (ed.get())) { jobs[index].afterOpen (*e); opened = true; }

        if (jobs[index].during)
            if (auto* e = dynamic_cast<StEqEditor*> (ed.get())) jobs[index].during (*e, ticks);

        if (++ticks > 70)
        {
            auto img = ed->createComponentSnapshot (ed->getLocalBounds(), true, 2.0f);
            auto file = dir.getChildFile (jobs[index].name + ".png");
            file.deleteFile();
            juce::FileOutputStream out (file);
            juce::PNGImageFormat().writeImageToStream (img, out);
            std::cout << "wrote " << file.getFullPathName() << "\n";
            if (auto* e = dynamic_cast<StEqEditor*> (ed.get()))
                if (auto* bp = e->getBandPanel(); bp != nullptr && jobs[index].scale == 1.0f)
                {
                    auto crop = ed->createComponentSnapshot (bp->getBounds().expanded (6), true, 4.0f);
                    auto f2 = dir.getChildFile (jobs[index].name + "_island.png");
                    f2.deleteFile();
                    juce::FileOutputStream o2 (f2);
                    juce::PNGImageFormat().writeImageToStream (crop, o2);
                }
            ed.reset();
            ++index;
        }
    }
};

juce::File snapshotDir;
juce::String snapshotsOnly;

struct SnapshotApp : juce::JUCEApplicationBase
{
    std::unique_ptr<StEqProcessor> proc;
    std::vector<std::unique_ptr<StEqProcessor>> extras;
   #if JUCE_MAC
    std::vector<AudioUnit> satUnits;
   #endif
    int64_t extraPos[4] {};
    juce::Random extraRng[4] { juce::Random (11), juce::Random (12), juce::Random (13), juce::Random (14) };
    float extraLp[4][3] {};
    std::unique_ptr<Snapshotter> snap;

    const juce::String getApplicationName() override { return "StEqSnapshots"; }
    const juce::String getApplicationVersion() override { return "1"; }
    bool moreThanOneInstanceAllowed() override { return true; }
    void anotherInstanceStarted (const juce::String&) override {}
    void suspended() override {}
    void resumed() override {}
    void systemRequestedQuit() override { quit(); }
    void unhandledException (const std::exception*, const juce::String&, int) override {}
    void shutdown() override
    {
        snap.reset();
       #if JUCE_MAC
        for (auto au : satUnits) AudioComponentInstanceDispose (au);
        satUnits.clear();
       #endif
        extras.clear();
        proc.reset();
    }

    void initialise (const juce::String&) override
    {
        proc = std::make_unique<StEqProcessor>();
        auto& p = *proc;
        p.setPlayConfigDetails (2, 2, 48000.0, 800);
        p.prepareToPlay (48000.0, 800);
        snapshotDir.createDirectory();

        auto load = [&p] (const juce::String& name)
        {
            for (int i = 0; i < (int) p.presets.getPresets().size(); ++i)
                if (p.presets.getPresets()[(size_t) i].name == name) p.presets.loadPreset (i);
        };
        auto selectBands = [&p] (juce::String sel, int prim)
        {
            p.uiState.setProperty ("selection", sel, nullptr);
            p.uiState.setProperty ("primary", prim, nullptr);
        };

        snap = std::make_unique<Snapshotter> (p, snapshotDir);
        snap->only = snapshotsOnly;
        snap->jobs.push_back ({ [&p, selectBands] { p.presets.loadPreset (0); selectBands ("", -1); }, "01_init" });
        snap->jobs.push_back ({ [load, selectBands] { load ("Vocal Presence"); selectBands ("2", 2); }, "02_vocal_presence" });
        snap->jobs.push_back ({ [load, selectBands] { load ("Vocal De-Harsh"); selectBands ("1", 1); }, "03_dynamic_band" });
        snap->jobs.push_back ({ [load, selectBands] { load ("Mid/Side Width"); selectBands ("0,1", 1); }, "04_mid_side_multi" });
        snap->jobs.push_back ({ [load, selectBands] { load ("Vocal De-Harsh"); selectBands ("1", 1); }, "05_dynamics_popover", 1.0f,
                                [] (StEqEditor& e) { e.openDynamicsPopover(); } });
        snap->jobs.push_back ({ [load, selectBands, &p]
        {
            load ("Vocal De-Harsh");
            p.setBandValue (1, "dyn_trig", 1.0f);
            p.setBandValue (1, "dyn_lo", 2000.0f);
            p.setBandValue (1, "dyn_hi", 6000.0f);
            selectBands ("1", 1);
        }, "05b_dynamics_free_trigger", 1.0f, [] (StEqEditor& e) { e.openDynamicsPopover(); } });
        snap->jobs.push_back ({ [load, selectBands] { load ("Vocal Resonance Tamer"); selectBands ("1", 1); }, "05c_spectral", 1.0f,
                                [] (StEqEditor& e) { e.openDynamicsPopover(); } });
        snap->jobs.push_back ({ [load, selectBands] { load ("Kick Punch"); selectBands ("1", 1); }, "06_small_scale", 0.75f });
        snap->jobs.push_back ({ [&p, selectBands]
        {
            p.presets.loadPreset (0);
            clearBands (p);
            p.addBand (Shape::bell, 120.0f, 6.0f, 1.0f, 3);
            p.addBand (Shape::bell, 900.0f, -9.0f, 0.8f, 8);
            p.addBand (Shape::bell, 5000.0f, 6.0f, 1.0f, 6);
            p.setBandValue (2, "dyn_range", -9.0f);
            selectBands ("1", 1);
        }, "06b_bell_slopes" });
        snap->jobs.push_back ({ [&p, load, selectBands]
        {
            load ("Mastering Air");
            selectBands ("0", 0);
        }, "07_linear_phase" });
        snap->jobs.push_back ({ [&p, selectBands]
        {
            p.presets.loadPreset (0);
            for (int b = 0; b < 12; ++b)
                p.addBand ((Shape) (b % 10), 30.0f * std::pow (1.8f, (float) b), (b % 2 ? 5.0f : -4.0f), 1.2f, 3, (Placement) (b % 5));
            selectBands ("3", 3);
        }, "08_many_bands" });
        snap->jobs.push_back ({ [&p, selectBands]
        {
            p.presets.loadPreset (0);
            p.addBand (Shape::lowCut, 30.0f, 0.0f, 0.71f, 8);
            p.addBand (Shape::highCut, 14000.0f, 0.0f, 2.5f, 3);
            p.addBand (Shape::notch, 2400.0f, 0.0f, 6.0f, 1);
            p.addBand (Shape::flatTilt, 1000.0f, 6.0f, 1.0f);
            auto& r = p.param (ids::gainScale); r.setValueNotifyingHost (r.convertTo0to1 (100.0f));
            selectBands ("1", 1);
        }, "09_cuts_and_tilt", 1.0f, [] (StEqEditor& e) { e.getDisplay().setDisplayRange (3); } });
        snap->jobs.push_back ({ [load, selectBands, &p] { load ("Hum Remover 60 Hz"); p.uiState.setProperty ("piano", true, nullptr); selectBands ("0", 0); }, "11_piano" });
        snap->jobs.push_back ({ [&p, selectBands] { p.uiState.setProperty ("piano", false, nullptr); p.presets.loadPreset (0); selectBands ("", -1); }, "10_eq_match", 1.0f,
                                [] (StEqEditor& e) { e.openMatch(); } });

        // instance list: this instance on "Lead Vocal", plus a bass and a guitar track playing
        auto addExtra = [this] (const char* name, juce::uint32 colour, std::function<void (StEqProcessor&)> setup)
        {
            auto e = std::make_unique<StEqProcessor>();
            e->setPlayConfigDetails (2, 2, 48000.0, 800);
            e->prepareToPlay (48000.0, 800);
            juce::AudioProcessor::TrackProperties tp;
            tp.name = juce::String (name);
            tp.colourARGB = colour;
            e->updateTrackProperties (tp);
            setup (*e);
            extras.push_back (std::move (e));
        };
        snap->jobs.push_back ({ [this, &p, load, selectBands, addExtra]
        {
            load ("Vocal Presence");
            selectBands ("", -1);
            juce::AudioProcessor::TrackProperties tp;
            tp.name = juce::String ("Lead Vocal");
            tp.colourARGB = 0xffe0a030;
            p.updateTrackProperties (tp);
            addExtra ("Bass", 0xff3a7ff0, [] (StEqProcessor& e) { e.addBand (Shape::lowCut, 35.0f, 0.0f, 0.71f, 3); e.addBand (Shape::bell, 90.0f, 4.0f, 1.2f); e.addBand (Shape::highCut, 5000.0f, 0.0f, 0.71f, 3); });
            addExtra ("Guitars", 0xff40c070, [] (StEqProcessor& e) { e.addBand (Shape::lowCut, 110.0f, 0.0f, 0.71f, 3); e.addBand (Shape::bell, 2500.0f, 3.0f, 0.9f); e.addBand (Shape::bell, 400.0f, -3.0f, 1.5f); });
           #if JUCE_MAC
            // ST Sat (the installed AU, another binary) on the vocal and guitar tracks
            for (auto* track : { "Lead Vocal", "Guitars" })
            {
                AudioComponentDescription d {};
                d.componentType = kAudioUnitType_Effect; d.componentSubType = 'Stst'; d.componentManufacturer = 'StAu';
                AudioUnit au = nullptr;
                AudioComponent c = AudioComponentFindNext (nullptr, &d);
                if (c != nullptr && AudioComponentInstanceNew (c, &au) == noErr)
                {
                    CFStringRef n = juce::String (track).toCFString();
                    AudioUnitSetProperty (au, kAudioUnitProperty_ContextName, kAudioUnitScope_Global, 0, &n, sizeof (n));
                    CFRelease (n);
                    satUnits.push_back (au);
                }
            }
           #endif
            st::InstanceRegistry::get().flush();
            snap->onTick = [this]
            {
                // the other tracks play too (their spectra and collisions show in the list)
                for (size_t i = 0; i < extras.size(); ++i)
                {
                    juce::AudioBuffer<float> b (2, 800);
                    juce::MidiBuffer m;
                    fillSignal (b, extraPos[i], extraRng[i], extraLp[i]);
                    extras[i]->processBlock (b, m);
                }
            };
        }, "12_instances", 1.0f, [this] (StEqEditor& e)
        {
            e.openInstances();
            if (auto* w = e.getMultiView(); w != nullptr && ! extras.empty())
            {
                w->openCard (extras[0]->getInstanceUid(), false);
                for (int i = 0; i < 40; ++i) w->tick (0.02);
            }
        } });
        snap->jobs.push_back ({ [] {}, "13_output", 1.0f, [] (StEqEditor& e) { e.openOutput(); } });
        snap->jobs.push_back ({ [&p, selectBands] { p.presets.loadPreset (0); const int b = p.addBand (Shape::highCut, 21500.0f, 0.0f, 1.0f, 3); selectBands (juce::String (b), b); },
                                "15_high_cut_near_nyquist" });
        snap->jobs.push_back ({ [load, selectBands] { load ("Vocal Presence"); selectBands ("", -1); }, "14_param_display", 1.0f, [] (StEqEditor& e)
        {
            auto& d = e.getDisplay();
            MouseSim m { d, {} };
            d.mouseMove (m.ev (d.dotPosition (2), {}));
            d.mouseMove (m.ev (d.getReadoutPart (2, "gain").getCentre(), {}));
        } });
        auto deep = [&p, load, selectBands] (int view)
        {
            p.uiState.setProperty ("camYaw", (double) EqDisplay::defaultYaw, nullptr);
            p.uiState.setProperty ("camPitch", (double) EqDisplay::defaultPitch, nullptr);
            load ("Vocal Presence");
            setParam (p, ids::mode3d, 1.0f);
            const float depths[] = { 0.0f, 35.0f, 80.0f, 55.0f, 20.0f, 65.0f };
            for (int k = 0; k < kMaxBands; ++k)
                if (p.getBand (k).used) setParam (p, ids::band (k, "depth"), depths[k % 6]);
            p.uiState.setProperty ("view3d", view, nullptr);
            p.uiState.setProperty ("autoRange", true, nullptr);
            selectBands ("2", 2);
        };
        snap->jobs.push_back ({ [deep] { deep (0); }, "16_3d_view" });
        snap->jobs.push_back ({ [deep] { deep (0); }, "16b_3d_orbited", 1.0f, [] (StEqEditor& e)
        {
            e.getDisplay().setCameraAngles (-0.45f, 0.95f);
            MouseSim m { e.getDisplay(), {} };
            e.getDisplay().mouseMove (m.ev (e.getDisplay().getGizmoCentre(), {}));
        } });
        snap->jobs.push_back ({ [deep] { deep (1); }, "17_top_view" });
        snap->jobs.push_back ({ [deep] { deep (2); }, "18_3d_mode_front" });
        snap->jobs.push_back ({ [&p] { setParam (p, ids::mode3d, 0.0f); p.uiState.setProperty ("view3d", 0, nullptr); }, "19_3d_off" });

        // the island's frequency scale in each of its views, driven like a user would
        auto scaleJob = [load, selectBands, &p] (bool notes)
        {
            return [load, selectBands, &p, notes]
            {
                load ("Vocal De-Harsh");
                selectBands ("1", 1);
                p.uiState.setProperty ("dynExpanded", false, nullptr);
                p.uiState.setProperty ("piano", notes, nullptr);
            };
        };
        auto dragScale = [] (float pixelsPerTick)
        {
            return [pixelsPerTick] (StEqEditor& e, int tick)
            {
                if (e.getBandPanel() == nullptr) return;
                auto& s = e.getBandPanel()->getScale();
                s.setPreference (st::FrequencyScale::Preference::automatic);
                s.setSettleOnPeaks (true);
                MouseSim m { s, {} };
                const auto at = s.getMarkerPosition().translated (-60.0f, 16.0f);
                const juce::ModifierKeys lb (juce::ModifierKeys::leftButtonModifier);
                if (tick == 12) s.mouseDown (m.ev (at, lb));
                if (tick > 12) s.mouseDrag (m.ev (at.translated (pixelsPerTick * (float) ((tick / 12) % 2 == 0 ? tick % 12 : 12 - tick % 12), 0.0f), lb, 1, true));
            };
        };
        snap->jobs.push_back ({ scaleJob (false), "20_scale_fine", 1.0f, {}, dragScale (0.35f) });
        snap->jobs.push_back ({ scaleJob (false), "21_scale_spectrum", 1.0f, {}, dragScale (5.0f) });
        snap->jobs.push_back ({ scaleJob (true), "22_scale_notes_sweep", 1.0f, {}, dragScale (5.0f) });
        snap->jobs.push_back ({ scaleJob (false), "23_scale_listen", 1.0f, {}, [] (StEqEditor& e, int tick) { if (tick == 10 && e.getBandPanel() != nullptr) e.getBandPanel()->setListening (true); } });
        snap->jobs.push_back ({ scaleJob (false), "24_scale_dynamics", 1.0f, {}, [] (StEqEditor& e, int) { if (e.getBandPanel() != nullptr) e.getBandPanel()->getScale().edited (st::FrequencyScale::Edit::dynamics); } });
        // the small box: of a dynamic band, held while the pointer is in it, and with the island close below
        auto dynamicBands = [&p, selectBands] (float gain, juce::String selected)
        {
            return [&p, selectBands, gain, selected]
            {
                p.uiState.setProperty ("piano", false, nullptr);
                p.uiState.setProperty ("dynExpanded", true, nullptr);
                p.presets.loadPreset (0);
                clearBands (p);
                for (int b = 0; b < 3; ++b) p.addBand (Shape::bell, 200.0f * std::pow (5.0f, (float) b), gain - 2.0f * (float) b, 1.0f);
                for (int b = 0; b < 3; ++b) p.setBandValue (b, "dyn_range", -1.0f - 2.0f * (float) b);
                p.setBandValue (1, "dyn_auto", 0.0f);
                selectBands (selected, 1);
            };
        };
        auto pointAt = [] (const char* part)
        {
            return [part] (StEqEditor& e, int tick)
            {
                auto& d = e.getDisplay();
                MouseSim m { d, {} };
                if (tick == 12) d.mouseMove (m.ev (d.dotPosition (1), {}));
                if (tick == 30) d.mouseMove (m.ev (d.getReadoutPart (1, part).getCentre(), {}));
            };
        };
        snap->jobs.push_back ({ dynamicBands (3.0f, "1"), "25_box_dynamic", 1.0f, {}, pointAt ("threshold") });
        snap->jobs.push_back ({ dynamicBands (-3.0f, "0,1,2"), "26_box_group_low", 1.0f, {}, pointAt ("range") });
        snap->jobs.push_back ({ dynamicBands (3.0f, "1"), "27_threshold_value", 1.0f, {}, [] (StEqEditor& e, int tick)
        {
            if (tick != 30 || e.getBandPanel() == nullptr) return;
            auto& meter = e.getBandPanel()->getThresholdMeter();
            MouseSim { meter, {} }.c.mouseDown (MouseSim { meter, {} }.ev (meter.getLocalBounds().getCentre().toFloat(), juce::ModifierKeys (juce::ModifierKeys::leftButtonModifier)));
        } });

        // window sizes: the one of before, the smallest and a large one, with what opens over the display; and the interface sizes
        const juce::Point<int> before (StEqEditor::designWidth, StEqEditor::designHeight), least (StEqEditor::windowSize.minWidth, StEqEditor::windowSize.minHeight), large (1900, 1150);
        for (auto [name, size] : { std::pair { "before", before }, std::pair { "smallest", least }, std::pair { "large", large } })
        {
            snap->jobs.push_back ({ dynamicBands (3.0f, "1"), juce::String ("30_") + name, 1.0f, {}, pointAt ("gain"), size });
            snap->jobs.push_back ({ dynamicBands (3.0f, ""), juce::String ("31_") + name + "_match", 1.0f, [] (StEqEditor& e) { e.openMatch(); e.openOutput(); }, {}, size });
        }
        snap->jobs.push_back ({ [&p, selectBands]
        {
            p.presets.loadPreset (0);
            p.addBand (Shape::bell, 400.0f, 9.0f, 1.0f, 8);
            p.addBand (Shape::notch, 2000.0f, 0.0f, 20.0f);
            p.addBand (Shape::highCut, 9000.0f, 0.0f, 4.0f, 8);
            p.setBandSlope (0, 8);
            selectBands ("", -1);
        }, "32_largest_steep", 1.0f, {}, {}, { StEqEditor::windowSize.maxWidth, StEqEditor::windowSize.maxHeight } });
        for (float scale : { 0.75f, 1.5f })
            snap->jobs.push_back ({ dynamicBands (3.0f, "0,1,2"), "33_interface_" + juce::String (juce::roundToInt (scale * 100.0f)), scale, {}, pointAt ("gain") });
        // the tone's page: untouched, static and following, on a regular and a spectral band, several bands, small windows
        struct Tone { const char* name; float transient, sustain; Saturation saturation; bool dynamic, spectral, deep; float scale; juce::Point<int> size; };
        for (const auto& t : { Tone { "34_tone_empty", 0.0f, 0.0f, Saturation::off, false, false, true, 1.0f, {} },
                               Tone { "34b_tone", 45.0f, -30.0f, Saturation::tape, false, false, true, 1.0f, {} },
                               Tone { "34c_tone_dynamic", 45.0f, -30.0f, Saturation::solidState, true, false, true, 1.0f, {} },
                               Tone { "34d_tone_spectral_2d", 0.0f, 60.0f, Saturation::tube, true, true, false, 1.0f, {} },
                               Tone { "34e_tone_smallest", 45.0f, -30.0f, Saturation::diode, true, false, true, 1.0f, least },
                               Tone { "34f_tone_large", 45.0f, -30.0f, Saturation::solidState, false, false, true, 1.0f, large },
                               Tone { "34g_tone_75", 45.0f, -30.0f, Saturation::solidState, true, false, true, 0.75f, {} } })
            snap->jobs.push_back ({ [&p, dynamicBands, t]
            {
                dynamicBands (3.0f, t.spectral ? "0,1,2" : "1")();
                setParam (p, ids::mode3d, t.deep ? 1.0f : 0.0f);
                p.uiState.setProperty ("view3d", (int) EqDisplay::View::front, nullptr);
                p.setBandValue (1, "dyn_range", t.spectral ? -3.0f : 0.0f);
                p.setBandValue (1, "spectral", t.spectral ? 1.0f : 0.0f);
                for (int b : { 1, 2 })
                {
                    p.setBandValue (b, "trans", t.transient);
                    p.setBandValue (b, "sus", t.sustain);
                    p.setBandValue (b, "sat", (float) (int) t.saturation);
                    p.setBandValue (b, "tone_dyn", t.dynamic ? 1.0f : 0.0f);
                }
            }, t.name, t.scale, [] (StEqEditor& e) { e.getBandPanel()->setSection (BandPanel::Section::tone); }, {}, t.size });
        snap->jobs.push_back ({ [&p, load, selectBands] { load ("Vocal Spectral Warmth"); setParam (p, ids::mode3d, 1.0f); selectBands ("2", 2); }, "35_tone_preset", 1.0f,
                                [] (StEqEditor& e) { e.getBandPanel()->setSection (BandPanel::Section::tone); } });
        snap->jobs.push_back ({ [&p] { p.uiState.setProperty ("piano", false, nullptr); }, "99_end" });
        snap->startTimerHz (60);
    }
};

juce::JUCEApplicationBase* createSnapshotApp() { return new SnapshotApp(); }
}

int runVideoRender (int argc, char** argv);   // VideoRender.cpp

/** --load: processor time with the window closed and open, silent and playing (what a DAW's meter shows). */
static int runLoad (const juce::StringArray& args)
{
    juce::ScopedJuceInitialiser_GUI gui;
    auto pOwner = std::make_unique<StEqProcessor>();
    auto& p = *pOwner;
    p.setPlayConfigDetails (2, 2, 48000.0, 512);
    p.prepareToPlay (48000.0, 512);
    st::LoadTest load (p);
    if (args.contains ("--seconds")) load.measureSeconds = args[args.indexOf ("--seconds") + 1].getDoubleValue();
    if (args.contains ("--size"))      // --size 1200x730: the content at 100 %
    {
        const auto size = args[args.indexOf ("--size") + 1];
        p.uiState.setProperty ("winW", size.upToFirstOccurrenceOf ("x", false, false).getIntValue(), nullptr);
        p.uiState.setProperty ("winH", size.fromFirstOccurrenceOf ("x", false, false).getIntValue(), nullptr);
    }
    if (args.contains ("--scale")) load.windowScale = args[args.indexOf ("--scale") + 1].getFloatValue();

    auto view = [&p] (EqDisplay::View v)
    {
        setParam (p, ids::mode3d, 1.0f);
        p.uiState.setProperty ("view3d", (int) v, nullptr);
    };
    auto select = [&p] (int b)
    {
        p.uiState.setProperty ("selection", b < 0 ? juce::String() : juce::String (b), nullptr);
        p.uiState.setProperty ("primary", b, nullptr);
        p.uiState.setProperty ("dynExpanded", false, nullptr);
    };

    // parts, to look at one alone: --only closed,open,bands,selected,views
    const auto only = juce::StringArray::fromTokens (args.contains ("--only") ? args[args.indexOf ("--only") + 1] : juce::String(), ",", "");
    auto part = [&only] (const char* name) { return only.isEmpty() || only.contains (name); };
    const bool silence = ! args.contains ("--playing");   // --playing: leave out the silent ones (they wait for the picture to settle)
    auto addBands = [&p] { for (int b = 0; b < 6; ++b) p.addBand (b == 0 ? Shape::lowCut : b == 5 ? Shape::highShelf : Shape::bell, 40.0f * std::pow (2.7f, (float) b), (b % 2 ? 4.0f : -3.0f), 1.0f, 2); };

    std::cout << "Load, percent of one core" << std::endl;
    view (EqDisplay::View::front);
    select (-1);
    if (part ("closed")) load.run ("no bands, window closed, playing", false, true);
    if (part ("open"))
    {
        load.run ("no bands, window open, playing", true, true);
        if (silence) load.run ("no bands, window open, silent", true, false);
        load.close();
    }
    addBands();
    if (part ("closed")) load.run ("6 bands, window closed, playing", false, true);
    if (part ("bands"))
    {
        load.run ("6 bands, window open, playing", true, true);
        if (silence) load.run ("6 bands, window open, silent", true, false);
        load.close();
    }
    select (2);
    if (part ("selected"))
    {
        load.run ("6 bands, one selected, playing", true, true);
        if (silence) load.run ("6 bands, one selected, silent", true, false);
        load.close();
    }
    setParam (p, ids::band (2, "dyn_range"), -6.0f);
    setParam (p, ids::band (3, "dyn_range"), -6.0f);
    if (part ("selected")) load.run ("6 bands (2 dynamic), one selected, playing", true, true);
    load.close();
    for (auto [v, name] : { std::pair { EqDisplay::View::threeD, "3D view" }, std::pair { EqDisplay::View::top, "Top view" } })
        if (part ("views"))
        {
            view (v);
            load.run (juce::String (name) + ", one selected, playing", true, true);
            load.close();
        }
    return 0;
}

int main (int argc, char** argv)
{
    juce::StringArray args (argv + 1, argc - 1);
    if (args.contains ("--video"))
        return runVideoRender (argc, argv);
    if (args.contains ("--load"))
        return runLoad (args);
    if (args.contains ("--state-compat"))
    {
        juce::ScopedJuceInitialiser_GUI gui;
        return runStateCompat (checks) == 0 ? 0 : 1;
    }
    if (args.contains ("--snapshot"))
    {
        snapshotDir = juce::File (args[args.indexOf ("--snapshot") + 1]);
        if (args.contains ("--only")) snapshotsOnly = args[args.indexOf ("--only") + 1];
        juce::JUCEApplicationBase::createInstance = &createSnapshotApp;
        return st::runTestApp (argc, argv);
    }
    return runTests (juce::StringArray::fromTokens (args.contains ("--only") ? args[args.indexOf ("--only") + 1] : juce::String(), ",", ""));
}
