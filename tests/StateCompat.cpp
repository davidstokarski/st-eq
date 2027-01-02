// Sessions, presets and automation of released versions must come back unchanged: loads states saved by the real
// 0.1.0 / 0.1.1 and 0.2.9 binaries (tests/fixtures, see the README there) and compares every parameter, the latency and the sound.
//   StEqPluginTests --state-compat
#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "StateFixtures.h"
#include <st_shell/testing/st_test_app.h>
#if JUCE_MAC
 #include <AudioToolbox/AudioToolbox.h>
 #include <dlfcn.h>
 #pragma clang diagnostic ignored "-Wnullable-to-nonnull-conversion"   // AudioToolbox C API in tests
#endif

using namespace steq;

int runStateCompat (int& numChecks);

namespace
{
// Normalised values. The table has 9 decimals and log / skew ranges go through pow / log, which may differ in the last
// bit of a float between platforms: 1e-6 is a few of those bits, and far below any parameter's smallest step.
constexpr float kValueTolerance = 1.0e-6f;
// Plain values, relative to the size of the value (or of the range, around 0).
constexpr double kPlainTolerance = 2.0e-6;

/** Released versions that share one parameter table. */
struct Release
{
    juce::StringArray versions;     // the last one's sound is the reference
    juce::String table;             // "<table>-params.csv", "<table>-host.csv", "<table>-<state>.f32.gz"
    int numParams;
    juce::String preset;            // the one in the preset_* states
    bool laterConvolver;            // its convolver came one partition later; the host makes up for what the plug-in reports
    juce::StringArray states, sounds;
};
const juce::StringArray commonStates { "default", "dense", "dense_audible", "mix", "preset_a", "preset_b", "preset_saved",
                                       "sweep000", "sweep010", "sweep025", "sweep050", "sweep075", "sweep090", "sweep100" };
juce::StringArray with (juce::StringArray a, const juce::String& s) { a.add (s); return a; }
const Release release01 { { "0.1.0", "0.1.1" }, "released", 563, "Vocal De-Harsh", true, commonStates, { "dense_audible", "mix", "preset_b" } };
const Release release029 { { "0.2.9" }, "0.2.9", 565, "Podcast Voice", false, with (commonStates, "steep"), { "dense_audible", "mix", "preset_b", "steep" } };

// Instances live on the heap here: several of them on the stack are too much for the 1 MB a Windows program has.
int checks = 0, failures = 0;
void check (bool ok, const juce::String& what)
{
    ++checks;
    if (! ok) { ++failures; std::cout << "FAIL: " << what << "\n"; }
}

/** Many comparisons of one kind as one check: reports how many failed and the first few. */
struct Tally
{
    juce::String what;
    int count = 0, bad = 0;
    juce::StringArray examples;
    double worst = 0.0;

    explicit Tally (const juce::String& w) : what (w) {}
    ~Tally() { check (bad == 0 && count > 0, what + ": " + juce::String (bad) + " of " + juce::String (count) + " wrong. " + examples.joinIntoString ("; ")); }
    void add (bool ok, const juce::String& example)
    {
        ++count;
        if (! ok) { ++bad; if (examples.size() < 6) examples.add (example); }
    }
    void isNear (double got, double expected, double tolerance, const juce::String& name)
    {
        const double d = std::abs (got - expected);
        worst = juce::jmax (worst, d);
        add (d <= tolerance, name + " = " + juce::String (got, 7) + ", was " + juce::String (expected, 7));
    }
};

//==============================================================================
/** A fixture file (embedded, so the tool runs anywhere); ".gz" files come back unpacked. Empty when missing. */
juce::MemoryBlock fixture (const juce::String& fileName)
{
    for (int i = 0; i < StateFixtures::namedResourceListSize; ++i)
    {
        if (fileName != StateFixtures::originalFilenames[i]) continue;
        int size = 0;
        const char* data = StateFixtures::getNamedResource (StateFixtures::namedResourceList[i], size);
        juce::MemoryBlock mb;
        if (! fileName.endsWith (".gz")) { mb.append (data, (size_t) size); return mb; }
        juce::MemoryInputStream in (data, (size_t) size, false);
        juce::GZIPDecompressorInputStream z (&in, false, juce::GZIPDecompressorInputStream::gzipFormat);
        z.readIntoMemoryBlock (mb);
        return mb;
    }
    check (false, "fixture " + fileName + " is there");
    return {};
}

juce::StringArray csvRow (const juce::String& line)
{
    juce::StringArray a;
    juce::String cell;
    bool quoted = false;
    for (auto t = line.getCharPointer(); ! t.isEmpty();)
    {
        const auto c = t.getAndAdvance();
        if (c == '"' && quoted && *t == '"') { cell << '"'; ++t; }
        else if (c == '"') quoted = ! quoted;
        else if (c == ',' && ! quoted) { a.add (cell); cell.clear(); }
        else cell << juce::String::charToString (c);
    }
    a.add (cell);
    return a;
}

/** The parameter table of the released plug-in. */
struct Released
{
    struct Param
    {
        juce::String id, name, label, choices;
        juce::uint32 hostId = 0;
        float def = 0.0f;
        int steps = 0;
        std::map<int, juce::String> text;            // percent of the range -> host text
        std::map<juce::String, float> values;        // state -> normalised value the old plug-in had after loading it
    };
    const Release& release;
    std::vector<Param> params;                       // in host order (without the VST3 wrapper's own bypass)
    std::map<juce::String, int> latency;
    std::vector<juce::uint32> auList;

    explicit Released (const Release& rel) : release (rel)
    {
        auto lines = juce::StringArray::fromLines (fixture (release.table + "-params.csv").toString());
        const auto head = csvRow (lines[0]);
        for (int l = 1; l < lines.size(); ++l)
        {
            const auto c = csvRow (lines[l]);
            if (c.size() != head.size()) continue;
            auto at = [&] (const char* column) { return c[head.indexOf (column)]; };
            if (at ("param_id") == "-") continue;
            Param p;
            p.id = at ("param_id");
            p.name = at ("name");
            p.label = at ("label");
            p.choices = at ("choices");
            p.hostId = (juce::uint32) at ("vst3_id").getLargeIntValue();
            p.def = at ("default").getFloatValue();
            p.steps = at ("steps").getIntValue();
            for (int i = 0; i < head.size(); ++i)
                if (head[i].startsWith ("text_")) p.text[head[i].substring (5).getIntValue()] = c[i];
            for (auto& s : release.states)
            {
                const int column = head.indexOf (s, false, head.indexOf ("text_100"));   // after the parameter's own "default"
                p.values[s] = c[column].getFloatValue();
            }
            params.push_back (p);
        }
        for (auto& line : juce::StringArray::fromLines (fixture (release.table + "-host.csv").toString()))
        {
            const auto c = csvRow (line);
            if (c[0].startsWith ("latency_")) latency[c[0].substring (8)] = c[1].getIntValue();
            if (c[0] == "au_parameter_list") for (int i = 1; i < c.size(); ++i) auList.push_back ((juce::uint32) c[i].getLargeIntValue());
        }
    }
};

juce::RangedAudioParameter* ranged (juce::AudioProcessorParameter* p) { return dynamic_cast<juce::RangedAudioParameter*> (p); }
int stepsOf (const juce::AudioProcessorParameter& p) { return p.getNumSteps() < 1000 ? p.getNumSteps() : 0; }

/** Host-side ID of a parameter, as the JUCE VST3 and AU wrappers make it. */
juce::uint32 hostIdOf (const juce::String& paramId) { return (juce::uint32) paramId.hashCode() & 0x7fffffffu; }

void load (StEqProcessor& p, const juce::MemoryBlock& mb)
{
    p.setStateInformation (mb.getData(), (int) mb.getSize());
}

juce::MemoryBlock save (StEqProcessor& p)
{
    juce::MemoryBlock mb;
    p.getStateInformation (mb);
    return mb;
}

/** Plain parameter values in a saved state. */
std::map<juce::String, double> plainValues (const juce::MemoryBlock& mb)
{
    std::map<juce::String, double> m;
    if (auto xml = juce::AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize()))
        if (auto* s = xml->getChildByName ("STATE"))
            for (auto* e : s->getChildWithTagNameIterator ("PARAM")) m[e->getStringAttribute ("id")] = e->getDoubleAttribute ("value");
    return m;
}

void expectValues (StEqProcessor& p, const Released& rel, const juce::String& state, const juce::String& what, const juce::StringArray& except = {})
{
    Tally t (what);
    for (auto& r : rel.params)
    {
        if (except.contains (r.id)) continue;
        if (auto* q = p.apvts.getParameter (r.id)) t.isNear (q->getValue(), r.values.at (state), kValueTolerance, r.id);
        else t.add (false, r.id + " is gone");
    }
}

double plainTolerance (double value, const juce::RangedAudioParameter& q)
{
    const auto& range = q.getNormalisableRange();
    const bool aroundZero = range.start <= 0.0f;
    return kPlainTolerance * juce::jmax (std::abs (value), aroundZero ? (double) (range.end - range.start) : 0.0);
}

//==============================================================================
/** What hosts key automation on: IDs, order, names, steps, defaults, ranges. New parameters may only follow the old ones. */
void testParameters (const Released& rel)
{
    std::cout << "  parameters\n";
    const auto count = juce::String (rel.release.numParams);
    check ((int) rel.params.size() == rel.release.numParams && (int) rel.auList.size() == rel.release.numParams, "the released table has all " + count + " parameters");
    check (JucePlugin_ManufacturerCode == 0x53744175 && JucePlugin_PluginCode == 0x53746571 && JucePlugin_IsSynth == 0,
           "plug-in identity ('Steq' 'StAu', an effect): hosts find the plug-in of an old session by it");

    const auto pOwner = std::make_unique<StEqProcessor>();
    auto& p = *pOwner;
    const auto& params = p.getParameters();
    Tally order ("same parameters at the same index"), names ("parameter names"), steps ("number of steps"), defaults ("defaults"),
          text ("text at fixed points of the range"), choices ("choices"), hostIds ("host IDs (VST3 / AU automation)"), labels ("units"), automatable ("automatable");
    for (size_t i = 0; i < rel.params.size(); ++i)
    {
        const auto& r = rel.params[i];
        auto* q = (int) i < params.size() ? ranged (params[(int) i]) : nullptr;
        order.add (q != nullptr && q->paramID == r.id, r.id + " -> " + (q != nullptr ? q->paramID : juce::String ("nothing")));
        hostIds.add (q != nullptr && hostIdOf (q->paramID) == r.hostId, r.id);
        q = p.apvts.getParameter (r.id);   // the rest by ID, so that one moved parameter isn't 500 errors
        if (q == nullptr) continue;
        names.add (q->getName (200) == r.name, r.id + " \"" + q->getName (200) + "\", was \"" + r.name + "\"");
        labels.add (q->getLabel() == r.label, r.id);
        automatable.add (q->isAutomatable(), r.id);
        steps.add (stepsOf (*q) == r.steps, r.id + " has " + juce::String (stepsOf (*q)) + ", had " + juce::String (r.steps));
        defaults.isNear (q->getDefaultValue(), r.def, kValueTolerance, r.id);
        for (auto& [percent, t] : r.text)
            text.add (q->getText ((float) percent * 0.01f, 200) == t, r.id + " at " + juce::String (percent) + "%: " + q->getText ((float) percent * 0.01f, 200) + ", was " + t);
        if (r.steps > 0)
        {
            juce::StringArray c;
            for (int k = 0; k < stepsOf (*q); ++k) c.add (q->getText ((float) k / (float) juce::jmax (1, stepsOf (*q) - 1), 200));
            choices.add (c.joinIntoString ("|") == r.choices, r.id + ": " + c.joinIntoString ("|"));
        }
    }

    // Logic's parameter list is sorted by version hint, then ID: new parameters need a higher hint to stay behind the old ones
    struct Entry { juce::uint32 id; int hint; };
    std::vector<Entry> au;
    for (auto* q : params) au.push_back ({ hostIdOf (ranged (q)->paramID), q->getVersionHint() });
    std::sort (au.begin(), au.end(), [] (auto a, auto b) { return a.hint != b.hint ? a.hint < b.hint : a.id < b.id; });
    Tally list ("the AU's parameter list starts with the released one");
    for (size_t i = 0; i < rel.auList.size(); ++i)
        list.add (i < au.size() && au[i].id == rel.auList[i], "position " + juce::String ((int) i));
}

/** Normalised -> plain over the whole range: the sweep states hold the plain value of every parameter at each point. */
void testRanges (const Released& rel)
{
    std::cout << "  ranges\n";
    const auto pOwner = std::make_unique<StEqProcessor>();
    auto& p = *pOwner;
    for (auto& v : rel.release.versions)
    {
        Tally t ("plain values across the range as in " + v);
        for (int percent : { 0, 10, 25, 50, 75, 90, 100 })
        {
            const auto old = plainValues (fixture (juce::String (v) + "-sweep" + juce::String (percent).paddedLeft ('0', 3) + ".vst3.gz"));
            for (auto& r : rel.params)
            {
                auto* q = p.apvts.getParameter (r.id);
                const auto it = old.find (r.id);
                if (q == nullptr || it == old.end()) { t.add (false, r.id + " missing"); continue; }
                t.isNear (q->convertFrom0to1 ((float) percent * 0.01f), it->second, plainTolerance (it->second, *q), r.id + " at " + juce::String (percent) + "%");
            }
        }
        std::cout << "    " << v << ": " << t.count << " points, largest difference " << t.worst << "\n";
    }
}

/** Every saved state, the way a host restores it: into a prepared instance, then the editor opens. */
void testStates (const Released& rel)
{
    std::cout << "  states\n";
    double worstPlain = 0.0;
    for (auto& v : rel.release.versions)
        for (auto& s : rel.release.states)
        {
            const auto name = juce::String (v) + " " + s;
            const auto blob = fixture (juce::String (v) + "-" + s + ".vst3.gz");
            const auto pOwner = std::make_unique<StEqProcessor>();
            auto& p = *pOwner;
            p.setPlayConfigDetails (2, 2, 48000.0, 512);
            p.prepareToPlay (48000.0, 512);
            load (p, blob);
            expectValues (p, rel, s, name + " loads with the old values");
            st::pumpMessages (0.02);   // stateRestored, the latency change
            // the released versions' convolver came one partition later; the host makes up for what the plug-in reports
            const int saved = rel.release.laterConvolver ? p.getEngine().getPhaseConfig().partition : 0;
            check (p.getLatencySamples() + saved == rel.latency.at (s), name + " latency " + juce::String (p.getLatencySamples()) + " + " + juce::String (saved)
                                                                            + ", was " + juce::String (rel.latency.at (s)));

            // plain values against the session file itself
            {
                Tally t (name + " plain values");
                for (auto& [id, plain] : plainValues (blob))
                    if (auto* q = p.apvts.getParameter (id)) t.isNear (q->convertFrom0to1 (q->getValue()), plain, plainTolerance (plain, *q), id);
                worstPlain = juce::jmax (worstPlain, t.worst);
            }

            // opening the editor must not touch the sound
            {
                std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
                ed->setSize (StEqEditor::designWidth, StEqEditor::designHeight);
                juce::Image img (juce::Image::ARGB, ed->getWidth(), ed->getHeight(), true);
                { juce::Graphics g (img); ed->paintEntireComponent (g, true); }
                st::pumpMessages (0.05);
                { juce::Graphics g (img); ed->paintEntireComponent (g, true); }
            }
            expectValues (p, rel, s, name + " unchanged after the editor was open");

            // save -> load -> save
            const auto again = save (p);
            const auto qOwner = std::make_unique<StEqProcessor>();
            auto& q = *qOwner;
            load (q, again);
            expectValues (q, rel, s, name + " after another save and load");
            const auto a = plainValues (again), b = plainValues (save (q));
            check (a.size() >= rel.params.size() && b.size() == a.size(), name + " saves every parameter");
            st::pumpMessages (0.01);
        }
    std::cout << "    largest plain difference to the session files " << worstPlain << "\n";

    for (auto& v : rel.release.versions)
        for (auto* s : { "default", "dense", "mix" })
        {
            const auto pOwner = std::make_unique<StEqProcessor>();
            auto& p = *pOwner;
            load (p, fixture (juce::String (v) + "-" + s + ".au.gz"));
            expectValues (p, rel, s, juce::String (v) + " " + s + " (AU) loads with the old values");
        }

    // one instance, one session after another: nothing of the previous one stays
    {
        const auto pOwner = std::make_unique<StEqProcessor>();
        auto& p = *pOwner;
        p.setPlayConfigDetails (2, 2, 48000.0, 512);
        p.prepareToPlay (48000.0, 512);
        for (auto* s : { "dense", "default", "sweep100", "mix", "dense_audible", "default" })
        {
            load (p, fixture (rel.release.versions[rel.release.versions.size() - 1] + "-" + s + ".vst3.gz"));
            st::pumpMessages (0.02);
            expectValues (p, rel, s, juce::String (s) + " loaded over another session");
        }
    }
}

/** The preset name of a session, and user presets saved by the old versions. */
void testPresets (const Released& rel)
{
    std::cout << "  presets\n";
    for (auto& v : rel.release.versions)
    {
        const auto pOwner = std::make_unique<StEqProcessor>();
        auto& p = *pOwner;
        load (p, fixture (juce::String (v) + "-preset_b.vst3.gz"));
        st::pumpMessages (0.02);
        check (p.presets.getCurrentName() == rel.release.preset, juce::String (v) + " session keeps its preset name");
        const int i = p.presets.getCurrentIndex();
        check (juce::isPositiveAndBelow (i, (int) p.presets.getPresets().size()) && p.presets.getPresets()[(size_t) i].name == rel.release.preset,
               juce::String (v) + " session finds its factory preset again");

        juce::TemporaryFile temp (".stpreset");
        const auto preset = fixture (juce::String (v) + "-user.stpreset.gz");
        temp.getFile().replaceWithData (preset.getData(), preset.getSize());
        const auto qOwner = std::make_unique<StEqProcessor>();
        auto& q = *qOwner;
        load (q, fixture (juce::String (v) + "-dense.vst3.gz"));   // what was there before must not shine through
        const float mode3d = q.param (ids::mode3d).getValue(), bypass = q.param (ids::bypass).getValue();
        check (q.presets.loadPresetFile (temp.getFile()), juce::String (v) + " user preset loads");
        expectValues (q, rel, "preset_saved", juce::String (v) + " user preset has the old values", { ids::mode3d, ids::bypass });
        check (juce::exactlyEqual (q.param (ids::mode3d).getValue(), mode3d), "a preset leaves 3D mode alone");
        check (juce::exactlyEqual (q.param (ids::bypass).getValue(), bypass), "... and the bypass");
        check (q.presets.getCurrentName() == rel.release.preset, juce::String (v) + " user preset name");
        st::pumpMessages (0.01);
    }
}

/** Missing, unknown and broken parts of a state. */
void testOddStates (const Released& rel)
{
    std::cout << "  incomplete and odd states\n";
    const auto source = fixture ("0.1.1-preset_b.vst3.gz");
    auto edited = [&source] (const std::function<void (juce::XmlElement&)>& edit)
    {
        auto xml = juce::AudioProcessor::getXmlFromBinary (source.getData(), (int) source.getSize());
        if (xml != nullptr) edit (*xml);
        juce::MemoryBlock mb;
        if (xml != nullptr) juce::AudioProcessor::copyXmlToBinary (*xml, mb);
        return mb;
    };
    auto openEditor = [] (StEqProcessor& p)
    {
        std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
        ed->setSize (StEqEditor::designWidth, StEqEditor::designHeight);
        juce::Image img (juce::Image::ARGB, ed->getWidth(), ed->getHeight(), true);
        juce::Graphics g (img);
        ed->paintEntireComponent (g, true);
        st::pumpMessages (0.05);
    };
    auto expectIntact = [&] (const juce::String& what, const std::function<void (juce::XmlElement&)>& edit)
    {
        const auto pOwner = std::make_unique<StEqProcessor>();
        auto& p = *pOwner;
        load (p, edited (edit));
        openEditor (p);
        expectValues (p, rel, "preset_b", what);
    };

    expectIntact ("no UI state", [] (juce::XmlElement& x) { x.deleteAllChildElementsWithTagName ("UI"); });
    expectIntact ("empty UI state", [] (juce::XmlElement& x) { x.getChildByName ("UI")->removeAllAttributes(); });
    expectIntact ("no version", [] (juce::XmlElement& x) { x.removeAttribute ("version"); });
    expectIntact ("unknown UI properties, children and parameters", [] (juce::XmlElement& x)
    {
        auto* ui = x.getChildByName ("UI");
        ui->setAttribute ("fromTheFuture", "yes");
        ui->createNewChildElement ("Panel")->setAttribute ("open", 1);
        auto* p = x.getChildByName ("STATE")->createNewChildElement ("PARAM");
        p->setAttribute ("id", "b1_unknown");
        p->setAttribute ("value", 0.5);
        x.getChildByName ("STATE")->createNewChildElement ("SOMETHING");
        x.createNewChildElement ("ELSE");
    });
    // every UI property a released version can have saved, with normal, extreme and nonsense values
    const juce::StringArray uiKeys { "scale", "selection", "primary", "dynExpanded", "toneExpanded", "range", "autoRange", "piano", "view3d", "camYaw", "camPitch",
                                     "anPre", "anPost", "anSc", "anRange", "anSpeed", "anTilt", "anFreeze", "anGrab", "anCollide", "anRes", "winW", "winH" };
    for (auto* value : { "0", "1", "-1", "2", "99", "-99", "0.5", "", "text", "0,1,2", "nan" })
        expectIntact (juce::String ("UI properties all \"") + value + "\"", [&] (juce::XmlElement& x)
        {
            for (auto& k : uiKeys) x.getChildByName ("UI")->setAttribute (k, value);
        });

    // a parameter the state doesn't have (as old sessions lack the ones added later) is at its default
    {
        const juce::StringArray missing { ids::outGain, ids::mode3d, ids::band (0, "freq"), ids::band (3, "used"), ids::band (23, "spec_tilt") };
        const auto pOwner = std::make_unique<StEqProcessor>();
        auto& p = *pOwner;
        load (p, edited ([&] (juce::XmlElement& x)
        {
            auto* s = x.getChildByName ("STATE");
            for (auto& id : missing) s->removeChildElement (s->getChildByAttribute ("id", id), true);
        }));
        expectValues (p, rel, "preset_b", "states with missing parameters: the others", missing);
        Tally t ("missing parameters are at their default in a new instance");
        for (auto& id : missing) t.isNear (p.param (id).getValue(), p.param (id).getDefaultValue(), kValueTolerance, id);
    }

    // parameters added since the release start at their default with an old session
    {
        const auto pOwner = std::make_unique<StEqProcessor>();
        auto& p = *pOwner;
        load (p, source);
        for (int i = (int) rel.params.size(); i < p.getParameters().size(); ++i)
        {
            auto* q = p.getParameters()[i];
            check (std::abs (q->getValue() - q->getDefaultValue()) < kValueTolerance, "new parameter " + q->getName (100) + " is at its default after an old session");
        }
    }

    // garbage changes nothing
    {
        const auto pOwner = std::make_unique<StEqProcessor>();
        auto& p = *pOwner;
        load (p, source);
        juce::MemoryBlock half (source.getData(), source.getSize() / 2), zeros (256, true);
        load (p, half);
        load (p, zeros);
        load (p, {});
        expectValues (p, rel, "preset_b", "a broken state leaves the instance as it was");
    }
    st::pumpMessages (0.02);
}

//==============================================================================
/** Loads a session into a running instance, starts playback again and plays 96 blocks of fixed noise; the last
    4 blocks, left then right (the same steps as fixtures/capture). */
std::vector<float> render (StEqProcessor& p, const juce::MemoryBlock& state, const juce::StringArray& switchedOn)
{
    juce::AudioBuffer<float> buf (2, 512);
    juce::MidiBuffer midi;
    auto silence = [&] (int blocks) { for (int i = 0; i < blocks; ++i) { buf.clear(); p.processBlock (buf, midi); } };
    p.setPlayConfigDetails (2, 2, 48000.0, 512);
    p.prepareToPlay (48000.0, 512);
    silence (2);
    load (p, state);
    for (auto& id : switchedOn)
        if (auto* q = p.apvts.getParameter (id)) q->setValueNotifyingHost (1.0f);
        else check (false, "parameter " + id + " is there");
    silence (2);
    st::pumpMessages (0.06);
    silence (14);
    p.releaseResources();
    p.prepareToPlay (48000.0, 512);
    juce::Random r (7);
    std::array<std::vector<float>, 2> out;
    for (int b = 0; b < 96; ++b)
    {
        for (int i = 0; i < 512; ++i)
            for (int c = 0; c < 2; ++c) buf.setSample (c, i, 0.4f * (r.nextFloat() - 0.5f));
        p.processBlock (buf, midi);
        if (b >= 92)
            for (int c = 0; c < 2; ++c) out[(size_t) c].insert (out[(size_t) c].end(), buf.getReadPointer (c), buf.getReadPointer (c) + 512);
    }
    out[0].insert (out[0].end(), out[1].begin(), out[1].end());
    return out[0];
}

/** The same samples come out as from the released binary.

    One band is left out: band 11 of "dense_audible", a 36 dB/oct notch at 21.7 kHz, is bypassed here and was bypassed in the
    released plug-in when its reference was recorded. At 48 kHz it sits next to Nyquist, where st-shell's EqDesign was changed
    on purpose: the released design was up to 21 dB off the analog curve there, the new one is closer, so the two cannot sound
    the same. The other 15 bands that play in that session (every third one is bypassed in it) are held to the released sound. */
void testSound (const Released& rel)
{
    std::cout << "  sound\n";
    for (auto& s : rel.release.sounds)
    {
        const auto ref = fixture (rel.release.table + "-" + s + ".f32.gz");
        const auto* old = static_cast<const float*> (ref.getData());
        const auto pOwner = std::make_unique<StEqProcessor>();
        auto& p = *pOwner;
        const juce::StringArray leftOut = s == "dense_audible" ? juce::StringArray { "b11_bypass" } : juce::StringArray();
        const auto now = render (p, fixture (rel.release.versions[rel.release.versions.size() - 1] + "-" + s + ".vst3.gz"), leftOut);
        check (now.size() * sizeof (float) == ref.getSize(), juce::String (s) + " reference length");
        if (now.size() * sizeof (float) != ref.getSize()) continue;

        // the released versions' convolver came one partition later, so the same sound is that much further on in their recording
        const auto saved = rel.release.laterConvolver ? (size_t) p.getEngine().getPhaseConfig().partition : 0, half = now.size() / 2;
        double peak = 0.0, diff = 0.0;
        for (size_t c = 0; c < 2; ++c)
            for (size_t i = 0; i + saved < half; ++i)
            {
                const float was = old[c * half + i + saved];
                peak = juce::jmax (peak, (double) std::abs (was));
                diff = juce::jmax (diff, (double) std::abs (now[c * half + i] - was));
            }
        // the same CPU gives the same bits; another one (SIMD width, libm) may round differently
        const double db = 20.0 * std::log10 (juce::jmax (1.0e-12, diff / juce::jmax (1.0e-9, peak)));
        std::cout << "    " << s << ": largest difference " << diff << " at peak " << peak << " (" << juce::String (db, 1) << " dB)\n";
        check (db < -90.0, juce::String (s) + " sounds as before (" + juce::String (db, 1) + " dB difference)");
        st::pumpMessages (0.01);
    }
}

//==============================================================================
#if JUCE_MAC
/** A released AU, loaded from its bundle (not the installed one). */
struct OldAu
{
    AudioUnit unit = nullptr;

    explicit OldAu (const juce::File& component)
    {
        auto* lib = dlopen (component.getChildFile ("Contents/MacOS/ST EQ").getFullPathName().toRawUTF8(), RTLD_NOW | RTLD_LOCAL);
        if (lib == nullptr) return;
        const auto factory = (AudioComponentFactoryFunction) dlsym (lib, "ST_EQAUFactory");
        if (factory == nullptr) return;
        const AudioComponentDescription d { kAudioUnitType_Effect, 'Steq', 'StAu', 0, 0 };
        static UInt32 version = 1;   // one registration per name and version
        CFStringRef name = ("Released: ST EQ " + juce::String (version)).toCFString();
        const auto c = AudioComponentRegister (&d, name, version++, factory);
        CFRelease (name);
        if (c != nullptr && AudioComponentInstanceNew (c, &unit) == noErr) AudioUnitInitialize (unit);
    }
    ~OldAu() { if (unit != nullptr) { AudioUnitUninitialize (unit); AudioComponentInstanceDispose (unit); } }

    /** Loads a state. False if that failed or if this isn't the version it should be. */
    bool load (const juce::MemoryBlock& mb, const juce::String& version) const
    {
        CFPropertyListRef info = nullptr;
        UInt32 size = sizeof (info);
        if (AudioUnitGetProperty (unit, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &info, &size) != noErr) return false;
        const auto own = (CFDataRef) CFDictionaryGetValue ((CFDictionaryRef) info, CFSTR ("jucePluginState"));
        const auto xml = own != nullptr ? juce::AudioProcessor::getXmlFromBinary (CFDataGetBytePtr (own), (int) CFDataGetLength (own)) : nullptr;
        const bool rightVersion = xml != nullptr && xml->getStringAttribute ("version") == version;
        CFMutableDictionaryRef d = CFDictionaryCreateMutableCopy (nullptr, 0, (CFDictionaryRef) info);
        CFDataRef data = CFDataCreate (nullptr, static_cast<const UInt8*> (mb.getData()), (CFIndex) mb.getSize());
        CFDictionarySetValue (d, CFSTR ("jucePluginState"), data);
        CFPropertyListRef edited = d;
        const auto result = AudioUnitSetProperty (unit, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &edited, sizeof (edited));
        CFRelease (data);
        CFRelease (d);
        CFRelease (info);
        return result == noErr && rightVersion;
    }
    float get (const Released::Param& r) const   // normalised
    {
        AudioUnitParameterValue v = -1.0f;
        AudioUnitGetParameter (unit, r.hostId, kAudioUnitScope_Global, 0, &v);
        return r.steps > 1 ? v / (float) (r.steps - 1) : v;
    }
};

/** Going back: a session saved by this build opens in the released versions with the same values. Needs dist/. */
void testOldBinaries (const Released& rel)
{
    for (auto& v : rel.release.versions)
    {
        juce::File au;
        for (auto dir = juce::File (__FILE__).getParentDirectory(); dir != dir.getParentDirectory() && ! au.exists(); dir = dir.getParentDirectory())
            if (const auto f = dir.getChildFile ("dist/ST EQ " + juce::String (v) + "/ST EQ.component"); f.isDirectory()) au = f;
        if (! au.exists()) { std::cout << "  new states in " << v << ": skipped (no dist/ST EQ " << v << ")\n"; continue; }

        std::cout << "  new states in " << v << " (" << au.getFullPathName() << ")\n";
        OldAu old (au);
        check (old.unit != nullptr, juce::String (v) + " AU loads");
        if (old.unit == nullptr) continue;
        for (auto* s : { "dense", "mix", "preset_b", "sweep090", "default" })
        {
            const auto pOwner = std::make_unique<StEqProcessor>();
            auto& p = *pOwner;
            load (p, fixture (juce::String ("0.1.1-") + s + ".vst3.gz"));
            {
                std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());   // adds this build's own UI state
                ed->setSize (StEqEditor::designWidth, StEqEditor::designHeight);
                st::pumpMessages (0.03);
            }
            check (old.load (save (p), v), juce::String (v) + " takes the new " + s + " state");
            st::pumpMessages (0.03);
            Tally t (juce::String (v) + " reads the new " + s + " state");
            for (auto& r : rel.params)
                if (auto* q = p.apvts.getParameter (r.id)) t.isNear (old.get (r), q->getValue(), kValueTolerance, r.id);
        }
    }
}
#endif
} // namespace

/** Returns the number of failures; adds the number of checks to `numChecks`. Needs a ScopedJuceInitialiser_GUI. */
int runStateCompat (int& numChecks)
{
    std::cout << std::unitbuf << "State compatibility with released versions\n";   // shown up to the end even if something crashes
    checks = failures = 0;
    const Released released (release01);
    for (auto* rel : { &release01, &release029 })
    {
        std::cout << " " << rel->versions.joinIntoString (", ") << "\n";
        const Released r (*rel);
        testParameters (r);
        testRanges (r);
        testStates (r);
        testPresets (r);
        testSound (r);
    }
    testOddStates (released);
   #if JUCE_MAC
    testOldBinaries (released);
   #endif
    std::cout << "  " << checks << " checks, " << failures << " failures\n";
    numChecks += checks;
    return failures;
}
