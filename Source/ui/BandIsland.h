#pragma once
#include "BandGroup.h"

namespace steq
{

/** Small glyph of a filter shape in `area` (shape button, menus). */
juce::Path shapeGlyph (Shape, juce::Rectangle<float> area);
/** Menu item icons (native menus render them as template images). */
std::unique_ptr<juce::Drawable> shapeMenuIcon (Shape);
std::unique_ptr<juce::Drawable> placementMenuIcon (Placement);
/** A shape menu (item IDs = shape index + 1) with glyphs, current shape ticked. */
juce::PopupMenu makeShapeMenu (int currentShape);

/** Shape tab of the island (glyph in the band's colour + name); click opens the shape menu, wheel steps, right-click: the parameter's menu. */
class ShapeButton : public juce::Component, public juce::SettableTooltipClient
{
public:
    ShapeButton (StEqProcessor&, int band, juce::Colour tint = {});
    void paint (juce::Graphics&) override;
    void mouseEnter (const juce::MouseEvent&) override { pointedAt = true; repaint(); }
    void mouseExit (const juce::MouseEvent&) override { pointedAt = false; repaint(); }
    void mouseDown (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    bool isPointedAt() const noexcept { return pointedAt; }

private:
    StEqProcessor& proc;
    const int band;
    juce::ParameterAttachment attachment;
    juce::Colour colour;
    int index = 0;
    bool pointedAt = false;
    st::WheelTurn wheel;
    void setIndex (int);
};

/** Placement tab of the island (icon in the band's colour + name), with the same gestures. */
class PlacementButton : public juce::Component, public juce::SettableTooltipClient
{
public:
    PlacementButton (juce::RangedAudioParameter&, juce::UndoManager&, juce::Colour bandColour);
    void paint (juce::Graphics&) override;
    void mouseEnter (const juce::MouseEvent&) override { repaint(); }
    void mouseExit (const juce::MouseEvent&) override { repaint(); }
    void mouseDown (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

private:
    juce::RangedAudioParameter& param;
    juce::UndoManager& undo;
    juce::ParameterAttachment attachment;
    juce::Colour colour;
    int index = 0;
    st::WheelTurn wheel;
};

//==============================================================================
/** Icon button for the island: rests dim, fades up on hover, lights in its colour when on (with a soft glow),
    so state changes and hover feedback ease instead of snapping. */
class IslandButton : public juce::Button, private juce::Timer
{
public:
    IslandButton (st::icons::Icon, const juce::String& tooltip = {});
    void setOnColour (juce::Colour c) { onColour = c; repaint(); }
    /** The section behind it is open: a faint tab. */
    void setOpen (bool o) { if (std::exchange (open, o) != o) startTimerHz (60); }
    void paintButton (juce::Graphics&, bool over, bool down) override;
    void buttonStateChanged() override { startTimerHz (60); }
    void enablementChanged() override { startTimerHz (60); }

private:
    st::icons::Icon icon;
    juce::Colour onColour;
    bool open = false;
    st::Animated hover, lit, opened;
    void timerCallback() override;
};

//==============================================================================
/** The floating band island: one pane of smoked glass whose top edge is a wide, shallow arch.

    Along the arch runs the adaptive frequency scale (st::FrequencyScale): frequency, Q (the bracket's two grips), the
    live spectrum while sweeping, a keyboard in notes mode. Under it the gain dial (its outer ring sets the dynamic
    range) and, in 3D mode, depth; the shape and placement tabs at the sides and a quiet row of icons along the bottom
    (left: band on / off, dynamics, tone, listen, notes; right: previous / next band, split, delete).

    The dynamics icon widens the island and opens the dynamics section between gain and depth: threshold with its
    automatic switch, attack, release (and density for spectral bands), the trigger range, side chain, audition,
    spectral and tilt, dynamics on / off and clear. The tone icon opens another page in the same place: transient, sustain,
    saturation and its flavour, and whether they follow the dynamics (then with the threshold). Opening a section never
    changes the sound.

    Geometry is written in design units (x from the island's middle, y from the top of the arch) drawn at kScale. The
    editor places the island with its middle over the band and calls advance() every frame. */
class BandPanel : public juce::Component
{
public:
    enum class Section { none, dynamics, tone };
    BandPanel (StEqProcessor&, int band, int numSelected, Section);
    ~BandPanel() override;

    int getBand() const noexcept { return band; }
    Section getSection() const noexcept { return section; }
    void setSection (Section);

    static constexpr float kScale = 0.8f;
    static constexpr float halfWidth = 318.0f, shoulder = 24.0f, bodyHeight = 198.0f, cornerRadius = 20.0f;   // design units
    static constexpr int marginX = 22, marginTop = 16, marginBottom = 24;                                    // component pixels
    static constexpr int height = marginTop + (int) (bodyHeight * kScale + 0.5f) + marginBottom;
    static constexpr int collapsedWidth = (int) (2.0f * halfWidth * kScale + 0.5f);
    /** Where the island's width is heading (the editor keeps it inside the display). */
    int getTargetIslandWidth() const noexcept { return juce::roundToInt (2.0f * halfFor (expAmt.target, depthAmt.target) * kScale); }
    int getPreferredWidth() const noexcept { return juce::roundToInt (2.0f * half() * kScale) + 2 * marginX; }

    std::function<void()> onRemove, onPrevious, onNext, onSplit, onSizeChanged;
    /** The bands selected now (with this one): the dials and the threshold take them all along. */
    std::function<juce::Array<int>()> getSelection;

    /** One frame: state, easing, the frequency scale, meters. */
    void advance (double dt);
    st::FrequencyScale& getScale() noexcept { return *scale; }
    /** The threshold's slider (dynamics section, and the tone's while it follows the dynamics). */
    juce::Component& getThresholdMeter() noexcept { return *threshold; }
    /** Listening to this band alone (the headphones icon; released when the island goes away). */
    void setListening (bool);
    bool isListening() const;
    /** Notes mode (shared by the island, the display and its keyboard): toggled by the piano icon. */
    std::function<void()> onNotesToggled;

    void paint (juce::Graphics&) override;
    void paintOverChildren (juce::Graphics&) override;
    void resized() override;
    bool hitTest (int x, int y) override { return outline.contains ((float) x, (float) y); }
    /** The island's outline (local coordinates): the display draws its frosted backdrop inside it. */
    const juce::Path& getOutline() const noexcept { return outline; }

private:
    StEqProcessor& proc;
    const int band, numSelected;
    Section section = Section::none;
    bool latchedSolo = false;

    std::unique_ptr<GroupScale> scale;
    std::unique_ptr<ShapeButton> shape;
    std::unique_ptr<PlacementButton> placement;
    std::unique_ptr<st::Dropdown> slope;
    std::unique_ptr<GroupKnob> gain, attack, release, density, depth, transient, sustain, drive;
    std::unique_ptr<juce::Component> threshold, autoBox, triggerButton, flavour;
    std::unique_ptr<juce::Button> gainQButton, followButton;

    IslandButton powerButton { st::icons::Icon::power, juce::String ("Band on / off (") + st::platform::kAltKey + "-click the dot)" };
    IslandButton dynamicsButton { st::icons::Icon::dynamics, "Dynamics settings" };
    IslandButton toneButton { st::icons::Icon::drive, "Tone: transient, sustain and saturation" };
    IslandButton listenButton { st::icons::Icon::headphones, "Listen to this band on its own" };
    IslandButton notesButton { st::icons::Icon::piano, "Notes: shows a keyboard and snaps frequencies to notes (Shift lands between them)" };
    IslandButton prevButton { st::icons::Icon::chevronLeft, "Previous band" }, nextButton { st::icons::Icon::chevronRight, "Next band" };
    IslandButton splitButton { st::icons::Icon::split, "Split into left / right or mid / side" };
    IslandButton closeButton { st::icons::Icon::close, "Delete band" };
    // dynamics section
    IslandButton dynBypassButton { st::icons::Icon::power, "Dynamics on / off" };
    IslandButton spectralButton { st::icons::Icon::bars, "Spectral dynamics: each frequency in the band is compressed / expanded on its own (linear phase, adds latency)" };
    IslandButton tiltButton { st::icons::Icon::tilt, "Spectral tilt: +3 dB/oct detector tilt so high frequencies are judged fairly" };
    IslandButton sidechainButton { st::icons::Icon::sidechain, "Trigger from the external side chain" };
    IslandButton auditionButton { st::icons::Icon::headphones, "Hold to hear what triggers the dynamics" };
    IslandButton clearDynButton { st::icons::Icon::trash, "Clear dynamics" };

    // tone section
    IslandButton clearToneButton { st::icons::Icon::trash, "Clear tone" };

    juce::Path outline;
    juce::Image backgroundCache;
    float cacheScale = 0.0f;
    BandParams lastParams;
    bool last3d = false, stateKnown = false, showsThreshold = false;
    int lastHoverMask = 0;

    /** Eased 0..1: a section open, the tone's instead of the dynamics', spectral controls, a tone that follows, 3D mode (depth knob). */
    st::Animated expAmt, pageAmt, specAmt, followAmt, depthAmt;
    bool animating = false;

    static float halfFor (float open, float deep) noexcept { return halfWidth + open * (38.0f + 49.0f * deep); }
    float half() const noexcept { return halfFor (expAmt.current, depthAmt.current); }
    float archRadius() const noexcept { const float h = half(); return (h * h + shoulder * shoulder) / (2.0f * shoulder); }
    float gainX() const noexcept;
    float depthX() const noexcept;
    float transientX() const noexcept { return sectionX() - 94.0f + 14.0f * followAmt.current; }   // makes room for the threshold
    float sustainX() const noexcept { return sectionX() - 26.0f + 4.0f * followAmt.current; }
    float sectionX() const noexcept;   // middle of the section
    juce::Point<float> toLocal (float x, float y) const noexcept { return { (float) getWidth() * 0.5f + x * kScale, (float) marginTop + y * kScale }; }
    juce::Rectangle<int> box (float centreX, float centreY, float w, float h) const noexcept;
    /** How much of each page is there, and of the threshold both can have. */
    float dynamicsAlpha() const noexcept { return juce::square (expAmt.current * (1.0f - pageAmt.current)); }
    float toneAlpha() const noexcept { return juce::square (expAmt.current * pageAmt.current); }
    float thresholdAlpha() const noexcept { return juce::jmax (dynamicsAlpha(), toneAlpha() * followAmt.current); }
    juce::Array<int> targets (const juce::String& suffix) const;   // the bands a control of the tone's acts on
    void readState (bool force);
    void buildOutline();
    void addArch (juce::Path&, float halfAngle) const;
    void paintBackground (juce::Graphics&);
    void paintCaption (juce::Graphics&, juce::Point<float> centre, std::initializer_list<std::pair<juce::String, juce::String>> parts, float size, float alpha) const;
};

} // namespace steq
