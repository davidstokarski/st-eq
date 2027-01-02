#include "PluginEditor.h"

using namespace steq;

StEqEditor::StEqEditor (StEqProcessor& p)
    : EditorBase (p, designWidth, designHeight, windowSize), proc (p), display (p), footer (p), hub (p)
{
    header.setProductName ("EQ");
    header.setLogoColour (juce::Colours::white);
    header.setMultiViewCallback ([this] { toggleInstances(); });   // multiview button (left of the gear), like the other ST plug-ins
    header.extendSettingsMenu = [this] (juce::PopupMenu& m)
    {
        // 3D mode (per instance, saved with it): bands get a depth; the display gets 3D / Top / Front views
        const bool on = proc.refs.is3D();
        m.addItem ("3D Mode", true, on, [safe = juce::Component::SafePointer<StEqEditor> (this), on]
        {
            if (safe == nullptr) return;
            safe->proc.undoManager.beginNewTransaction ("3D mode");
            safe->proc.setValue (steq::ids::mode3d, on ? 0.0f : 1.0f);
            if (! on) safe->display.setView (steq::EqDisplay::View::threeD);
        });

        // cuts that keep the analog slope up to 20 kHz (saved with the session; those from older versions have it off)
        const bool analog = proc.refs.analogCuts.getBool();
        m.addItem ("Analog Low / High Cuts", true, analog, [safe = juce::Component::SafePointer<StEqEditor> (this), analog]
        {
            if (safe == nullptr) return;
            safe->proc.undoManager.beginNewTransaction ("Analog cuts");
            safe->proc.setValue (steq::ids::analogCuts, analog ? 0.0f : 1.0f);
        });

        // the band island's frequency scale: the user's settings, shared by every ST EQ (open ones follow at once)
        juce::PopupMenu scale;
        const auto settings = getScaleSettings();
        auto pick = [] (auto change) { return [change] { auto s = getScaleSettings(); change (s); setScaleSettings (s); }; };
        const juce::StringArray names { "Automatic", "Always Range and Q", "Always Fine", "Always Spectrum" };
        for (int i = 0; i < names.size(); ++i)
        {
            scale.addItem (names[i], true, settings.view == i, pick ([i] (ScaleSettings& s) { s.view = i; }));
            if (i == 0) scale.addSeparator();
        }
        scale.addSeparator();
        scale.addItem ("Settle onto Peaks", true, settings.settle, pick ([] (ScaleSettings& s) { s.settle = ! s.settle; }));
        scale.addItem ("Show Notes", true, display.isPiano(), [safe = juce::Component::SafePointer<StEqEditor> (this)]
        {
            if (safe != nullptr) safe->display.setPiano (! safe->display.isPiano());
        });
        // which way drag and scroll move the frequency
        scale.addSeparator();
        using Direction = st::FrequencyScale::Direction;
        scale.addItem ("Drag Left / Scroll Up for Higher", true, settings.direction == Direction::standard,
                       pick ([] (ScaleSettings& s) { s.direction = Direction::standard; }));
        scale.addItem ("Drag Right / Scroll Down for Higher", true, settings.direction == Direction::reversed,
                       pick ([] (ScaleSettings& s) { s.direction = Direction::reversed; }));
        m.addSubMenu ("Frequency Scale", scale);
    };

    auto& content = getContent();
    content.addAndMakeVisible (display);
    content.addAndMakeVisible (footer);
    footer.setBufferedToImage (true);
    header.setBufferedToImage (true);
    header.toFront (false);
    content.addMouseListener (&presses, true);

    footer.onAnalyzerChanged = [this] (const AnalyzerSettings& a) { display.setAnalyzer (a); hub.setAnalyzer (a); };
    footer.onMatchRequested = [this] { toggleMatch(); };
    footer.onInstancesRequested = [this] { toggleInstances(); };
    footer.onOutputRequested = [this] { toggleOutput(); };
    hub.setAnalyzer (display.getAnalyzer());
    hub.onListChanged = [] {};
    display.onMatchRequested = [this] { toggleMatch(); };
    display.onSelectionChanged = [this] { updatePanel(); };
    display.onFrame = [this] (double dt) { animate (dt); };
    display.onBandEdited = [this] (int b, EqDisplay::Edit what, float pixels)
    {
        if (panel == nullptr || panel->getBand() != b) return;
        auto& scale = panel->getScale();
        scaleFollowsDrag = what == EqDisplay::Edit::frequency;
        if (scaleFollowsDrag) scale.frequencyMoved (pixels);
        else scale.edited (what == EqDisplay::Edit::q ? st::FrequencyScale::Edit::q
                         : what == EqDisplay::Edit::gain ? st::FrequencyScale::Edit::gain : st::FrequencyScale::Edit::dynamics);
    };
    // the band island's frosted backdrop includes the window backdrop behind the display: a half-resolution copy,
    // made once per size (painting the backdrop at another scale would make the shell rebuild its cached one every frame)
    display.paintBackdrop = [this] (juce::Graphics& g)
    {
        const auto bounds = getContent().getLocalBounds();
        if (backdropCopy.isNull())
        {
            backdropCopy = juce::Image (juce::Image::RGB, bounds.getWidth() / 2, bounds.getHeight() / 2, false);
            juce::Graphics bg (backdropCopy);
            bg.addTransform (juce::AffineTransform::scale (0.5f));
            paintBackground (bg, bounds);
        }
        g.drawImage (backdropCopy, bounds.toFloat().translated ((float) -display.getX(), (float) -display.getY()), juce::RectanglePlacement::stretchToFit);
    };

    // restore the selection
    juce::Array<int> sel;
    for (auto& s : juce::StringArray::fromTokens (proc.uiState.getProperty ("selection").toString(), ",", ""))
        if (const int b = s.getIntValue(); s.isNotEmpty() && juce::isPositiveAndBelow (b, kMaxBands) && proc.getBand (b).used) sel.addIfNotAlreadyThere (b);
    const int prim = (int) proc.uiState.getProperty ("primary", -1);
    panelFade.snap (0.0f);
    display.setSelection (sel, sel.contains (prim) ? prim : (sel.isEmpty() ? -1 : sel.getLast()));
    if (panel != nullptr) { panelX.snap (targetPanelX()); panelFade.snap (1.0f); }

    relayout();
    st::userSettings::addListener (this);
}

StEqEditor::~StEqEditor()
{
    st::userSettings::removeListener (this);
    getContent().removeMouseListener (&presses);
    multiView.reset();
    outputPanel.reset();
    display.setCollisionReference (nullptr);
    matchPopover.reset();
    panel.reset();
    outgoing.reset();
}

StEqEditor::ScaleSettings StEqEditor::getScaleSettings()
{
    ScaleSettings s;
    s.view = juce::jlimit (0, 3, st::userSettings::getInt (scaleViewKey, 0));
    s.settle = st::userSettings::getBool (settleKey, true);
    s.direction = scaleDirection();
    return s;
}

void StEqEditor::setScaleSettings (const ScaleSettings& s)
{
    // only what changed: every write tells all the open ST EQs
    const auto now = getScaleSettings();
    if (s.view != now.view) st::userSettings::setInt (scaleViewKey, s.view);
    if (s.settle != now.settle) st::userSettings::setBool (settleKey, s.settle);
    if (s.direction != now.direction) st::userSettings::setBool (reversedKey, s.direction == st::FrequencyScale::Direction::reversed);
}

st::FrequencyScale::Direction StEqEditor::scaleDirection()
{
    // read from the shared settings file each time: ST EQs in other processes (sandboxed hosts) may have changed it
    return st::userSettings::getBool (reversedKey, false) ? st::FrequencyScale::Direction::reversed : st::FrequencyScale::Direction::standard;
}

void StEqEditor::applyScaleSettings()
{
    if (panel == nullptr) return;
    const auto s = getScaleSettings();
    panel->getScale().setPreference ((st::FrequencyScale::Preference) s.view);
    panel->getScale().setSettleOnPeaks (s.settle);
}

void StEqEditor::updatePanel()
{
    const int b = display.getPrimary();
    const int n = display.getSelection().size();

    if (b < 0)
    {
        display.setTriggerBar (-1, -1.0f);
        if (panel != nullptr)
        {
            outgoing = std::move (panel);
            outgoing->setInterceptsMouseClicks (false, false);
            outgoingFade.snap (outgoing->getAlpha());
        }
        return;
    }

    if (panel != nullptr && panel->getBand() == b && panelCount == n)
        return;
    panelCount = n;

    const bool hadPanel = panel != nullptr;
    const bool listening = hadPanel && panel->isListening();   // keep listening while stepping through the bands
    // the section that was open stays open where the band uses it, and always if only the bands selected with it have changed
    using Section = BandPanel::Section;
    auto section = (bool) proc.uiState.getProperty ("dynExpanded", false) ? Section::dynamics
                 : (bool) proc.uiState.getProperty ("toneExpanded", false) ? Section::tone : Section::none;
    if (const auto p = proc.getBand (b); hadPanel && panel->getBand() == b) section = panel->getSection();
    else if (! (section == Section::tone ? p.hasTone() : p.usesDynamics())) section = Section::none;
    if (hadPanel)
    {
        outgoing = std::move (panel);
        outgoing->setInterceptsMouseClicks (false, false);
        outgoingFade.snap (outgoing->getAlpha());
    }

    panel = std::make_unique<BandPanel> (proc, b, n, section);
    panel->getSelection = [this] { return display.getSelection(); };
    panel->onRemove = [this] { juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<StEqEditor> (this)] { if (safe != nullptr) safe->display.removeSelected(); }); };
    panel->onPrevious = [this] { stepBand (-1); };
    panel->onNext = [this] { stepBand (1); };
    panel->onNotesToggled = [this] { display.setPiano (! display.isPiano()); };
    panel->getScale().getSpectrum = [this]() -> const st::SpectrumAnalyzer*
    {
        const auto& a = display.getAnalyzer();
        return a.post ? &display.getSpectrum (1) : (a.pre ? &display.getSpectrum (0) : nullptr);
    };
    panel->getScale().getDirection = &StEqEditor::scaleDirection;
    applyScaleSettings();
    if (listening) panel->setListening (true);
    panel->getScale().snapToTargets();
    panel->onSizeChanged = [this]
    {
        if (panel != nullptr)
        {
            proc.uiState.setProperty ("dynExpanded", panel->getSection() == Section::dynamics, nullptr);
            proc.uiState.setProperty ("toneExpanded", panel->getSection() == Section::tone, nullptr);
        }
        animate (0.0);
    };
    panel->onSplit = [this]
    {
        juce::PopupMenu m;
        m.addItem (1, "Split into Left / Right");
        m.addItem (2, "Split into Mid / Side");
        st::showMenu (m, nullptr, [safe = juce::Component::SafePointer<StEqEditor> (this)] (int r)
        {
            if (safe != nullptr && r > 0) safe->display.splitSelected (r == 2);
        }, true);
    };
    panel->setBufferedToImage (true);
    getContent().addAndMakeVisible (*panel);
    header.toFront (false);

    if (! hadPanel) panelX.snap (targetPanelX());
    panelFade.snap (hadPanel ? 0.35f : 0.0f);
    panel->setAlpha (panelFade.current);
    animate (0.0);
}

void StEqEditor::stepBand (int dir)
{
    std::vector<std::pair<float, int>> order;
    for (int b = 0; b < kMaxBands; ++b)
        if (proc.getBand (b).used) order.push_back ({ proc.getBand (b).freq, b });
    if (order.empty()) return;
    std::sort (order.begin(), order.end());
    int idx = 0;
    for (int i = 0; i < (int) order.size(); ++i) if (order[(size_t) i].second == display.getPrimary()) idx = i;
    idx = (idx + dir + (int) order.size()) % (int) order.size();
    display.select (order[(size_t) idx].second);
}

void StEqEditor::toggleMatch()
{
    if (matchPopover != nullptr) { matchPopover.reset(); return; }
    matchPopover = std::make_unique<MatchPopover> (proc, display, hub);
    matchPopover->onClose = [this] { juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<StEqEditor> (this)] { if (safe != nullptr) safe->matchPopover.reset(); }); };
    getContent().addAndMakeVisible (*matchPopover);
    placePopovers();
    matchPopover->toFront (true);
}

void StEqEditor::toggleInstances()
{
    if (multiView != nullptr) { multiView.reset(); display.grabKeyboardFocus(); return; }
    outputPanel.reset();
    matchPopover.reset();
    st::MultiView::Options o;
    o.leftmostKind = "ST EQ";
    o.glowFor = [this] (st::ProcessorBase& p) { return hub.collisionFor (p); };   // tracks colliding with this one
    multiView = std::make_unique<st::MultiView> (proc, o);
    multiView->onClose = [this]
    {
        juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<StEqEditor> (this)] { if (safe != nullptr && safe->multiView != nullptr) safe->toggleInstances(); });
    };
    // covers the whole plugin window (header and bottom bar included) until closed
    getContent().addAndMakeVisible (*multiView);
    multiView->setBounds (getContent().getLocalBounds());
    multiView->toFront (true);
}

void StEqEditor::toggleOutput()
{
    if (outputPanel != nullptr) { outputPanel.reset(); return; }
    outputPanel = std::make_unique<OutputPanel> (proc);
    outputPanel->onClose = [this] { juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<StEqEditor> (this)] { if (safe != nullptr) safe->outputPanel.reset(); }); };
    getContent().addAndMakeVisible (*outputPanel);
    placePopovers();
    outputPanel->toFront (true);
}

void StEqEditor::placePopovers()
{
    const int w = getContent().getWidth();
    if (matchPopover != nullptr)
        matchPopover->setBounds ((w - MatchPopover::width) / 2 - 20, 110 - MatchPopover::margin, MatchPopover::width, MatchPopover::height);
    if (outputPanel != nullptr)
    {
        const int x = juce::jmin (w - OutputPanel::panelWidth - 8, footer.getOutputButtonBounds().getRight() - OutputPanel::panelWidth);
        outputPanel->setBounds (x - OutputPanel::margin, getDisplayHeight() - 6 - OutputPanel::panelHeight - OutputPanel::margin, OutputPanel::width, OutputPanel::height);
    }
}

float StEqEditor::minPanelX() const
{
    // the display's own buttons (sketch, notes) stay free on the left
    return display.getPlotArea().getX() + 38.0f + 0.5f * (float) (panel != nullptr ? panel->getTargetIslandWidth() : BandPanel::collapsedWidth);
}

float StEqEditor::maxPanelX() const
{
    return juce::jmax (minPanelX(), display.getPlotArea().getRight() - 4.0f - 0.5f * (float) (panel != nullptr ? panel->getTargetIslandWidth() : BandPanel::collapsedWidth));
}

float StEqEditor::targetPanelX() const
{
    // the middle of the island (its scale's marker) sits over the band, as far as the display's edges allow
    return juce::jlimit (minPanelX(), maxPanelX(), display.getBandX (display.getPrimary()));
}

void StEqEditor::animate (double dt)
{
    // other instances: spectra + collisions (only while something shows them)
    hub.update (dt, display.getSpectrum (1), multiView != nullptr || matchPopover != nullptr || display.getAnalyzer().collisions);
    display.setCollisionReference (hub.getReference());

    if (panel != nullptr)
    {
        if (display.isDraggingBands() && scaleFollowsDrag) panel->getScale().frequencyMoved (0.0f);   // held still: keep the view
        panel->advance (dt);

        // the island follows its band, but never slides away under the pointer (while you work in it)
        if (! panel->isMouseOverOrDragging (true)) panelX.setTarget (targetPanelX());
        else panelX.setTarget (juce::jlimit (minPanelX(), maxPanelX(), panelX.current));
        panelX.tick (dt, 7.0f);
        panelFade.setTarget (1.0f);
        panelFade.tick (dt, 14.0f);
        panel->setBounds (juce::roundToInt (panelX.current - (float) panel->getPreferredWidth() * 0.5f), getPanelY() + juce::roundToInt ((1.0f - panelFade.current) * 8.0f),
                          panel->getPreferredWidth(), BandPanel::height);
        panel->setAlpha (panelFade.current);
        auto frost = panel->getOutline();
        frost.applyTransform (juce::AffineTransform::translation ((float) (panel->getX() - display.getX()), (float) (panel->getY() - display.getY())));
        display.setFrost (frost, panelFade.current);

        // free trigger range bar just above the island while the dynamics section is open
        if (panel->getSection() == BandPanel::Section::dynamics) display.setTriggerBar (panel->getBand(), (float) (getPanelY() + BandPanel::marginTop) - 12.0f);
        else display.setTriggerBar (-1, -1.0f);
    }
    else
        display.setFrost ({}, 0.0f);

    if (outgoing != nullptr)
    {
        outgoingFade.setTarget (0.0f);
        if (! outgoingFade.tick (dt, 16.0f) || outgoingFade.current < 0.02f) outgoing.reset();
        else outgoing->setAlpha (outgoingFade.current);
    }
}

void StEqEditor::paintBackdropDetail (juce::Graphics& g, juce::Rectangle<int> area)
{
    // a slightly darker strip behind the header, with a faint hairline under it
    const auto& t = st::Theme::get();
    const float w = (float) area.getWidth();
    g.setColour (t.bg0.withAlpha (0.55f));
    g.fillRect (0.0f, 0.0f, w, (float) EditorBase::headerHeight);
    st::paint::fadedLine (g, { 0.0f, (float) EditorBase::headerHeight - 0.5f }, { w, (float) EditorBase::headerHeight - 0.5f },
                          juce::Colours::white.withAlpha (0.06f), 1.0f, 0.05f);
}

void StEqEditor::layout (juce::Rectangle<int>)
{
    auto all = getContent().getLocalBounds();
    backdropCopy = {};
    display.setBounds (all.withHeight (getDisplayHeight()));
    if (multiView != nullptr) multiView->setBounds (all);
    footer.setBounds (all.removeFromBottom (footerHeight));
    placePopovers();
    panelX.snap (targetPanelX());
    animate (0.0);
}
