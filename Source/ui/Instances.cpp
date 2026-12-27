#include "Instances.h"

namespace steq
{

//==============================================================================
InstanceHub::InstanceHub (StEqProcessor& p) : own (p)
{
    setAnalyzer (AnalyzerSettings {});
    st::InstanceRegistry::get().addListener (this);
    rebuild();
}

InstanceHub::~InstanceHub()
{
    st::InstanceRegistry::get().removeListener (this);
}

void InstanceHub::setAnalyzer (const AnalyzerSettings& a)
{
    // same display mapping as EqDisplay's analysers, lighter FFT (several instances may be read)
    options = {};
    options.fftOrder = 12;
    options.hopSize = 1024;
    options.numDisplayPoints = 400;
    options.minHz = 8.0f;
    options.maxHz = 32000.0f;
    options.slopeDbPerOct = AnalyzerSettings::tilts[a.tiltIndex];
    options.releaseDbPerSec = 24.0f;
    options.attack = 0.5f;
    options.smoothingPasses = 4;
    options.nonConsuming = true;
    for (auto& e : others)
        e->spectrum = std::make_unique<st::SpectrumAnalyzer> (e->proc->postAnalyzer, options);
}

void InstanceHub::rebuild()
{
    const auto all = st::InstanceRegistry::get().getInstances();
    bool changed = false;

    // drop instances that are gone
    for (size_t i = others.size(); i-- > 0;)
        if (! all.contains (others[i]->proc) || others[i]->ref.get() == nullptr)
        {
            others.erase (others.begin() + (long) i);
            changed = true;
        }

    // add new ones (in creation order)
    for (auto* p : all)
    {
        auto* eq = dynamic_cast<StEqProcessor*> (p);
        if (eq == nullptr || eq == &own) continue;
        const bool known = std::any_of (others.begin(), others.end(), [eq] (const auto& e) { return e->proc == eq; });
        if (known) continue;
        auto e = std::make_unique<Entry>();
        e->proc = eq;
        e->ref = p;
        e->spectrum = std::make_unique<st::SpectrumAnalyzer> (eq->postAnalyzer, options);
        others.push_back (std::move (e));
        changed = true;
    }
    std::sort (others.begin(), others.end(), [] (const auto& a, const auto& b) { return a->proc->getInstanceNumber() < b->proc->getInstanceNumber(); });

    // names / colours may have changed too
    juce::ignoreUnused (changed);
    if (onListChanged) onListChanged();
}

void InstanceHub::instanceRemoved (uint64_t, st::ProcessorBase* p)
{
    for (size_t i = 0; i < others.size(); ++i)
        if (p != nullptr && others[i]->proc == p)
        {
            others.erase (others.begin() + (long) i);
            break;
        }
    if (onListChanged) onListChanged();
}

void InstanceHub::update (double dt, const st::SpectrumAnalyzer& ownPost, bool active)
{
    hasReference = false;
    if (! active || others.empty()) return;

    const auto& mine = ownPost.getLevelsDb();
    reference.assign (mine.size(), -200.0f);
    for (auto& e : others)
    {
        if (e->ref.get() == nullptr || e->spectrum == nullptr) continue;
        e->spectrum->update (dt);
        const auto& lv = e->spectrum->getLevelsDb();
        const size_t n = juce::jmin (lv.size(), mine.size());

        float peak = 0.0f;
        for (size_t i = 0; i < n; ++i)
            peak = juce::jmax (peak, collisionAmount (mine[i], lv[i]));
        const float k = peak > e->collision ? 0.5f : (float) (1.0 - std::exp (-dt / 0.6));
        e->collision += k * (peak - e->collision);

        if (! e->collide) continue;
        for (size_t i = 0; i < n; ++i) reference[i] = juce::jmax (reference[i], lv[i]);
        hasReference = true;
    }
}

float InstanceHub::collisionFor (const st::ProcessorBase& p) const
{
    for (auto& e : others)
        if (e->proc == &p) return e->collision;
    return 0.0f;
}

//==============================================================================
EqStrip::EqStrip (StEqProcessor& p) : CardView (p), proc (p), spectrum (p.postAnalyzer)
{
    // starts with the band the instance's own window has selected
    selected = proc.uiState.getProperty ("selection").toString().upToFirstOccurrenceOf (",", false, false).getIntValue();
    advance (0.0);
    range.snap (range.target);
}

juce::Array<int> EqStrip::usedBands() const
{
    juce::Array<int> used;
    for (int b = 0; b < kMaxBands; ++b) if (proc.refs.readBand (b).used) used.add (b);
    return used;
}

/** The dot sits on its band's gain; a shape without one has it on the middle line. */
float EqStrip::dotDb (const BandParams& b) const { return st::dsp::eq::hasGain (b.shape) ? b.gain * proc.refs.gainScale.get() * 0.01f : 0.0f; }

juce::Point<float> EqStrip::getPointFor (float hz, float db, juce::Rectangle<float> r) const
{
    return { r.getX() + r.getWidth() * st::card::positionOf (hz), r.getCentreY() - db / range.current * r.getHeight() * 0.36f };
}

bool EqStrip::advance (double dt)
{
    bool changed = fresh;
    fresh = false;
    const auto used = usedBands();
    if (! isDragging() && ! used.contains (selected)) { selected = used.isEmpty() ? -1 : used[0]; changed = true; }

    const float scale = proc.refs.gainScale.get() * 0.01f;
    float widest = 0.0f;
    for (int b = 0; b < kMaxBands; ++b)
    {
        auto& d = bands[(size_t) b];
        const auto p = proc.refs.readBand (b);
        float live = p.isActive() && p.isDynamic() ? proc.bandMeter (b).dynDb.load() : 0.0f;
        if (! std::isfinite (live)) live = 0.0f;
        if (p.used && st::dsp::eq::hasGain (p.shape)) widest = juce::jmax (widest, std::abs (p.gain * scale), std::abs (p.gain * scale + p.dynRange));
        if (p == d.params && juce::exactlyEqual (scale, d.scale) && std::abs (live - d.live) < 0.03f) continue;
        d.params = p;
        d.scale = scale;
        d.live = live;
        changed = true;
        if (! p.isActive()) { d.db.fill (0.0f); continue; }
        const auto analog = st::dsp::eq::designAnalog (makeSpec (p, scale, live));
        for (int i = 0; i <= numPoints; ++i)
            d.db[(size_t) i] = juce::jlimit (-90.0f, 60.0f, (float) analog.magnitudeDb (st::card::hzAt ((float) i / (float) numPoints)));
    }
    if (! isDragging()) range.setTarget (widest <= 8.0f ? 8.0f : widest <= 14.0f ? 14.0f : 30.0f);
    changed = range.tick (dt, 12.0f) || changed;
    return (getMode() != Mode::small && spectrum.update (dt)) || changed;
}

void EqStrip::paintPicture (juce::Graphics& g, juce::Rectangle<float> r, Mode mode)
{
    const auto& t = st::Theme::get();
    const bool small = mode == Mode::small, open = mode == Mode::open;
    const float z = r.getCentreY();
    // a small card's curve stays below the name
    auto yOf = [&] (float db) { return juce::jlimit (small ? r.getY() + 23.0f : r.getY() + 4.0f, r.getBottom() + 6.0f, getPointFor (1000.0f, db, r).y); };
    auto line = [&] (const std::function<float (int)>& db)
    {
        return st::card::line (numPoints, [&] (float x) { return juce::Point<float> (r.getX() + x * r.getWidth(), yOf (db (juce::roundToInt (x * (float) numPoints)))); });
    };

    if (! small)
    {
        st::card::grid (g, r, open);
        const auto level = spectrum.line (r.withTrimmedTop (r.getHeight() * 0.3f));
        g.setGradientFill (juce::ColourGradient (t.spectrum.withAlpha (0.3f), 0.0f, r.getY() + r.getHeight() * 0.3f, t.spectrum.withAlpha (0.03f), 0.0f, r.getBottom(), false));
        g.fillPath (st::card::filled (level, r.getBottom()));
        g.setColour (t.spectrum.withAlpha (0.4f));
        g.strokePath (level, juce::PathStrokeType (1.0f));
    }
    st::paint::fadedLine (g, { r.getX(), z }, { r.getRight(), z }, juce::Colours::white.withAlpha (0.13f), 1.0f, 0.1f);

    // each band's own share, then their sum in the light of the bands it passes
    const auto used = usedBands();
    std::array<float, (size_t) numPoints + 1> sum {};
    juce::ColourGradient light (t.curve, r.getX(), 0.0f, t.curve, r.getRight(), 0.0f, false);
    auto byFrequency = used;
    std::sort (byFrequency.begin(), byFrequency.end(), [this] (int a, int b) { return bands[(size_t) a].params.freq < bands[(size_t) b].params.freq; });
    for (int b : byFrequency)
    {
        const auto& d = bands[(size_t) b];
        if (! d.params.isActive()) continue;
        for (size_t i = 0; i < sum.size(); ++i) sum[i] += d.db[i];
        g.setColour (bandColour (b).withAlpha (small ? 0.3f : 0.18f));
        g.fillPath (st::card::filled (line ([&d] (int i) { return d.db[(size_t) i]; }), z));
        light.addColour (juce::jlimit (0.002, 0.998, (double) st::card::positionOf (d.params.freq)), t.curve.interpolatedWith (bandColour (b), 0.6f));
    }
    g.setGradientFill (light);
    g.strokePath (line ([&sum] (int i) { return sum[(size_t) i]; }), juce::PathStrokeType (small ? 2.0f : 2.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    if (small) return;
    for (int i = 0; i < used.size(); ++i)
    {
        const int b = used[i];
        const auto& p = bands[(size_t) b].params;
        const auto at = getPointFor (p.freq, dotDb (p), r).withY (yOf (dotDb (p)));
        const bool lit = open && b == selected, over = open && activeHandle() == i;
        const float radius = lit ? 6.5f : over ? 6.0f : open ? 5.0f : 4.0f;
        const auto dot = juce::Rectangle<float> (2.0f * radius, 2.0f * radius).withCentre (at);
        const auto c = bandColour (b).withMultipliedAlpha (p.bypass ? 0.4f : 1.0f);
        g.setColour (lit ? c : t.bg1);
        g.fillEllipse (dot);
        g.setColour (lit ? juce::Colours::white : c);
        g.drawEllipse (dot, 2.0f);
    }
}

std::vector<st::CardView::Handle> EqStrip::getHandles (juce::Rectangle<float> r) const
{
    std::vector<Handle> handles;
    const float perPixel = range.current / (r.getHeight() * 0.36f), z = r.getCentreY(), scale = proc.refs.gainScale.get() * 0.01f;
    for (int b : usedBands())
    {
        const auto p = proc.refs.readBand (b);
        Handle h;
        h.area = juce::Rectangle<float> (18.0f, 18.0f).withCentre (getPointFor (p.freq, dotDb (p), r).withY (juce::jlimit (r.getY() + 4.0f, r.getBottom() + 6.0f, getPointFor (p.freq, dotDb (p), r).y)));
        h.name = "Band " + juce::String (b + 1);
        h.x = &proc.bandParam (b, "freq");
        h.xValue = [r] (float x) { return st::card::hzAt ((x - r.getX()) / r.getWidth()); };
        if (st::dsp::eq::hasGain (p.shape) && std::abs (scale) > 0.05f)
        {
            h.y = &proc.bandParam (b, "gain");
            h.yValue = [z, perPixel, scale] (float y) { return (z - y) * perPixel / scale; };
        }
        h.press = [this, b] { const_cast<EqStrip*> (this)->selected = b; };
        handles.push_back (std::move (h));
    }
    return handles;
}

st::CardView::Heading EqStrip::getHeading() const
{
    const auto used = usedBands();
    auto* self = const_cast<EqStrip*> (this);
    if (selected < 0 || ! used.contains (selected))
        return { "Add Band", {}, st::Theme::get().curve, [self] { self->selected = self->proc.addBand (Shape::bell, 1000.0f, 0.0f, 1.0f); } };
    const auto p = proc.refs.readBand (selected);
    return { shapeNames[(int) p.shape], juce::String (used.indexOf (selected) + 1) + " of " + juce::String (used.size()), bandColour (selected), [self] { self->showShapeMenu(); } };
}

std::vector<st::CardView::KnobSpec> EqStrip::getKnobs() const
{
    if (selected < 0) return { { &proc.param (ids::outGain), "Output", {}, true, {} } };
    const auto p = proc.refs.readBand (selected);
    std::vector<KnobSpec> k { { &proc.bandParam (selected, "freq"), "Freq", {}, false, st::card::hzText } };
    if (st::dsp::eq::hasGain (p.shape)) k.push_back ({ &proc.bandParam (selected, "gain"), "Gain", {}, true, [] (float v) { return st::card::signedText (v); } });
    else if (p.shape == Shape::lowCut || p.shape == Shape::highCut) k.push_back ({ &proc.bandParam (selected, "slope"), "Slope", {}, false, {} });
    if (st::dsp::eq::hasQ (p.shape)) k.push_back ({ &proc.bandParam (selected, "q"), "Q", {}, false, [s = p.shape] (float v) { return juce::String (shownQ (s, v), 2); }, [s = p.shape] { return storedQ (s, 1.0f); } });
    return k;
}

void EqStrip::showShapeMenu()
{
    if (selected < 0) return;
    juce::PopupMenu m;
    const int band = selected, now = (int) proc.refs.readBand (band).shape;
    auto item = [this, band] (const juce::String& text, std::function<void (EqStrip&)> run)
    {
        return juce::PopupMenu::Item (text).setAction ([safe = juce::Component::SafePointer<EqStrip> (this), run = std::move (run), band]
        {
            if (safe != nullptr && safe->proc.refs.readBand (band).used) run (*safe);
        });
    };
    for (int i = 0; i < shapeNames.size(); ++i)
        m.addItem (item (shapeNames[i], [band, i] (EqStrip& s) { s.proc.setBandShape (band, (Shape) i); }).setTicked (i == now));
    m.addSeparator();
    const bool off = proc.refs.readBand (band).bypass;
    m.addItem (item (off ? "Turn Band On" : "Bypass Band", [band, off] (EqStrip& s) { s.proc.setBandValue (band, "bypass", off ? 0.0f : 1.0f); }));
    m.addItem (item ("Remove Band", [band] (EqStrip& s) { s.proc.removeBand (band); }));
    st::showMenu (m, this, {}, true);
}

void EqStrip::mouseDoubleClick (const juce::MouseEvent& e)
{
    const auto r = pictureArea();
    if (getMode() != Mode::open || ! r.contains (e.position) || activeHandle() >= 0) return;
    for (auto& h : getHandlesNow()) if (h.area.expanded (3.0f).contains (e.position)) return;
    const float db = (r.getCentreY() - e.position.y) / (r.getHeight() * 0.36f) * range.current;
    if (const int b = proc.addBand (Shape::bell, st::card::hzAt ((e.position.x - r.getX()) / r.getWidth()), juce::jlimit (-30.0f, 30.0f, db), 1.0f); b >= 0) selected = b;
    tick (0.0);
}

} // namespace steq
