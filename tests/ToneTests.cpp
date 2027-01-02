// The bands' tone (Source/dsp/Tone.*): transient, sustain, saturation, and how they follow a band's dynamics, regular and spectral.
#include "PluginProcessor.h"
#include <thread>

using namespace steq;

namespace
{
int failures = 0, checks = 0;
void check (bool ok, const juce::String& what)
{
    ++checks;
    if (! ok) { ++failures; std::cout << "FAIL: " << what << "\n"; }
}
double toDb (double m) { return 20.0 * std::log10 (std::max (1.0e-12, m)); }
juce::String num (double v, int decimals = 1) { return juce::String (v, decimals); }

using Sound = std::array<std::vector<float>, 2>;

struct Plugin
{
    std::unique_ptr<StEqProcessor> p = std::make_unique<StEqProcessor>();
    double fs;

    explicit Plugin (double rate = 48000.0, int channels = 2) : fs (rate)
    {
        p->setPlayConfigDetails (channels, channels, fs, 512);
        p->prepareToPlay (fs, 512);
    }
    void set (const juce::String& id, float plain) { auto& q = p->param (id); q.setValueNotifyingHost (q.convertTo0to1 (plain)); }
    void band (int b, const char* suffix, float plain) { set (ids::band (b, suffix), plain); }
    void mode (ProcMode m, int res = 0) { set (ids::mode, (float) (int) m); set (ids::resolution, (float) res); }
    int add (Shape shape, float hz, float gain = 0.0f, float q = 1.0f, Placement place = Placement::stereo) { return p->addBand (shape, hz, gain, q, 1, place); }

    /** From a standing start; the output is moved back by the latency the plug-in reports. */
    Sound play (const Sound& in, int block = 512, const std::function<void (int pos)>& each = {})
    {
        p->applyModeChange();
        p->refreshFirNow();
        juce::MidiBuffer midi;
        juce::AudioBuffer<float> buf (p->getMainBusNumOutputChannels(), block);
        for (int done = 0; done < (int) (0.05 * fs); done += block) { buf.clear(); p->processBlock (buf, midi); }
        p->getEngine().reset();
        const int n = (int) in[0].size(), late = p->getLatencySamples(), nc = buf.getNumChannels();
        Sound out { std::vector<float> ((size_t) n), std::vector<float> ((size_t) n) };
        for (int pos = 0; pos < n + late; pos += block)
        {
            if (each) each (pos);
            buf.clear();
            for (int c = 0; c < nc; ++c)
                for (int i = 0; i < block && pos + i < n; ++i) buf.setSample (c, i, in[(size_t) c][(size_t) (pos + i)]);
            p->processBlock (buf, midi);
            for (int c = 0; c < nc; ++c)
                for (int i = 0; i < block; ++i)
                    if (const int at = pos + i - late; at >= 0 && at < n) out[(size_t) c][(size_t) at] = buf.getSample (c, i);
        }
        return out;
    }
};

//==============================================================================
/** Music in miniature, all at -6 dBFS peak: drums, a bass line, a voice-like line, chords, and everything together. */
std::vector<float> music (const juce::String& what, double fs, double seconds = 4.0)
{
    const int n = (int) (seconds * fs);
    std::vector<float> x ((size_t) n);
    juce::Random rng (5);
    const double tau = juce::MathConstants<double>::twoPi;
    if (what == "drums" || what == "mix")
    {
        double phase = 0.0;
        float low = 0.0f, high = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            const double t = i / fs, beat = std::fmod (t, 0.5), off = std::fmod (t + 0.5, 1.0), tick = std::fmod (t, 0.125);
            phase += tau * (48.0 + 130.0 * std::exp (-beat / 0.03)) / fs;
            const float noise = rng.nextFloat() * 2.0f - 1.0f;
            low += 0.35f * (noise - low);
            high = noise - low;
            x[(size_t) i] += (float) (0.9 * std::exp (-beat / 0.13) * std::sin (phase)
                                      + 0.5 * std::exp (-off / 0.09) * (low + 0.6 * std::sin (tau * 190.0 * off)) + 0.12 * std::exp (-tick / 0.03) * high);
        }
    }
    if (what == "bass" || what == "mix")
    {
        const double notes[] = { 41.2, 55.0, 49.0, 61.7 };
        for (int i = 0; i < n; ++i)
        {
            const double t = i / fs, in = std::fmod (t, 0.5), hz = notes[(int) (t / 0.5) % 4], env = std::min (1.0, in / 0.004) * std::exp (-in / 0.35);
            for (int h = 1; h <= 12; ++h) x[(size_t) i] += (float) (0.4 * env * std::exp (-in * h / 0.8) / h * std::sin (tau * hz * h * t));
        }
    }
    if (what == "voice" || what == "mix")
        for (int i = 0; i < n; ++i)
        {
            const double t = i / fs, syllable = std::fmod (t, 0.33), env = std::min (1.0, syllable / 0.03) * (syllable < 0.26 ? 1.0 : std::max (0.0, (0.33 - syllable) / 0.07));
            const double hz = 180.0 * std::pow (2.0, ((int) (t / 0.33) * 5 % 7) / 12.0), vibrato = 0.02 * std::sin (tau * 5.0 * t);
            for (int h = 1; h * hz < 9000.0 && h * hz < 0.45 * fs; ++h)
            {
                const double f = h * hz, formant = std::exp (-std::pow ((f - 600.0) / 250.0, 2.0)) + 0.6 * std::exp (-std::pow ((f - 1500.0) / 300.0, 2.0)) + 0.35 * std::exp (-std::pow ((f - 3000.0) / 500.0, 2.0)) + 0.05;
                x[(size_t) i] += (float) (0.25 * env * formant * std::sin (tau * f * t + h * vibrato));
            }
        }
    if (what == "chords" || what == "mix")
        for (int i = 0; i < n; ++i)
        {
            const double t = i / fs;
            for (double hz : { 220.0, 277.2, 329.6, 415.3 })
                for (int h = 1; h <= 6; ++h) x[(size_t) i] += (float) (0.05 / h * std::sin (tau * hz * h * t + hz));
        }
    float top = 0.0f;
    for (float v : x) top = std::max (top, std::abs (v));
    for (float& v : x) v *= 0.5f / top;
    return x;
}
Sound stereo (std::vector<float> x) { return { x, x }; }

double rms (const std::vector<float>& x, size_t from = 0)
{
    double s = 0.0;
    for (size_t i = from; i < x.size(); ++i) s += (double) x[i] * x[i];
    return std::sqrt (s / (double) (x.size() - from));
}
std::vector<float> minus (std::vector<float> a, const std::vector<float>& b) { for (size_t i = 0; i < a.size(); ++i) a[i] -= b[i]; return a; }
double peak (const std::vector<float>& x) { double m = 0.0; for (float v : x) m = std::max (m, (double) std::abs (v)); return m; }

//==============================================================================
const std::array<ProcMode, 3> kModes { ProcMode::zeroLatency, ProcMode::naturalPhase, ProcMode::linearPhase };
const std::array<Saturation, 4> kFlavours { Saturation::solidState, Saturation::tube, Saturation::tape, Saturation::diode };
juce::String name (ProcMode m) { return modeNames[(int) m]; }
juce::String name (Saturation s) { return saturationNames[(int) s]; }

Sound sine (double hz, double level, double fs, double seconds)
{
    std::vector<float> x ((size_t) (seconds * fs));
    for (size_t i = 0; i < x.size(); ++i) x[i] = (float) (level * std::sin (juce::MathConstants<double>::twoPi * hz * (double) i / fs));
    return stereo (x);
}
Sound plus (Sound a, const Sound& b) { for (size_t c = 0; c < 2; ++c) for (size_t i = 0; i < a[c].size(); ++i) a[c][i] += b[c][i]; return a; }

/** Level (amplitude) of a tone over the last `seconds`, Hann windowed. */
double toneLevel (const std::vector<float>& x, double hz, double fs, double seconds = 0.5)
{
    const size_t n = (size_t) (seconds * fs), from = x.size() - n;
    std::complex<double> s;
    double window = 0.0;
    for (size_t i = 0; i < n; ++i)
    {
        const double w = 0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * (double) i / (double) n);
        s += w * x[from + i] * std::polar (1.0, -juce::MathConstants<double>::twoPi * hz * (double) i / fs);
        window += w;
    }
    return 2.0 * std::abs (s) / window;
}
double apart (const Sound& a, const Sound& b, size_t from = 0)
{
    double m = 0.0;
    for (size_t c = 0; c < 2; ++c)
        for (size_t i = from; i < a[c].size(); ++i) m = std::max (m, (double) std::abs (a[c][i] - b[c][i]));
    return m;
}
double mean (const std::vector<float>& x) { double s = 0.0; for (float v : x) s += v; return s / (double) x.size(); }
}

//==============================================================================
/** Without tone everything is as it was; what the settings say then doesn't matter. */
static void testNeutral()
{
    std::cout << "Tone: neutral\n";
    const auto in = stereo (music ("mix", 48000.0, 1.5));
    for (auto mode : kModes)
        for (bool spectral : { false, true })
        {
            auto bands = [&] (Plugin& a)
            {
                a.mode (mode);
                a.add (Shape::bell, 300.0f, 4.0f);
                a.add (Shape::highShelf, 5000.0f, -3.0f, 0.7f);
                a.add (Shape::bell, 2500.0f, 0.0f, 0.7f);
                a.band (2, "dyn_range", -9.0f);
                a.band (2, "spectral", spectral ? 1.0f : 0.0f);
            };
            Plugin a, b;
            bands (a);
            bands (b);
            for (int k = 0; k < 3; ++k) { b.band (k, "sat_drive", 90.0f); b.band (k, "tone_dyn", 1.0f); }
            check (a.p->getBand (1).tone.drive < 0.5f && ! b.p->getBand (1).hasTone() && ! b.p->getBand (2).followsDynamics(), "neutral bands have no tone");
            const auto x = a.play (in), y = b.play (in);
            const double d = apart (x, y);
            // (a Mac's FFT rounds the last bit by where in memory it works)
            check (mode == ProcMode::zeroLatency && ! spectral ? juce::exactlyEqual (d, 0.0) : d < 1.0e-6, name (mode) + (spectral ? ", spectral" : "") + ": bands without tone are untouched (" + juce::String (d, 9) + ")");

            // tone of a band that is off, or whose shape has no part of its own, and tone that was on and is off again
            Plugin c;
            bands (c);
            const int off = c.add (Shape::bell, 800.0f), cut = c.add (Shape::lowCut, 20.0f);
            for (int k : { off, cut }) { c.band (k, "trans", 100.0f); c.band (k, "sus", -50.0f); }
            c.band (off, "bypass", 1.0f);
            Plugin e;
            bands (e);
            e.p->addBand (Shape::bell, 800.0f, 0.0f, 1.0f);
            e.add (Shape::lowCut, 20.0f);
            check (apart (c.play (in), e.play (in)) < 1.0e-6, name (mode) + ": no tone from a bypassed band or a cut");
        }
}

/** The latency the plug-in reports is the one it has, its bypass the same, and the drive never moves it. */
static void testToneLatency()
{
    std::cout << "Tone: latency and bypass\n";
    for (double fs : { 44100.0, 48000.0, 96000.0, 192000.0 })
        for (auto mode : kModes)
            for (bool spectral : { false, true })
            {
                const auto what = juce::String (fs / 1000.0) + " kHz, " + name (mode) + (spectral ? ", spectral" : "");
                Plugin a (fs);
                a.mode (mode);
                a.add (Shape::bell, 3000.0f, 0.0f, 0.7f);
                if (spectral) { a.band (0, "spectral", 1.0f); a.band (0, "dyn_range", -0.1f); a.band (0, "dyn_auto", 0.0f); a.band (0, "dyn_thresh", 0.0f); }
                a.p->applyModeChange();
                const int before = a.p->getLatencySamples();
                a.band (0, "sat", (float) (int) Saturation::tube);
                a.p->applyModeChange();
                const int late = a.p->getLatencySamples(), more = late - before, index = ToneStage::factorIndexFor (mode, fs);
                check (late == a.p->getEngine().getLatencySamples() && (index == 0 ? more == 0 : more > 20 && more < 100), what + ": " + juce::String (more) + " samples more");
                if (! spectral) std::cout << "  " << what << ": saturation adds " << more << " samples (" << (1 << index) << "x)\n";
                for (float drive : { 0.0f, 100.0f }) { a.band (0, "sat_drive", drive); a.p->applyModeChange(); check (a.p->getLatencySamples() == late, what + ": the drive doesn't change the latency"); }

                // quiet: the click comes out where the report says, as it went in. loud: what is added belongs to it
                Sound click { std::vector<float> ((size_t) (0.25 * fs)), {} };
                const size_t at = (size_t) (0.1 * fs);
                click[0][at] = 0.001f;
                click[1] = click[0];
                a.band (0, "sat_drive", 40.0f);
                auto out = a.play (click);
                check (apart (out, click) < 2.0e-5, what + ": a quiet click comes back as it was, in time (" + juce::String (apart (out, click) * 1000.0, 4) + ")");
                for (auto& ch : click) ch[at] = 1.0f;
                a.band (0, "sat_drive", 90.0f);
                out = a.play (click);
                const auto added = minus (out[0], click[0]);
                const auto top = std::max_element (added.begin(), added.end(), [] (float x, float y) { return std::abs (x) < std::abs (y); });
                const int off = (int) (top - added.begin()) - (int) at;
                check (peak (added) > 0.01 && std::abs (off) <= (int) std::ceil (fs / 12000.0), what + ": what a saturation adds is in time (" + juce::String (off) + " samples, " + num (toDb (peak (added))) + " dB)");

                // bypass: the input, as late as reported, to the last bit
                a.set (ids::bypass, 1.0f);
                const auto in = stereo (music ("drums", fs, 0.3));
                const auto through = a.play (in);
                check (juce::exactlyEqual (apart (through, in), 0.0), what + ": bypass is the delayed input (" + juce::String (apart (through, in), 9) + ")");
            }
}

/** Each placement changes its part only, also in a mono instance. */
static void testTonePlacement()
{
    std::cout << "Tone: placement\n";
    Sound in { music ("drums", 48000.0, 1.5), music ("voice", 48000.0, 1.5) };
    auto ms = [] (const Sound& x) { Sound y = x; for (size_t i = 0; i < x[0].size(); ++i) { y[0][i] = 0.5f * (x[0][i] + x[1][i]); y[1][i] = 0.5f * (x[0][i] - x[1][i]); } return y; };
    for (bool saturate : { false, true })
        for (auto place : { Placement::stereo, Placement::left, Placement::right, Placement::mid, Placement::side })
        {
            Plugin a;
            a.mode (saturate ? ProcMode::naturalPhase : ProcMode::zeroLatency);
            a.add (Shape::bell, 700.0f, 0.0f, 0.5f, place);
            if (saturate) { a.band (0, "sat", 2.0f); a.band (0, "sat_drive", 80.0f); }
            else          { a.band (0, "trans", 100.0f); a.band (0, "sus", -100.0f); }
            const auto out = a.play (in);
            const bool sides = place == Placement::mid || place == Placement::side;
            const auto x = sides ? ms (in) : in, y = sides ? ms (out) : out;
            const double first = rms (minus (y[0], x[0])), second = rms (minus (y[1], x[1]));
            const bool one = place != Placement::right && place != Placement::side, two = place != Placement::left && place != Placement::mid;
            check ((one ? first > 1.0e-3 : first < 1.0e-6) && (two ? second > 1.0e-3 : second < 1.0e-6),
                   juce::String (saturate ? "saturation" : "transient") + " on " + placementNames[(int) place] + " (" + juce::String (first, 7) + " / " + juce::String (second, 7) + ")");
        }
    const Sound one { in[0], in[0] };
    for (auto place : { Placement::stereo, Placement::mid, Placement::side })
    {
        Plugin a (48000.0, 1);
        a.add (Shape::bell, 700.0f, 0.0f, 0.5f, place);
        a.band (0, "sat", 2.0f);
        a.band (0, "sat_drive", 80.0f);
        a.band (0, "trans", 100.0f);
        const double d = rms (minus (a.play (one)[0], one[0]));
        check (place == Placement::side ? d < 1.0e-7 : d > 1.0e-3, "a mono instance, " + placementNames[(int) place] + " (" + juce::String (d, 7) + ")");
    }
}

/** Harmonics of its own for each flavour, the level kept, no direct current, little folded back, nothing outside the band. */
static void testSaturation()
{
    std::cout << "Tone: saturation\n";
    const double fs = 48000.0;
    std::array<std::array<double, 2>, 4> harmonics {};
    for (size_t f = 0; f < kFlavours.size(); ++f)
    {
        auto with = [&] (ProcMode mode, float drive, double rate = 48000.0)
        {
            Plugin a (rate);
            a.mode (mode);
            a.add (Shape::bell, 500.0f, 0.0f, 0.7f);
            a.band (0, "sat", (float) (int) kFlavours[f]);
            a.band (0, "sat_drive", drive);
            return a;
        };
        // the balance of second and third at a moderate drive
        {
            auto a = with (ProcMode::naturalPhase, 35.0f);
            const auto y = a.play (sine (500.0, 0.1, fs, 1.5))[0];
            const double one = toneLevel (y, 500.0, fs);
            harmonics[f] = { toDb (toneLevel (y, 1000.0, fs) / one), toDb (toneLevel (y, 1500.0, fs) / one) };
            std::cout << "  " << name (kFlavours[f]).paddedRight (' ', 12) << " second " << num (harmonics[f][0]) << " dB, third " << num (harmonics[f][1]) << " dB";
            check (std::max (harmonics[f][0], harmonics[f][1]) > -40.0, name (kFlavours[f]) + ": harmonics in the band");
            check (std::abs (mean (std::vector<float> (y.end() - 24000, y.end()))) < 1.0e-4, name (kFlavours[f]) + ": no direct current");
            // quiet sound stays as it is; far outside the band, too
            const auto soft = sine (500.0, 0.0005, fs, 0.5), far = sine (8000.0, 0.1, fs, 1.0);
            check (toDb (rms (minus (a.play (soft)[0], soft[0])) / rms (soft[0])) < -40.0, name (kFlavours[f]) + ": quiet sound stays as it is");
            const auto z = a.play (far)[0];
            check (toDb (rms (minus (z, far[0])) / rms (far[0])) < -30.0, name (kFlavours[f]) + ": four octaves above nothing happens (" + num (toDb (rms (minus (z, far[0])) / rms (far[0]))) + " dB)");
        }
        // the level over music and drives; 0 % is nothing at all
        {
            double most = 0.0, folded = -200.0;
            for (auto* what : { "drums", "bass", "voice", "mix" })
            {
                const auto in = stereo (music (what, fs, 2.0));
                auto none = with (ProcMode::naturalPhase, 0.0f);
                check (apart (none.play (in), in) < 1.0e-7, name (kFlavours[f]) + ", " + what + ": drive 0 % is nothing");
                Plugin bare;
                bare.mode (ProcMode::naturalPhase);
                bare.add (Shape::bell, 500.0f, 0.0f, 0.7f);
                bare.p->soloBand = 0;
                const double region = rms (bare.play (in)[0]);
                for (float drive : { 20.0f, 40.0f, 70.0f, 100.0f })
                {
                    auto a = with (ProcMode::naturalPhase, drive);
                    a.p->soloBand = 0;
                    const double change = toDb (rms (a.play (in)[0]) / region);
                    most = std::abs (change) > std::abs (most) ? change : most;
                }
            }
            std::cout << ", level over music " << num (most, 2) << " dB at most";
            check (std::abs (most) < 1.6, name (kFlavours[f]) + ": the level stays (" + num (most, 2) + " dB)");

            // what folds back: a high tone driven hard; 48 kHz with no oversampling is the worst there is
            struct Case { ProcMode mode; double rate, top, level; float drive; double limit; };
            for (auto c : { Case { ProcMode::zeroLatency, 48000.0, 3100.0, 0.25, 40.0f, -42.0 }, Case { ProcMode::zeroLatency, 48000.0, 7100.0, 0.5, 50.0f, -25.0 },
                            Case { ProcMode::naturalPhase, 48000.0, 7100.0, 0.5, 50.0f, -60.0 }, Case { ProcMode::linearPhase, 96000.0, 7100.0, 0.5, 50.0f, -60.0 },
                            Case { ProcMode::zeroLatency, 192000.0, 7100.0, 0.5, 50.0f, -60.0 } })
            {
                folded = -200.0;
                for (double hz : { 3100.0, 7100.0 })
                {
                    if (hz > c.top) continue;
                    auto a = with (c.mode, c.drive, c.rate);
                    a.band (0, "freq", (float) hz);
                    const auto y = a.play (sine (hz, c.level, c.rate, 1.0))[0];
                    const double one = toneLevel (y, hz, c.rate);
                    for (int h = 2; h < 60; ++h)
                    {
                        double at = std::fmod (h * hz, c.rate);
                        if (at > 0.5 * c.rate) at = c.rate - at;
                        if (h * hz > 0.5 * c.rate && at < 20000.0 && at > 20.0 && std::abs (std::remainder (at, hz)) > 20.0) folded = std::max (folded, toDb (toneLevel (y, at, c.rate) / one));
                    }
                }
                std::cout << (c.top < 7000.0 ? ", folded back " : " / ") << juce::String (juce::roundToInt (folded));
                check (folded < c.limit, name (kFlavours[f]) + ", " + name (c.mode) + " at " + juce::String (c.rate / 1000.0) + " kHz: folds back " + num (folded) + " dB");
            }
            std::cout << " dB\n";
        }
    }
    // told apart by their harmonics
    for (size_t a = 0; a < 4; ++a)
        for (size_t b = a + 1; b < 4; ++b)
            check (std::hypot (harmonics[a][0] - harmonics[b][0], harmonics[a][1] - harmonics[b][1]) > 2.0, name (kFlavours[a]) + " and " + name (kFlavours[b]) + " differ");
    check (harmonics[1][0] > harmonics[1][1], "a tube's second harmonic leads");
    for (auto f : std::array<size_t, 3> { 0, 1, 3 }) check (harmonics[2][1] > harmonics[f][1], "tape has the strongest third");
}

/** The level match where the level moves: a quiet part behind a loud one is not raised for long and doesn't sink later, a hit keeps its
    attack, a bass note gets no more harmonics than the curve gives it. */
static void testToneLevel()
{
    std::cout << "Tone: the level of a saturated band when the sound gets quieter and louder\n";
    const double fs = 48000.0;
    auto with = [&] (Saturation s, float drive, const std::vector<float>& x, int block = 512)
    {
        Plugin a;
        a.add (Shape::flatTilt, 1000.0f);
        a.band (0, "sat", (float) (int) s);
        a.band (0, "sat_drive", drive);
        return a.play (stereo (x), block)[0];
    };
    auto level = [&] (const std::vector<float>& x, double from, double seconds = 0.02)     // without the direct current, which leaves slowly
    {
        const std::vector<float> part (x.begin() + (int) (from * fs), x.begin() + (int) ((from + seconds) * fs));
        return std::sqrt (std::max (0.0, rms (part) * rms (part) - mean (part) * mean (part)));
    };
    for (auto s : kFlavours)
        for (float drive : { 20.0f, 40.0f, 100.0f })
            for (double by : { -10.0, -20.0, -40.0, 10.0, 20.0, 40.0 })
            {
                const double before = by < 0.0 ? 0.5 : 0.5 * std::pow (10.0, -by / 20.0), after = before * std::pow (10.0, by / 20.0);
                auto x = sine (200.0, 1.0, fs, 4.0)[0];
                for (size_t i = 0; i < x.size(); ++i) x[i] *= (float) (i < 48000 ? before : after);
                const auto y = with (s, drive, x);
                auto raised = [&] (double at) { return toDb (level (y, 1.0 + at) / level (x, 1.0 + at)); };
                double later = 0.0;
                for (double at = 0.2; at < 2.9; at += 0.1) later = std::max (later, std::abs (raised (at)));
                const auto what = name (s) + " at " + num (drive, 0) + " %, " + (by < 0.0 ? "" : "+") + num (by, 0) + " dB";
                check (later < 0.4, what + ": right after 0.2 s and ever after (" + num (later, 2) + " dB)");
                if (by < 0.0) check (raised (0.1) < (by < -30.0 ? 5.0 : 1.0), what + ": nearly so after 0.1 s (" + num (raised (0.1), 2) + " dB)");
                if (by > 0.0) check (std::abs (raised (0.05)) < 1.5, what + ": louder, it is there at once (" + num (raised (0.05), 2) + " dB)");
            }
    // a steady bass note: the gain stands still, so that its harmonics are those of the curve with one gain for all of it
    using Kind = st::dsp::analog::Colour::Kind;
    const Kind kinds[] = { Kind::solid, Kind::tube, Kind::tape, Kind::diode };
    const float starts[] = { 0.0f, 0.0f, -3.0f, 2.0f };
    for (size_t f = 0; f < kFlavours.size(); ++f)
        for (float drive : { 20.0f, 40.0f, 100.0f })
        {
            const auto x = sine (50.0, 0.5, fs, 3.0)[0], y = with (kFlavours[f], drive, x);
            auto hot = x, quiet = x;
            st::dsp::analog::Colour curve;
            st::dsp::analog::QuietColour plain;
            curve.prepare (fs);
            curve.reset (kinds[f]);
            plain.prepare (fs);
            plain.reset();
            const float g = st::dsp::dbToGain (starts[f] + ToneStage::kMaxDriveDb * 0.01f * drive);
            for (auto& v : hot) v *= g;
            curve.process (kinds[f], hot.data(), (int) hot.size());
            plain.process (kinds[f], quiet.data(), (int) quiet.size());
            const double gain = level (quiet, 2.0, 1.0) / level (hot, 2.0, 1.0);
            double most = 0.0;
            for (int h = 2; h <= 7; ++h)
                if (const double own = gain * toneLevel (hot, 50.0 * h, fs, 1.0); own > 1.0e-3) most = std::max (most, std::abs (toDb (toneLevel (y, 50.0 * h, fs, 1.0) / own)));
            const double change = toDb (level (y, 2.0, 1.0) / level (x, 2.0, 1.0));
            check (std::abs (change) < 0.1 && most < 0.3, name (kFlavours[f]) + " at " + num (drive, 0) + " %: a bass note keeps its level (" + num (change, 2) + " dB) and has the curve's harmonics (" + num (most, 2) + " dB)");
        }
    // hits: neither the attack gives way nor is the tail raised
    for (auto s : kFlavours)
    {
        auto x = sine (80.0, 0.5, fs, 3.0)[0];
        for (size_t i = 0; i < x.size(); ++i) x[i] *= (float) std::exp (-std::fmod ((double) i / fs, 0.5) / 0.1);
        const auto y = with (s, 40.0f, x);
        const double attack = toDb (level (y, 2.0, 0.0125) / level (x, 2.0, 0.0125)), tail = toDb (level (y, 2.25, 0.2) / level (x, 2.25, 0.2));
        check (std::abs (attack) < 1.5 && std::abs (tail) < 1.0, name (s) + ": a hit keeps its attack (" + num (attack, 2) + " dB) and its tail (" + num (tail, 2) + ")");
        for (int block : { 1, 33 }) { const double d = toDb (peak (minus (with (s, 40.0f, x, block), y))); check (d < -70.0, name (s) + ", blocks of " + juce::String (block) + ": the same hits (" + num (d) + " dB)"); }
    }
}

/** Attack and tail of hits, by band, in every mode; the next band and steady sound stay. */
static void testTransient()
{
    std::cout << "Tone: transient and sustain\n";
    const double fs = 48000.0;
    auto hits = [&] (double hz)   // one every half second, each with a tail
    {
        std::vector<float> x ((size_t) (2.0 * fs));
        for (size_t i = 0; i < x.size(); ++i)
        {
            const double t = std::fmod ((double) i / fs, 0.5);
            x[i] = (float) (0.1 * std::exp (-t / 0.1) * std::sin (juce::MathConstants<double>::twoPi * hz * t));
        }
        return stereo (x);
    };
    // the change of the hits after the first, in a window after their start
    auto change = [&] (const Sound& y, const Sound& x, double from, double to)
    {
        double a = 0.0, b = 0.0;
        for (int hit = 1; hit < 4; ++hit)
            for (size_t i = (size_t) ((0.5 * hit + from) * fs); i < (size_t) ((0.5 * hit + to) * fs); ++i) { a += (double) y[0][i] * y[0][i]; b += (double) x[0][i] * x[0][i]; }
        return 10.0 * std::log10 (a / b);
    };
    for (auto mode : kModes)
    {
        struct Case { const char* what; Shape shape; float corner; double hz, next; };
        for (auto c : { Case { "bell", Shape::bell, 200.0f, 200.0, 4000.0 }, Case { "low shelf", Shape::lowShelf, 300.0f, 80.0, 6000.0 },
                        Case { "high shelf", Shape::highShelf, 2500.0f, 9000.0, 150.0 }, Case { "flat tilt", Shape::flatTilt, 1000.0f, 1000.0, 0.0 } })
        {
            auto with = [&] (float transient, float sustain, const Sound& x)
            {
                Plugin a;
                a.mode (mode);
                a.add (c.shape, c.corner, 0.0f, 0.7f);
                a.band (0, "trans", transient);
                a.band (0, "sus", sustain);
                return a.play (x);
            };
            const auto x = hits (c.hz), up = with (100.0f, 0.0f, x), down = with (-100.0f, 0.0f, x), longer = with (0.0f, 100.0f, x), shorter = with (0.0f, -100.0f, x);
            const double a = change (up, x, 0.0, 0.01), b = change (down, x, 0.0, 0.01), rest = change (up, x, 0.15, 0.4), d = change (longer, x, 0.25, 0.45), e = change (shorter, x, 0.25, 0.45), front = change (longer, x, 0.0, 0.01);
            if (mode == ProcMode::zeroLatency)
                std::cout << "  " << juce::String (c.what).paddedRight (' ', 11) << " attack " << num (a) << " / " << num (b) << " dB, tail " << num (d) << " / " << num (e) << " dB\n";
            check (a > 4.0 && b < -4.0 && std::abs (rest) < 0.5, name (mode) + ", " + c.what + ": transient moves the attack (" + num (a) + " / " + num (b) + ", later " + num (rest) + " dB)");
            check (d > 4.0 && e < -4.0 && std::abs (front) < 1.5, name (mode) + ", " + c.what + ": sustain moves the tail (" + num (d) + " / " + num (e) + ", attack " + num (front) + " dB)");
            if (c.next > 0.0)
            {
                const auto n = hits (c.next);
                const double other = change (with (100.0f, 100.0f, n), n, 0.0, 0.4);
                check (std::abs (other) < 1.0, name (mode) + ", " + c.what + ": " + num (c.next, 0) + " Hz stays (" + num (other, 2) + " dB)");
            }
            const auto steady = sine (c.hz, 0.2, fs, 1.5);
            check (std::abs (toDb (rms (with (100.0f, 100.0f, steady)[0], 48000) / rms (steady[0], 48000))) < 0.1, name (mode) + ", " + c.what + ": a steady tone stays");
        }
    }
    check (Plugin().p->getLatencySamples() == 0, "no latency");
    // the same on drums, where an ear would judge it
    const auto in = stereo (music ("drums", fs, 3.0));
    for (auto [t, s] : { std::pair { 60.0f, 0.0f }, { -60.0f, 0.0f }, { 0.0f, 60.0f }, { 0.0f, -60.0f } })
    {
        Plugin a;
        a.add (Shape::lowShelf, 150.0f, 0.0f, 0.7f);
        a.band (0, "trans", t);
        a.band (0, "sus", s);
        const auto y = a.play (in);
        std::cout << "  drums, low shelf 150 Hz, transient " << (int) t << " sustain " << (int) s << ": level " << num (toDb (rms (y[0]) / rms (in[0]))) << " dB, peak "
                  << num (toDb (peak (y[0]) / peak (in[0]))) << " dB\n";
        check (peak (y[0]) < 1.5, "drums stay in hand");
    }
}

/** The dynamics open the tone: nothing below the threshold, all of it far above, with any trigger, without a range, in every mode. */
static void testFollowing()
{
    std::cout << "Tone: following the dynamics\n";
    const double fs = 48000.0;
    for (auto mode : kModes)
        for (float range : { 0.0f, -6.0f })
        {
            auto run = [&] (bool tone, double level, const std::function<void (Plugin&)>& more = {})
            {
                Plugin a;
                a.mode (mode);
                a.add (Shape::bell, 500.0f, 0.0f, 0.7f);
                a.band (0, "dyn_range", range);
                a.band (0, "dyn_auto", 0.0f);
                a.band (0, "dyn_thresh", -30.0f);
                a.band (0, "tone_dyn", 1.0f);
                if (tone) { a.band (0, "sat", (float) (int) Saturation::tube); a.band (0, "sat_drive", 60.0f); }
                if (more) more (a);
                return a.play (sine (500.0, level, fs, 1.5));
            };
            auto second = [&] (const Sound& y) { return toDb (toneLevel (y[0], 1000.0, fs) / toneLevel (y[0], 500.0, fs)); };
            const auto what = name (mode) + ", range " + num (range, 0);
            const double below = apart (run (true, 0.01), run (false, 0.01));   // 10 dB under the threshold
            check (below < 1.0e-6, what + ": below the threshold nothing (" + juce::String (below, 9) + ")");
            const double loud = second (run (true, 0.3)), fixed = second (run (true, 0.3, [] (Plugin& a) { a.band (0, "tone_dyn", 0.0f); }));
            check (loud > -45.0 && loud > fixed - 6.0 && loud < fixed + 0.5, what + ": far above it nearly all of it (" + num (loud) + " dB, static " + num (fixed) + ")");
            const double idle = second (run (true, 0.3, [] (Plugin& a) { a.band (0, "dyn_bypass", 1.0f); }));
            check (std::abs (idle - second (run (true, 0.3, [] (Plugin& a) { a.band (0, "tone_dyn", 0.0f); a.band (0, "dyn_bypass", 1.0f); }))) < 0.1, what + ": with the dynamics bypassed the tone is static");
            // a trigger of its own, away from the tone
            const double elsewhere = second (run (true, 0.1, [] (Plugin& a) { a.band (0, "dyn_trig", 1.0f); a.band (0, "dyn_lo", 5000.0f); a.band (0, "dyn_hi", 9000.0f); }));
            check (elsewhere < -80.0, what + ": a free trigger elsewhere keeps it closed (" + num (elsewhere) + " dB)");
            if (range == 0.0f) std::cout << "  " << name (mode) << ": second harmonic " << num (loud) << " dB above the threshold, static " << num (fixed) << " dB\n";
        }

    // a range of 0: the band itself stays at rest, its meter moves
    Plugin a;
    a.add (Shape::bell, 500.0f);
    a.band (0, "dyn_auto", 0.0f);
    a.band (0, "trans", 50.0f);
    a.band (0, "tone_dyn", 1.0f);
    a.play (sine (500.0, 0.3, fs, 0.5));
    const auto band = a.p->getBand (0);
    check (! band.isDynamic() && band.followsDynamics() && a.p->bandMeter (0).amount.load() > 0.5f && std::abs (a.p->bandMeter (0).dynDb.load()) < 1.0e-3f && a.p->bandMeter (0).levelDb.load() > -20.0f,
           "a band without a range shows its level and how far the tone is open");

    // the external side chain opens it: the same sound with a silent and with a loud one
    for (bool spectral : { false, true })
    {
        double second[2] {};
        for (int loud : { 0, 1 })
        {
            auto q = std::make_unique<StEqProcessor>();
            check (q->enableAllBuses() && q->hasSidechain(), "the side chain is there");
            q->setRateAndBufferSizeDetails (fs, 512);
            q->addBand (Shape::bell, 500.0f, 0.0f, 0.7f);
            for (auto& [id, v] : { std::pair { "sat", 2.0f }, { "sat_drive", 60.0f }, { "tone_dyn", 1.0f }, { "dyn_auto", 0.0f }, { "dyn_thresh", -30.0f }, { "dyn_sc", 1.0f }, { "spectral", spectral ? 1.0f : 0.0f } })
                q->setBandValue (0, id, v);
            q->prepareToPlay (fs, 512);
            juce::AudioBuffer<float> buf (4, 512);
            juce::MidiBuffer midi;
            const auto x = sine (500.0, 0.3, fs, 1.0)[0];
            std::vector<float> y;
            for (int pos = 0; pos + 512 <= (int) x.size(); pos += 512)
            {
                for (int c = 0; c < 4; ++c) buf.copyFrom (c, 0, x.data() + pos, 512, c < 2 ? 1.0f : (float) loud);
                q->processBlock (buf, midi);
                y.insert (y.end(), buf.getReadPointer (0), buf.getReadPointer (0) + 512);
            }
            second[loud] = toDb (toneLevel (y, 1000.0, fs) / toneLevel (y, 500.0, fs));
        }
        check (second[0] < -80.0 && second[1] > -45.0, juce::String (spectral ? "spectral" : "regular") + ": the side chain opens the tone (" + num (second[0]) + " / " + num (second[1]) + " dB)");
    }

    // with a spectral band elsewhere the audio comes later than the detector: what it says is kept as long
    for (bool other : { false, true })
    {
        Plugin b;
        b.add (Shape::bell, 500.0f, 0.0f, 0.5f);
        b.band (0, "dyn_auto", 0.0f); b.band (0, "dyn_thresh", -30.0f); b.band (0, "dyn_attack", 0.1f); b.band (0, "dyn_release", 5.0f);
        b.band (0, "sat", 1.0f); b.band (0, "sat_drive", 90.0f); b.band (0, "tone_dyn", 1.0f);
        if (other) { b.add (Shape::bell, 15000.0f); b.band (1, "spectral", 1.0f); b.band (1, "dyn_range", -1.0f); b.band (1, "dyn_auto", 0.0f); b.band (1, "dyn_thresh", 0.0f); }
        auto burst = sine (500.0, 0.3, fs, 0.6);
        for (auto& ch : burst) for (size_t i = 0; i < ch.size(); ++i) if (i < 9600 || i > 14400) ch[i] = 0.0f;   // 0.1 s
        const auto d = minus (b.play (burst)[0], burst[0]);
        double inside = 0.0, whole = 0.0;
        for (size_t i = 0; i < d.size(); ++i) { const double e = (double) d[i] * d[i]; whole += e; if (i >= 9600 && i < 14400) inside += e; }
        check (whole > 1.0e-3 && inside > 0.9 * whole, juce::String (other ? "beside a spectral band" : "alone") + ": the tone opens when the sound is loud (" + num (100.0 * inside / whole) + " % of it)");
    }
}

/** Spectral: only the loud bins get the tone. */
static void testSpectralTone()
{
    std::cout << "Tone: spectral bands\n";
    const double fs = 48000.0;
    for (auto mode : kModes)
        for (float range : { 0.0f, -6.0f })
        {
            auto run = [&] (bool spectral, bool tone, const Sound& x, const std::function<void (Plugin&)>& more = {})
            {
                Plugin a;
                a.mode (mode, 1);
                a.add (Shape::bell, 1000.0f, 0.0f, 0.3f);
                a.band (0, "spectral", spectral ? 1.0f : 0.0f);
                a.band (0, "dyn_range", range);
                a.band (0, "dyn_auto", 0.0f);
                a.band (0, "dyn_thresh", -30.0f);
                a.band (0, "spec_density", 100.0f);
                a.band (0, "tone_dyn", 1.0f);
                if (tone) { a.band (0, "sat", (float) (int) Saturation::tape); a.band (0, "sat_drive", 70.0f); }
                if (! spectral) { a.add (Shape::bell, 15000.0f); a.band (1, "spectral", 1.0f); a.band (1, "dyn_range", 0.1f); a.band (1, "dyn_auto", 0.0f); a.band (1, "dyn_thresh", 0.0f); }
                if (more) more (a);
                return a.play (x);
            };
            const auto what = name (mode) + ", range " + num (range, 0);
            // loud 1000 Hz, quiet 1690 Hz: harmonics of the loud one; no products of the two
            const auto both = plus (sine (1000.0, 0.3, fs, 2.0), sine (1690.0, 0.005, fs, 2.0));
            const auto y = run (true, true, both), plain = run (true, false, both), all = run (false, true, both);
            const double third = toDb (toneLevel (y[0], 3000.0, fs) / toneLevel (y[0], 1000.0, fs));
            auto mixed = [&] (const Sound& z) { return toDb ((toneLevel (z[0], 310.0, fs) + toneLevel (z[0], 2380.0, fs) + toneLevel (z[0], 3690.0, fs)) / 0.005); };
            const double quiet = toDb (toneLevel (y[0], 1690.0, fs) / toneLevel (plain[0], 1690.0, fs));
            if (range == 0.0f) std::cout << "  " << name (mode) << ": third harmonic of the loud tone " << num (third) << " dB; the quiet one " << num (quiet, 2) << " dB, mixed with it " << num (mixed (y)) << " dB (regular band " << num (mixed (all)) << ")\n";
            check (third > -35.0, what + ": the loud tone gets harmonics (" + num (third) + " dB)");
            check (std::abs (quiet) < 0.2 && mixed (y) < -40.0 && mixed (y) < mixed (all) - 20.0, what + ": the quiet one stays out of it (" + num (quiet, 2) + " dB, products " + num (mixed (y)) + ", regular " + num (mixed (all)) + " dB)");

            // all of it below the threshold: untouched
            const auto soft = sine (1000.0, 0.004, fs, 1.0);
            check (apart (run (true, true, soft), run (true, false, soft)) < 1.0e-6, what + ": nothing below the threshold");
            // a range of 0 leaves the sound itself alone
            if (juce::exactlyEqual (range, 0.0f)) check (apart (run (true, false, both), both, 4800) < 1.0e-5, what + ": without tone it is the delayed input");
            // placement, free trigger
            Sound wide { both[0], sine (900.0, 0.3, fs, 2.0)[0] };
            const auto right = run (true, true, wide, [] (Plugin& a) { a.band (0, "place", (float) (int) Placement::right); });
            const auto rightPlain = run (true, false, wide, [] (Plugin& a) { a.band (0, "place", (float) (int) Placement::right); });
            check (rms (minus (right[0], rightPlain[0])) < 1.0e-6 && rms (minus (right[1], rightPlain[1])) > 1.0e-3, what + ": right only");
            const auto away = [] (Plugin& a) { a.band (0, "dyn_trig", 1.0f); a.band (0, "dyn_lo", 6000.0f); a.band (0, "dyn_hi", 9000.0f); };
            check (apart (run (true, true, both, away), run (true, false, both, away)) < 1.0e-6, what + ": a free trigger elsewhere keeps it closed");
        }
    // transient and sustain on the loud bins, on music
    const auto in = stereo (music ("drums", fs, 3.0));
    auto shaped = [&] (float transient, float sustain)
    {
        Plugin a;
        a.add (Shape::lowShelf, 150.0f, 0.0f, 0.7f);
        a.band (0, "spectral", 1.0f);
        a.band (0, "tone_dyn", 1.0f);
        a.band (0, "trans", transient);
        a.band (0, "sus", sustain);
        return toDb (peak (a.play (in)[0]) / peak (in[0]));
    };
    const double up = shaped (100.0f, 0.0f), down = shaped (-100.0f, 0.0f);
    std::cout << "  drums, spectral low shelf: transient +100 % moves the peaks by " << num (up) << " dB, -100 % by " << num (down) << " dB\n";
    check (up > 1.0 && down < -0.3, "spectral: transient works on the loud bins (" + num (up) + " / " + num (down) + " dB)");
}

/** Listening to one band: its tone is heard with it, the others' isn't; not with the trigger. */
static void testToneSolo()
{
    std::cout << "Tone: solo\n";
    const double fs = 48000.0;
    for (auto mode : kModes)
        for (bool spectral : { false, true })
        {
            Plugin a;
            a.mode (mode);
            a.add (Shape::bell, 500.0f, 0.0f, 0.7f);
            a.add (Shape::bell, 6000.0f, 0.0f, 0.7f);
            for (int b : { 0, 1 }) { a.band (b, "sat", 2.0f); a.band (b, "sat_drive", 70.0f); }
            if (spectral) { a.band (0, "spectral", 1.0f); a.band (0, "tone_dyn", 1.0f); a.band (0, "dyn_auto", 0.0f); a.band (0, "dyn_thresh", -40.0f); }
            const auto in = plus (sine (500.0, 0.3, fs, 1.0), sine (6130.0, 0.3, fs, 1.0));
            auto second = [&] (double hz) { const auto y = a.play (in)[0]; return toDb (toneLevel (y, 2.0 * hz, fs)); };
            const auto what = name (mode) + (spectral ? ", spectral" : "");
            a.p->soloBand = 0;
            const double own = second (500.0), other = second (6130.0);
            a.p->soloTrigger = true;
            const double trigger = second (500.0);
            check (own > -45.0 && other < -75.0, what + ": solo has the band's own saturation (" + num (own) + " dB) and no other (" + num (other) + ")");
            check (trigger < -75.0, what + ": the trigger signal is heard as it is (" + num (trigger) + " dB)");
        }
}

/** Whatever moves or switches while music plays: nothing clicks. Measured above 12 kHz under a 200 Hz tone. */
static void testToneClicks()
{
    std::cout << "Tone: no clicks\n";
    const double fs = 48000.0;
    struct Case { const char* what; std::function<void (Plugin&, int step)> change; bool spectral = false; };
    const Case cases[] = {
        { "another flavour", [] (Plugin& a, int i) { a.band (0, "sat", (float) (i % 5)); } },
        { "drive jumps", [] (Plugin& a, int i) { a.band (0, "sat_drive", i % 2 ? 100.0f : 0.0f); } },
        { "another shape", [] (Plugin& a, int i) { a.band (0, "shape", std::array { 0.0f, 1.0f, 3.0f, 7.0f, 8.0f }[(size_t) (i % 5)]); } },   // (those with a tone: the filter of a cut that comes or goes is heard without one)
        { "another placement", [] (Plugin& a, int i) { a.band (0, "place", (float) (i % 5)); } },
        { "frequency jumps", [] (Plugin& a, int i) { a.band (0, "freq", i % 2 ? 2000.0f : 100.0f); } },
        { "band bypass", [] (Plugin& a, int i) { a.band (0, "bypass", i % 2 ? 1.0f : 0.0f); } },
        { "transient and sustain jump", [] (Plugin& a, int i) { a.band (0, "trans", i % 2 ? 100.0f : -100.0f); a.band (0, "sus", i % 3 ? 100.0f : 0.0f); } },
        { "following on and off", [] (Plugin& a, int i) { a.band (0, "tone_dyn", (float) (i % 2)); } },
        { "following on and off, spectral", [] (Plugin& a, int i) { a.band (0, "tone_dyn", (float) (i % 2)); }, true },
        { "another flavour, spectral", [] (Plugin& a, int i) { a.band (0, "sat", (float) (i % 5)); }, true },
    };
    const auto in = sine (200.0, 0.4, fs, 3.0);
    for (auto mode : { ProcMode::zeroLatency, ProcMode::naturalPhase })
        for (const auto& c : cases)
        {
            auto run = [&] (bool moving, int step = 0)
            {
                Plugin a;
                a.mode (mode);
                a.add (Shape::bell, 200.0f, 0.0f, 0.5f);
                a.add (Shape::bell, 200.0f, 0.0f, 0.5f);   // (always saturates: switching the first one's then is no change of latency, which interrupts by nature)
                a.band (1, "sat", 1.0f);
                a.band (1, "sat_drive", 5.0f);
                a.band (0, "sat", 1.0f);
                a.band (0, "sat_drive", 50.0f);
                a.band (0, "trans", 50.0f);
                a.band (0, "dyn_auto", 0.0f);
                a.band (0, "dyn_thresh", -40.0f);
                if (c.spectral) { a.band (0, "spectral", 1.0f); a.band (0, "tone_dyn", 1.0f); }
                if (! moving) c.change (a, step);
                auto y = a.play (in, 64, [&] (int pos) { if (moving && pos > 0 && pos % 4800 == 0) c.change (a, pos / 4800); });
                st::dsp::EqCascade high;
                st::dsp::EqBandSpec above;
                above.shape = Shape::lowCut; above.freq = 12000.0; above.order = 12;
                high.setDesign (st::dsp::eq::designDigital (above, fs), false);
                high.process (0, y[0].data(), (int) y[0].size());
                return toDb (peak (std::vector<float> (y[0].begin() + 9600, y[0].end())));
            };
            double still = -200.0;   // the harmonics themselves reach up there
            for (int step = 0; step < 10; ++step) still = std::max (still, run (false, step));
            const double level = run (true);
            check (level < std::max (-62.0, still + 2.0), name (mode) + ": " + c.what + " doesn't click (" + num (level) + " dB above 12 kHz, at rest " + num (still) + ")");
        }
}

/** Hosts cut their blocks as they like, down to single samples: settings that move are as smooth then, and a render is what was
    heard. */
static void testToneBlocks()
{
    std::cout << "Tone: block sizes\n";
    const double fs = 48000.0;
    const auto low = sine (200.0, 0.4, fs, 2.0);
    for (auto mode : { ProcMode::zeroLatency, ProcMode::naturalPhase })
    {
        auto jumps = [&] (int block)
        {
            Plugin a;
            a.mode (mode);
            a.add (Shape::bell, 200.0f, 0.0f, 0.5f);
            a.band (0, "sat", 1.0f);
            auto y = a.play (low, block, [&] (int pos) { if (pos > 0 && pos % 4800 < block) a.band (0, "freq", (pos / 4800) % 2 ? 2000.0f : 100.0f); })[0];
            st::dsp::EqCascade high;
            st::dsp::EqBandSpec above;
            above.shape = Shape::lowCut; above.freq = 12000.0; above.order = 12;
            high.setDesign (st::dsp::eq::designDigital (above, fs), false);
            high.process (0, y.data(), (int) y.size());
            return toDb (peak (std::vector<float> (y.begin() + 9600, y.end())));
        };
        for (int block : { 1, 5 }) { const double level = jumps (block); check (level < jumps (512) + 3.0, name (mode) + ", blocks of " + juce::String (block) + ": a frequency that jumps is as quiet above 12 kHz (" + num (level) + " dB)"); }
    }
    const auto mix = stereo (music ("mix", fs, 2.0));
    for (auto mode : kModes)
    {
        auto run = [&] (int block)
        {
            Plugin a;
            a.mode (mode);
            a.add (Shape::bell, 300.0f, 2.0f, 0.5f);
            for (auto [suffix, value] : { std::pair { "sat", 3.0f }, { "sat_drive", 60.0f }, { "trans", 60.0f }, { "sus", -40.0f } }) a.band (0, suffix, value);
            return a.play (mix, block);
        };
        const auto usual = run (512);
        for (int block : { 1, 7, 1000 }) { const double d = toDb (apart (run (block), usual, 48000)); check (d < -65.0, name (mode) + ", blocks of " + juce::String (block) + ": the same sound (" + num (d) + " dB)"); }
    }
}

/** The sound runs on a thread of its own, as in a host, while everything about the tone is changed and the latency comes and goes. */
static void testToneThreads()
{
    std::cout << "Tone: changed while it plays\n";
    Plugin a;
    for (int b = 0; b < 6; ++b) a.add (Shape::bell, 100.0f * std::pow (2.5f, (float) b));
    const auto in = music ("mix", 48000.0, 1.0);
    std::atomic<bool> stop { false }, finite { true };
    std::atomic<int> blocks { 0 };
    std::thread sound ([&]
    {
        juce::AudioBuffer<float> buf (2, 128);
        juce::MidiBuffer midi;
        for (size_t at = 0; ! stop; at = (at + 128) % (in.size() - 128))
        {
            for (int c = 0; c < 2; ++c) buf.copyFrom (c, 0, in.data() + at, 128);
            {
                const juce::ScopedLock sl (a.p->getCallbackLock());      // (as the wrappers do)
                if (! a.p->isSuspended()) a.p->processBlock (buf, midi);
            }
            for (int c = 0; c < 2; ++c) if (! (buf.getMagnitude (c, 0, 128) < 100.0f)) finite = false;
            ++blocks;
            std::this_thread::yield();
        }
    });
    juce::Random rng (9);
    for (int i = 0; i < 400; ++i)
    {
        const int b = rng.nextInt (6);
        a.band (b, "sat", (float) rng.nextInt (5));
        a.band (b, "trans", rng.nextFloat() * 200.0f - 100.0f);
        a.band (b, "tone_dyn", (float) rng.nextInt (2));
        a.band (b, "spectral", rng.nextInt (8) == 0 ? 1.0f : 0.0f);
        if (i % 20 == 0) a.mode ((ProcMode) rng.nextInt (3));
        if (i % 4 == 0) a.p->applyModeChange();
        (void) a.p->bandMeter (b).amount.load();
        juce::Thread::sleep (1);
    }
    stop = true;
    sound.join();
    check (finite && blocks > 50, "finite and bounded all the time (" + juce::String (blocks.load()) + " blocks)");
}

/** A plug-in in front that went mad for a moment: the tone finds back, as the EQ itself does. */
static void testToneRecovers()
{
    std::cout << "Tone: absurd input\n";
    const double fs = 48000.0;
    for (auto mode : kModes)
        for (float bad : { 1.0e4f, 1.0e12f, 1.0e20f, 3.0e30f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN() })
        {
            Plugin a;
            a.mode (mode);
            for (int b = 0; b < 4; ++b) { a.add (Shape::bell, 100.0f * std::pow (4.0f, (float) b)); a.band (b, "sat", (float) (b + 1)); }
            auto in = sine (400.0, 0.2, fs, 10.0);
            const auto clean = a.play (in);
            for (auto& ch : in) std::fill (ch.begin() + 1000, ch.begin() + 1100, bad);
            const auto y = a.play (in);
            bool finite = true;
            for (size_t i = y[0].size() - 24000; i < y[0].size(); ++i) finite &= std::isfinite (y[0][i]) && std::isfinite (y[1][i]);
            const double d = toDb (apart (y, clean, y[0].size() - 24000));
            check (finite && d < -40.0, name (mode) + ": " + juce::String (bad) + " is forgotten (" + (finite ? num (d) + " dB apart" : juce::String ("not finite")) + ")");
        }
}

/** Anything set to anything: finite, bounded, the same in any block size when nothing moves. */
static void testToneStress()
{
    std::cout << "Tone: stress\n";
    juce::Random rng (77);
    for (double fs : { 44100.0, 48000.0, 88200.0, 192000.0 })
        for (int round = 0; round < 6; ++round)
        {
            Plugin a (fs, round == 5 ? 1 : 2);
            a.mode ((ProcMode) (round % 3));
            for (int b = 0; b < kMaxBands; ++b)
            {
                // (one after the other: compilers draw the arguments of a call in an order of their own, which would be other settings)
                const auto shape = (Shape) rng.nextInt (10);
                const float hz = 20.0f * std::pow (1000.0f, rng.nextFloat()), gain = rng.nextFloat() * 12.0f - 6.0f, q = 0.1f * std::pow (100.0f, rng.nextFloat());
                a.add (shape, hz, gain, q, (Placement) rng.nextInt (5));
                a.band (b, "trans", rng.nextFloat() * 200.0f - 100.0f);
                a.band (b, "sus", rng.nextFloat() * 200.0f - 100.0f);
                a.band (b, "sat", (float) rng.nextInt (5));
                a.band (b, "sat_drive", rng.nextFloat() * 100.0f);
                a.band (b, "tone_dyn", (float) rng.nextInt (2));
                a.band (b, "dyn_range", rng.nextBool() ? rng.nextFloat() * 12.0f - 6.0f : 0.0f);
                a.band (b, "spectral", round >= 3 && rng.nextInt (3) == 0 ? 1.0f : 0.0f);
            }
            Sound in = stereo (music ("mix", fs, 0.4));
            for (auto& ch : in) for (auto& v : ch) v = v * 2.0f + 0.05f * (rng.nextFloat() - 0.5f);
            bool finite = true;
            double top = 0.0;
            for (int block : { 1, 7, 333, 2048 })
            {
                const auto y = a.play (in, block, [&] (int pos)
                {
                    if (block <= 7 || pos % 3 != 0) return;
                    const int b = rng.nextInt (kMaxBands);
                    const auto* what = rng.nextBool() ? "freq" : "sat_drive";
                    a.band (b, what, 20.0f + 80.0f * rng.nextFloat());
                });
                for (auto& ch : y) for (float v : ch) { finite &= std::isfinite (v); top = std::max (top, (double) std::abs (v)); }
            }
            check (finite && top < 300.0, num (fs, 0) + " Hz, round " + juce::String (round) + ": finite and bounded (" + num (top) + ")");
        }
    // a click of full scale and then silence: it comes to rest
    Plugin a;
    a.mode (ProcMode::naturalPhase);
    for (int b = 0; b < 4; ++b) { a.add (Shape::bell, 100.0f * std::pow (4.0f, (float) b)); a.band (b, "sat", (float) (b + 1)); a.band (b, "sat_drive", 100.0f); a.band (b, "sus", 100.0f); }
    auto click = stereo (std::vector<float> (96000));
    for (auto& ch : click) ch[100] = 1.0f;
    const auto y = a.play (click)[0];
    check (peak (std::vector<float> (y.end() - 9600, y.end())) < 1.0e-5, "silence after a click is silent (" + num (toDb (peak (std::vector<float> (y.end() - 9600, y.end())))) + " dB)");
}

/** The five parameters: where hosts find them, and through save, load, copy, paste and remove. */
static void testToneParameters()
{
    std::cout << "Tone: parameters\n";
    Plugin a;
    auto& p = *a.p;
    const auto& all = p.getParameters();
    const juce::StringArray suffixes { "trans", "sus", "sat", "sat_drive", "tone_dyn" };
    bool inPlace = all.size() == 565 + kMaxBands * suffixes.size(), hints = true, silent = true;
    for (int i = 565; i < all.size() && inPlace; ++i)
    {
        auto* q = dynamic_cast<juce::RangedAudioParameter*> (all[i]);
        inPlace = q != nullptr && q->paramID == ids::band ((i - 565) / suffixes.size(), suffixes[(i - 565) % suffixes.size()]);
        hints &= q != nullptr && q->getVersionHint() == 3;
        silent &= q != nullptr && juce::exactlyEqual (q->getValue(), q->getDefaultValue());
    }
    check (inPlace, "they follow the released 565 parameters, band by band");
    check (hints && silent, "version hint 3, at their defaults in a new instance");
    check (p.param ("b3_sat").getText (0.25f, 100) == "Solid State" && p.param ("b3_sat").getNumSteps() == 5 && p.param ("b3_trans").getText (0.5f, 100).containsChar ('0'), "their texts");

    const int b = a.add (Shape::bell, 900.0f);
    a.band (b, "trans", 35.0f); a.band (b, "sus", -62.0f); a.band (b, "sat", 3.0f); a.band (b, "sat_drive", 71.0f); a.band (b, "tone_dyn", 1.0f);
    const auto set = p.getBand (b).tone;
    auto same = [&] (const BandTone& t) { return std::abs (t.transient - 0.35f) < 1.0e-3f && std::abs (t.sustain + 0.62f) < 1.0e-3f && t.saturation == Saturation::tape && std::abs (t.drive - 0.71f) < 1.0e-3f && t.followsDynamics; };
    auto none = [] (const BandTone& t) { return ! t.shapes() && ! t.saturates() && ! t.followsDynamics && std::abs (t.drive - 0.4f) < 1.0e-3f; };
    check (same (set), "read as set");
    juce::MemoryBlock state;
    p.getStateInformation (state);
    Plugin other;
    other.p->setStateInformation (state.getData(), (int) state.getSize());
    check (same (other.p->getBand (b).tone), "save and load");
    const auto pasted = p.pasteBands (p.bandsToText ({ b }));
    check (pasted.size() == 1 && same (p.getBand (pasted[0]).tone), "copy and paste");
    // bands copied in an earlier version have none
    auto text = p.bandsToText ({ b });
    for (auto& s : suffixes) { const int at = text.indexOf (" " + s + "=\""); text = text.substring (0, at) + text.substring (text.indexOf (at + s.length() + 3, "\"") + 1); }
    const auto old = p.pasteBands (text);
    check (old.size() == 1 && none (p.getBand (old[0]).tone), "a band copied in an earlier version comes without tone");
    p.removeBand (b);
    check (none (p.getBand (b).tone), "a removed band leaves nothing behind");
    p.presets.loadPreset (1);
    check (none (p.getBand (pasted[0]).tone), "a factory preset has no tone of the sound before it");
}

/** The factory presets that show it: behind the released ones, whose places sessions remember; heard, and no louder than without. */
static void testTonePresets()
{
    std::cout << "Tone: factory presets\n";
    const juce::StringArray released { "Init", "Vocal Presence", "Vocal De-Harsh", "Vocal Resonance Tamer", "Podcast Voice", "Kick Punch", "Snare Crack", "Overheads Air",
                                       "Bass Clarity", "Dynamic Low End", "Mix Bus Smile", "Mid/Side Width", "Tilt Darker", "Mastering Air", "Gentle Master Tilt",
                                       "Telephone", "Hum Remover 50 Hz", "Hum Remover 60 Hz" };
    Plugin a;
    const auto& all = a.p->presets.getPresets();
    for (int i = 0; i < released.size(); ++i) check (all[(size_t) i].name == released[i], released[i] + " is still preset " + juce::String (i));
    int n = released.size();
    for (auto [preset, sound] : { std::pair { "Drum Bus Snap", "drums" }, { "Bass Growl when Loud", "bass" }, { "Vocal Spectral Warmth", "voice" } })
    {
        check (all[(size_t) n].name == preset, juce::String (preset) + " comes after them");
        const auto in = stereo (music (sound, a.fs));
        a.p->presets.loadPreset (n++);
        const auto with = a.play (in)[0];
        for (int b = 0; b < kMaxBands; ++b)
            for (auto* s : { "trans", "sus", "sat" }) a.band (b, s, 0.0f);
        const auto without = a.play (in)[0];
        const double louder = toDb (rms (with) / rms (without)), change = toDb (rms (minus (with, without)) / rms (without));
        check (std::abs (louder) < 1.5 && change > -35.0, juce::String (preset) + ": " + num (louder, 2) + " dB louder, tone at " + num (change) + " dB");
        std::cout << "  " << preset << ": " << num (louder, 2) << " dB louder than without tone, which is " << num (change) << " dB of it\n";
    }
}

/** Processor time of tone alone: the same bands with and without it. */
static void testToneCpu()
{
    std::cout << "Tone: processor time (% of one core at 48 kHz, 512 samples)\n";
    const auto in = stereo (music ("mix", 48000.0, 1.0));
    auto cost = [&] (ProcMode mode, int bands, int saturation, bool shapes, bool follows, bool spectral)
    {
        Plugin a;
        a.mode (mode);
        for (int b = 0; b < bands; ++b)
        {
            a.add (Shape::bell, 30.0f * std::pow (600.0f, (float) b / 24.0f), 2.0f);
            a.band (b, "sat", (float) saturation);
            if (shapes) { a.band (b, "trans", 40.0f); a.band (b, "sus", 20.0f); }
            a.band (b, "tone_dyn", follows ? 1.0f : 0.0f);
            a.band (b, "spectral", spectral ? 1.0f : 0.0f);
        }
        a.p->applyModeChange();
        a.p->refreshFirNow();
        juce::AudioBuffer<float> buf (2, 512);
        juce::MidiBuffer midi;
        double best = 1.0e9;
        for (int round = 0; round < 5; ++round)
        {
            double spent = 0.0;
            for (int pos = 0; pos + 512 <= (int) in[0].size(); pos += 512)
            {
                for (int c = 0; c < 2; ++c) buf.copyFrom (c, 0, in[(size_t) c].data() + pos, 512);
                const auto t = juce::Time::getHighResolutionTicks();
                a.p->processBlock (buf, midi);
                spent += juce::Time::highResolutionTicksToSeconds (juce::Time::getHighResolutionTicks() - t);
            }
            best = std::min (best, 100.0 * spent / ((double) in[0].size() / 48000.0));
        }
        return best;
    };
    double worst = 0.0;
    for (auto mode : kModes)
    {
        const double bare1 = cost (mode, 1, 0, false, false, false), bare24 = cost (mode, 24, 0, false, false, false);
        std::cout << "  " << name (mode) << ": 1 band " << num (bare1, 2) << ", 24 bands " << num (bare24, 2) << "; with transient " << num (cost (mode, 1, 0, true, false, false), 2) << " / " << num (cost (mode, 24, 0, true, false, false), 2);
        for (auto f : kFlavours)
        {
            const double all = cost (mode, 24, (int) f, false, false, false);
            worst = std::max (worst, all);
            std::cout << "; " << name (f) << " " << num (cost (mode, 1, (int) f, false, false, false), 2) << " / " << num (all, 2);
        }
        std::cout << "; 6 spectral bands " << num (cost (mode, 6, 0, false, false, true), 2) << ", following with tape " << num (cost (mode, 6, 3, true, true, true), 2) << "\n";
    }
    check (worst < 40.0, "24 saturated bands at once stay affordable (" + num (worst) + " %)");
}

int runToneTests (const juce::StringArray& only, int& numChecks);
int runToneTests (const juce::StringArray& only, int& numChecks)
{
    const std::pair<const char*, void (*)()> parts[] = {
        { "toneneutral", testNeutral }, { "tonelatency", testToneLatency }, { "toneplacement", testTonePlacement }, { "saturation", testSaturation }, { "tonelevel", testToneLevel },
        { "transient", testTransient }, { "tonedynamics", testFollowing }, { "tonespectral", testSpectralTone }, { "tonesolo", testToneSolo },
        { "toneclicks", testToneClicks }, { "toneblocks", testToneBlocks }, { "tonethreads", testToneThreads }, { "tonerecovers", testToneRecovers }, { "tonestress", testToneStress }, { "toneparams", testToneParameters }, { "tonepresets", testTonePresets }, { "tonecpu", testToneCpu }
    };
    for (auto& [part, run] : parts)
        if (only.isEmpty() || only.contains (part)) run();
    numChecks += checks;
    return failures;
}
