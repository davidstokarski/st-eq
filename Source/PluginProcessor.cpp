#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "FactoryPresets.h"

using namespace steq;

namespace
{
    constexpr int kChunk = 256;   // processing chunk size (dynamic bands slice internally to 32)
}

StEqProcessor::StEqProcessor()
    : ProcessorBase (BusesProperties().withInput ("Input", juce::AudioChannelSet::stereo(), true)
                                      .withOutput ("Output", juce::AudioChannelSet::stereo(), true)
                                      .withInput ("Sidechain", juce::AudioChannelSet::stereo(), false),
                     createParameterLayout()),
      worker (refs, engine, watcher)
{
    refs.bind (apvts);
    registerFactoryPresets (presets);
    // A new instance has the analog cuts and bell slopes. Their defaults are off, for sessions and presets from before there was a choice.
    // Nobody has changed anything by that: it is no undo step, and the preset isn't modified.
    for (auto& id : { ids::analogCuts, ids::bellSlopes })
        if (auto* p = apvts.getParameter (id)) p->setValueNotifyingHost (1.0f);
    apvts.copyState();   // (takes the value into the state now, not with the timer)
    undoManager.clearUndoHistory();
    std::vector<float> fresh;
    for (auto* p : getParameters()) fresh.push_back (p->getValue());
    presets.slotRestored (fresh);
    // 3D mode is the instance's display / depth setting, not part of the sound: presets and A/B leave it alone
    presets.keepParameters = { ids::mode3d };
    ab.keepParameters = { ids::mode3d };

    // ST EQ identity: a neutral, slightly violet charcoal display (instead of ST Sat's red haze), a warm white
    // response curve that picks up the bands' colours, and a light-grey analyser.
    auto& theme = st::Theme::get();
    theme.displayTop  = juce::Colour (0xff27252c);
    theme.displayGlow = juce::Colour (0xff3b3a43);
    theme.bg0 = juce::Colour (0xff111013);
    theme.bg1 = juce::Colour (0xff18171b);
    theme.bg2 = juce::Colour (0xff1f1e23);
    theme.bg3 = juce::Colour (0xff29282e);
    theme.bg4 = juce::Colour (0xff36353c);
    theme.stroke = juce::Colour (0xff36353b);
    theme.strokeSoft = juce::Colour (0xff201f24);
    theme.glassPanel = juce::Colour (0xa8292830);
    theme.spectrum = juce::Colour (0xffd9d7e0);
    theme.curve = juce::Colour (0xfff5f1ec);
    st::Knob::setDoubleClickEntersValue (true);   // double-click types a value, Cmd-click resets
    for (auto& id : modeParameterIds()) apvts.addParameterListener (id, this);
}

juce::StringArray StEqProcessor::modeParameterIds()
{
    // Anything that changes the latency / processing layout: mode, resolution, and whether any band uses
    // spectral dynamics (the STFT stage only runs while one exists) or a saturation (oversampled only then).
    juce::StringArray a { ids::mode, ids::resolution };
    for (int b = 0; b < kMaxBands; ++b)
        for (auto* s : { "spectral", "used", "sat" }) a.add (ids::band (b, s));
    return a;
}

bool StEqProcessor::anySpectralBand() const noexcept
{
    for (auto& b : refs.bands)
        if (b.used.getBool() && b.spectral.getBool()) return true;
    return false;
}

bool StEqProcessor::anySaturatedBand() const noexcept
{
    for (auto& b : refs.bands)
        if (b.used.getBool() && b.sat.getInt() != (int) Saturation::off) return true;
    return false;
}

StEqProcessor::~StEqProcessor()
{
    unregisterInstance();   // first: views of this instance (elsewhere) still use its members
    for (auto& id : modeParameterIds()) apvts.removeParameterListener (id, this);
    cancelPendingUpdate();
    worker.stop();
}

bool StEqProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto in = layouts.getMainInputChannelSet();
    const auto out = layouts.getMainOutputChannelSet();
    if (out != juce::AudioChannelSet::mono() && out != juce::AudioChannelSet::stereo()) return false;
    if (in != out) return false;

    if (layouts.inputBuses.size() > 1)
    {
        const auto sc = layouts.getChannelSet (true, 1);
        if (! sc.isDisabled() && sc != juce::AudioChannelSet::mono() && sc != juce::AudioChannelSet::stereo())
            return false;
    }
    return true;
}

bool StEqProcessor::hasSidechain() const
{
    if (auto* bus = getBus (true, 1))
        return bus->isEnabled() && bus->getNumberOfChannels() > 0;
    return false;
}

void StEqProcessor::prepareToPlay (double sampleRate, int)
{
    prepareShell (sampleRate);
    scAnalyzer.prepare (sampleRate);

    currentRate = sampleRate;
    currentChannels = juce::jlimit (1, 2, getMainBusNumOutputChannels());

    worker.stop();
    engine.prepare (sampleRate, kChunk, currentChannels, (ProcMode) juce::jlimit (0, 2, refs.mode.getInt()), refs.resolution.getInt(), anySpectralBand(), anySaturatedBand());
    watcher.mark();
    worker.start();
    prepared.store (true, std::memory_order_release);
    setLatencySamples (engine.getLatencySamples());
}

void StEqProcessor::releaseResources()
{
    worker.stop();
}

void StEqProcessor::applyModeChange()
{
    if (! prepared.load (std::memory_order_acquire)) return;
    const auto mode = (ProcMode) juce::jlimit (0, 2, refs.mode.getInt());
    const int res = juce::jlimit (0, 4, refs.resolution.getInt());
    const bool spectral = anySpectralBand(), saturated = anySaturatedBand();
    if (! engine.needsModeChange (mode, res, spectral, saturated))
        return;

    // Re-preparing the convolver allocates: pause processing (the wrapper outputs silence for the
    // few blocks this takes), rebuild, restart the FIR worker, then tell the host the new latency.
    worker.stop();
    suspendProcessing (true);
    engine.setMode (mode, res, spectral, saturated);
    engine.reset();
    watcher.mark();
    suspendProcessing (false);
    worker.start();
    setLatencySamples (engine.getLatencySamples());
}

void StEqProcessor::refreshFirNow()
{
    worker.stop();
    worker.computeNow();
}

//==============================================================================
void StEqProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    st::dsp::FastNoDenormals noDenormals;
    if (! prepared.load (std::memory_order_acquire)) return;

    auto main = getBusBuffer (buffer, false, 0);
    const int total = buffer.getNumSamples();
    if (total <= 0) return;
    const int numIn = getMainBusNumInputChannels();
    for (int c = numIn; c < main.getNumChannels(); ++c)
        main.clear (c, 0, total);

    const int channels = juce::jmin (2, main.getNumChannels());
    if (channels == 0) return;

    auto sanitize = [] (float* p, int n) noexcept
    {
        st::dsp::Float4 acc = st::dsp::four (0.0f);
        int i = 0;
        for (; i + 4 <= n; i += 4) acc += st::dsp::load4 (p + i);
        float sum = st::dsp::lane (acc, 0) + st::dsp::lane (acc, 1) + st::dsp::lane (acc, 2) + st::dsp::lane (acc, 3);
        for (; i < n; ++i) sum += p[i];
        if (! std::isfinite (sum))
            for (int k = 0; k < n; ++k)
                if (! std::isfinite (p[k])) p[k] = 0.0f;
    };
    for (int c = 0; c < channels; ++c) sanitize (main.getWritePointer (c), total);

    juce::AudioBuffer<float> sc;
    const bool scOn = hasSidechain();
    if (scOn) sc = getBusBuffer (buffer, true, 1);
    const int scChannels = (scOn && sc.getNumSamples() >= total) ? juce::jmin (2, sc.getNumChannels()) : 0;
    for (int c = 0; c < scChannels; ++c) sanitize (sc.getWritePointer (c), total);

    inputMeter.push (main, total);
    preAnalyzer.push (main, total);
    if (scChannels > 0) scAnalyzer.push (sc, total);

    if (watcher.take())
    {
        GlobalSettings g;
        g.outGainDb = refs.outGain.get();
        g.pan = refs.outPan.get() * 0.01f;
        g.autoGain = refs.autoGain.getBool();
        g.gainScale = refs.readGainScale();
        g.phaseInvert = refs.phaseInv.getBool();
        g.character = (Character) juce::jlimit (0, 2, refs.character.getInt());
        g.bypass = refs.bypass.getBool();
        g.panMidSide = refs.panMode.getInt() == 1;
        g.analogCuts = refs.analogCuts.getBool();

        const bool scaleChanged = ! juce::exactlyEqual (g.gainScale, engine.getGainScale());
        engine.setGlobal (g);
        for (int b = 0; b < kMaxBands; ++b)
            if (refs.bands[(size_t) b].used.getBool() || engine.isBandUsed (b) || scaleChanged)
                engine.setBand (b, refs.readBand (b));
    }
    engine.setSolo (soloBand.load (std::memory_order_relaxed), soloTrigger.load (std::memory_order_relaxed));

    for (int start = 0; start < total; start += kChunk)
    {
        const int n = juce::jmin (kChunk, total - start);
        float* io[2] = { main.getWritePointer (0, start), channels > 1 ? main.getWritePointer (1, start) : nullptr };
        const float* scp[2] = { scChannels > 0 ? sc.getReadPointer (0, start) : nullptr,
                                scChannels > 1 ? sc.getReadPointer (1, start) : nullptr };
        engine.process (io, channels, scChannels > 0 ? scp : nullptr, scChannels, n);
    }

    outputMeter.push (main, total);
    postAnalyzer.push (main, total);
}

//==============================================================================
int StEqProcessor::getNumUsedBands() const noexcept
{
    int n = 0;
    for (int b = 0; b < kMaxBands; ++b) n += refs.bands[(size_t) b].used.getBool() ? 1 : 0;
    return n;
}

void StEqProcessor::setValue (const juce::String& id, float plain)
{
    if (auto* p = apvts.getParameter (id))
    {
        p->beginChangeGesture();
        p->setValueNotifyingHost (p->convertTo0to1 (plain));
        p->endChangeGesture();
    }
}

void StEqProcessor::clearDynamics (const juce::Array<int>& bands)
{
    for (int b : bands)
        for (auto* s : { "dyn_range", "tone_dyn" }) setBandValue (b, s, 0.0f);
}

void StEqProcessor::clearTone (const juce::Array<int>& bands)
{
    for (int b : bands)
        for (auto* s : { "trans", "sus", "sat", "sat_drive", "tone_dyn" })
            if (auto& p = bandParam (b, s); ! juce::exactlyEqual (p.getValue(), p.getDefaultValue())) setBandValue (b, s, p.convertFrom0to1 (p.getDefaultValue()));
}

void StEqProcessor::setBandValue (int band, const juce::String& suffix, float plain)
{
    setValue (ids::band (band, suffix), plain);
}

void StEqProcessor::setBandShape (int band, Shape shape)
{
    const auto p = getBand (band);
    if (p.shape == shape) return;
    const float q = storedQ (shape, shownQ (p.shape, p.q));
    setBandValue (band, "shape", (float) (int) shape);
    if (! juce::exactlyEqual (q, p.q)) setBandValue (band, "q", q);
    // a cut (usually 24 dB/oct) or shelf becomes the classic bell; a flat top is something to ask for
    if (shape == Shape::bell && refs.bellSlopes.getBool() && refs.bands[(size_t) band].slope.getInt() != kClassicBellSlope)
        setBandValue (band, "slope", (float) kClassicBellSlope);
}

void StEqProcessor::setBandSlope (int band, int slope)
{
    const auto shape = getBand (band).shape;
    slope = offeredSlope (shape, slope);
    if (shape == Shape::bell && slope != kClassicBellSlope && ! refs.bellSlopes.getBool())
    {
        // The first steep bell of a session from before there were any: the other bells' slopes did nothing so far and may hold
        // anything. They are set to what they sound like, then slopes count.
        for (int b = 0; b < kMaxBands; ++b)
            if (getBand (b).shape == Shape::bell && refs.bands[(size_t) b].slope.getInt() != kClassicBellSlope)
                setBandValue (b, "slope", (float) kClassicBellSlope);
        setValue (ids::bellSlopes, 1.0f);
    }
    setBandValue (band, "slope", (float) slope);
}

/** Factory presets (Init, too) are this version's: they have the analog cuts and bell slopes. */
void StEqProcessor::prepareState (juce::ValueTree& state, const juce::ValueTree&, Origin origin) const
{
    if (origin != Origin::factoryPreset) return;
    for (auto& id : { ids::analogCuts, ids::bellSlopes })
        if (auto p = state.getChildWithProperty ("id", id); p.isValid()) p.setProperty ("value", 1.0f, nullptr);
}

int StEqProcessor::addBand (Shape shape, float freq, float gain, float q, int slope, Placement place, bool newTransaction)
{
    int slot = -1;
    for (int b = 0; b < kMaxBands; ++b)
        if (! refs.bands[(size_t) b].used.getBool()) { slot = b; break; }
    if (slot < 0) return -1;

    if (newTransaction) undoManager.beginNewTransaction ("Add band");
    for (auto& s : ids::bandSuffixes)
    {
        auto& p = bandParam (slot, s);
        p.setValueNotifyingHost (p.getDefaultValue());
    }
    setBandValue (slot, "shape", (float) (int) shape);
    setBandValue (slot, "freq", freq);
    setBandValue (slot, "gain", gain);
    setBandValue (slot, "q", q);
    setBandSlope (slot, slope);
    setBandValue (slot, "place", (float) (int) place);
    setBandValue (slot, "used", 1.0f);
    return slot;
}

void StEqProcessor::removeBand (int band)
{
    if (! juce::isPositiveAndBelow (band, kMaxBands)) return;
    if (soloBand.load() == band) soloBand = -1;
    for (auto& s : ids::bandSuffixes)
    {
        auto& p = bandParam (band, s);
        p.beginChangeGesture();
        p.setValueNotifyingHost (p.getDefaultValue());
        p.endChangeGesture();
    }
}

juce::String StEqProcessor::bandsToText (const juce::Array<int>& bands) const
{
    juce::XmlElement root ("STEQBands");
    root.setAttribute ("bell_slopes", 1);   // a bell's slope is what it sounds like (without this: from a version where it did nothing)
    for (int b : bands)
    {
        if (! juce::isPositiveAndBelow (b, kMaxBands)) continue;
        auto* e = root.createNewChildElement ("Band");
        for (auto& s : ids::bandSuffixes)
            if (s != "used")
                e->setAttribute (s, (double) apvts.getRawParameterValue (ids::band (b, s))->load());
        if (const auto p = getBand (b); p.shape == Shape::bell) e->setAttribute ("slope", p.slope);
    }
    return root.toString (juce::XmlElement::TextFormat().singleLine());
}

juce::Array<int> StEqProcessor::pasteBands (const juce::String& text, bool newTransaction)
{
    juce::Array<int> added;
    auto xml = juce::parseXML (text);
    if (xml == nullptr || ! xml->hasTagName ("STEQBands")) return added;

    if (newTransaction) undoManager.beginNewTransaction ("Paste bands");
    for (auto* e : xml->getChildWithTagNameIterator ("Band"))
    {
        const int slot = addBand ((Shape) e->getIntAttribute ("shape"), (float) e->getDoubleAttribute ("freq", 1000.0),
                                  (float) e->getDoubleAttribute ("gain"), (float) e->getDoubleAttribute ("q", 1.0), 1, Placement::stereo, false);
        if (slot < 0) break;
        for (auto& s : ids::bandSuffixes)
            if (s != "used" && s != "slope" && e->hasAttribute (s))
                setBandValue (slot, s, (float) e->getDoubleAttribute (s));
        if (e->hasAttribute ("slope") && (getBand (slot).shape != Shape::bell || xml->getBoolAttribute ("bell_slopes")))
            setBandSlope (slot, juce::roundToInt (e->getDoubleAttribute ("slope")));
        added.add (slot);
    }
    return added;
}

std::unique_ptr<juce::Component> StEqProcessor::createStripView()
{
    return std::make_unique<steq::EqStrip> (*this);
}

st::InstanceRegistry::Card StEqProcessor::getCard() const
{
    return { "EQ", "M1.5 10.5C5 10.5 5.6 4 8.6 4S11.6 13 14 13S16 10.5 16.5 10.5", steq::modeNames[refs.mode.getInt()] };
}

juce::AudioProcessorEditor* StEqProcessor::createEditor()
{
    return new StEqEditor (*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new StEqProcessor();
}
