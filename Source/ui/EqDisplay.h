#pragma once
#include "BandGroup.h"

namespace steq
{

/** Analyzer settings (editor-only, kept in uiState). */
struct AnalyzerSettings
{
    bool pre = true, post = true, sidechain = false;
    int rangeIndex = 1;          // 60 / 90 / 120 dB
    int speedIndex = 1;          // slow / medium / fast
    int tiltIndex = 2;           // 0 / 3 / 4.5 / 6 dB/oct
    bool freeze = false, grab = true;
    bool collisions = true;      // highlight where other instances' spectra collide with this one
    int resolutionIndex = 2;     // FFT 2048 / 4096 / 8192 / 16384
    static const char* resolutionNames[4];

    static const float ranges[3];
    static const float tilts[4];
    void load (const juce::ValueTree& ui);
    void save (juce::ValueTree& ui) const;
};

/** The full-window interactive EQ display.

    Draws (back to front): faded grid + scales, analyzer (pre faint, post warm, side chain cool), each band's
    filled area in its colour, the response curve(s), dynamic-range handles, band dots, the hover readout,
    rubber band, sketch stroke, spectrum-grab peaks and the output meter on the right edge.

    Interaction: double-click / drag the curve to create bands, drag dots (Shift fine,
    Cmd = Q alone, Alt constrains), wheel = Q (cut slopes step), Alt+wheel = dynamic range, Cmd+wheel = gain, wheel over a handle = its value,
    Alt-click = bypass, Shift-Cmd-click = invert the gain, rubber-band and Cmd/Shift-click selection, right-click menus, Delete removes,
    Cmd-C / Cmd-V copy and paste, double-click a dot to type a frequency (Tab: gain, Q). The handles of the range, the trigger and the
    depth answer like a knob: double-click types, Cmd / Alt-click resets, right-click opens the parameter's menu.

    3D mode (the instance's mode_3d parameter, on by default): every band also has a depth. Views (buttons top
    right, kept in uiState "view3d", Front by default; compact strips follow the instance): 3D (a raised, turned
    perspective camera you orbit with the axis gizmo; each band's curve stands at its depth, the total curve runs
    through the bands' depths, the analyser is a waterfall of recent spectra on the near floor; drag a dot for
    frequency / gain, its shadow on the floor for depth), Top (frequency across, depth up, the waterfall as
    ridgelines: drag a dot for frequency / depth) and Front (the normal display). */
class EqDisplay : public juce::Component, public juce::SettableTooltipClient
{
public:
    /** compact: an embedded editor for another instance (instance list): no meter, scales, side buttons or
        range box; its analysers read the instance's spectrum without consuming it. */
    explicit EqDisplay (StEqProcessor&, bool compact = false);
    ~EqDisplay() override;

    // selection
    const juce::Array<int>& getSelection() const noexcept { return selection; }
    int getPrimary() const noexcept { return primary; }
    void select (int band, bool addToSelection = false);
    void setSelection (const juce::Array<int>&, int primaryBand);
    void removeSelected();
    /** Splits the selected stereo bands into left / right (or mid / side) pairs. */
    void splitSelected (bool midSide);
    std::function<void()> onSelectionChanged;
    std::function<void (double dt)> onFrame;
    /** What the user is changing on a band with the mouse here (dragging or scrolling, not automation), for the
        island's frequency scale: called for every step with the pixels moved. */
    enum class Edit { frequency, gain, q, dynamics };
    std::function<void (int band, Edit, float pixels)> onBandEdited;
    /** True while bands are being dragged. */
    bool isDraggingBands() const noexcept { return drag == Drag::bands || drag == Drag::solo || drag == Drag::value; }
    /** Notes: band frequencies snap to them, and the island's scale shows a keyboard (uiState "piano"). */
    void setPiano (bool);
    bool isPiano() const noexcept { return piano; }

    // 3D mode
    enum class View { threeD, top, front };
    /** The view shown: the instance's choice while its 3D mode is on, else Front. */
    View getView() const;
    void setView (View);
    /** 3D view: screen position of (frequency, display dB, depth 0..1). */
    juce::Point<float> project (float hz, float db, float depth) const noexcept;
    /** 3D view: the floor point under a band's dot (drag it to change the depth). */
    juce::Point<float> depthHandle (int band) const;
    /** View buttons (3D, Top, Front), shown while 3D mode is on (not in compact rows). */
    juce::Rectangle<float> getViewButton (View) const;
    /** 3D view: the axis gizmo under the view buttons; drag it to turn / tilt the camera, double-click resets. */
    juce::Point<float> getGizmoCentre() const noexcept;
    /** 3D camera angles (radians; per instance, uiState "camYaw" / "camPitch"). */
    float getCameraYaw() const;
    float getCameraPitch() const;
    void setCameraAngles (float yaw, float pitch);
    static constexpr float defaultYaw = 0.15f, defaultPitch = 0.40f;

    // settings
    /** EQ scale. Auto (default): fits the bands and the curve with some headroom, from 6 dB up; grows while a node is dragged
        past the edge and shrinks back once there's room (after the drag). A fixed one is a floor: it grows as far as a node
        needs to stay in view, and comes back. */
    void setDisplayRange (int index);              // fixed: 0..3 -> 3 / 6 / 12 / 30 dB
    void setAutoRange();
    bool isAutoRange() const noexcept { return autoRange; }
    /** Current scale (+/- dB at the edge of the EQ area), animated. */
    float getDisplayRangeDb() const noexcept { return displayRange; }
    static const float displayRanges[4];
    static constexpr float minRange = 6.0f, maxRange = 30.0f;     // auto; further only for the nodes themselves
    /** The scale the auto range aims for with the current bands (before animation). */
    float autoRangeTarget() const;
    /** The scale the current choice, auto or fixed, should have now: every node and range handle fits in. */
    float rangeGoal() const;
    /** Advances the range animation (normally every frame; tests call it directly). Returns true if it moved. */
    bool advanceRange (double seconds);
    /** Runs one UI frame (parameters, analyser, animations): the frame clock calls it; tests too. */
    void advanceFrame (double dt) { frame (dt); }
    void setAnalyzer (const AnalyzerSettings&);
    const AnalyzerSettings& getAnalyzer() const noexcept { return analyzer; }
    void setSketchMode (bool);
    bool isSketchMode() const noexcept { return sketchMode; }
    std::function<void (bool)> onSketchModeChanged;
    std::function<void (int)> onRangeChanged;

    /** 0 = pre, 1 = post, 2 = side chain. */
    st::SpectrumAnalyzer& getSpectrum (int which) noexcept { return which == 0 ? *preSpectrum : (which == 1 ? *postSpectrum : *scSpectrum); }
    std::function<void()> onMatchRequested;

    /** Plot geometry (local), for placing the band panel. */
    juce::Rectangle<float> getPlotArea() const noexcept { return plot; }
    float xForHz (float hz) const noexcept;
    float hzForX (float x) const noexcept;
    float getBandX (int band) const;
    float yForDb (float db) const noexcept;
    float dbForY (float y) const noexcept;
    juce::Point<float> dotPosition (int band) const;
    /** y of the (first) total curve at hz, from the curves as last built. */
    float getCurveY (float hz) const { return curveYAt (xForHz (hz)); }
    /** Re-reads the band parameters now (normally done every frame). */
    void syncFromParameters() { readParameters(); rebuildCurves(); }
    /** Spectrum (dB per analyser point, same mapping as getSpectrum(1)) of the other instances to show
        collisions against; null = none. The vector must outlive the display or be reset to null. */
    void setCollisionReference (const std::vector<float>* levels) { collisionRef = levels; }
    bool isCompact() const noexcept { return compact; }
    /** Parameter display of `band`: bounds of "freq", "gain", "q", "range", "threshold", "shape", "bypass", "solo" or "remove"
        (tests / tooling). */
    juce::Rectangle<float> getReadoutPart (int band, const juce::String& part) const;
    /** The band whose parameter display is open, -1 = none. That of a selected band stays until a press elsewhere, on another dot or
        Escape: another dot only pointed at shows its own as long as it is, then this one is back. Without a selected one, that of a band
        pointed at goes a moment after the pointer. */
    int getReadoutBand() const noexcept { return readoutBand; }
    /** Closes it (a press somewhere else in the window). */
    void closeReadout();
    /** Changes the sign of the gains, as one undo step. */
    void invertGain (const juce::Array<int>& targets);
    /** Shows the free trigger range bar of `band` at local y (band < 0 hides it). */
    void setTriggerBar (int band, float y);
    /** Frosted glass under the band island: inside `outline` (local coordinates) the display is drawn blurred,
        together with what lies behind it (`paintBackdrop`, in local coordinates), faded in by `alpha`. */
    void setFrost (const juce::Path& outline, float alpha);
    std::function<void (juce::Graphics&)> paintBackdrop;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    bool keyPressed (const juce::KeyPress&) override;

private:
    StEqProcessor& proc;
    const bool compact;
    const std::vector<float>* collisionRef = nullptr;
    std::vector<float> maxHold;   // Freeze: maximum of the post spectrum since freeze was switched on
    void paintCollisions (juce::Graphics&, juce::Rectangle<float> area, float range);
    std::unique_ptr<st::SpectrumAnalyzer> preSpectrum, postSpectrum, scSpectrum;
    AnalyzerSettings analyzer;
    std::unique_ptr<st::FrameClock> clock;
    st::IconButton sketchButton { st::icons::Icon::pencil, "EQ Sketch: draw the curve you want, bands are created to match" };
    st::IconButton pianoButton { st::icons::Icon::piano, "Notes: band frequencies snap to notes (Shift-drag to bypass), and the band's scale shows a keyboard" };
    bool piano = false;

    juce::Rectangle<float> plot, eqArea, meterArea;
    std::unique_ptr<juce::Component> rangeBox;
    int triggerBand = -1;          // free-trigger range bar (shown while the band's dynamics are expanded)
    float triggerBarY = -1.0f;
    int rangeIndex = 2;              // fixed range choice
    bool autoRange = true, rangeReady = false;
    float displayRange = 12.0f, rangeTarget = 12.0f;
    int dragLead = -1;                            // the band whose dot or range handle was taken...
    float leadQ = 1.0f;                           // ...its Q then...
    bool dragsQ = false;                          // ...and whether with Cmd: Q alone, and the selection stays as it is
    juce::Point<float> dragWay, dragMove, dragQ;  // the pointer's way, and its parts for the dot and for Q
    float dragDbAccum = 0.0f, lastDragY = 0.0f;   // band drags accumulate dB step by step (stable while the scale moves)
    juce::Point<float> lastDragPos;               // 3D view: the previous drag point (dB steps on the band's plane)
    st::PointerTrail trail;                       // the way of the pointer in a drag, its fine part shortened
    void rangeChanged();
    float nodesNeed() const, curveNeed() const;   // dB from the middle: the nodes with their range handles, the gain shapes' sum
    static constexpr float minHz = 10.0f, maxHz = 30000.0f;

    // --- band state cache (read every frame from the parameters) ---------------------------------
    std::array<BandParams, kMaxBands> bands {};
    float gainScale = 1.0f;
    int procMode = 0;
    double sampleRate = 48000.0;
    bool analogCuts = false;
    std::array<float, kMaxBands> liveDyn {};
    std::array<std::array<float, SpectralDynamics::kGrid>, kMaxBands> specAmount {};   // spectral bands: live amount per grid frequency
    std::array<int, kMaxBands> specVersion {};

    // --- curves ----------------------------------------------------------------------------------
    static constexpr int kFewPoints = 360, kPoints = 840;
    int numPoints = kFewPoints;      // one every 2.8 px: steep slopes stay smooth in a large window
    std::array<float, kPoints> freqs {}, xs {};
    struct Curve
    {
        std::array<float, kPoints> db {}, rangeDb {}, liveDb {};   // static, static + dynamic range, live (with dynamics)
        BandParams key; float scale = 0.0f, dyn = 0.0f; int mode = -1, specVersion = -1; double sr = 0.0; bool valid = false, hasRange = false;
    };
    std::array<Curve, kMaxBands> curves;
    std::array<std::array<float, kPoints>, 2> totals {};
    int totalsCount = 1;            // 1 = single stereo curve, 2 = two channel curves
    juce::String totalsLabels[2];
    bool curvesDirty = true;
    // Pictures of what stands still: the grid (under the spectrum) and everything over the spectrum. While something in
    // them changes from frame to frame they are drawn directly; the picture is made once they stayed the same for a frame.
    juce::Image curveLayer, gridLayer;
    float layerScale = 0.0f;
    bool gridDirty = true;
    bool gridSettled = false, curvesSettled = false;   // drawn once as they are now
    bool layerHasTop = false;                          // the total curve and the dots are in curveLayer too
    double sinceLive = 10.0;                           // seconds since a dynamic band last moved the total curve
    int gridVersion = 0, totalsVersion = 0;
    void dropCurveLayer() { curveLayer = {}; curvesSettled = false; }
    /** The part of the display that moves with the sound (all but the strip under the header). */
    juce::Rectangle<int> movingArea() const noexcept { return getLocalBounds().withTrimmedTop (compact ? 0 : (int) plot.getY()); }
    juce::Rectangle<int> meterStrip() const noexcept { return getLocalBounds().withTrimmedTop ((int) plot.getY()).withLeft ((int) meterArea.getX() - 10); }
    std::vector<juce::Point<float>> outline;           // the spectrum as it is being drawn

    // --- animation ---------------------------------------------------------------------------------
    std::array<st::Animated, kMaxBands> hoverAmt, selectAmt;
    st::Animated previewAlpha, sketchAlpha;
    double sinceRepaint = 0.0;

    // --- interaction -----------------------------------------------------------------------------
    juce::Array<int> selection;
    int primary = -1;
    int hoverBand = -1, hoverDynBand = -1;
    juce::Point<float> mousePos { -100.0f, -100.0f };
    bool mouseInside = false;

    enum class Drag { none, bands, pendingQ, dynRange, rubber, sketch, pendingCurve, pendingGrab, triggerLo, triggerHi, value, solo, depth, orbit };

    // --- parameter display (next to a dot): live values you can drag / wheel / double-click, and quick buttons (shape,
    //     bypass, solo: click and hold, drag to move the band while listening, delete). It follows its dot, but stands still
    //     while the pointer is in it or on the way there ------------------------------------------------------------------
    enum class Part { none, freq, gain, q, range, threshold, shape, bypass, solo, remove };
    static constexpr int kMaxValues = 5;
    struct Readout
    {
        juce::Rectangle<float> box, buttons;
        std::array<juce::Rectangle<float>, kMaxValues> values {};
        std::array<Part, kMaxValues> parts {};
        juce::Rectangle<float> shape, bypass, solo, remove;
        int lines = 0;
    };
    Readout readoutLayout (int band) const;
    juce::Point<float> readoutPlace (int band, juce::Point<float> size) const;   // beside the dot, clear of the edges and the island
    Part partAt (juce::Point<float>) const;
    static bool isValue (Part p) noexcept { return p >= Part::freq && p <= Part::threshold; }
    static const char* suffixOf (Part) noexcept;
    static Edit editOf (const juce::String& suffix);
    int readoutBand = -1, readoutLast = -1;        // open, and the one still fading out
    juce::Point<float> readoutAt, readoutSoloAt;   // its top left corner, now and when a solo drag began
    bool readoutHeld = false, readoutNear = false; // the pointer is in it or on the way; ... or on its dot or range handle
    int readoutDynamics = 0;                       // its lines of the dynamics (they stay while it is held)
    /** 1: the threshold, where only the tone follows it; 2: the range as well. */
    static int dynamicLines (const BandParams& p) noexcept { return p.isDynamic() ? 2 : p.detects() ? 1 : 0; }
    double readoutLeaving = 0.0;                   // seconds left once nothing keeps it
    st::Animated readoutAlpha;
    int readoutHome = -1;                          // the selected band whose it is: back there once another dot is left
    int readoutAsked = -1;                         // a dot on the way into the box: its own opens if the pointer rests on it
    juce::Point<float> readoutAskedAt;
    double readoutAsking = 0.0;
    void openReadout (int band);
    int homeOfReadout();
    void leaveReadout();
    bool advanceReadout (double dt);
    Part hoverPart = Part::none, valuePart = Part::none;
    float valueStart = 0.0f, valueStart2 = 0.0f;
    st::ValueDrag valueDrag;
    BandGroup group { proc }, turnA { proc }, turnB { proc }, turnQ { proc };   // what a drag / the wheel moves
    st::WheelTurn wheel;
    /** What the wheel turns: one value of a band and those selected with it (a line of the small box, a range or depth handle), or
        the bands of a dot, whose value the modifiers pick. Looked up where a turn begins: most of it moves away as it is turned. */
    struct Turned { int band = -1; juce::String suffix; juce::Array<int> bands; } turned;
    Turned turnedAt (juce::Point<float>) const;
    Turned handleAt (juce::Point<float>) const;    // of a range, a trigger or a depth; band -1 = none
    void showHandleMenu (const Turned&, juce::Point<float>);
    void typeHandle (const Turned&, juce::Point<float>);
    st::ValueEntry handleEntry;
    bool justReset = false;                        // by this click or the one before: two quick ones are no double-click
    void newStep (const juce::String& name);
    void resetValue (int band, const juce::String& suffix);
    juce::Array<int> groupFor (int band, const juce::String& suffix) const { return BandGroup::membersOf (proc, selection, band, suffix); }
    int lastSoloBand = -1;
    Drag drag = Drag::none;
    juce::Point<float> dragStart;
    struct Start { int band; float freq, gain, q, range; BandParams params; };
    std::vector<Start> dragStarts;
    juce::Rectangle<float> rubber;
    juce::Array<int> rubberBase;
    bool axisLocked = false, lockHorizontal = true;
    int pendingAltClick = -1;          // band to bypass if an Alt-click ends without a drag
    int pendingCmdClick = -1;          // band to select or deselect if a Cmd-click does (Drag::pendingQ until then)
    juce::ModifierKeys pendingMods;
    float pendingGrabHz = 0.0f;
    std::vector<juce::Point<float>> sketchPoints;
    // progressive sketch: bands are fitted while drawing, on top of the curve as it was when the stroke began
    std::array<float, kPoints> sketchBase {};
    juce::Array<int> sketchBands;
    double lastSketchFit = 0.0;
    void refitSketch();
    bool sketchMode = false;

    // spectrum grab
    struct Peak { float hz, db, x, y; };
    std::vector<Peak> peaks;
    int hoverPeak = -1;
    bool grabFrozen = false;

    // output meter
    std::array<float, 2> meterDb { -100.0f, -100.0f }, meterHold { -100.0f, -100.0f };
    float meterMax = -100.0f;
    std::array<double, 2> holdTime {};

    // value entry
    std::unique_ptr<juce::TextEditor> entry, retiredEntry;
    int entryBand = -1, entryField = 0;
    juce::String entryText;            // as it opened

    // --- 3D mode ---------------------------------------------------------------------------------------
    bool mode3d = false;
    int hoverDepthBand = -1;
    juce::Point<float> depthGrabOffset;
    bool hoverGizmo = false;
    float orbitYaw0 = 0.0f, orbitPitch0 = 0.0f;
    bool gizmoAt (juce::Point<float>) const noexcept;
    bool flatView() const { return getView() == View::front; }
    // 3D camera: a raised, turned perspective view of the box (frequency x gain x depth), fitted to the plot
    struct Camera
    {
        juce::Rectangle<float> key; float keyYaw = 0, keyPitch = 0; bool valid = false;
        float cy = 1, sy = 0, cp = 1, sp = 0;     // yaw / pitch
        float kx = 1, ky = 1, ox = 0, oy = 0;     // fit to the plot
        juce::Point<float> raw (float X, float Y, float Z) const noexcept;
        /** Inverse of raw on the plane at Z: the X, Y under a raw screen point (false if the plane is edge-on). */
        bool unproject (juce::Point<float> r, float Z, float& X, float& Y) const noexcept;
    };
    mutable Camera camera;
    bool cameraHeld = false;
    const Camera& getCamera() const noexcept;
    juce::Point<float> projectUnit (float u, float v, float depth) const noexcept;   // u: 0..1 frequency, v: -1..1 gain
    /** 3D: the (frequency, dB) on the vertical plane at a depth under a screen point. */
    bool planePoint (juce::Point<float>, float depth, float& hz, float& db) const noexcept;
    /** 3D: the depth whose floor point along a frequency's floor line is nearest a screen point. */
    float depthAlongFloor (float hz, juce::Point<float>) const noexcept;
    /** 3D: how big things look at a depth relative to the front (perspective). */
    float depthScale (float depth) const noexcept;
    // 3D analyser: a waterfall of recent spectra receding from the front over the floor
    static constexpr int kWaterfall = 32, kWaterfall3D = 14;   // history kept; slices the 3D view shows (Top shows all)
    std::array<std::vector<float>, kWaterfall> waterfall;
    std::vector<float> waterfallHz, preHz;
    int waterfallHead = 0, waterfallCount = 0, waterfallStill = 0;   // still: the newest slices that all look the same
    double waterfallClock = 0.0;
    bool pushWaterfall (double dt);
    juce::Rectangle<float> topArea() const noexcept;
    float topY (float depth) const noexcept;
    float topDepth (float y) const noexcept;
    int depthHandleAt (juce::Point<float>) const;
    int viewButtonAt (juce::Point<float>) const;
    /** Depth (0..1) of the total curve at each point: the bands' depths weighted by how much each one acts there. */
    void curveDepths (std::array<float, kPoints>&) const;
    /** Screen point for a click in the 3D / Top view, as the same band would sit in the Front view (+ its depth). */
    juce::Point<float> frontPointFor (juce::Point<float>, float& depth) const;
    void paint3D (juce::Graphics&, bool backdrop = false);   // backdrop: the small blurred copy under the island
    void paintLabels3D (juce::Graphics&);
    void paintBox3D (juce::Graphics&) const;
    void drawBox3D (juce::Graphics&);
    juce::Image boxLayer;               // the 3D view's floor, walls and grid, kept while camera and scale stand still
    std::array<float, 22> boxKey {};
    void paintTop (juce::Graphics&);
    void paintViewButtons (juce::Graphics&);

    // --- helpers -----------------------------------------------------------------------------------
    float analyzerY (float db) const noexcept;
    float dotDb (const BandParams&) const noexcept;          // display dB of the band's dot
    /** Vertical drag by dDb (display dB) of a dot that stands on a gain or a curve, by dy pixels where up and down is Q. Returns Q. */
    float applyVertical (int band, const BandParams& start, float dDb, float dy);
    float curveYAt (float x) const;
    int bandAt (juce::Point<float>) const;
    int dynHandleAt (juce::Point<float>) const;
    juce::Rectangle<float> dynHandleBounds (int band) const;

    void frame (double dt);
    bool readParameters();
    void rebuildCurves();
    void computeBandCurve (int band, Curve&);
    void paintGridLayer (juce::Graphics&, float pixelScale);
    void paintCurveLayer (juce::Graphics&, float pixelScale);
    void paintOverCurves (juce::Graphics&);   // the total curve, handles and dots
    void paintGrid (juce::Graphics&);
    void paintCurves (juce::Graphics&);   // the bands (cached layer)
    void paintTotals (juce::Graphics&);   // the total curve(s), live
    /** The total curve's colour across the plot: its own colour, tinted by the bands that act there. */
    juce::ColourGradient curveTint (float alpha) const;
    void reportEdit (int band, Edit, float pixels);
    float dragPixelsX = 0.0f, dragPixelsY = 0.0f;   // recent movement of a band drag (which way it mostly goes)
    juce::Point<float> lastReportPos;
    void paintSpectrum (juce::Graphics&, bool threads = true);
    void paintFrost (juce::Graphics&);
    juce::Path frostOutline;
    float frostAlpha = 0.0f;
    juce::Image frostImage, frostBase, frostTotals, frostShown;   // being painted, what stands still under / over the spectrum, the result
    juce::Rectangle<int> frostArea;
    int frostGrid = -1, frostTotalsVersion = -1;
    double frostAge = 1.0;                                         // seconds since the 3D views' copy was made
    void paintDots (juce::Graphics&);
    void paintDynHandles (juce::Graphics&);
    void paintPreview (juce::Graphics&);
    void paintReadout (juce::Graphics&);
    void paintMeter (juce::Graphics&);
    void paintGrab (juce::Graphics&);
    void paintTriggerBar (juce::Graphics&);
    int triggerHandleAt (juce::Point<float>) const;
    void updatePeaks();
    void createAnalyzers();
    void showAnalyzerRange();

    // actions
    int createBandAt (juce::Point<float>, bool fromCurveDrag, juce::ModifierKeys);   // Alt: dynamic, with Shift: spectral
    float snapToNote (float hz) const noexcept;
    Shape shapeForPosition (juce::Point<float>, bool fromCurveDrag) const;
    void beginBandDrag (const juce::MouseEvent&, const juce::Array<int>& which, int lead, bool onlyQ = false);
    void applyBandDrag (const juce::MouseEvent&);
    void endGestures();
    bool holdsItsBands() const;
    void letGo();
    void showBandMenu (int band);
    void showBackgroundMenu();
    void showEntry (int band, int field);
    void commitEntry (bool moveNext);
    void finishSketch();
    void notifySelection();

    juce::Array<int> gestureBands;
    void beginGesture (int band, const char* suffix);
    void setPlain (int band, const char* suffix, float v);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (EqDisplay)
};

/** "1.25 kHz", "440 Hz" */
juce::String formatFrequency (float hz);
/** 0..1: how strongly two spectra (analyser dB) collide at one frequency (both loud). */
float collisionAmount (float ownDb, float otherDb) noexcept;
/** Note name with cents, e.g. "A4", "C#2 +13". */
juce::String noteName (float hz);
/** Parses "2k", "1.5 kHz", "440", note names ("A4", "C#2+13"). Returns < 0 on failure. */
float parseFrequency (const juce::String&);

} // namespace steq
