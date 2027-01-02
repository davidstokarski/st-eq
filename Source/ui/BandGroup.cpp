#include "BandGroup.h"

namespace steq
{

juce::Array<int> BandGroup::membersOf (const StEqProcessor& proc, const juce::Array<int>& selection, int band, const juce::String& suffix)
{
    if (! selection.contains (band)) return { band };
    auto takesPart = [&suffix] (const BandParams& p)
    {
        if (suffix == "q") return st::dsp::eq::hasQ (p.shape);
        if (suffix == "sat_drive") return st::dsp::eq::hasGain (p.shape) && p.tone.saturates();
        if (suffix == "gain" || suffix == "dyn_range" || suffix == "trans" || suffix == "sus" || suffix == "sat" || suffix == "tone_dyn") return st::dsp::eq::hasGain (p.shape);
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

void BandGroup::set (float n)
{
    if (std::exchange (wasAutomatic, false))
        for (auto& m : members) setAutomatic (proc, { m.band }, false);
    for (auto& m : members) write (m, n);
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
    : st::Knob (p.bandParam (b, suffix), &p.undoManager, ""), proc (p), band (b), main (std::make_unique<Link> (*this, suffix))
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

GroupKnob::~GroupKnob() = default;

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
    const juce::ScopedValueSetter<bool> p (pressed, true), m (moving, true);
    st::Knob::mouseDrag (e);
}

void GroupKnob::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    const juce::ScopedValueSetter<bool> p (pressed, true), m (moving, true);
    st::Knob::mouseWheelMove (e, w);
}

GroupKnob::Link::Link (GroupKnob& k, const juce::String& s) : knob (k), suffix (s), param (k.proc.bandParam (k.band, s)), others (k.proc)
{
    param.addListener (this);
}

void GroupKnob::Link::parameterGestureChanged (int, bool begins)
{
    if (! begins) { others.end(); knob.resetting = false; return; }
    if (! knob.isInUse() || knob.getSelection == nullptr) return;
    auto bands = BandGroup::membersOf (knob.proc, knob.getSelection(), knob.band, suffix);
    bands.removeFirstMatchingValue (knob.band);
    start = param.getValue();
    if (! bands.isEmpty()) others.begin (bands, suffix);
}

void GroupKnob::Link::parameterValueChanged (int, float value)
{
    // (automation of this parameter can arrive on the audio thread during a drag)
    if (! juce::MessageManager::existsAndIsCurrentThread() || ! others.isActive() || ! knob.isInUse()) return;
    if (knob.moving) others.moveTo (value - start);
    else others.set (value);
}

} // namespace steq
