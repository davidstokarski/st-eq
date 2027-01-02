#pragma once
#include "../PluginProcessor.h"

namespace steq
{

/** One parameter of several bands, edited together. Moved, every band keeps its distance to the others, limited by the
    parameter's ends, and has it back when the same move comes back; set (typed, reset), all get the same value. Each band is a
    gesture of its own for the host; the undo step is the caller's. Message thread. */
class BandGroup
{
public:
    explicit BandGroup (StEqProcessor& p) noexcept : proc (p) {}
    ~BandGroup() { end(); }

    /** Who takes part when `suffix` of `band` is edited: the whole selection if the band is in it, else the band alone. Of the
        others only those the control acts on: with a gain for gain, range, tone and the switches of the dynamics, saturated ones
        for the drive, dynamic ones for the dials of the dynamics. */
    static juce::Array<int> membersOf (const StEqProcessor&, const juce::Array<int>& selection, int band, const juce::String& suffix);

    /** A threshold starts where it is now, also on automatic, and the first move makes it a manual one. */
    void begin (const juce::Array<int>& bands, const juce::String& suffix);
    bool isActive() const noexcept { return ! members.empty(); }
    /** False once one of its bands is gone. */
    bool allInUse() const noexcept;
    /** By a part of the parameter's whole travel, from where the group is / was at begin(). */
    void moveBy (float step);
    void moveTo (float fromStart);
    /** from: the band it is the value of. The Q of other shapes goes by its number as shown. */
    void set (float normalised, int from);
    void end();

    /** One event of the wheel; the events of a turn (`first` begins one) share their start. */
    void turn (const juce::Array<int>& bands, const juce::String& suffix, float steps, bool first);

    /** The value a band's threshold has now, automatic or not. */
    static float thresholdNow (const StEqProcessor&, int band) noexcept;
    /** Automatic thresholds on or off, as complete gestures. */
    static void setAutomatic (StEqProcessor&, const juce::Array<int>& bands, bool on);

private:
    struct Member { int band; juce::RangedAudioParameter* param; float start, written; };
    StEqProcessor& proc;
    std::vector<Member> members;
    juce::String suffix;
    float travelled = 0.0f;
    bool wasAutomatic = false, held = false;

    void take (const juce::Array<int>& bands, const juce::String&);
    void hold (bool);
    void write (Member&, float normalised);
};

/** A control of the island that, with several bands selected, takes the others along: a drag and the wheel move them by the same
    amount, a typed value and a reset set them all. It listens to the gestures on its own parameters while it is the one being
    used; what the host automates, or the display edits, stays with the band it is meant for. */
class TakesOthers
{
public:
    TakesOthers (StEqProcessor& p, int b) : proc (p), band (b) {}
    virtual ~TakesOthers() = default;
    /** The bands that are selected now. */
    std::function<juce::Array<int>()> getSelection;

protected:
    struct Link : juce::AudioProcessorParameter::Listener
    {
        Link (TakesOthers&, const juce::String& suffix);
        ~Link() override { param.removeListener (this); }
        void parameterValueChanged (int, float) override;
        void parameterGestureChanged (int, bool) override;
        TakesOthers& control;
        const juce::String suffix;
        juce::RangedAudioParameter& param;
        BandGroup others;
        float start = 0.0f;
    };
    StEqProcessor& proc;
    const int band;
    bool pressed = false, turning = false, resetting = false;     // in a mouse handler, as a drag or the wheel; a reset from the menu
    virtual bool isTyping() const noexcept = 0;
};

class GroupKnob : public st::Knob, public TakesOthers
{
public:
    GroupKnob (StEqProcessor&, int band, const juce::String& suffix);

    /** The ring edits another parameter of the band. */
    void setRing (const juce::String& suffix, const juce::String& label);

    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;

private:
    std::unique_ptr<Link> main, ring;
    bool isTyping() const noexcept override { return valueEntry.isOpen(); }
};

/** The island's scale: its grips move the Q of all selected bands; the frequency is the band's own. */
class GroupScale : public st::FrequencyScale, public TakesOthers
{
public:
    GroupScale (StEqProcessor&, int band);

    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

private:
    Link width;
    bool isTyping() const noexcept override { return valueEntry.isOpen(); }
};

} // namespace steq
