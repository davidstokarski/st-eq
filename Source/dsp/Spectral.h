#pragma once
#include "../Params.h"

namespace steq
{

/** Per-band UI feed (relaxed atomics). */
struct BandMeter
{
    std::atomic<float> dynDb { 0.0f }, levelDb { -100.0f }, thresholdDb { -30.0f };
    std::atomic<float> amount { 0.0f };   // 0..1 of the dynamic range (of the loudest bin): also for a band whose range is 0 and whose tone follows
};

/** Spectral dynamics: for every band with spectral dynamics on, the dynamic part of the band (the difference
    between its range curve and its static curve) is applied per FFT bin, each bin compressed / expanded from
    its own level. That tames resonances that come and go inside a wide band without touching the rest.

    Runs in series after the main EQ (which applies the bands' static gains) as one STFT stage
    (linear phase, latency = FFT size). Detection uses the band's input (latency-aligned dry signal) or the
    external side chain, with
      - Density : frequency smoothing of the detector (low = groups of bins react together, high = per bin),
      - Tilt    : +3 dB/oct detector tilt around the band frequency so bright content isn't under-detected,
      - Auto threshold: long-term average detector level of the band + 6 dB.
    A free trigger range uses the loudest bin in that range for the whole band.

    A band whose tone follows its dynamics has its loud bins extracted: each bin of the band's region (ToneStage's) as far as
    it reacts, after all gains, as sound of its own beside the main signal. That also works without a range. */
class SpectralDynamics
{
public:
    static constexpr int kGrid = 64;   // display grid (log 20 Hz .. 20 kHz)
    static float gridFrequency (int i) noexcept { return 20.0f * std::pow (1000.0f, (float) i / (float) (kGrid - 1)); }
    /** FFT order for a linear-phase resolution index at a sample rate. */
    static int fftOrderFor (int resolution, double sampleRate) noexcept;

    /** Message thread (allocates). framePhase: see StftProcessor::reset (kept for every later reset). */
    void prepare (double sampleRate, int fftOrder, int numChannels, int framePhase, int maxBlockSize);
    void release() { stft.release(); order = 0; }
    void reset() noexcept;
    bool isPrepared() const noexcept { return stft.isPrepared(); }
    int getLatencySamples() const noexcept { return stft.isPrepared() ? stft.getLatencySamples() : 0; }
    int getFftOrder() const noexcept { return order; }

    /** Audio thread. */
    void setBand (int band, const BandParams&, float gainScale) noexcept;
    /** dry / sc: two latency-aligned detector channels each (sc may be null). bypassGains keeps detecting but
        leaves the audio untouched (solo). */
    void process (float* const* io, int numChannels, const float* const* dry, const float* const* sc,
                  bool bypassGains, int numSamples, bool dryMatchesMain = false) noexcept;

    /** Two channels per band of what process() extracted in its last block (silence for the others). A band on one side, mid or side
        has it in the first. */
    const float* const* getExtracted() const noexcept { return extracted.getArrayOfReadPointers(); }

    /** UI feeds. amount: 0..1 of the band's dynamic range applied around each grid frequency. */
    std::array<BandMeter, kMaxBands> meters;
    std::array<std::array<std::atomic<float>, kGrid>, kMaxBands> amount {};

private:
    struct Band
    {
        BandParams params;
        float scale = 1.0f;
        bool on = false, extracts = false, curveDirty = true, detectorDirty = true, timingDirty = true, wasOn = false;
        std::vector<float> delta, absDelta, offset, env;   // per bin: dB delta at full range, |delta|, detector offset (tilt), envelope (dB)
        std::vector<float> coefF, omcF, fwdPF, bwdPF;      // 4-bin float32 SIMD smoothing recurrence coefficients (computed in double)
        int k0 = 0, k1 = -1;                          // bins with a dynamic delta
        int d0 = 0, d1 = -1;                          // bins to detect: those, and the region's of an extracting band
        int t0 = 0, t1 = -1;                          // free trigger bins
        std::vector<float> region;                    // per bin, for an extracting band: 0..1, zero outside r0..r1
        int r0 = 0, r1 = -1;
        bool opened = false;                          // some of them react in this frame
        float avgDb = -60.0f, att = 0.5f, rel = 0.05f, maxDelta = 0.0f, weightSum = 0.0f;
    };

    st::dsp::StftProcessor stft;
    double sampleRate = 48000.0;
    int order = 0, numCh = 2, bins = 0, framePhase = 0;
    float avgCoeff = 0.01f, binWidth = 23.4375f;
    std::array<Band, kMaxBands> bands;
    std::vector<float> binHz, binLog2Hz, binLogFrac;
    std::vector<int> binLogIdx;
    std::vector<double> designFreqs;
    std::array<std::vector<float>, 10> power;      // [source * 5 + placement]
    std::array<bool, 10> powerReady {};
    std::array<std::vector<float>, 5> gainDb;      // per placement
    std::array<int, 5> gainLo {}, gainHi {};
    std::vector<float> smooth;
    std::array<int, kGrid> gridBin {};
    bool bypass = false, haveSc = false;
    juce::AudioBuffer<float> extracted;

    void design (Band&) noexcept;
    const float* detectorPower (int source, Placement) noexcept;
    void frame() noexcept;
    void detectAndApply() noexcept;
    /** Fills the extra outputs: how far each bin reacts was left in their real parts by detectAndApply(). */
    void extract() noexcept;
};

} // namespace steq
