#include "BandGroup.h"

namespace steq
{

juce::Array<int> BandGroup::membersOf (const StEqProcessor& proc, const juce::Array<int>& selection, int band, const juce::String& suffix)
{
    if (! selection.contains (band) || suffix == "dyn_lo" || suffix == "dyn_hi") return { band };      // (a trigger range is the band's own)
    static const juce::StringArray wantGain { "gain", "dyn_range", "dyn_bypass", "dyn_sc", "dyn_trig", "spectral", "spec_tilt", "trans", "sus", "sat", "tone_dyn" };
    auto takesPart = [&suffix] (const BandParams& p)
    {
        if (suffix == "q") return st::dsp::eq::hasQ (p.shape);
        if (suffix == "sat_drive") return st::dsp::eq::hasGain (p.shape) && p.tone.saturates();
        if (wantGain.contains (suffix)) return st::dsp::eq::hasGain (p.shape);
        return ! (suffix.startsWith ("dyn_") || suffix.startsWith ("spec")) || p.usesDynamics();
    };
    juce::Array<int> all;
    for (int b : selection)
        if (const auto p = proc.getBand (b); b == band || (p.used && takesPart (p))) all.add (b);
    return all;
}

float BandGroup::thresholdNow (const StEqProcessor& proc, int band) noexcept
{
    const auto p = proc.getBand (band);
    const float db = p.dynAuto ? proc.bandMeter (band).thresholdDb.load (std::memory_order_relaxed) : p.dynThresh;
    return std::isfinite (db) ? juce::jlimit (-80.0f, 0.0f, db) : p.dynThresh;
}

void BandGroup::setAutomatic (StEqProcessor& proc, const juce::Array<int>& bands, bool on)
{
    for (int b : bands)
        if (proc.getBand (b).dynAuto != on) proc.setBandValue (b, "dyn_auto", on ? 1.0f : 0.0f);
}

void BandGroup::take (const juce::Array<int>& bands, const juce::String& s)
{
    suffix = s;
    travelled = 0.0f;
    wasAutomatic = s == "dyn_thresh";
    members.clear();
    for (int b : bands)
    {
        auto& p = proc.bandParam (b, s);
        const float now = wasAutomatic ? p.convertTo0to1 (thresholdNow (proc, b)) : p.getValue();
        members.push_back ({ b, &p, now, p.getValue() });
    }
}

void BandGroup::hold (bool on)
{
    if (std::exchange (held, on) == on) return;
    for (auto& m : members)
        if (on) m.param->beginChangeGesture(); else m.param->endChangeGesture();
}

void BandGroup::write (Member& m, float n)
{
    m.param->setValueNotifyingHost (m.param->convertTo0to1 (m.param->convertFrom0to1 (juce::jlimit (0.0f, 1.0f, n))));
    m.written = m.param->getValue();
}

void BandGroup::begin (const juce::Array<int>& bands, const juce::String& s)
{
    end();
    take (bands, s);
    hold (true);
}

bool BandGroup::allInUse() const noexcept
{
    return std::all_of (members.begin(), members.end(), [this] (const Member& m) { return proc.refs.bands[(size_t) m.band].used.getBool(); });
}

void BandGroup::moveBy (float step)
{
    if (members.empty()) return;
    const auto [lowest, highest] = std::minmax_element (members.begin(), members.end(), [] (auto& a, auto& b) { return a.start < b.start; });
    moveTo (juce::jlimit (-highest->start, 1.0f - lowest->start, travelled + step));    // no further than the last one goes
}

void BandGroup::moveTo (float fromStart)
{
    if (juce::exactlyEqual (fromStart, travelled)) return;
    if (std::exchange (wasAutomatic, false))
        for (auto& m : members) setAutomatic (proc, { m.band }, false);
    travelled = fromStart;
    for (auto& m : members) write (m, m.start + travelled);
}

void BandGroup::set (float n, int from)
{
    if (std::exchange (wasAutomatic, false))
        for (auto& m : members) setAutomatic (proc, { m.band }, false);
    const auto shape = [this] (int b) { return proc.getBand (b).shape; };
    for (auto& m : members)
        write (m, suffix == "q" ? m.param->convertTo0to1 (storedQ (shape (m.band), shownQ (shape (from), m.param->convertFrom0to1 (n)))) : n);
}

void BandGroup::end()
{
    hold (false);
    members.clear();
}

void BandGroup::turn (const juce::Array<int>& bands, const juce::String& s, float steps, bool first)
{
    bool same = ! first && s == suffix && (int) members.size() == bands.size();
    for (size_t i = 0; same && i < members.size(); ++i)
        same = members[i].band == bands[(int) i] && std::abs (members[i].param->getValue() - members[i].written) < 1.0e-5f      // (moved by something else)
               && ! (s == "dyn_thresh" && proc.getBand (members[i].band).dynAuto);
    if (! same) take (bands, s);
    if (members.empty()) return;
    auto& p = *members.front().param;
    const auto& range = p.getNormalisableRange();
    hold (true);
    moveBy (steps * (st::feel::isDecibels (p) ? st::feel::wheelDb / (range.end - range.start) : st::feel::wheelStep));
    hold (false);
}

//==============================================================================
GroupKnob::GroupKnob (StEqProcessor& p, int b, const juce::String& suffix)
    : st::Knob (p.bandParam (b, suffix), &p.undoManager, ""), TakesOthers (p, b), main (std::make_unique<Link> (*this, suffix))
{
    getResetValue = [this]
    {
        // the menu's reset comes without a press: it is ours until the gesture that follows is over (there may be none)
        if (! pressed)
        {
            resetting = true;
            juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<GroupKnob> (this)] { if (safe != nullptr) safe->resetting = false; });
        }
        return param.convertFrom0to1 (param.getDefaultValue());
    };
}

void GroupKnob::setRing (const juce::String& suffix, const juce::String& label)
{
    setRimParameter (&proc.bandParam (band, suffix), label, false);
    ring = std::make_unique<Link> (*this, suffix);
}

void GroupKnob::mouseDown (const juce::MouseEvent& e)
{
    const juce::ScopedValueSetter<bool> p (pressed, true);
    st::Knob::mouseDown (e);
}

void GroupKnob::mouseDoubleClick (const juce::MouseEvent& e)
{
    const juce::ScopedValueSetter<bool> p (pressed, true);
    st::Knob::mouseDoubleClick (e);
}

void GroupKnob::mouseDrag (const juce::MouseEvent& e)
{
    const juce::ScopedValueSetter<bool> p (pressed, true), m (turning, true);
    st::Knob::mouseDrag (e);
}

void GroupKnob::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    const juce::ScopedValueSetter<bool> p (pressed, true), m (turning, true);
    st::Knob::mouseWheelMove (e, w);
}

GroupScale::GroupScale (StEqProcessor& p, int b)
    : st::FrequencyScale (p.bandParam (b, "freq"), p.bandParam (b, "q"), &p.undoManager), TakesOthers (p, b), width (*this, "q") {}

void GroupScale::mouseDown (const juce::MouseEvent& e)
{
    const juce::ScopedValueSetter<bool> p (pressed, true);
    st::FrequencyScale::mouseDown (e);
}

void GroupScale::mouseDrag (const juce::MouseEvent& e)
{
    const juce::ScopedValueSetter<bool> p (pressed, true), m (turning, true);
    st::FrequencyScale::mouseDrag (e);
}

void GroupScale::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    const juce::ScopedValueSetter<bool> p (pressed, true), m (turning, true);
    st::FrequencyScale::mouseWheelMove (e, w);
}

//==============================================================================
TakesOthers::Link::Link (TakesOthers& c, const juce::String& s) : control (c), suffix (s), param (c.proc.bandParam (c.band, s)), others (c.proc)
{
    param.addListener (this);
}

void TakesOthers::Link::parameterGestureChanged (int, bool begins)
{
    if (! begins) { others.end(); control.resetting = false; return; }
    if (! (control.pressed || control.resetting || control.isTyping()) || control.getSelection == nullptr) return;
    auto bands = BandGroup::membersOf (control.proc, control.getSelection(), control.band, suffix);
    bands.removeFirstMatchingValue (control.band);
    start = param.getValue();
    if (! bands.isEmpty()) others.begin (bands, suffix);
}

void TakesOthers::Link::parameterValueChanged (int, float value)
{
    // (automation of this parameter can arrive on the audio thread during a drag)
    if (! juce::MessageManager::existsAndIsCurrentThread() || ! others.isActive() || ! (control.pressed || control.resetting || control.isTyping())) return;
    if (control.turning) others.moveTo (value - start);
    else others.set (value, control.band);
}

} // namespace steq
