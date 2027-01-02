#pragma once
#include "PluginProcessor.h"
#include "ui/EqDisplay.h"
#include "ui/Panels.h"
#include "ui/Instances.h"

class StEqEditor : public st::EditorBase, private st::userSettings::Listener
{
public:
    explicit StEqEditor (StEqProcessor&);
    ~StEqEditor() override;

    /** The window of 0.2.10 and earlier, which a session from then still opens with; the island was drawn for it. */
    static constexpr int designWidth = 1040, designHeight = 620;
    /** A new window, and how far it can be dragged: the display gets the room, everything else keeps its size. */
    static constexpr FreeSize windowSize { 1200, 730, 960, 560, 2400, 1500 };
    static constexpr int footerHeight = 34;
    int getDisplayHeight() noexcept { return getContent().getHeight() - footerHeight; }
    /** Island top: its body sits just above the frequency labels. */
    int getPanelY() noexcept { return getDisplayHeight() - 28 - steq::BandPanel::height + steq::BandPanel::marginBottom; }

    steq::EqDisplay& getDisplay() noexcept { return display; }
    steq::BandPanel* getBandPanel() noexcept { return panel.get(); }
    void openDynamicsPopover() { if (panel != nullptr) panel->setSection (steq::BandPanel::Section::dynamics); }
    void openMatch() { if (matchPopover == nullptr) toggleMatch(); }
    /** Opens the multiview (every ST plug-in in the session; covers the whole plugin window). */
    void openInstances() { if (multiView == nullptr) toggleInstances(); }
    void openOutput() { if (outputPanel == nullptr) toggleOutput(); }
    steq::InstanceHub& getInstanceHub() noexcept { return hub; }
    st::MultiView* getMultiView() noexcept { return multiView.get(); }

    /** The frequency scale's settings (settings menu > Frequency Scale): which view it holds (0 = automatic, then
        range, fine, spectrum), whether sweeps settle onto spectrum peaks and which way dragging and scrolling move the
        frequency. They belong to the user, not to the session: kept for the next one, and a change made in one ST EQ
        reaches every open one at once (st::userSettings tells them; the direction is also read as each drag or scroll
        starts). */
    struct ScaleSettings
    {
        int view = 0;
        bool settle = true;
        st::FrequencyScale::Direction direction = st::FrequencyScale::Direction::standard;
    };
    static ScaleSettings getScaleSettings();
    static void setScaleSettings (const ScaleSettings&);
    static st::FrequencyScale::Direction scaleDirection();
    /** ST EQ's own items of the settings (gear) menu, as it shows them now (tests). */
    juce::PopupMenu getSettingsItems() { juce::PopupMenu m; if (header.extendSettingsMenu) header.extendSettingsMenu (m); return m; }

private:
    StEqProcessor& proc;
    steq::EqDisplay display;
    steq::FooterBar footer;
    steq::InstanceHub hub;
    std::unique_ptr<st::MultiView> multiView;
    std::unique_ptr<steq::OutputPanel> outputPanel;
    std::unique_ptr<steq::BandPanel> panel, outgoing;
    std::unique_ptr<steq::MatchPopover> matchPopover;
    st::Animated panelX, panelFade, outgoingFade;
    juce::Image backdropCopy;   // window backdrop at half resolution (the island's frosted glass)
    int panelCount = -1;
    /** A press anywhere but in the display closes the display's small box. */
    struct Presses : juce::MouseListener
    {
        explicit Presses (steq::EqDisplay& d) : display (d) {}
        void mouseDown (const juce::MouseEvent& e) override
        {
            if (e.eventComponent != &display && ! display.isParentOf (e.eventComponent)) display.closeReadout();
        }
        steq::EqDisplay& display;
    } presses { display };

    void layout (juce::Rectangle<int> body) override;
    void placePopovers();
    void paintBackdropDetail (juce::Graphics&, juce::Rectangle<int>) override;
    void updatePanel();
    void animate (double dt);
    float targetPanelX() const, minPanelX() const, maxPanelX() const;   // the island's middle
    bool scaleFollowsDrag = false;   // a band drag in the display is mostly moving its frequency

    // the frequency scale's settings belong to the user, not to the session or a preset
    static inline const juce::String scaleViewKey = "eqScaleView", settleKey = "eqScaleSettle", reversedKey = "eqScaleReversed";
    void applyScaleSettings();
    void userSettingsChanged() override { applyScaleSettings(); }   // in this ST EQ or any other
    void stepBand (int direction);
    void toggleMatch();
    void toggleInstances();
    void toggleOutput();
};
