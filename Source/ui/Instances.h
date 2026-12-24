#pragma once
#include "EqDisplay.h"

namespace steq
{

//==============================================================================
/** The other ST EQ instances in this session (st::InstanceRegistry): a spectrum per instance (read from its
    analyser tap without disturbing it), the collision reference (loudest of the instances taking part, per
    analyser point) and how strongly each one collides with this instance. Message thread. */
class InstanceHub : private st::InstanceRegistry::Listener
{
public:
    explicit InstanceHub (StEqProcessor& own);
    ~InstanceHub() override;

    struct Entry
    {
        StEqProcessor* proc = nullptr;
        juce::WeakReference<st::ProcessorBase> ref;
        std::unique_ptr<st::SpectrumAnalyzer> spectrum;
        bool collide = true;      // part of the collision reference
        float collision = 0.0f;   // 0..1, smoothed peak collision with this instance
    };

    const std::vector<std::unique_ptr<Entry>>& getOthers() const noexcept { return others; }
    int getNumInstances() const noexcept { return (int) others.size() + 1; }

    /** Analyser mapping must match the display's (tilt, points). */
    void setAnalyzer (const AnalyzerSettings&);
    /** Updates spectra and collisions (only while `active`: panel open or collisions shown). */
    void update (double dt, const st::SpectrumAnalyzer& ownPost, bool active);
    /** How strongly instance `p` collides with this one (0 for this instance or unknown ones). */
    float collisionFor (const st::ProcessorBase& p) const;
    /** Collision reference for the display, or null when no other instance takes part. */
    const std::vector<float>* getReference() const noexcept { return hasReference ? &reference : nullptr; }

    /** Called synchronously when the list changes (rows may reference an instance that is going away). */
    std::function<void()> onListChanged;

private:
    StEqProcessor& own;
    std::vector<std::unique_ptr<Entry>> others;
    std::vector<float> reference;
    bool hasReference = false;
    st::SpectrumAnalyzer::Options options;

    void rebuild();
    void instancesChanged() override { rebuild(); }
    void instanceRemoved (uint64_t uid, st::ProcessorBase* local) override;
};

//==============================================================================
/** ST EQ's card in the multiview (st::MultiView, via StEqProcessor::createStripView): the curve with what the dynamics
    are doing to it, the spectrum behind it, and when it is open the bands' dots to drag and the selected band's knobs.
    Double-click the open picture to add a band. */
class EqStrip : public st::CardView
{
public:
    explicit EqStrip (StEqProcessor&);

    int getSelectedBand() const noexcept { return selected; }
    /** Where a frequency and a gain are in the picture. */
    juce::Point<float> getPointFor (float hz, float db, juce::Rectangle<float> picture) const;

    void mouseDoubleClick (const juce::MouseEvent&) override;

private:
    static constexpr int numPoints = 200;
    struct Drawn
    {
        BandParams params;
        float live = 0.0f, scale = 1.0f;
        std::array<float, (size_t) numPoints + 1> db {};
    };
    StEqProcessor& proc;
    st::card::Spectrum spectrum;
    std::array<Drawn, (size_t) kMaxBands> bands;
    st::Animated range { 8.0f, 8.0f };
    int selected = -1;
    bool fresh = true;

    juce::Array<int> usedBands() const;
    float dotDb (const BandParams&) const;
    void showShapeMenu();
    void paintPicture (juce::Graphics&, juce::Rectangle<float>, Mode) override;
    bool advance (double dt) override;
    Heading getHeading() const override;
    std::vector<Handle> getHandles (juce::Rectangle<float>) const override;
    std::vector<KnobSpec> getKnobs() const override;
};

} // namespace steq
