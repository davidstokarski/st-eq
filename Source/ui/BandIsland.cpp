#include "BandIsland.h"

namespace steq
{

juce::Path shapeGlyph (Shape s, juce::Rectangle<float> r)
{
    juce::Path p;
    const float x0 = r.getX(), x1 = r.getRight(), y0 = r.getY(), y1 = r.getBottom();
    const float mid = r.getCentreY(), cx = r.getCentreX(), w = r.getWidth();
    auto X = [&] (float t) { return x0 + w * t; };

    switch (s)
    {
        case Shape::bell:   // a simple arch
            p.startNewSubPath (X (0.12f), y1 - 1.0f);
            p.cubicTo (X (0.3f), y1 - 1.0f, X (0.36f), y0 + 1.0f, cx, y0 + 1.0f);
            p.cubicTo (X (0.64f), y0 + 1.0f, X (0.7f), y1 - 1.0f, X (0.88f), y1 - 1.0f);
            break;
        case Shape::lowShelf:
            p.startNewSubPath (x0, y0 + 1.0f);
            p.lineTo (X (0.3f), y0 + 1.0f);
            p.cubicTo (cx, y0 + 1.0f, cx, y1 - 1.0f, X (0.7f), y1 - 1.0f);
            p.lineTo (x1, y1 - 1.0f);
            break;
        case Shape::highShelf:
            p.startNewSubPath (x0, y1 - 1.0f);
            p.lineTo (X (0.3f), y1 - 1.0f);
            p.cubicTo (cx, y1 - 1.0f, cx, y0 + 1.0f, X (0.7f), y0 + 1.0f);
            p.lineTo (x1, y0 + 1.0f);
            break;
        case Shape::lowCut:
            p.startNewSubPath (X (0.12f), y1);
            p.cubicTo (X (0.3f), y0 + 2.0f, X (0.4f), y0 + 2.0f, X (0.55f), y0 + 2.0f);
            p.lineTo (x1, y0 + 2.0f);
            break;
        case Shape::highCut:
            p.startNewSubPath (x0, y0 + 2.0f);
            p.lineTo (X (0.45f), y0 + 2.0f);
            p.cubicTo (X (0.6f), y0 + 2.0f, X (0.7f), y0 + 2.0f, X (0.88f), y1);
            break;
        case Shape::notch:
            p.startNewSubPath (x0, y0 + 2.0f);
            p.lineTo (X (0.38f), y0 + 2.0f);
            p.cubicTo (X (0.47f), y0 + 2.0f, X (0.48f), y1, cx, y1);
            p.cubicTo (X (0.52f), y1, X (0.53f), y0 + 2.0f, X (0.62f), y0 + 2.0f);
            p.lineTo (x1, y0 + 2.0f);
            break;
        case Shape::bandPass:
            p.startNewSubPath (X (0.12f), y1);
            p.cubicTo (X (0.38f), y1 - 2.0f, X (0.4f), y0, cx, y0);
            p.cubicTo (X (0.6f), y0, X (0.62f), y1 - 2.0f, X (0.88f), y1);
            break;
        case Shape::tiltShelf:
            p.startNewSubPath (x0, y1 - 2.0f);
            p.lineTo (X (0.3f), y1 - 2.0f);
            p.cubicTo (cx, y1 - 2.0f, cx, y0 + 2.0f, X (0.7f), y0 + 2.0f);
            p.lineTo (x1, y0 + 2.0f);
            p.startNewSubPath (x0, mid); p.lineTo (X (0.12f), mid);
            break;
        case Shape::flatTilt:
            p.startNewSubPath (x0, y1 - 1.0f);
            p.lineTo (x1, y0 + 1.0f);
            break;
        case Shape::allPass:
            p.startNewSubPath (x0, mid);
            p.lineTo (X (0.3f), mid);
            p.addEllipse (cx - 3.5f, mid - 3.5f, 7.0f, 7.0f);
            p.startNewSubPath (X (0.7f), mid);
            p.lineTo (x1, mid);
            break;
    }
    return p;
}

//==============================================================================
namespace
{
    std::unique_ptr<juce::Drawable> iconFromPath (const juce::Path& p, float stroke, bool filled = false)
    {
        // fixed 24x24 frame so every glyph keeps its proportions inside the menu
        auto comp = std::make_unique<juce::DrawableComposite>();
        auto frame = std::make_unique<juce::DrawableRectangle>();
        frame->setRectangle (juce::Parallelogram<float> (juce::Rectangle<float> (0.0f, 0.0f, 24.0f, 24.0f)));
        frame->setFill (juce::Colours::transparentBlack);
        frame->setStrokeThickness (0.0f);
        auto glyph = std::make_unique<juce::DrawablePath>();
        glyph->setPath (p);
        glyph->setFill (filled ? juce::FillType (juce::Colours::black) : juce::FillType (juce::Colours::transparentBlack));
        glyph->setStrokeFill (juce::Colours::black);
        glyph->setStrokeType (juce::PathStrokeType (stroke, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        comp->addChild (std::move (frame));
        comp->addChild (std::move (glyph));
        comp->resetBoundingBoxToContentArea();
        return comp;
    }
}

std::unique_ptr<juce::Drawable> shapeMenuIcon (Shape s)
{
    return iconFromPath (shapeGlyph (s, juce::Rectangle<float> (2.0f, 6.0f, 20.0f, 12.0f)), 1.8f);
}

std::unique_ptr<juce::Drawable> placementMenuIcon (Placement p)
{
    if (p == Placement::stereo)
        return iconFromPath (st::icons::path (st::icons::Icon::stereoLink), 1.8f);
    static const char* letters[] = { "", "L", "R", "M", "S" };
    juce::Path path;
    path.addEllipse (3.0f, 3.0f, 18.0f, 18.0f);
    juce::GlyphArrangement ga;
    ga.addFittedText (st::fonts::bold (12.0f), letters[(int) p], 6.0f, 5.0f, 12.0f, 14.0f, juce::Justification::centred, 1);
    juce::Path text;
    ga.createPath (text);
    auto comp = iconFromPath (path, 1.6f);
    auto t = std::make_unique<juce::DrawablePath>();
    t->setPath (text);
    t->setFill (juce::Colours::black);
    dynamic_cast<juce::DrawableComposite*> (comp.get())->addChild (std::move (t));
    return comp;
}

juce::PopupMenu makeShapeMenu (int current)
{
    juce::PopupMenu m;
    for (int i = 0; i < shapeNames.size(); ++i)
        m.addItem (juce::PopupMenu::Item (shapeNames[i]).setID (i + 1).setTicked (i == current).setImage (shapeMenuIcon ((Shape) i)));
    return m;
}

//==============================================================================
namespace
{
    /** The island's own neutral greys (the theme's text colours are warm; the island is cool smoked glass). */
    namespace ink
    {
        const juce::Colour label  { 0xffe4e2ea };   // captions
        const juce::Colour value  { 0xffa9a7b1 };   // values next to them, quiet text
        const juce::Colour faint  { 0xff6d6b74 };
        const juce::Colour icon   { 0xffb7b5bf };
    }

    constexpr float ui (float designUnits) noexcept { return designUnits * BandPanel::kScale; }

    /** A pane on the glass (shape, placement, trigger): slightly lifted, hairline edge. */
    void paintTab (juce::Graphics& g, juce::Rectangle<float> r, bool hover)
    {
        const float radius = juce::jmin (ui (8.0f), r.getHeight() * 0.32f);
        g.setColour (juce::Colours::white.withAlpha (hover ? 0.085f : 0.055f));
        g.fillRoundedRectangle (r, radius);
        g.setColour (juce::Colours::white.withAlpha (hover ? 0.15f : 0.09f));
        g.drawRoundedRectangle (r.reduced (0.5f), radius - 0.5f, 1.0f);
    }

    void paintMenuArrow (juce::Graphics& g, juce::Rectangle<float> tab, bool hover)
    {
        const juce::Point<float> c (tab.getRight() - ui (16.0f), tab.getCentreY());
        juce::Path p;
        p.addTriangle (c.x - ui (4.0f), c.y - ui (2.2f), c.x + ui (4.0f), c.y - ui (2.2f), c.x, c.y + ui (2.6f));
        g.setColour (hover ? ink::label : ink::value);
        g.fillPath (p);
    }

    juce::String signedDb (float db, bool fine)
    {
        const float a = std::abs (db);
        const auto digits = juce::String (a, fine ? 2 : 1);
        return (digits.containsAnyOf ("123456789") ? (db < 0.0f ? juce::String::fromUTF8 ("\xe2\x88\x92") : juce::String ("+")) : juce::String()) + digits;
    }

    /** Entries of a list the wheel moves on by. A turn of it is one undo step, begun here. */
    int turnList (st::WheelTurn& wheel, const void* what, juce::UndoManager& undo, const juce::String& name, const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
    {
        const float steps = st::feel::wheelSteps (e, w);
        if (juce::exactlyEqual (steps, 0.0f)) return 0;
        if (wheel.begins (what)) { st::StateUndoManager::takeValuesOf (&undo); undo.beginNewTransaction (name); }
        return wheel.entries (what, steps);
    }

    //==========================================================================
    /** A control of this band that takes those selected with it along (BandGroup::membersOf says which). */
    struct GroupControl : juce::Component, juce::SettableTooltipClient
    {
        StEqProcessor& proc;
        const int band;
        const std::function<juce::Array<int>()>& getSelection;
        const juce::String suffix;
        GroupControl (StEqProcessor& p, int b, const std::function<juce::Array<int>()>& s, const char* id) : proc (p), band (b), getSelection (s), suffix (id) {}

        juce::Array<int> targets() const { return BandGroup::membersOf (proc, getSelection ? getSelection() : juce::Array<int> { band }, band, suffix); }
        /** A new undo step; what was typed in an open field counts before it. */
        void step (const juce::String& name) { st::ValueEntry::closeAny(); st::StateUndoManager::takeValuesOf (&proc.undoManager); proc.undoManager.beginNewTransaction (name); }
        /** The parameter's menu (right-click). */
        void showMenu (const std::function<void (juce::PopupMenu&)>& addItems = {}) { st::showParameterMenu (*this, proc.bandParam (band, suffix), [this] { reset(); }, addItems); }
        virtual void reset()
        {
            auto& p = proc.bandParam (band, suffix);
            step ("Reset value");
            for (int b : targets()) proc.setBandValue (b, suffix, p.convertFrom0to1 (p.getDefaultValue()));
            repaint();
        }
    };

    struct ThresholdControl : GroupControl
    {
        ThresholdControl (StEqProcessor& p, int b, const std::function<juce::Array<int>()>& s) : GroupControl (p, b, s, "dyn_thresh") {}
        void setAutomatic (bool on)
        {
            step ("Auto threshold");
            BandGroup::setAutomatic (proc, targets(), on);
            repaint();
        }
        void reset() override { setAutomatic (true); }
    };

    /** Threshold meter + slider of the dynamics section: trigger level (green -> yellow), threshold handle. Drag and wheel move the
        threshold from where it is, also from automatic; double-click types it, Cmd-click returns to automatic, right-click: its menu. */
    struct ThresholdMeter : ThresholdControl
    {
        float level = -100.0f, thresh = -30.0f;
        BandGroup group;
        st::ValueDrag drag;
        st::WheelTurn wheel;
        st::ValueEntry entry;
        static constexpr float lo = -80.0f, hi = 0.0f;

        ThresholdMeter (StEqProcessor& p, int b, const std::function<juce::Array<int>()>& s) : ThresholdControl (p, b, s), group (p)
        {
            setTooltip (juce::String ("Threshold: drag or scroll (Shift = fine), double-click to type, ") + st::platform::kCmdKey + "-click (or A) for automatic");
            setMouseCursor (juce::MouseCursor::UpDownResizeCursor);
        }

        juce::Rectangle<float> bar() const { return getLocalBounds().toFloat().withSizeKeepingCentre (5.0f, (float) getHeight() - 2.0f); }
        float yFor (float db) const { const auto b = bar(); return juce::jmap (juce::jlimit (lo, hi, db), lo, hi, b.getBottom(), b.getY() + 6.0f); }
        bool isInUse() const { return drag.isActive() || isMouseOver(); }

        /** True if the number beside it has changed, too. */
        bool update (float l, float th)
        {
            const bool other = std::abs (th - thresh) > 0.1f || (isInUse() && std::abs (th - thresh) > 0.005f);
            if (std::abs (l - level) > 0.2f || other) { level = l; thresh = th; repaint(); }
            return other && isInUse();
        }

        void paint (juce::Graphics& g) override
        {
            const auto& t = st::Theme::get();
            const auto b = bar();
            g.setColour (juce::Colours::black.withAlpha (0.45f));
            g.fillRoundedRectangle (b, 2.0f);
            if (level > lo)
            {
                const auto green = t.seriesColour (0).interpolatedWith (t.warning, 0.3f);
                g.setGradientFill (juce::ColourGradient (green.darker (0.2f), 0.0f, b.getBottom(), t.warning, 0.0f, b.getY(), false));
                g.fillRoundedRectangle (b.withTop (yFor (level)), 2.0f);
            }
            const bool autoOn = proc.getBand (band).dynAuto;
            const float y = yFor (thresh);
            g.setColour (autoOn && ! isInUse() ? t.textDim : t.text);
            g.fillRoundedRectangle (juce::Rectangle<float> ((float) getWidth() - 2.0f, 3.0f).withCentre ({ b.getCentreX(), y }), 1.5f);
        }

        void mouseEnter (const juce::MouseEvent&) override { repaint(); }
        void mouseExit (const juce::MouseEvent&) override { repaint(); }
        void mouseDown (const juce::MouseEvent& e) override
        {
            if (e.mods.isPopupMenu())
            {
                showMenu ([this] (juce::PopupMenu& m) { m.addItem ("Enter value...", [safe = juce::Component::SafePointer<ThresholdMeter> (this)] { if (safe != nullptr) safe->type(); }); });
                return;
            }
            st::WheelTurn::endAny();
            if (e.mods.isAltDown() || e.mods.isCommandDown()) { setAutomatic (true); return; }
            step ("Threshold");
            auto& p = proc.bandParam (band, "dyn_thresh");
            group.begin (targets(), "dyn_thresh");
            drag.begin (*this, e, p.convertTo0to1 (BandGroup::thresholdNow (proc, band)), st::feel::pixelsFor (p));
        }
        void mouseDrag (const juce::MouseEvent& e) override
        {
            if (! drag.isActive()) return;
            drag.move (e);
            group.moveBy (drag.getLastStep());
        }
        void mouseUp (const juce::MouseEvent& e) override
        {
            if (! drag.isActive()) return;
            group.end();
            st::StateUndoManager::takeValuesOf (&proc.undoManager);
            drag.end (e);
            repaint();
        }
        void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
        {
            const float steps = st::feel::wheelSteps (e, w);
            if (juce::exactlyEqual (steps, 0.0f)) return;
            st::ValueEntry::closeAny();
            const bool first = wheel.begins (this);
            if (first) step ("Threshold");
            group.turn (targets(), "dyn_thresh", steps, first);
        }
        void mouseDoubleClick (const juce::MouseEvent& e) override { if (! e.mods.isAnyModifierKeyDown() && ! e.mods.isPopupMenu()) type(); }
        void type()
        {
            auto* panel = getParentComponent();
            if (panel == nullptr) return;
            entry.open (*panel, getBounds().withSizeKeepingCentre (52, 18), st::params::formatDb (BandGroup::thresholdNow (proc, band), 1), [this] (const juce::String& text)
            {
                auto& p = proc.bandParam (band, "dyn_thresh");
                const auto v = st::params::readValue (p, text);
                if (! v) return;
                step ("Threshold");
                group.begin (targets(), "dyn_thresh");
                group.set (*v, band);
                group.end();
            });
        }
    };

    /** "A" box above the threshold meter: automatic threshold on / off. */
    struct AutoBox : ThresholdControl
    {
        AutoBox (StEqProcessor& p, int b, const std::function<juce::Array<int>()>& s) : ThresholdControl (p, b, s)
        {
            setTooltip ("Automatic threshold");
            setMouseCursor (juce::MouseCursor::PointingHandCursor);
        }
        void paint (juce::Graphics& g) override
        {
            const auto& t = st::Theme::get();
            const bool on = proc.getBand (band).dynAuto;
            auto r = getLocalBounds().toFloat().reduced (0.5f);
            g.setColour (on ? t.bg4.brighter (0.15f) : t.bg3);
            g.fillRoundedRectangle (r, 3.0f);
            g.setColour (juce::Colours::white.withAlpha (on ? 0.25f : 0.1f));
            g.drawRoundedRectangle (r, 3.0f, 1.0f);
            g.setFont (st::fonts::semibold (9.5f));
            g.setColour (on ? t.text : t.textFaint);
            g.drawText ("A", r, juce::Justification::centred, false);
        }
        void mouseDown (const juce::MouseEvent& e) override { if (e.mods.isPopupMenu()) showMenu(); else setAutomatic (! proc.getBand (band).dynAuto); }
    };

    /** Slope above the shape tab: just the value in grey (brighter on hover); click for the menu, wheel steps. A bell has its own
        list, and its first slope in a session from before there were any goes through the processor (setBandSlope). */
    struct SlopeBox : st::Dropdown
    {
        StEqProcessor& proc;
        const int band;
        st::WheelTurn wheel;
        SlopeBox (StEqProcessor& p, int b) : st::Dropdown (p.bandParam (b, "slope"), &p.undoManager), proc (p), band (b) {}

        void mouseDown (const juce::MouseEvent& e) override
        {
            const auto p = proc.getBand (band);
            if (p.shape != Shape::bell || e.mods.isPopupMenu()) { st::Dropdown::mouseDown (e); return; }
            juce::PopupMenu m;
            for (int i : slopesFor (p.shape)) m.addItem (i + 1, slopeNames[i], true, i == p.slope);
            st::showMenu (m, this, [safe = juce::Component::SafePointer<SlopeBox> (this)] (int r) { if (safe == nullptr || r <= 0) return; safe->proc.undoManager.beginNewTransaction ("Slope"); safe->proc.setBandSlope (safe->band, r - 1); });
        }
        void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
        {
            const auto p = proc.getBand (band);
            if (p.shape != Shape::bell) { st::Dropdown::mouseWheelMove (e, w); return; }
            const int step = turnList (wheel, this, proc.undoManager, "Slope", e, w);
            const auto& all = slopesFor (p.shape);
            const int n = (int) all.size(), at = (int) (std::find (all.begin(), all.end(), p.slope) - all.begin()), to = juce::jlimit (0, n - 1, at - step);
            if (to != at) proc.setBandSlope (band, all[(size_t) to]);
        }
        void paint (juce::Graphics& g) override
        {
            g.setFont (st::fonts::semibold (ui (13.5f)));
            g.setColour (isMouseOver (true) ? ink::label : ink::value);
            g.drawFittedText (slopeNames[proc.getBand (band).slope], getLocalBounds(), juce::Justification::centredLeft, 1, 0.8f);
        }
    };

    /** "⟷ Band" / "⟷ Free" trigger box. */
    struct TriggerButton : GroupControl
    {
        TriggerButton (StEqProcessor& p, int b, const std::function<juce::Array<int>()>& s) : GroupControl (p, b, s, "dyn_trig")
        {
            setTooltip ("Trigger on the band's own range, or on a free range (drag its handles in the display)");
            setMouseCursor (juce::MouseCursor::PointingHandCursor);
        }
        void paint (juce::Graphics& g) override
        {
            const bool free = proc.getBand (band).trigger == Trigger::free;
            auto r = getLocalBounds().toFloat().reduced (0.5f);
            paintTab (g, r, isMouseOver());
            auto icon = r.removeFromLeft (25.0f).reduced (6.5f, 0.0f);
            const float y = icon.getCentreY();
            juce::Path p;
            p.startNewSubPath (icon.getX(), y); p.lineTo (icon.getRight(), y);
            p.startNewSubPath (icon.getX() + 3.0f, y - 3.0f); p.lineTo (icon.getX(), y); p.lineTo (icon.getX() + 3.0f, y + 3.0f);
            p.startNewSubPath (icon.getRight() - 3.0f, y - 3.0f); p.lineTo (icon.getRight(), y); p.lineTo (icon.getRight() - 3.0f, y + 3.0f);
            g.setColour (ink::value);
            g.strokePath (p, juce::PathStrokeType (1.2f));
            g.setFont (st::fonts::semibold (ui (13.5f)));
            g.setColour (ink::label);
            g.drawText (free ? "Free" : "Band", r, juce::Justification::centredLeft, false);
        }
        void mouseEnter (const juce::MouseEvent&) override { repaint(); }
        void mouseExit (const juce::MouseEvent&) override { repaint(); }
        void mouseDown (const juce::MouseEvent& e) override
        {
            if (e.mods.isPopupMenu()) { showMenu(); return; }
            const float free = proc.getBand (band).trigger == Trigger::free ? 0.0f : 1.0f;
            step ("Trigger");
            for (int b : targets()) proc.setBandValue (b, suffix, free);
            repaint();
        }
    };

    /** The saturation's flavour: click for the menu. On or off changes the latency, so the wheel leaves it alone. */
    struct FlavourButton : GroupControl
    {
        FlavourButton (StEqProcessor& p, int b, const std::function<juce::Array<int>()>& s) : GroupControl (p, b, s, "sat")
        {
            setTooltip ("Saturation of the band's own part of the sound. Natural and Linear Phase oversample it (a little more latency), Zero Latency does not");
            setMouseCursor (juce::MouseCursor::PointingHandCursor);
        }
        int index() const { return (int) proc.getBand (band).tone.saturation; }
        void set (int i)
        {
            for (int b : targets()) proc.setBandValue (b, suffix, (float) i);
            repaint();
        }
        void paint (juce::Graphics& g) override
        {
            const auto r = getLocalBounds().toFloat();
            const int i = index();
            paintTab (g, r, isMouseOver());
            g.setFont (st::fonts::semibold (ui (13.5f)));
            g.setColour (isMouseOver() ? juce::Colours::white : i > 0 ? ink::label : ink::value);
            g.drawFittedText (saturationNames[i], r.withTrimmedLeft (ui (12.0f)).withTrimmedRight (ui (24.0f)).toNearestInt(), juce::Justification::centredLeft, 1, 0.8f);
            paintMenuArrow (g, r, isMouseOver());
        }
        void mouseEnter (const juce::MouseEvent&) override { repaint(); }
        void mouseExit (const juce::MouseEvent&) override { repaint(); }
        void mouseDown (const juce::MouseEvent& e) override
        {
            if (e.mods.isPopupMenu()) { showMenu(); return; }
            juce::PopupMenu m;
            for (int i = 0; i < saturationNames.size(); ++i)
            {
                m.addItem (i + 1, saturationNames[i], true, i == index());
                if (i == 0) m.addSeparator();
            }
            st::showMenu (m, this, [safe = juce::Component::SafePointer<FlavourButton> (this)] (int r) { if (safe != nullptr && r > 0) { safe->step ("Saturation"); safe->set (r - 1); } });
        }
    };

    /** A word with a dot ("Gain-Q" above the shape tab of a bell, "Dynamic" in the tone section): lit in the band's colour when on. */
    struct TextToggle : juce::Button
    {
        juce::Colour on;
        TextToggle (const juce::String& text, const juce::String& tip, juce::Colour c) : juce::Button (text), on (c)
        {
            setTooltip (tip);
            setMouseCursor (juce::MouseCursor::PointingHandCursor);
        }
        void paintButton (juce::Graphics& g, bool over, bool) override
        {
            const bool lit = getToggleState();
            const auto dot = juce::Rectangle<float> (ui (5.0f), ui (5.0f)).withCentre ({ ui (3.5f), (float) getHeight() * 0.5f });
            g.setColour (lit ? on : ink::faint);
            if (lit) g.fillEllipse (dot); else g.drawEllipse (dot, 1.0f);
            g.setFont (st::fonts::semibold (ui (13.5f)));
            g.setColour (over ? ink::label : (lit ? on.interpolatedWith (juce::Colours::white, 0.45f) : ink::value));
            g.drawText (getName(), getLocalBounds().toFloat().withTrimmedLeft (ui (12.0f)), juce::Justification::centredLeft, false);
        }
    };
}

//==============================================================================
IslandButton::IslandButton (st::icons::Icon i, const juce::String& tip) : juce::Button (tip), icon (i)
{
    setTooltip (tip);
    setMouseCursor (juce::MouseCursor::PointingHandCursor);
}

void IslandButton::timerCallback()
{
    hover.setTarget (isEnabled() ? (isDown() ? 1.0f : (isMouseOver() ? 0.85f : 0.0f)) : 0.0f);
    lit.setTarget (getToggleState() ? 1.0f : 0.0f);
    const bool a = hover.tick (1.0 / 60.0, 16.0f);
    const bool b = lit.tick (1.0 / 60.0, 12.0f);
    opened.setTarget (open ? 1.0f : 0.0f);
    const bool c = opened.tick (1.0 / 60.0, 12.0f);
    const bool moving = a || b || c;
    repaint();
    if (! moving) stopTimer();
}

void IslandButton::paintButton (juce::Graphics& g, bool, bool)
{
    const auto r = getLocalBounds().toFloat();
    const auto area = r.reduced (juce::jmax (2.5f, r.getHeight() * 0.15f));
    const float h = hover.current, on = lit.current;

    if (opened.current > 0.01f)
    {
        g.setColour (juce::Colours::white.withAlpha (0.075f * opened.current));
        g.fillRoundedRectangle (r.reduced (0.5f), ui (7.0f));
    }

    // quiet grey at rest, eases to white on hover; "on" lights in its colour
    auto col = ink::icon.withAlpha (isEnabled() ? 0.95f : 0.3f).interpolatedWith (juce::Colours::white, h);
    if (on > 0.001f && ! onColour.isTransparent())
        col = col.interpolatedWith (onColour.interpolatedWith (juce::Colours::white, 0.12f + 0.25f * h), on);
    st::icons::draw (g, icon, area, col, 1.5f);
}

//==============================================================================
ShapeButton::ShapeButton (StEqProcessor& p, int b, juce::Colour c)
    : proc (p), band (b), attachment (p.bandParam (b, "shape"), [this] (float v) { index = juce::roundToInt (v); repaint(); }, &p.undoManager), colour (c)
{
    attachment.sendInitialUpdate();
    setTooltip ("Filter shape (wheel to step)");
    setMouseCursor (juce::MouseCursor::PointingHandCursor);
}

void ShapeButton::setIndex (int i)
{
    proc.setBandShape (band, (Shape) juce::jlimit (0, shapeNames.size() - 1, i));
}

void ShapeButton::paint (juce::Graphics& g)
{
    const auto r = getLocalBounds().toFloat();
    const bool hover = isMouseOver();
    paintTab (g, r, hover);
    g.setColour (colour);
    g.strokePath (shapeGlyph ((Shape) index, juce::Rectangle<float> (ui (17.0f), ui (9.5f)).withCentre ({ ui (20.0f), r.getCentreY() })),
                  juce::PathStrokeType (1.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    g.setFont (st::fonts::semibold (ui (15.0f)));
    g.setColour (hover ? juce::Colours::white : ink::label);
    g.drawFittedText (shapeNames[index], r.withTrimmedLeft (ui (36.0f)).withTrimmedRight (ui (24.0f)).toNearestInt(), juce::Justification::centredLeft, 1, 0.75f);
    paintMenuArrow (g, r, hover);
}

void ShapeButton::mouseDown (const juce::MouseEvent& e)
{
    auto choose = [safe = juce::Component::SafePointer<ShapeButton> (this)] (int i) { if (safe == nullptr || i < 0) return; safe->proc.undoManager.beginNewTransaction ("Shape"); safe->setIndex (i); };
    if (e.mods.isPopupMenu()) st::showParameterMenu (*this, proc.bandParam (band, "shape"), [choose] { choose ((int) Shape::bell); });
    else st::showMenu (makeShapeMenu (index), this, [choose] (int r) { choose (r - 1); });
}

void ShapeButton::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    if (const int to = juce::jlimit (0, shapeNames.size() - 1, index - turnList (wheel, this, proc.undoManager, "Shape", e, w)); to != index) setIndex (to);
}

//==============================================================================
PlacementButton::PlacementButton (juce::RangedAudioParameter& p, juce::UndoManager& um, juce::Colour c)
    : param (p), undo (um), attachment (p, [this] (float v) { index = juce::roundToInt (v); repaint(); }, &um), colour (c)
{
    attachment.sendInitialUpdate();
    setTooltip ("Stereo placement: both channels, left, right, mid or side only (wheel to step)");
    setMouseCursor (juce::MouseCursor::PointingHandCursor);
}

void PlacementButton::paint (juce::Graphics& g)
{
    const auto r = getLocalBounds().toFloat();
    const bool hover = isMouseOver();
    paintTab (g, r, hover);
    const juce::Point<float> c (ui (20.0f), r.getCentreY());
    g.setColour (colour);
    if (index == 0)
    {
        // stereo: two overlapping rings
        const float rad = ui (4.6f);
        for (float dx : { -2.8f, 2.8f })
            g.drawEllipse (juce::Rectangle<float> (rad * 2.0f, rad * 2.0f).withCentre (c.translated (ui (dx), 0.0f)), 1.3f);
    }
    else
    {
        static const char* letters[] = { "", "L", "R", "M", "S" };
        const auto ring = juce::Rectangle<float> (ui (16.0f), ui (16.0f)).withCentre (c);
        g.drawEllipse (ring, 1.2f);
        g.setFont (st::fonts::bold (ui (10.5f)));
        g.drawText (letters[index], ring, juce::Justification::centred, false);
    }
    g.setFont (st::fonts::semibold (ui (15.0f)));
    g.setColour (hover ? juce::Colours::white : ink::label);
    g.drawFittedText (placementNames[index], r.withTrimmedLeft (ui (36.0f)).withTrimmedRight (ui (24.0f)).toNearestInt(), juce::Justification::centredLeft, 1, 0.75f);
    paintMenuArrow (g, r, hover);
}

void PlacementButton::mouseDown (const juce::MouseEvent& e)
{
    auto choose = [safe = juce::Component::SafePointer<PlacementButton> (this)] (int i)
    {
        if (safe == nullptr || i < 0) return;
        safe->undo.beginNewTransaction ("Stereo placement");
        safe->attachment.setValueAsCompleteGesture ((float) i);
    };
    if (e.mods.isPopupMenu()) { st::showParameterMenu (*this, param, [choose] { choose ((int) Placement::stereo); }); return; }
    juce::PopupMenu m;
    for (int i = 0; i < placementNames.size(); ++i)
        m.addItem (juce::PopupMenu::Item (placementNames[i]).setID (i + 1).setTicked (i == index).setImage (placementMenuIcon ((Placement) i)));
    st::showMenu (m, this, [choose] (int r) { choose (r - 1); });
}

void PlacementButton::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    if (const int to = juce::jlimit (0, placementNames.size() - 1, index - turnList (wheel, this, undo, "Stereo placement", e, w)); to != index) attachment.setValueAsCompleteGesture ((float) to);
}

//==============================================================================
BandPanel::BandPanel (StEqProcessor& p, int b, int selected, Section open) : proc (p), band (b), numSelected (selected)
{
    auto* um = &proc.undoManager;
    auto P = [this] (const char* s) -> juce::RangedAudioParameter& { return proc.bandParam (band, s); };
    const auto col = bandColour (band);
    const auto& t = st::Theme::get();

    scale = std::make_unique<GroupScale> (proc, band);
    scale->getSelection = [this] { return getSelection ? getSelection() : juce::Array<int> { band }; };
    scale->setColour (col);
    scale->getShownQ = [this] (float q) { return shownQ (proc.getBand (band).shape, q); };
    scale->getDefaultQ = [this] { return storedQ (proc.getBand (band).shape, 1.0f); };
    addAndMakeVisible (*scale);

    shape = std::make_unique<ShapeButton> (proc, band, col);
    placement = std::make_unique<PlacementButton> (P ("place"), proc.undoManager, col);
    slope = std::make_unique<SlopeBox> (proc, band);
    slope->setTooltip ("Filter slope; a bell steeper than 12 dB/oct has a flat top (mouse wheel over a cut filter's dot steps it)");
    gainQButton = std::make_unique<TextToggle> ("Gain-Q", "Gain-Q interaction: analog-style bells that narrow as the gain increases", col);

    auto knob = [&] (std::unique_ptr<GroupKnob>& k, const char* id, const char* tip)
    {
        k = std::make_unique<GroupKnob> (proc, band, id);
        k->getSelection = [this] { return getSelection ? getSelection() : juce::Array<int> { band }; };
        k->setSize (st::Knob::Size::mini);
        k->setLook (st::Knob::Look::glass);
        k->setColour (col);
        k->setTooltip (tip);
        addAndMakeVisible (*k);
    };
    knob (gain, "gain", "Gain. Drag the outer ring for dynamic EQ (range).");
    knob (attack, "dyn_attack", "Attack");
    knob (release, "dyn_release", "Release");
    knob (density, "spec_density", "Spectral density: low = neighbouring frequencies react together, high = each frequency on its own");
    knob (depth, "depth", "Depth (3D mode): moves the band back. Boosts get wider with small room reflections; cuts leave the centre and move to the sides");
    knob (transient, "trans", "Transient: more or less attack in the band's part of the sound");
    knob (sustain, "sus", "Sustain: longer or shorter tails in the band's part of the sound");
    knob (drive, "sat_drive", "Saturation: how hard the band is driven. It keeps its level");
    transient->setBipolar (true);
    sustain->setBipolar (true);
    gain->setRecessed (true);
    gain->setBipolar (true);
    gain->setRing ("dyn_range", "Range");
    gain->setRimStyle (st::Knob::RimStyle::range);
    gain->setRimActivitySource ([this] { return proc.bandMeter (band).dynDb.load (std::memory_order_relaxed); });

    threshold = std::make_unique<ThresholdMeter> (proc, band, getSelection);
    autoBox = std::make_unique<AutoBox> (proc, band, getSelection);
    triggerButton = std::make_unique<TriggerButton> (proc, band, getSelection);
    flavour = std::make_unique<FlavourButton> (proc, band, getSelection);
    followButton = std::make_unique<TextToggle> ("Dynamic", "Transient, sustain and saturation follow the band's dynamics: they come in above the threshold, with its attack and release, "
                                                            "also without a range. In a spectral band only the loud frequencies get them", col);

    for (juce::Component* c : { (juce::Component*) shape.get(), (juce::Component*) placement.get(), (juce::Component*) slope.get(), (juce::Component*) gainQButton.get(),
                                threshold.get(), autoBox.get(), triggerButton.get(), flavour.get(), (juce::Component*) followButton.get() })
        addAndMakeVisible (c);
    for (auto* ib : { &powerButton, &dynamicsButton, &toneButton, &listenButton, &notesButton, &prevButton, &nextButton, &splitButton, &closeButton,
                      &dynBypassButton, &spectralButton, &tiltButton, &sidechainButton, &auditionButton, &clearDynButton, &clearToneButton })
    {
        ib->setOnColour (col);
        addAndMakeVisible (*ib);
    }

    auto toggle = [this] (const char* name, const char* id, float value) { proc.undoManager.beginNewTransaction (name); proc.setBandValue (band, id, value); };
    auto toggleAll = [this] (const char* name, const char* id, bool on)
    {
        proc.undoManager.beginNewTransaction (name);
        for (int b : targets (id)) proc.setBandValue (b, id, on ? 1.0f : 0.0f);
    };
    powerButton.onClick = [this, toggle] { toggle ("Bypass band", "bypass", proc.getBand (band).bypass ? 0.0f : 1.0f); };
    dynamicsButton.onClick = [this] { setSection (section == Section::dynamics ? Section::none : Section::dynamics); };
    toneButton.onClick = [this] { setSection (section == Section::tone ? Section::none : Section::tone); };
    listenButton.onClick = [this] { setListening (! isListening()); };
    notesButton.onClick = [this] { if (onNotesToggled) onNotesToggled(); };
    prevButton.onClick = [this] { if (onPrevious) onPrevious(); };
    nextButton.onClick = [this] { if (onNext) onNext(); };
    splitButton.onClick = [this] { if (onSplit) onSplit(); };
    closeButton.onClick = [this] { if (onRemove) onRemove(); };
    gainQButton->onClick = [this, toggle] { toggle ("Gain-Q", "gq", proc.getBand (band).gainQ ? 0.0f : 1.0f); };
    dynBypassButton.onClick = [this, toggleAll] { toggleAll ("Dynamics bypass", "dyn_bypass", ! proc.getBand (band).dynBypass); };
    spectralButton.onClick = [this, toggleAll] { toggleAll ("Spectral dynamics", "spectral", ! proc.getBand (band).spectral); };
    tiltButton.onClick = [this, toggleAll] { toggleAll ("Spectral tilt", "spec_tilt", ! proc.getBand (band).specTilt); };
    sidechainButton.onClick = [this, toggleAll] { toggleAll ("Side chain", "dyn_sc", ! proc.getBand (band).sidechain); };
    clearDynButton.onClick = [this] { proc.undoManager.beginNewTransaction ("Clear dynamics"); proc.clearDynamics (targets ("dyn_range")); setSection (Section::none); };
    followButton->onClick = [this, toggleAll] { toggleAll ("Tone follows dynamics", "tone_dyn", ! proc.getBand (band).tone.followsDynamics); };
    clearToneButton.onClick = [this] { proc.undoManager.beginNewTransaction ("Clear tone"); proc.clearTone (targets ("trans")); setSection (Section::none); };
    auditionButton.setOnColour (t.warning);
    auditionButton.onStateChange = [this]
    {
        if (auditionButton.isDown()) { latchedSolo = false; proc.soloTrigger = true; proc.soloBand = band; }
        else if (proc.soloTrigger.load() && proc.soloBand.load() == band) { proc.soloBand = -1; proc.soloTrigger = false; }
    };

    setSection (open);
    expAmt.snap (expAmt.target);
    specAmt.snap (proc.getBand (band).spectral ? 1.0f : 0.0f);
    followAmt.snap (proc.getBand (band).followsDynamics() ? 1.0f : 0.0f);
    last3d = proc.refs.is3D();
    depthAmt.snap (last3d ? 1.0f : 0.0f);
    setSize (getPreferredWidth(), height);
    readState (true);
    scale->setNotes ((bool) proc.uiState.getProperty ("piano", false));
    scale->snapToTargets();
}

BandPanel::~BandPanel()
{
    if (latchedSolo) setListening (false);
    if (proc.soloTrigger.load() && proc.soloBand.load() == band) { proc.soloBand = -1; proc.soloTrigger = false; }
}

juce::Array<int> BandPanel::targets (const juce::String& suffix) const { return BandGroup::membersOf (proc, getSelection ? getSelection() : juce::Array<int> { band }, band, suffix); }
bool BandPanel::isListening() const { return proc.soloBand.load() == band && ! proc.soloTrigger.load(); }

void BandPanel::setListening (bool on)
{
    if (on) { proc.soloTrigger = false; proc.soloBand = band; }
    else if (isListening()) proc.soloBand = -1;
    latchedSolo = on;
}

void BandPanel::setSection (Section s)
{
    if (! st::dsp::eq::hasGain (proc.getBand (band).shape)) s = Section::none;
    if (s == section) return;
    section = s;
    if (s != Section::none)
    {
        pageAmt.setTarget (s == Section::tone ? 1.0f : 0.0f);
        if (expAmt.current < 0.02f) pageAmt.snap (pageAmt.target);
    }
    expAmt.setTarget (s != Section::none ? 1.0f : 0.0f);
    animating = true;
    dynamicsButton.setOpen (s == Section::dynamics);
    toneButton.setOpen (s == Section::tone);
    dynamicsButton.setTooltip (s == Section::dynamics ? "Hide dynamics settings" : "Dynamics settings");
    toneButton.setTooltip (s == Section::tone ? "Hide tone settings" : "Tone: transient, sustain and saturation");
    if (onSizeChanged) onSizeChanged();
}

juce::Rectangle<int> BandPanel::box (float cx, float cy, float w, float h) const noexcept
{
    return juce::Rectangle<float> (w * kScale, h * kScale).withCentre (toLocal (cx, cy)).toNearestInt();
}

// Closed: gain and depth sit together in the middle (gain alone without 3D mode). Open: they move out to the sides
// and the section fills the room between them.
float BandPanel::gainX() const noexcept
{
    const float d = depthAmt.current;
    return juce::jmap (expAmt.current, -58.0f * d, -160.0f - 48.0f * d);
}
float BandPanel::depthX() const noexcept { return juce::jmap (expAmt.current, 66.0f, 205.0f); }
float BandPanel::sectionX() const noexcept { return juce::jmap (depthAmt.current, 55.0f, 9.0f); }

void BandPanel::advance (double dt)
{
    readState (false);
    // a shape without a gain has no section; but the island gets narrower then, and the shape's tab would go from under the wheel
    if (section != Section::none && ! st::dsp::eq::hasGain (lastParams.shape) && ! shape->isPointedAt()) setSection (Section::none);

    if (animating)
    {
        const bool a = expAmt.tick (dt, 14.0f), b = specAmt.tick (dt, 14.0f), c = depthAmt.tick (dt, 14.0f),
                   d = pageAmt.tick (dt, 14.0f), e = followAmt.tick (dt, 14.0f);
        backgroundCache = {};
        if (getWidth() != getPreferredWidth()) setSize (getPreferredWidth(), height);
        else resized();
        repaint();
        animating = a || b || c || d || e;
    }

    int mask = 0, bit = 1;
    for (auto* k : { gain.get(), attack.get(), release.get(), density.get(), depth.get(), transient.get(), sustain.get(), drive.get() })
    {
        if (k->isMouseOverOrDragging()) mask |= bit;
        bit <<= 1;
    }
    if (mask != lastHoverMask) { lastHoverMask = mask; repaint(); }

    if (thresholdAlpha() > 0.02f)
    {
        auto* meter = static_cast<ThresholdMeter*> (threshold.get());
        const bool used = meter->isInUse();
        if (meter->update (proc.bandMeter (band).levelDb.load(), BandGroup::thresholdNow (proc, band)) || used != showsThreshold) repaint();
        showsThreshold = used;
    }

    const bool notes = (bool) proc.uiState.getProperty ("piano", false);
    scale->setNotes (notes);
    notesButton.setToggleState (notes, juce::dontSendNotification);
    scale->setListening (isListening());
    listenButton.setToggleState (isListening(), juce::dontSendNotification);
    scale->advance (dt);
}

void BandPanel::readState (bool force)
{
    const auto p = proc.getBand (band);
    const bool is3d = proc.refs.is3D();
    if (! force && p == lastParams && is3d == last3d) return;

    // what the user changes inside the island steers the scale (automation and the display don't)
    if (! force && isMouseOverOrDragging (true))
    {
        const auto& o = lastParams;
        auto same = [] (float a, float b) { return juce::exactlyEqual (a, b); };
        if (! same (p.dynRange, o.dynRange) || ! same (p.dynThresh, o.dynThresh) || ! same (p.attackMs, o.attackMs) || ! same (p.releaseMs, o.releaseMs)
            || ! same (p.specDensity, o.specDensity) || p.dynAuto != o.dynAuto || ! (p.tone == o.tone))
            scale->edited (st::FrequencyScale::Edit::dynamics);
        else if (! same (p.gain, o.gain)) scale->edited (st::FrequencyScale::Edit::gain);
    }
    lastParams = p;

    if (is3d != last3d)
    {
        last3d = is3d;
        depthAmt.setTarget (is3d ? 1.0f : 0.0f);
        animating = true;
        if (onSizeChanged) onSizeChanged();
    }
    if (! juce::exactlyEqual (specAmt.target, p.spectral ? 1.0f : 0.0f)) { specAmt.setTarget (p.spectral ? 1.0f : 0.0f); animating = true; }
    if (const float f = p.followsDynamics() ? 1.0f : 0.0f; ! juce::exactlyEqual (followAmt.target, f)) { followAmt.setTarget (f); animating = true; }

    const bool canGain = st::dsp::eq::hasGain (p.shape);
    gain->setEnabled (canGain);
    gain->setAlpha (canGain ? 1.0f : 0.4f);
    scale->setQEnabled (st::dsp::eq::hasQ (p.shape));
    slope->setVisible (hasSlope (p.shape));
    gainQButton->setVisible (p.shape == Shape::bell);
    gainQButton->setToggleState (p.gainQ, juce::dontSendNotification);
    powerButton.setToggleState (! p.bypass, juce::dontSendNotification);
    dynamicsButton.setEnabled (canGain);
    dynamicsButton.setToggleState (p.detects(), juce::dontSendNotification);
    toneButton.setEnabled (canGain);
    toneButton.setToggleState (p.hasTone(), juce::dontSendNotification);
    drive->setEnabled (p.tone.saturates());
    followButton->setToggleState (p.tone.followsDynamics, juce::dontSendNotification);
    clearToneButton.setEnabled (p.hasTone() || p.tone.followsDynamics);
    dynBypassButton.setToggleState (! p.dynBypass, juce::dontSendNotification);
    spectralButton.setToggleState (p.spectral, juce::dontSendNotification);
    tiltButton.setToggleState (p.specTilt, juce::dontSendNotification);
    sidechainButton.setToggleState (p.sidechain, juce::dontSendNotification);
    splitButton.setEnabled (p.place == Placement::stereo);
    clearDynButton.setEnabled (p.usesDynamics());
    if (section != Section::none) { autoBox->repaint(); flavour->repaint(); }
    repaint();
}

void BandPanel::addArch (juce::Path& p, float a) const
{
    // one cubic: exact to a tiny fraction of a pixel for an arc this flat (juce::Path::addCentredArc uses straight steps)
    const float R = archRadius(), k = 4.0f / 3.0f * std::tan (a * 0.5f) * R, s = R * std::sin (a), y = R - R * std::cos (a);
    p.startNewSubPath (toLocal (-s, y));
    p.cubicTo (toLocal (-s + k * std::cos (a), y - k * std::sin (a)), toLocal (s - k * std::cos (a), y - k * std::sin (a)), toLocal (s, y));
}

void BandPanel::buildOutline()
{
    // the arch is a true arc (the scale follows it); rounded corners lead into it without a kink
    const float h = half(), R = archRadius(), r = cornerRadius, H = bodyHeight;
    const float xa = h - r * 0.85f;                                   // where the arc hands over to the corner
    const float ya = R - std::sqrt (R * R - xa * xa), slopeA = xa / (R - ya);
    const float a = std::asin (xa / R);
    juce::Path p;
    addArch (p, a);
    const float yc = ya + slopeA * (h - xa);                          // tangent meets the side here
    p.quadraticTo (toLocal (h, yc), toLocal (h, yc + r * 0.9f));
    p.lineTo (toLocal (h, H - r));
    p.quadraticTo (toLocal (h, H), toLocal (h - r, H));
    p.lineTo (toLocal (-h + r, H));
    p.quadraticTo (toLocal (-h, H), toLocal (-h, H - r));
    p.lineTo (toLocal (-h, yc + r * 0.9f));
    p.quadraticTo (toLocal (-h, yc), toLocal (-xa, ya));
    p.closeSubPath();
    outline = p;
}

void BandPanel::resized()
{
    buildOutline();
    const float h = half(), x0 = -h, x1 = h;

    // the scale covers the top of the island (its hit area follows the arch)
    const int bodyW = juce::roundToInt (2.0f * h * kScale), top = marginTop - 4;
    scale->setBounds ((getWidth() - bodyW) / 2, top, bodyW, juce::roundToInt ((shoulder + 70.0f) * kScale) + 4);
    scale->setArch (h, archRadius(), (float) getWidth() * 0.5f - (float) scale->getX(), 4.0f / kScale, kScale);

    shape->setBounds (box (x0 + 78.0f, 118.0f, 124.0f, 32.0f));
    slope->setBounds (box (x0 + 53.0f, 88.0f, 66.0f, 17.0f));          // both show on a bell
    gainQButton->setBounds (box (x0 + 126.0f, 88.0f, 74.0f, 17.0f));
    placement->setBounds (box (x1 - 78.0f, 118.0f, 124.0f, 32.0f));

    auto knobBox = [this] (st::Knob& k, float cx, float cy, float face, bool recessed)
    {
        // Knob::geometry: outerR = R - max (2, 0.07R) - 1.5; face = outerR * (recessed ? 0.74 : 0.96)
        const float outer = face * kScale / (recessed ? 0.74f : 0.96f);
        const float R = juce::jmax ((outer + 1.5f) / 0.93f, outer + 3.5f);
        k.setBounds (juce::Rectangle<float> (2.0f * R, 2.0f * R).withCentre (toLocal (cx, cy)).toNearestInt());
    };
    knobBox (*gain, gainX(), 119.0f, 34.0f, true);
    knobBox (*depth, depthX(), 124.0f, 30.0f, false);

    auto button = [this] (IslandButton& b, float cx, float cy) { b.setBounds (box (cx, cy, 27.0f, 27.0f)); };
    constexpr float row = 165.0f;
    button (powerButton, x0 + 28.0f, row);
    button (dynamicsButton, x0 + 59.0f, row);
    button (toneButton, x0 + 90.0f, row);
    button (listenButton, x0 + 121.0f, row);
    button (notesButton, x0 + 152.0f, row);
    button (prevButton, x1 - 130.0f, row);
    button (nextButton, x1 - 90.0f, row);
    button (splitButton, x1 - 58.0f, row);
    button (closeButton, x1 - 27.0f, row);

    // dynamics section, around its own middle
    const float m = sectionX(), sp = specAmt.current;
    autoBox->setBounds (box (m - 122.0f, 86.0f, 20.0f, 15.0f));
    threshold->setBounds (box (m - 122.0f, 134.0f, 18.0f, 74.0f));
    knobBox (*attack, m - 74.0f + 2.0f * sp, 108.0f, 20.0f, false);
    knobBox (*release, m - 18.0f - 10.0f * sp, 108.0f, 20.0f, false);
    knobBox (*density, m + 20.0f, 108.0f, 20.0f, false);
    triggerButton->setBounds (box (m + 88.0f, 108.0f, 80.0f, 27.0f));
    button (dynBypassButton, m - 84.0f, row);
    button (spectralButton, m - 48.0f, row);
    button (tiltButton, m - 12.0f, row);
    button (sidechainButton, m + 40.0f, row);
    button (auditionButton, m + 76.0f, row);
    button (clearDynButton, m + 116.0f, row);

    // the tone's page, in the same place
    knobBox (*transient, transientX(), 108.0f, 20.0f, false);
    knobBox (*sustain, sustainX(), 108.0f, 20.0f, false);
    knobBox (*drive, m + 62.0f, 108.0f, 20.0f, false);
    followButton->setBounds (box (m - 62.0f, row, 76.0f, 20.0f));
    flavour->setBounds (box (m + 44.0f, row + 0.5f, 110.0f, 25.0f));
    button (clearToneButton, m + 116.0f, row);

    auto fade = [] (juce::Component& c, float a)
    {
        c.setAlpha (juce::jlimit (0.0f, 1.0f, a));
        c.setVisible (a > 0.02f);
        c.setInterceptsMouseClicks (a > 0.5f, a > 0.5f);
    };
    const float x = dynamicsAlpha(), tone = toneAlpha();
    for (auto* c : std::initializer_list<juce::Component*> { threshold.get(), autoBox.get() }) fade (*c, thresholdAlpha());
    for (auto* c : std::initializer_list<juce::Component*> { transient.get(), sustain.get(), flavour.get(), followButton.get(), &clearToneButton }) fade (*c, tone);
    fade (*drive, tone);
    for (auto* c : std::initializer_list<juce::Component*> { triggerButton.get(), attack.get(), release.get(),
                                                             &dynBypassButton, &spectralButton, &sidechainButton, &auditionButton, &clearDynButton })
        fade (*c, x);
    fade (*density, x * sp);
    fade (tiltButton, x * sp);
    fade (*depth, depthAmt.current * depthAmt.current);
}

void BandPanel::paintBackground (juce::Graphics& g)
{
    const auto col = bandColour (band);
    const float top = toLocal (0.0f, 0.0f).y, bottom = toLocal (0.0f, bodyHeight).y;

    // soft shadow, only outside the glass (inside, what's behind shows through)
    {
        juce::Path outside;
        outside.addRectangle (getLocalBounds().toFloat());
        outside.addPath (outline);
        outside.setUsingNonZeroWinding (false);
        g.saveState();
        g.reduceClipRegion (outside);
        juce::DropShadow (juce::Colours::black.withAlpha (0.5f), 18, { 0, 5 }).drawForPath (g, outline);
        g.restoreState();
    }

    // smoked glass over the display's frosted backdrop: lighter at the top, a sheen under the arch
    juce::ColourGradient tint (juce::Colour (0xff4a4753).withAlpha (0.34f), 0.0f, top, juce::Colour (0xff141317).withAlpha (0.6f), 0.0f, bottom, false);
    tint.addColour (0.45, juce::Colour (0xff25232a).withAlpha (0.46f));
    g.setGradientFill (tint);
    g.fillPath (outline);
    g.setGradientFill (juce::ColourGradient (juce::Colours::white.withAlpha (0.1f), 0.0f, top, juce::Colours::white.withAlpha (0.0f), 0.0f, top + ui (62.0f), false));
    g.fillPath (outline);

    // where the section sits, the glass is a touch darker
    if (expAmt.current > 0.01f)
    {
        const auto r = juce::Rectangle<float> (ui (266.0f), ui (112.0f)).withCentre (toLocal (sectionX(), 133.0f));
        g.setColour (juce::Colours::black.withAlpha (0.16f * expAmt.current));
        g.fillRoundedRectangle (r, ui (12.0f));
        g.setColour (juce::Colours::white.withAlpha (0.05f * expAmt.current));
        g.drawRoundedRectangle (r.reduced (0.5f), ui (12.0f), 1.0f);
    }

    // hairline edge: lit from above
    juce::ColourGradient edge (juce::Colours::white.withAlpha (0.34f), 0.0f, top, juce::Colours::white.withAlpha (0.16f), 0.0f, bottom, false);
    edge.addColour (0.35, juce::Colours::white.withAlpha (0.12f));
    g.setGradientFill (edge);
    g.strokePath (outline, juce::PathStrokeType (1.0f));

    // along the arch, the band's colour, fading out towards the shoulders
    {
        const float R = archRadius(), h = half(), a = std::asin ((h - 12.0f) / R);
        juce::Path arch;
        addArch (arch, a);
        const auto bright = col.interpolatedWith (juce::Colours::white, 0.12f);
        juce::ColourGradient rim (bright.withAlpha (0.0f), toLocal (-h + 12.0f, 0.0f).x, 0.0f, bright.withAlpha (0.0f), toLocal (h - 12.0f, 0.0f).x, 0.0f, false);
        rim.addColour (0.5, bright.withAlpha (0.85f));
        g.setGradientFill (rim);
        g.strokePath (arch, juce::PathStrokeType (1.4f));
    }
}

void BandPanel::paint (juce::Graphics& g)
{
    const float ps = juce::jmax (1.0f, g.getInternalContext().getPhysicalPixelScaleFactor());
    if (backgroundCache.isNull() || ! juce::exactlyEqual (ps, cacheScale) || backgroundCache.getWidth() != juce::roundToInt ((float) getWidth() * ps))
    {
        cacheScale = ps;
        backgroundCache = juce::Image (juce::Image::ARGB, juce::roundToInt ((float) getWidth() * ps), juce::roundToInt ((float) getHeight() * ps), true);
        juce::Graphics bg (backgroundCache);
        bg.addTransform (juce::AffineTransform::scale (ps));
        paintBackground (bg);
    }
    g.drawImage (backgroundCache, getLocalBounds().toFloat(), juce::RectanglePlacement::stretchToFit);
}

void BandPanel::paintCaption (juce::Graphics& g, juce::Point<float> centre, std::initializer_list<std::pair<juce::String, juce::String>> parts, float size, float alpha) const
{
    // "Name value  Name value", centred as one line: names light, values quieter
    const auto nameFont = st::fonts::semibold (ui (size)), valueFont = st::fonts::medium (ui (size));
    const float gap = ui (size * 0.28f), between = ui (size * 0.95f);
    float total = -between;
    for (auto& [name, value] : parts)
        total += st::fonts::stringWidth (nameFont, name) + (value.isEmpty() ? 0.0f : (name.isEmpty() ? 0.0f : gap) + st::fonts::stringWidth (valueFont, value)) + between;
    float x = centre.x - total * 0.5f;
    auto draw = [&] (const juce::String& s, const juce::Font& f, juce::Colour c)
    {
        const float w = st::fonts::stringWidth (f, s);
        g.setFont (f);
        g.setColour (c.withMultipliedAlpha (alpha));
        g.drawText (s, juce::Rectangle<float> (x, centre.y - 8.0f, w + 2.0f, 16.0f), juce::Justification::centredLeft, false);
        x += w;
    };
    for (auto& [name, value] : parts)
    {
        if (name.isNotEmpty()) draw (name, nameFont, ink::label);
        if (value.isNotEmpty()) { if (name.isNotEmpty()) x += gap; draw (value, valueFont, ink::value); }
        x += between;
    }
}

void BandPanel::paintOverChildren (juce::Graphics& g)
{
    const auto p = proc.getBand (band);
    const float x1 = half();

    const bool fine = gain->isMouseOverOrDragging();
    if (st::dsp::eq::hasGain (p.shape))
    {
        const auto at = toLocal (gainX(), 184.0f);
        if (std::abs (p.dynRange) > 0.05f || gain->isRimActive())
            paintCaption (g, at, { { "Gain", signedDb (p.gain, fine && ! gain->isRimActive()) }, { "Range", signedDb (p.dynRange, gain->isRimActive()) } }, 14.0f, 1.0f);
        else
            paintCaption (g, at, { { "Gain", signedDb (p.gain, fine) } }, 14.0f, 1.0f);
    }
    if (depthAmt.current > 0.02f)
        paintCaption (g, toLocal (depthX(), 184.0f), { { "Depth", juce::String (juce::roundToInt (p.depth)) + "%" } }, 14.0f, depthAmt.current * depthAmt.current);

    if (numSelected > 1)
    {
        g.setFont (st::fonts::semibold (ui (13.5f)));
        g.setColour (ink::label);
        g.drawText (juce::String (numSelected) + " selected", box (x1 - 76.0f, 88.0f, 120.0f, 17.0f).toFloat(), juce::Justification::centredLeft, false);
    }

    g.setFont (st::fonts::semibold (ui (15.5f)));
    g.setColour (p.bypass ? ink::faint : ink::label);
    g.drawText (juce::String (band + 1), box (x1 - 110.0f, 165.0f, 26.0f, 18.0f).toFloat(), juce::Justification::centred, false);

    if (expAmt.current > 0.02f)
    {
        const float a = dynamicsAlpha(), tone = toneAlpha(), m = sectionX(), sp = specAmt.current;
        auto caption = [&] (st::Knob& k, const char* text, float x, float alpha)
        {
            const bool value = k.isMouseOverOrDragging();
            paintCaption (g, toLocal (x, 141.0f), { { value ? juce::String() : juce::String (text), value ? k.getParameter().getCurrentValueAsText() : juce::String() } }, 12.5f, alpha);
        };
        if (a > 0.02f)
        {
            caption (*attack, "Attack", m - 74.0f + 2.0f * sp, a);
            caption (*release, "Release", m - 18.0f - 10.0f * sp, a);
            if (sp > 0.02f) caption (*density, "Density", m + 20.0f, a * sp);
        }
        if (tone > 0.02f)
        {
            caption (*transient, "Transient", transientX(), tone);
            caption (*sustain, "Sustain", sustainX(), tone);
            caption (*drive, "Saturation", m + 62.0f, tone * (p.tone.saturates() ? 1.0f : 0.45f));
            st::paint::fadedLine (g, toLocal (m + 14.0f, 86.0f), toLocal (m + 14.0f, 148.0f), juce::Colours::white.withAlpha (0.12f * tone), 1.0f, 0.35f);
        }
        if (showsThreshold) paintCaption (g, toLocal (m - 116.0f, 180.0f), { { juce::String(), signedDb (BandGroup::thresholdNow (proc, band), false) } }, 12.5f, thresholdAlpha());
    }
}

} // namespace steq
