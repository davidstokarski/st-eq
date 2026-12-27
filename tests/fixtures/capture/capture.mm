// Captures saved states and parameter tables from a released ST EQ binary (hosted VST3 + AU).
//   CFFIXED_USER_HOME=<empty folder> capture <vst3> <au> <version> <outdir>
// Only the sound of a session that was captured before:
//   CFFIXED_USER_HOME=<empty folder> capture --sound <vst3> <session.vst3.gz> <out.f32.gz> [<parameter to switch on, by name> ...]
// The preset / A-B states come from clicks in the 0.1.x header, which still fit 0.2.9: a later one may need other coordinates
// (look at <version>-editor.png).
#import <AppKit/AppKit.h>
#include <AudioToolbox/AudioToolbox.h>
#include <dlfcn.h>
#include <objc/runtime.h>
#define JUCE_DONT_DECLARE_PROJECTINFO 1
#include <JuceHeader.h>
#pragma clang diagnostic ignored "-Wnullable-to-nonnull-conversion"
using namespace juce;

static void pump (int ms) { MessageManager::getInstance()->runDispatchLoopUntil (ms); }
static void die (const String& s) { std::cout << "ERROR " << s << std::endl; _exit (1); }

//==============================================================================
struct Host
{
    std::unique_ptr<AudioPluginInstance> p;
    juce::AudioBuffer<float> buf;
    Host (const String& path, double sr = 48000.0)
    {
        static VST3PluginFormat fmt;
        OwnedArray<PluginDescription> d;
        fmt.findAllTypesForFile (d, path);
        if (d.isEmpty()) die ("no VST3 in " + path);
        uid = d[0]->createIdentifierString();
        desc = *d[0];
        String err;
        p = fmt.createInstanceFromDescription (*d[0], sr, 512, err);
        if (p == nullptr) die (err);
        for (int i = 1; i < p->getBusCount (true); ++i) p->getBus (true, i)->enable (false);   // no side chain, as in most sessions
        p->prepareToPlay (sr, 512);
        buf.setSize (jmax (p->getTotalNumInputChannels(), p->getTotalNumOutputChannels()), 512);
        run (2);
    }
    ~Host() { p->releaseResources(); p = nullptr; pump (30); }
    void run (int blocks) { MidiBuffer m; for (int i = 0; i < blocks; ++i) { buf.clear(); p->processBlock (buf, m); } }
    void settle() { run (2); pump (60); run (4); pump (40); run (2); }
    void set (int i, float v) { p->getParameters()[i]->setValue (v); }
    MemoryBlock component()   // the IComponent chunk: what the DAW stores and hands back
    {
        settle();
        MemoryBlock mb; p->getStateInformation (mb);
        auto xml = AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize());
        if (xml == nullptr) die ("host state");
        for (auto* e : xml->getChildIterator())
            if (e->hasTagName ("IComponent")) { MemoryBlock r; r.fromBase64Encoding (e->getAllSubText()); return r; }
        die ("no IComponent"); return {};
    }
    void load (const MemoryBlock& comp)
    {
        XmlElement root ("VST3PluginState");
        root.createNewChildElement ("IComponent")->addTextElement (comp.toBase64Encoding());
        MemoryBlock mb; AudioProcessor::copyXmlToBinary (root, mb);
        p->setStateInformation (mb.getData(), (int) mb.getSize());
        settle();
    }
    /** 96 blocks of fixed noise from a cold start; returns the last 4 blocks, left then right. */
    MemoryBlock render (double sr = 48000.0)
    {
        p->releaseResources(); p->prepareToPlay (sr, 512);
        Random r (7);
        std::vector<float> l, rr;
        MidiBuffer m;
        for (int b = 0; b < 96; ++b)
        {
            buf.clear();
            for (int i = 0; i < 512; ++i) { buf.setSample (0, i, 0.4f * (r.nextFloat() - 0.5f)); buf.setSample (1, i, 0.4f * (r.nextFloat() - 0.5f)); }
            p->processBlock (buf, m);
            if (b >= 92) { l.insert (l.end(), buf.getReadPointer (0), buf.getReadPointer (0) + 512); rr.insert (rr.end(), buf.getReadPointer (1), buf.getReadPointer (1) + 512); }
        }
        l.insert (l.end(), rr.begin(), rr.end());
        return { l.data(), l.size() * sizeof (float) };
    }
    std::vector<float> values() { std::vector<float> v; for (auto* q : p->getParameters()) v.push_back (q->getValue()); return v; }
    String uid; PluginDescription desc;
};

//==============================================================================
static AudioComponent registerAu (const String& path)
{
    auto* h = dlopen ((path + "/Contents/MacOS/ST EQ").toRawUTF8(), RTLD_NOW | RTLD_LOCAL);
    if (h == nullptr) die (dlerror());
    auto f = (AudioComponentFactoryFunction) dlsym (h, "ST_EQAUFactory");
    AudioComponentDescription d { kAudioUnitType_Effect, 'Steq', 'StAu', 0, 0 };
    return AudioComponentRegister (&d, CFSTR ("Compat: ST EQ"), 0x7fff0000, f);
}
struct Au
{
    AudioUnit u = nullptr;
    Au (AudioComponent c)
    {
        if (AudioComponentInstanceNew (c, &u) != noErr) die ("AU new");
        Float64 sr = 48000.0; AudioUnitSetProperty (u, kAudioUnitProperty_SampleRate, kAudioUnitScope_Output, 0, &sr, sizeof sr);
        AudioUnitInitialize (u);
    }
    ~Au() { AudioUnitUninitialize (u); AudioComponentInstanceDispose (u); pump (30); }
    NSMutableDictionary* info()
    {
        CFPropertyListRef pl = nullptr; UInt32 sz = sizeof pl;
        if (AudioUnitGetProperty (u, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &pl, &sz) != noErr) die ("ClassInfo");
        return [(__bridge NSDictionary*) pl mutableCopy];
    }
    MemoryBlock state() { NSData* d = info()[@"jucePluginState"]; return { d.bytes, d.length }; }
    void load (const MemoryBlock& mb)
    {
        auto* i = info(); i[@"jucePluginState"] = [NSData dataWithBytes: mb.getData() length: mb.getSize()];
        CFPropertyListRef pl = (__bridge CFPropertyListRef) i;
        if (AudioUnitSetProperty (u, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &pl, sizeof pl) != noErr) die ("set ClassInfo");
        pump (60);
    }
    float get (UInt32 id) { float v = -99; AudioUnitGetParameter (u, id, kAudioUnitScope_Global, 0, &v); return v; }
    std::vector<AudioUnitParameterID> list()
    {
        UInt32 size = 0; AudioUnitGetPropertyInfo (u, kAudioUnitProperty_ParameterList, kAudioUnitScope_Global, 0, &size, nullptr);
        std::vector<AudioUnitParameterID> ids (size / 4);
        AudioUnitGetProperty (u, kAudioUnitProperty_ParameterList, kAudioUnitScope_Global, 0, ids.data(), &size);
        return ids;
    }
};

static String innerXml (const MemoryBlock& mb)
{
    auto x = AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize());
    return x != nullptr ? x->toString() : String();
}
static void write (const File& f, const MemoryBlock& mb)
{
    f.deleteFile(); FileOutputStream o (f); GZIPCompressorOutputStream z (o, 9, GZIPCompressorOutputStream::windowBitsGZIP); z.write (mb.getData(), mb.getSize()); z.flush();
}
static MemoryBlock read (const File& f)
{
    FileInputStream in (f);
    if (! in.openedOk()) die ("cannot read " + f.getFullPathName());
    GZIPDecompressorInputStream z (&in, false, GZIPDecompressorInputStream::gzipFormat);
    MemoryBlock mb; z.readIntoMemoryBlock (mb); return mb;
}
/** The reference sound of a session, in a fresh instance. `on`: parameters switched on after it was loaded. */
static MemoryBlock soundOf (const String& vst3, const MemoryBlock& session, const StringArray& on)
{
    Host f (vst3); f.load (session);
    for (auto& name : on)
    {
        int found = -1;
        for (int i = 0; i < f.p->getParameters().size(); ++i) if (f.p->getParameters()[i]->getName (200) == name) found = i;
        if (found < 0) die ("no param " + name);
        f.set (found, 1.0f);
    }
    f.settle();
    const auto r1 = f.render(), r2 = f.render();
    std::cout << "  render repeatable " << (r1 == r2) << " peak " << FloatVectorOperations::findMaximum ((const float*) r1.getData(), 4096) << " in ch " << f.p->getTotalNumInputChannels() << std::endl;
    return r1;
}
/** Bands that are bypassed for the reference sound: StateCompat.cpp (testSound) does the same and says why. */
static StringArray bypassedFor (const String& state) { return state == "dense_audible" ? StringArray { "Band 11 Bypass" } : StringArray(); }
static String csv (const String& s) { return "\"" + s.replace ("\"", "\"\"") + "\""; }

//==============================================================================
static NSView* pluginView (NSView* v)   // deepest JUCE view inside the host window
{
    NSView* best = nil;
    for (NSView* s in v.subviews) if (NSView* r = pluginView (s)) best = r;
    if (best != nil) return best;
    return [NSStringFromClass ([v class]) hasPrefix: @"JUCEView"] ? v : nil;
}
// the editor window stays off screen: tell JUCE's hit test that it is the one under the pointer
static NSInteger theWindow = 0;
static NSInteger windowAtPoint (id, SEL, NSPoint, NSInteger) { return theWindow; }
static void click (NSView* v, float x, float y, float scale = 1.0f)
{
    NSPoint p = NSMakePoint (x * scale, y * scale);
    if (! v.isFlipped) p.y = v.bounds.size.height - p.y;
    p = [v convertPoint: p toView: nil];
    auto ev = [&] (NSEventType t, int n) { return [NSEvent mouseEventWithType: t location: p modifierFlags: 0 timestamp: [[NSProcessInfo processInfo] systemUptime]
                                                  windowNumber: v.window.windowNumber context: nil eventNumber: 0 clickCount: n pressure: 1.0f]; };
    [v mouseMoved: ev (NSEventTypeMouseMoved, 0)]; pump (60);
    [v mouseDown: ev (NSEventTypeLeftMouseDown, 1)]; pump (60);
    [v mouseUp: ev (NSEventTypeLeftMouseUp, 1)]; pump (250);
}

int main (int argc, char** argv)
{
    if (argc < 5) die ("usage");
    ScopedJuceInitialiser_GUI gui;
    Process::setDockIconVisible (false);
    if (String (argv[1]) == "--sound")
    {
        if (SystemStats::getEnvironmentVariable ("CFFIXED_USER_HOME", {}).isEmpty()) die ("set CFFIXED_USER_HOME to an empty folder");
        write (File (String (argv[4])), soundOf (argv[2], read (File (String (argv[3]))), StringArray (argv + 5, argc - 5)));
        _exit (0);
    }
    const String vst3 (argv[1]), au (argv[2]), ver (argv[3]);
    const File out { String (argv[4]) };
    out.createDirectory();
    if (SystemStats::getEnvironmentVariable ("CFFIXED_USER_HOME", {}).isEmpty()) die ("set CFFIXED_USER_HOME to an empty folder (this tool saves a user preset)");

    auto h = std::make_unique<Host> (vst3);
    auto params = h->p->getParameters();
    const int n = params.size();
    const auto defaults = h->values();
    std::cout << h->uid << " v" << h->desc.version << " params " << n << " latency " << h->p->getLatencySamples()
              << " in/out " << h->p->getTotalNumInputChannels() << "/" << h->p->getTotalNumOutputChannels() << std::endl;

    StringArray names; for (auto* q : params) names.add (q->getName (200));
    auto idx = [&] (const String& nm) { const int i = names.indexOf (nm); if (i < 0) die ("no param " + nm); return i; };
    std::cout << "last param: " << names[n - 1] << " id " << dynamic_cast<HostedAudioProcessorParameter*> (params[n - 1])->getParameterID() << std::endl;

    // text at fixed points
    const float pts[] = { 0.0f, 0.1f, 0.25f, 0.5f, 0.75f, 0.9f, 1.0f };
    std::vector<std::pair<String, MemoryBlock>> states;
    states.push_back ({ "default", h->component() });

    auto steps = [&] (int i) { return params[i]->getNumSteps() < 1000 ? params[i]->getNumSteps() : 0; };
    auto dense = [&] (int seed, bool audible)
    {
        Random r (seed);
        for (int i = 0; i < n - 1; ++i)
        {
            const int s = steps (i);
            float v;
            if (s > 1)
            {
                const int def = roundToInt (defaults[(size_t) i] * (float) (s - 1));
                int k = r.nextInt (s - 1); if (k >= def) ++k;      // any step but the default
                v = (float) k / (float) (s - 1);
            }
            else
                do v = r.nextFloat(); while (std::abs (v - defaults[(size_t) i]) < 0.02f);
            h->set (i, v);
        }
        if (audible)   // a state whose sound can be compared: not bypassed, zero latency, 3D on, every third band bypassed
        {
            h->set (idx ("Bypass"), 0.0f);
            h->set (idx ("Processing Mode"), 0.0f);
            h->set (idx ("3D Mode"), 1.0f);
            h->set (idx ("Gain Scale"), 0.43f);
            for (int b = 1; b <= 24; ++b)
            {
                const String p = "Band " + String (b) + " ";
                h->set (idx (p + "Bypass"), b % 3 == 0 ? 1.0f : 0.0f);
                h->set (idx (p + "Spectral Dynamics"), 0.0f);
                h->set (idx (p + "Gain"), 0.3f + 0.4f * r.nextFloat());
                h->set (idx (p + "Dynamic Range"), 0.35f + 0.3f * r.nextFloat());
            }
        }
    };
    dense (20261, false); states.push_back ({ "dense", h->component() });
    dense (20262, true);  states.push_back ({ "dense_audible", h->component() });

    h = std::make_unique<Host> (vst3); params = h->p->getParameters();
    auto setText = [&] (const String& nm, const String& t) { const int i = idx (nm); const float v = params[i]->getValueForText (t); h->set (i, v); };
    // typical mix: low cut, dynamic bell, spectral de-harsh, shelf on the sides, linear phase high
    {
        auto band = [&] (int b, const String& shape, const String& f, const String& g, const String& q, const String& slope, const String& place)
        {
            const String p = "Band " + String (b) + " ";
            h->set (idx (p + "Used"), 1.0f);
            setText (p + "Shape", shape); setText (p + "Frequency", f); setText (p + "Gain", g); setText (p + "Q", q);
            setText (p + "Slope", slope); setText (p + "Stereo Placement", place);
        };
        band (1, "Low Cut", "32.5", "0", "0.71", "24 dB/oct", "Stereo");
        band (2, "Bell", "247", "-3.2", "1.35", "12 dB/oct", "Stereo");
        band (3, "Bell", "3150", "1.8", "0.9", "12 dB/oct", "Mid");
        band (4, "Bell", "5200", "0", "0.6", "12 dB/oct", "Stereo");
        band (5, "High Shelf", "11000", "2.4", "0.71", "12 dB/oct", "Side");
        setText ("Band 2 Dynamic Range", "-5.5"); setText ("Band 2 Threshold", "-34"); h->set (idx ("Band 2 Auto Threshold"), 0.0f);
        setText ("Band 2 Attack", "22"); setText ("Band 2 Release", "310");
        setText ("Band 4 Dynamic Range", "-7"); h->set (idx ("Band 4 Spectral Dynamics"), 1.0f); setText ("Band 4 Spectral Density", "72");
        h->set (idx ("Band 5 Gain-Q Interaction"), 1.0f); setText ("Band 3 Depth", "35");
        setText ("Processing Mode", "Linear Phase"); setText ("Linear Phase Resolution", "High"); setText ("Character", "Subtle");
        setText ("Output Gain", "-1.5");
        h->settle();
        for (auto s : { "Band 1 Shape", "Band 1 Frequency", "Band 1 Slope", "Band 2 Attack", "Processing Mode", "Band 5 Stereo Placement", "Output Gain" })
            std::cout << "  " << s << " = " << params[idx (s)]->getText (params[idx (s)]->getValue(), 100) << std::endl;
    }
    states.push_back ({ "mix", h->component() });

    // from 0.2.9 on: steep bells and the analog cuts, zero latency (their sound is kept, too)
    if (names.contains ("Bell Slopes"))
    {
        h = std::make_unique<Host> (vst3); params = h->p->getParameters();
        h->set (idx ("Bell Slopes"), 1.0f); h->set (idx ("Analog Cuts"), 1.0f);
        int b = 0;
        for (auto& [shape, f, g, q, slope] : std::initializer_list<std::array<const char*, 5>> {
                 { "Low Cut", "40", "0", "1", "48 dB/oct" }, { "Bell", "120", "4", "1", "24 dB/oct" }, { "Bell", "400", "-6", "2", "36 dB/oct" },
                 { "Bell", "1300", "3", "0.7", "48 dB/oct" }, { "Bell", "3800", "-4", "1.5", "72 dB/oct" }, { "Bell", "9000", "5", "1", "96 dB/oct" },
                 { "High Cut", "16000", "0", "1", "24 dB/oct" } })
        {
            const String p = "Band " + String (++b) + " ";
            h->set (idx (p + "Used"), 1.0f);
            setText (p + "Shape", shape); setText (p + "Frequency", f); setText (p + "Gain", g); setText (p + "Q", q); setText (p + "Slope", slope);
            h->settle();
            StringArray shown;
            for (auto* n : { "Shape", "Frequency", "Gain", "Q", "Slope" }) shown.add (params[idx (p + n)]->getText (params[idx (p + n)]->getValue(), 100));
            std::cout << "  steep " << shown.joinIntoString (", ") << std::endl;
        }
        states.push_back ({ "steep", h->component() });
    }

    // preset, A / B and "Save" through the real editor (header buttons clicked)
    h = std::make_unique<Host> (vst3); params = h->p->getParameters();
    {
        std::unique_ptr<AudioProcessorEditor> ed (h->p->createEditorIfNeeded());
        ed->setTopLeftPosition (-4000, 100);
        ed->addToDesktop (ComponentPeer::windowIsTemporary);
        ed->setVisible (true);
        pump (800);
        auto* v = pluginView ((__bridge NSView*) ed->getPeer()->getNativeHandle());
        if (v == nil) die ("no editor view");
        std::cout << "editor " << v.bounds.size.width << "x" << v.bounds.size.height << " " << NSStringFromClass ([v class]).UTF8String << std::endl;
        const float y = 22.0f, left = 520.0f - 300.0f;
        const float abX = left + 30 + 6 + 30 + 24 + 19, copyX = left + 90 + 38 + 6 + 22, saveX = left + 600 - 22, nextX = left + 600 - 44 - 10 - 12;
        theWindow = v.window.windowNumber;
        method_setImplementation (class_getClassMethod ([NSWindow class], @selector (windowNumberAtPoint:belowWindowWithWindowNumber:)), (IMP) windowAtPoint);
        auto progName = [&] { return innerXml (h->component()).fromFirstOccurrenceOf ("stPresetName=", false, false).upToFirstOccurrenceOf (">", false, false); };
        for (int i = 0; i < 4; ++i) click (v, nextX, y);
        std::cout << "  after next x4: " << progName() << std::endl;
        click (v, copyX, y);                      // A -> B
        click (v, abX, y);                        // B
        h->set (idx ("Band 1 Gain"), 0.61f); h->set (idx ("Output Gain"), 0.47f); h->settle();
        click (v, abX, y); const auto aState = h->component();   // A
        click (v, abX, y); const auto bState = h->component();   // B again
        std::cout << "  A/B differ: " << (aState != bState) << std::endl;
        states.push_back ({ "preset_a", aState });
        click (v, 866.0f, 59.0f); click (v, 1000.0f * 0.0f + 18.5f, 555.0f);   // Top view, piano strip
        click (v, 928.0f, 59.0f); click (v, 910.0f, 59.0f);                     // Front view again
        click (v, 808.0f, 220.0f); pump (500);                                  // select a band (island opens)
        states.push_back ({ "preset_b", h->component() });
        // save as user preset: Save button, then the prompt's Save (name prefilled with the preset's)
        click (v, saveX, y); pump (300);
        if (auto* rep = [v bitmapImageRepForCachingDisplayInRect: v.bounds])
        {
            [v cacheDisplayInRect: v.bounds toBitmapImageRep: rep];
            [[rep representationUsingType: NSBitmapImageFileTypePNG properties: @{}]
                writeToFile: [NSString stringWithUTF8String: out.getChildFile (ver + "-editor.png").getFullPathName().toRawUTF8()] atomically: YES];
        }
        const float px = 520.0f + 180 - 20 - 48, py = 310.0f - 82 + 20 + 34 + 36 + 18 + 15;
        click (v, px, py); pump (300);
        states.push_back ({ "preset_saved", h->component() });
        ed = nullptr;
    }
    auto saved = File::getSpecialLocation (File::userHomeDirectory).findChildFiles (File::findFiles, true, "*.stpreset");
    std::cout << "  saved presets: " << saved.size() << std::endl;
    for (auto& f : saved) { std::cout << "   " << f.getFullPathName() << std::endl; f.copyFileTo (out.getChildFile (ver + "-user.stpreset")); f.deleteFile(); }

    // the whole range: every parameter at fixed normalised points
    h = std::make_unique<Host> (vst3); params = h->p->getParameters();
    for (float pt : pts)
    {
        for (int i = 0; i < n - 1; ++i) h->set (i, pt);
        states.push_back ({ "sweep" + String (roundToInt (pt * 100.0f)).paddedLeft ('0', 3), h->component() });
    }

    // AU: what the same version exposes to Logic
    auto comp = registerAu (au);
    auto a = std::make_unique<Au> (comp);
    const auto auList = a->list();
    std::cout << "AU params " << auList.size() << std::endl;
    std::map<String, String> idOfHash;
    {
        auto x = AudioProcessor::getXmlFromBinary (states[0].second.getData(), (int) states[0].second.getSize());
        for (auto* e : x->getChildByName ("STATE")->getChildWithTagNameIterator ("PARAM"))
            idOfHash[String ((uint32) (e->getStringAttribute ("id").hashCode() & 0x7fffffff))] = e->getStringAttribute ("id");
        std::cout << "PARAM ids in state " << idOfHash.size() << std::endl;
    }
    StringArray hostIds; for (auto* q : params) hostIds.add (dynamic_cast<HostedAudioProcessorParameter*> (q)->getParameterID());

    // what the old plug-in itself reads back from each state, in a fresh instance (VST3 and AU must agree)
    std::vector<std::vector<float>> reload; std::vector<int> latency;
    for (auto& [name, mb] : states)
    {
        Host f (vst3); f.load (mb); f.settle();
        reload.push_back (f.values()); latency.push_back (f.p->getLatencySamples());
        Au g (comp); g.load (mb);
        if (name == "dense_audible" || name == "mix" || name == "preset_b" || name == "steep")
            write (out.getChildFile (ver + "-" + name + ".f32.gz"), soundOf (vst3, mb, bypassedFor (name)));
        int bad = 0; double worst = 0;
        for (int i = 0; i < n - 1; ++i)
        {
            const int s = steps (i);
            const float av = g.get ((UInt32) hostIds[i].getLargeIntValue()) / (s > 1 ? (float) (s - 1) : 1.0f);
            const double d = std::abs (av - reload.back()[(size_t) i]); worst = jmax (worst, d); if (d > 1.0e-6) ++bad;
        }
        const bool same = innerXml (f.component()) == innerXml (mb);
        const auto auState = g.state();
        std::cout << "  " << name << ": " << mb.getSize() << " bytes, latency " << latency.back() << ", AU vs VST3 " << bad << " differ (max " << worst << "), re-saved identical " << same
                  << ", AU chunk = VST3 chunk " << (innerXml (auState) == innerXml (f.component())) << std::endl;
        write (out.getChildFile (ver + "-" + name + ".vst3.gz"), mb);
        if (name == "dense" || name == "default" || name == "mix") write (out.getChildFile (ver + "-" + name + ".au.gz"), auState);
    }

    // table
    String t;
    t << "index,vst3_id,param_id,name,default,steps,label,automatable";
    for (float pt : pts) t << ",text_" << String (roundToInt (pt * 100.0f));
    for (auto& s : states) t << "," << s.first;
    t << ",choices\n";
    for (int i = 0; i < n; ++i)
    {
        auto* q = params[i];
        t << i << "," << hostIds[i] << "," << (idOfHash.count (hostIds[i]) ? idOfHash[hostIds[i]] : String ("-")) << "," << csv (q->getName (200)) << "," << String (q->getDefaultValue(), 9) << "," << steps (i)
          << "," << csv (q->getLabel()) << "," << (q->isAutomatable() ? 1 : 0);
        for (float pt : pts) t << "," << csv (q->getText (pt, 200));
        for (auto& v : reload) t << "," << String (v[(size_t) i], 9);
        StringArray choices;
        for (int k = 0; k < steps (i); ++k) choices.add (q->getText ((float) k / (float) (steps (i) - 1), 200));
        t << "," << csv (choices.joinIntoString ("|"));
        t << "\n";
    }
    out.getChildFile (ver + "-params.csv").replaceWithText (t, false, false, "\n");
    String m;
    m << "uid," << h->uid << "\nversion," << h->desc.version << "\n";
    for (size_t i = 0; i < states.size(); ++i) m << "latency_" << states[i].first << "," << latency[i] << "\n";
    m << "au_parameter_list";
    for (auto id : auList) m << "," << String ((uint32) id);
    m << "\n";
    out.getChildFile (ver + "-host.csv").replaceWithText (m, false, false, "\n");
    std::cout << "done" << std::endl;
    a = nullptr; h = nullptr;
    _exit (0);
}
