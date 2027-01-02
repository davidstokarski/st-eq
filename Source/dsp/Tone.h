#pragma once
#include "../Params.h"

namespace steq
{

/** What bands do besides their gain: transient, sustain and saturation, each on the band's own part of the signal (its region:
    band pass for a bell, low or high pass for the shelves, everything for the flat tilt).

    All bands work side by side on the EQ's output y, and each adds only what it changes:
        out = y + sum of the bands' changes,   change = G (r + S (r)) - r
      r : the region. For a spectral band whose tone follows its dynamics: the loud bins that SpectralDynamics hands over.
      S : what the saturation adds. The shell's analog::Colour, driven by up to kMaxDriveDb and brought back to the level it came
          in with, less what the same part makes of a quiet signal. So quiet sound, and everything outside the region, stays as it is.
      G : the gain of st::dsp::TransientShaper, listening to the region.
    G's part needs no latency in any mode. S runs at the host's rate in Zero Latency and above 96 kHz, otherwise 4x / 2x oversampled
    (factorIndexFor), which delays everything by getLatencySamples(). With no tone in use the stage doesn't run.

    What a change of settings can't glide to (another saturation, shape, placement, solo) fades out, changes and fades in again. */
class ToneStage
{
public:
    static constexpr int kSubBlock = 32;
    static constexpr float kMaxDriveDb = 36.0f;

    /** Oversampling (power of two) for bands that saturate. */
    static int factorIndexFor (ProcMode, double sampleRate) noexcept;

    /** Message thread (allocates). spectralLatency: how much later than the detectors y arrives (0: no spectral stage). */
    void prepare (double sampleRate, int maxBlockSize, int numChannels, int factorIndex, int spectralLatency);
    void reset() noexcept;
    int getLatencySamples() const noexcept { return latency; }
    int getFactorIndex() const noexcept { return factorIndex; }

    /** Audio thread. `extracted`: the band's signal comes from the spectral stage. */
    void setBand (int band, const BandParams&, bool extracted) noexcept;
    /** True for a band whose tone follows a detector; it then needs setAmount() for every sub-block. */
    bool wantsAmount (int band) const noexcept { return voices[(size_t) band].wanted.follows; }
    /** How far the band's dynamics react (0..1) at the end of these samples of the block to come. */
    void setAmount (int band, int pos, int n, float amount) noexcept;

    /** In place. extracted: two channels per band (or null). solo: only this band, and all of y is its region (-1: no solo,
        kNone: no band at all). Returns false if it had nothing to do. */
    bool process (float* const* io, int numChannels, const float* const* extracted, int solo, int numSamples) noexcept;
    static constexpr int kNone = kMaxBands;

private:
    enum class Region { none, band, low, high, whole };
    /** What can't glide. */
    struct Setup
    {
        Region region = Region::none;
        Placement place = Placement::stereo;
        Saturation saturation = Saturation::off;
        bool follows = false, extracted = false;
        bool operator== (const Setup&) const noexcept = default;
    };
    /** One of the two halves of a voice, at home in a Setup, heard as far as its gate is open. */
    struct Part
    {
        Setup now;
        bool open = false;
        int wait = 0;                             // samples until the gate may open (the resampler's filters fill first)
        float gate = 0.0f;
        bool runs() const noexcept { return open || gate > 0.0f; }
    };
    /** The region as sound: a state variable filter for two channels, whose corner can move. */
    struct Filter
    {
        st::dsp::Double2 s1 {}, s2 {};
        std::array<double, 4> c {}, goal {};      // a1, a2, a3, k
        void reset() noexcept { s1 = s2 = st::dsp::pair (0.0); }
        void design (double hz, double q, double rate, bool glide) noexcept;
        /** beside (or null): the band around a shelf's corner, which makes a gain on `out` a shelf without a dip. */
        void run (Region, const float* const* in, float* const* out, float* const* beside, int channels, int n) noexcept;
    };
    /** Brings a driven sound back to the level it came in with, by the energies of both over about the last 30 ms. How much gain that
        takes depends on the level: loud sound needs up to all of the drive back, quiet sound none. Three poles in a row forget a
        loud part within 0.15 s, yet a bass note's own waves leave the gain alone; where the level moves all at once they go along
        at once. Hits that ring out find the gain a little late all the same: what that comes to over about a second is the trim.
        It works in pieces of its own length (a third of a millisecond), whatever blocks the host sends. */
    struct LevelMatch
    {
        using Recent = std::array<float, 3>;
        using Pair = std::array<float, 2>;                     // a value per channel
        float gain = 1.0f, step = 0.0f, trim = 1.0f;           // now; what it gains per sample
        int left = 0;                                          // samples (oversampled) until the piece is over
        float sumIn = 0.0f;                                    // energies and means of this piece: in, driven, and with the gain
        Pair sumOut {}, sumMean {}, sumMade {}, sumMadeMean {};
        Recent in {};
        std::array<Recent, 2> out {}, mean {};
        float longIn = 0.0f;
        Pair longOut {}, longMean {};
    };
    struct Voice
    {
        Setup wanted;
        BandTone tone;
        float freq = 1000.0f, q = 1.0f;                       // as set
        float logFreq = 0.0f, logQ = 0.0f;                    // as they glide
        bool runs = false;

        Part shape, colour;
        Filter shapeFilter, colourFilter;
        st::dsp::TransientShaper shaper;
        float transient = 0.0f, sustain = 0.0f, drive = 0.0f;
        std::array<st::dsp::analog::Colour, 2> parts;
        std::array<st::dsp::analog::QuietColour, 2> quiet;
        float lastAmount = 0.0f, heldAmount = 0.0f;
        LevelMatch match;
        std::unique_ptr<st::dsp::Oversampler> up;             // of an extracted signal
    };

    std::array<Voice, kMaxBands> voices;
    double fs = 48000.0;
    int numCh = 2, factorIndex = 0, latency = 0, spectralLate = 0, tail = 0;
    float gateStep = 0.002f;
    /** How far settings get in a sub-block: a whole one, and the shorter one at the end of a host's block. */
    float whole = 0.05f, rest = 0.05f;
    int restLength = 0;
    float glideFor (int samples) const noexcept;
    int matchPiece = 16;                                       // samples (oversampled) of a LevelMatch's piece
    float matchLevel = 0.03f, matchLong = 0.001f, matchUp = 0.5f, matchDown = 0.1f;
    /** driven -> driven at the level of `still`, less `still`. most: the gain that undoes the drive. */
    void matchLevels (LevelMatch&, float* const* driven, const float* const* still, int channels, float most, int n) const noexcept;
    bool starting = true;
    st::dsp::Oversampler oversampler;
    st::dsp::DelayLine delay, amountDelay;
    st::dsp::DcBlocker dcBlocker;
    juce::AudioBuffer<float> amounts, sumLow, sumHigh;

    /** Opens, closes or changes a part for the next n samples; its gate moves from the returned value to part.gate. */
    template <typename Start> float moveGate (Part&, const Setup& wanted, bool on, int wait, int n, Start&&) noexcept;
    void runShape (Voice&, const float* const* y, const float* const* extracted, const float* open, float* gains, int pos, int n) noexcept;
    void runColour (Voice&, const float* const* in, const float* open, float drive0, int pos, int n) noexcept;
    void runVoice (Voice&, const float* amount, const float* const* y, const float* const* high, const float* const* extracted, int solo, int n) noexcept;
};

} // namespace steq
