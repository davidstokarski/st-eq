# ST EQ — guide for agents

ST EQ is a 24-band parametric / dynamic EQ in the ST family, built on the shared module in `../st-shell`
(https://github.com/davidstokarski/st-shell). Read the shell docs first:

- `../st-shell/CLAUDE.md` — non-negotiables (design, real-time safety, native menus, verification)
- `../st-shell/docs/DESIGN.md`, `../st-shell/docs/ARCHITECTURE.md`, `../st-shell/docs/EXAMPLES.md`
- `../st-sat` is the reference plugin; this one follows its structure.

Plugin-specific notes:

- Parameters: `Source/Params.*`. IDs are permanent. 24 fixed band slots `b<n>_<suffix>` with a `used` flag;
  adding / removing a band = setting `used` (undoable, see `StEqProcessor::addBand / removeBand`).
- Filter maths lives in the shell (`st::dsp::eq`, analog prototypes + analog-matched biquads, `EqCascade`).
- Q as shown and typed: shelves and cuts count relative to their flat setting (`shownQ` / `storedQ` in Params: stored 0.7071
  = shown 1.00), the other shapes as stored. Only text converts (parameter text, too, by the band's shape); state, automation,
  presets and DSP use the stored Q. A user changing a shape goes through `StEqProcessor::setBandShape` (keeps the number).
- Low / high cuts: `analog_cuts` (settings menu) picks the shell's `CutStyle::analog` (exact at the corner and at 20 kHz) or
  the bilinear cuts of 0.2.8 and earlier. Its default is off, so older sessions and presets sound as they did; new
  instances (constructor) and factory presets (`prepareState`) switch it on. Natural Phase uses `matched` either way.
- Bell slopes: 12 dB/oct is the classic biquad, 24 / 36 / 48 / 72 / 96 are flat-top bells (`EqBandSpec::bellSlopes` in the shell).
  Up to 0.2.8 a bell ignored `b<n>_slope`, and saved bells can hold any value there, so `bell_slopes` gates it: default off,
  switched on by the constructor and `prepareState` like `analog_cuts`. `ParamRefs::readBand` applies it: `BandParams::slope` is
  the slope as heard, so nothing else asks for the gate; never read a bell's raw slope for sound or display. There is no switch in
  the UI: picking a steeper slope in an older session (`StEqProcessor::setBandSlope`, which every slope control uses) sets the
  other bells to 12 dB/oct, as they sound, and turns the gate on, as one undo step. Whatever `setBandShape` turns into a bell gets
  12 dB/oct. Copied bands carry the slope as heard. `steq::hasSlope / slopesFor`, not the shell's `hasSlope` (false for bells).
- Another slope while audio plays is a short cross-fade inside the shell's `EqCascade` (it used to pop), everything else glides.
  Until `EqCascade::isGliding()` is false the band has to be run on (`isSettled` asks). Test: `--only automation`.
- DSP: `Source/dsp/Engine.*` — Zero Latency (IIR), Natural Phase (IIR + short correction FIR), Linear Phase
  (FIR of the analog magnitude, dynamic bands as IIR deltas). FIRs and auto gain are computed off the audio
  thread by `Source/dsp/FirWorker.*` and swapped lock-free into `st::dsp::PartitionedConvolver`.
  Mode / resolution changes re-prepare on the message thread inside `suspendProcessing` (`applyModeChange`).
- Spectral dynamics: `Source/dsp/Spectral.*` — one STFT stage (shell `st::dsp::StftProcessor`) after the main EQ,
  applying each spectral band's dynamic delta per bin. It only exists while a band has `spectral` on
  (`StEqProcessor::anySpectralBand`), so toggling it re-prepares through `applyModeChange` (latency changes).
  UI reads spectral meters via `StEqProcessor::bandMeter`.
- Tone (transient, sustain, saturation per band): `Source/dsp/Tone.*`, one stage behind the spectral one and before the character.
  Every band adds only its change to the EQ's output, all side by side, so the bands' own path (and a session without tone) stays
  bit-identical. Settings in `BandParams::tone`; `hasTone()` asks for a shape with a gain, `followsDynamics()` needs no range:
  `isDynamic()` keeps meaning the gain, `detects()` is either (the meters run then, `BandMeter::amount` says how far it is open).
  A spectral band that follows gets its loud bins as sound of their own (`SpectralDynamics::getExtracted`), otherwise it is
  treated like any other. `b<n>_sat` other than Off on a used band is part of the layout (`anySaturatedBand`): in Natural and
  Linear Phase it means oversampling and latency. The drive must never be, or dragging it would interrupt the sound. The drive
  keeps the level (`ToneStage::LevelMatch`): the gain follows the energies within ~0.1 s, since quiet sound needs none of it. Any stage
  with latency behind the EQ belongs in `Engine::getLatencySamples()`; the bypass and the raw dry copy follow from it.
  Tests: `tests/ToneTests.cpp` (parts `tone...`, `saturation`, `transient`), the island's page: `--only tonepage`.
- New factory presets go to the end of the list, whatever their category: sessions remember a preset by its place as well.
- 3D mode (`mode_3d`, per instance, on by default; settings menu; presets and A/B leave it alone via the shell's
  `keepParameters`): each band's `depth` (0..100 %, read as 0 while
  3D mode is off). Engine (`applyBandWithDepth`): the band's change (out - in) moves back — a boost loses some
  directness and gains width (decorrelated side) and small early reflections; a cut's mid part fades, so at 100 %
  only the sides are cut. Zero latency everywhere: in Linear Phase depth bands run as IIR bands (the FIR leaves them
  out). Display: `Source/ui/Display3D.cpp` (3D / Top views, uiState `view3d`; Front is the normal display; compact
  strips follow the instance). The 3D view is a raised, slightly turned perspective camera (`getCamera`,
  `planePoint` / `depthAlongFloor` invert it for dragging) with the analyser as a waterfall of recent spectra on the
  near floor (`pushWaterfall`); the axis gizmo under the view buttons orbits it (uiState `camYaw` / `camPitch`,
  double-click resets). The Top view shows the same history as ridgelines. New instances open in the Front view.
  Keep the paint cost in check (tests: "3D / Top view with the analyser waterfall").
  Island: Depth knob (only there in 3D mode).
- Instances: `Source/ui/Instances.*` — `InstanceHub` (other ST EQs via `st::InstanceRegistry`, their spectra through
  the analyser history tap, collisions) and `EqStrip` (ST EQ's module in the shell's `st::MultiView`: a compact,
  fully editable `EqDisplay (proc, true)` + bypass switch). The multiview (all ST plug-ins, by track) is the shell's;
  the editor opens it full-window. Instances can disappear at any time: the registry removes them synchronously.
  The tests load the installed ST Sat AU in-process to check the cross-binary multiview.
- EQ Sketch / EQ Match share the band fitter in `Source/dsp/Sketch.*`.
- UI: `Source/ui/EqDisplay.*` (display + all band interaction), `Source/ui/BandIsland.*` (the floating band
  controls; dynamics expand inline), `Source/ui/Panels.*` (EQ Match and output popovers, bottom bar), `Source/PluginEditor.*`.
  ST EQ has its own look and must keep it: don't model it on another company's plug-in. Neutral graphite (set in the
  processor constructor), woven band curves (a faint fill and a few thin scaled copies, `paintCurves`), a fine warm
  white total line tinted by the bands it passes (`paintTotals`, `curveTint`), small ring dots, a grey analyser with
  threads under its edge, the white ST mark.
- The island (`BandPanel`) is smoked glass with an arched top. It is laid out in design units (origin: its middle and
  the top of the arch; `kScale`). The display draws a blurred copy of itself inside the island's outline
  (`EqDisplay::setFrost`, fed by the editor every frame) and skips what that covers; the island tints it. Frequency and
  Q are not knobs: they live on the arch in `st::FrequencyScale`. Gain (with the dynamic range on its rim) and Depth
  (3D mode only) are `Knob::Look::glass`; only the range marker is white. The dynamics and the tone button open a section in
  the same place, one at a time (`BandPanel::Section`, uiState `dynExpanded` / `toneExpanded`), and never change the sound; the
  threshold is on both pages while the tone follows it; the headphones latch the band's solo until clicked again, the island
  closes or the window does. Island colours are `ink` in BandIsland.cpp, not the warm theme text.
- The window has a free size (`StEqEditor::windowSize`, the shell's `FreeSize`): the island and the popovers keep theirs,
  `EqDisplay::resized` ends the EQ range above the island. Place things from `getContent()`, not from `designWidth` /
  `designHeight`: those are the released window, which sessions without a saved size still open with.
- Several selected bands: `BandGroup` moves one value of all of them by the same way, each limited on its own; the island's
  dials (`GroupKnob`), the grips of its scale (`GroupScale`: Q only), the switches of both sections (not the one that plays the
  trigger), the tone's flavour, the threshold meter, the range handle, the small box and the wheel use it. Thresholds start from
  where an automatic one is. Only the control in use takes the others along, so automation of one band stays there.
- The wheel in the display keeps what its turn began on (`EqDisplay::turned`, asked from `st::WheelTurn::goesOn`): the dot or handle
  moves away from under the pointer. Nothing in the island may move under it either. Test: `--only wheel`.
- The display's small box (`readout...` in EqDisplay) keeps its own place: it holds still under the pointer, goes back
  beside its dot otherwise, and stays for a selected band (`readoutHome`): another dot has its own only while it, or the way into its
  box, is pointed at. A dot on the way from a dot to its box opens its own only where the pointer rests on it (`readoutAsked`).
  It is painted over the stored pictures: `repaint()` is enough.
- Cmd on a dot decides by the first move (`Drag::pendingQ`): none = selects on release, one = a drag of Q alone that leaves the
  selection. Cmd pressed during a drag turns up and down into Q from there on (`dragMove` / `dragQ`).
- The handles of range, trigger and depth are `handleAt`: wheel, typing, reset and the parameter's menu are the same code for all.
- Phase mode, resolution and the saturation's flavour change the latency: the wheel leaves them alone. Bypass is in `keepParameters`.
- A drag in the display ends by itself when one of its bands goes (undo, a preset, the host) or the window closes
  (`EqDisplay::letGo`). Test: `--only interrupted`.
- EQ scale: `rangeGoal()` is what has to fit. A chosen range is the least that is shown; the grown value is never saved.
- Frequency scale: range and Q at rest and while Q, gain or dynamics change; fine for small moves; spectrum while
  sweeping; notes as a toggle (uiState `piano`; the display's button switches the same, and new bands snap too). The display reports its own drags
  and scrolls through `onBandEdited`. Settings menu > Frequency Scale pins a view (`eqScaleView`), switches settling
  onto peaks (`eqScaleSettle`) and picks which way dragging the ruler and scrolling on it move the frequency
  (`eqScaleReversed`; standard: drag left / scroll up = higher); all are per-user settings, not part of the session
  (`StEqEditor::getScaleSettings / setScaleSettings`). A change made in one ST EQ reaches every open one at once: each
  editor is an `st::userSettings::Listener` (other processes: within half a second, the shell watches the file), and
  the direction is also read as each drag or scroll starts (`FrequencyScale::getDirection`). Test: "the scale's
  settings (direction, view, settling) are one set for every ST EQ".
- Saved sessions are a promise: `tests/StateCompat.cpp` (`--state-compat`, also in the full run) loads states, presets and
  reference audio captured from the released 0.1.0 / 0.1.1 / 0.2.9 binaries (`tests/fixtures/`, see its README). New parameters
  go at the end with a version hint above every released one (2: 0.2.9, 3: the bands' tone) and a default that leaves the sound alone; the editor must not write
  parameters when it opens; never reuse a uiState key. Capture fixtures for each new release.
- What moves with the sound is drawn anew in each frame: the spectrum, the meter, the total curve while a dynamic band is at
  work. Everything else is kept as pictures (`paintGridLayer`, `paintCurveLayer`: bands, total curve, handles, dots; the frost keeps
  what is under and over the spectrum). Anything new drawn there must drop its picture when it changes (`dropCurveLayer`,
  `gridDirty`) and gets a line in `testStoredPictures`. With silence nothing is drawn. The 3D views move ~30 times a second.
- Processor time as a DAW shows it: `StEqPluginTests --load` (parts: `--only closed,open,bands,selected,views`; `--playing`, `--size 1200x730`).
- Verify: `StEqPluginTests` (responses per mode vs analog, latency, dynamics, stress, state, CPU, UI paint cost; parts by name to run
  side by side: `--only pictures,interaction`, names in `runTests`),
  `StEqPluginTests --snapshot <dir>` (`--only <part of a name>`; look at the PNGs), `auval -v aufx Steq StAu`.
  Tests keep `StEqProcessor`s on the heap: a few on the stack overflow the 1 MB of a Windows program (try it here: `ulimit -s 1024`).
- Website videos: `StEqPluginTests --video <dir> [scene ...]` (`tests/VideoRender.cpp`, on the shell's
  `st_shell/testing/st_video.h`) renders the use-case clips (needs ffmpeg): a synthesized mix plays through the
  processor in real time while a scripted pointer drives the editor's own mouse handlers (with a drawn cursor).
  Scenes: vocal-cleanup, dynamic-deess, drum-bus, 3d-depth.
  The website repo's README says how they are cut into its demo montage.
- Release: `scripts/release.sh`.
