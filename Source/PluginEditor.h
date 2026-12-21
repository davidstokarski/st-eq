#pragma once
#include "PluginProcessor.h"
#include "ui/EqDisplay.h"
#include "ui/Panels.h"
#include "ui/Instances.h"

class StEqEditor : public st::EditorBase
{
public:
    explicit StEqEditor (StEqProcessor&);
    ~StEqEditor() override;

    static constexpr int designWidth = 1040, designHeight = 620;
    static constexpr int footerHeight = 34, displayHeight = designHeight - footerHeight;
    /** Island top: its body sits just above the frequency labels. */
    static constexpr int panelY = displayHeight - 28 - steq::BandPanel::height + steq::BandPanel::marginBottom;

    steq::EqDisplay& getDisplay() noexcept { return display; }
    steq::BandPanel* getBandPanel() noexcept { return panel.get(); }
    void openDynamicsPopover() { if (panel != nullptr) panel->setExpanded (true); }
    void openMatch() { if (matchPopover == nullptr) toggleMatch(); }
    /** Opens the multiview (every ST plug-in in the session; covers the whole plugin window). */
    void openInstances() { if (multiView == nullptr) toggleInstances(); }
    void openOutput() { if (outputPanel == nullptr) toggleOutput(); }
    steq::InstanceHub& getInstanceHub() noexcept { return hub; }
    st::MultiView* getMultiView() noexcept { return multiView.get(); }

    /** Which way dragging the frequency scale and scrolling on it move the frequency (settings menu). It belongs to the
        user: every ST EQ follows a change at once, open ones included (each scale reads it as a drag or scroll starts),
        and it is kept for the next session. */
    static st::FrequencyScale::Direction scaleDirection();
    static void setScaleDirection (st::FrequencyScale::Direction);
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

    void layout (juce::Rectangle<int> body) override;
    void paintBackground (juce::Graphics&, juce::Rectangle<int>) override;
    void updatePanel();
    void animate (double dt);
    float targetPanelX() const, minPanelX() const, maxPanelX() const;   // the island's middle
    bool scaleFollowsDrag = false;   // a band drag in the display is mostly moving its frequency

    // the frequency scale's settings belong to the user, not to the session or a preset
    static inline const juce::String scaleViewKey = "eqScaleView", settleKey = "eqScaleSettle", reversedKey = "eqScaleReversed";
    static int scaleView();
    void applyScaleSettings();
    void stepBand (int direction);
    void toggleMatch();
    void toggleInstances();
    void toggleOutput();
};
