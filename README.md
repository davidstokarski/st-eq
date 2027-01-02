# ST EQ

24-band parametric and dynamic EQ with zero-latency, natural-phase and linear-phase processing. VST3 and AU for
macOS (Apple Silicon + Intel), VST3 for Windows and Linux. Built on [st-shell](https://github.com/davidstokarski/st-shell).

![ST EQ](docs/screenshot.png)

## Download

**[⬇ Download ST EQ for macOS (VST3 + AU)](https://github.com/davidstokarski/st-eq/releases/latest/download/ST-EQ-macOS.zip)**
· **[⬇ Download ST EQ for Windows (VST3)](https://github.com/davidstokarski/st-eq/releases/latest/download/ST-EQ-Windows.zip)**
· **[⬇ Download ST EQ for Linux (VST3)](https://github.com/davidstokarski/st-eq/releases/latest/download/ST-EQ-Linux.tar.gz)**
— or pick a version on the [Releases page](https://github.com/davidstokarski/st-eq/releases).

On macOS:

1. Copy `ST EQ.vst3` to `~/Library/Audio/Plug-Ins/VST3/` and `ST EQ.component` to `~/Library/Audio/Plug-Ins/Components/`.
   The same folders in `/Library`, for every user of the Mac, work too.
2. The builds are ad-hoc signed (not notarised). If macOS blocks them, run once:
   ```bash
   sudo find /Library/Audio/Plug-Ins ~/Library/Audio/Plug-Ins -name "ST EQ.*" -exec xattr -dr com.apple.quarantine {} +
   ```
   It asks for your Mac password, which stays invisible while you type.
3. Restart your DAW.

On Windows (64-bit, VST3), extract the zip and run `Install.cmd`, or copy `ST EQ.vst3` to
`C:\Program Files\Common Files\VST3\`. The builds aren't code-signed yet: if Windows warns you, choose More info, then Run anyway.

On Linux (64-bit Intel / AMD, VST3; Ubuntu 22.04, Debian 12, Fedora 36 or newer), extract the archive and run `./install.sh`,
or copy `ST EQ.vst3` to `~/.vst3/`.

## Features

- **24 bands**, 10 shapes: Bell, Low / High Shelf, Low / High Cut, Notch, Band Pass, Tilt Shelf, Flat Tilt, All Pass
- Slopes 6–96 dB/oct plus Brickwall for every shape that has a slope; resonant cuts and shelves; Gain-Q interaction
- **Flat-top bells**: a bell's slope goes from the classic 12 dB/oct up to 96 dB/oct. Steeper bells are flat on top and leave
  what is next to them alone, as wide at half their gain as the classic one with the same Q. Bells in sessions and presets
  from 0.2.8 and earlier stay as they were
- **Analog-matched filters**: no cramping near Nyquist in Zero Latency mode; low / high cuts keep the analog slope up to
  20 kHz (settings menu > Analog Low / High Cuts; sessions from 0.2.8 and earlier keep the cuts they were made with)
- **Q 1.00 is flat** for every shelf and cut; changing a band's shape keeps its Q reading
- **Processing modes**: Zero Latency, Natural Phase (analog magnitude *and* phase, ~2.7 ms latency at 48 kHz),
  Linear Phase (Low … Maximum resolution, 4k–64k taps)
- **Per-band stereo placement**: stereo, left, right, mid, side — split a band into L/R or M/S pairs in one click
- **Dynamic EQ** on every bell / shelf / tilt band: drag the ring around Gain (or the ▲▼ handle in the display) for
  the range; the dynamics button on the island opens the section in place with an auto / manual threshold meter, attack / release,
  band or free trigger range (drag its handles in the display), external side chain and audition
- **Adaptive frequency scale** along the top of the band island: at rest it shows the band's true width (drag its ends
  for Q); small moves open it up for fine tuning; sweeping brings up the live spectrum and settles onto peaks. Add a
  keyboard with note snapping, or pin one view in Settings > Frequency Scale (where you can also reverse which way dragging
  and scrolling move the frequency); these settings apply to every open ST EQ at once
- **Spectral dynamics**: switch a dynamic band to spectral (the bars icon in its dynamics section, Alt-Shift-click to
  create one, or the band menu) and each frequency inside it is compressed / expanded on its own — resonances that
  come and go are tamed without touching the rest of the band. Density and Tilt in the expanded section;
  linear phase (adds the processing resolution's FFT size of latency)
- **Transient, Sustain and Saturation per band** (bells, shelves and tilts; the wave button on the island opens them): more or less
  attack, more or less tail, and Solid State, Tube, Tape or Diode colour on the band's part of the sound only, at the level it came
  in with. *Dynamic* opens them with the band's threshold, also without a dynamic range; in a spectral band then only the loud
  frequencies get them. A small wave marks the dots of such bands. Natural and
  Linear Phase oversample the saturation (4x at 44.1 / 48 kHz, 2x at 88.2 / 96 kHz; 1.3 ms more latency at 48 kHz), Zero Latency stays at zero
- **Multiview** (centre of the bottom bar): every ST plug-in in the session, covering the whole plugin window — a row
  per track with its name and colour and each ST plug-in on it as a module side by side (ST EQ first, then ST Sat...),
  all editable from here; the row under the mouse grows; zoom, search, pinning, a track list that shows what's in
  view; EQ modules of tracks that collide with this one glow red
- **Collisions**: where this track and another one with an ST EQ are loud at the same frequencies the analyser turns red
- **Parameter display**: hover a dot for live values (drag, wheel or double-click them; a dynamic band has its range and
  threshold there, too) and quick buttons — shape, bypass, delete, and headphones: click and hold to solo the band, drag
  while listening to move it. A selected band's display stays open until you press elsewhere: another dot shows its own only as
  long as you point at it
- **Several bands at once**: gain, Q, range, threshold, attack, release and tone of all selected bands move together, whichever
  way you change them (island, parameter display, range handle, wheel); each keeps its distance to the others. The switches in
  the dynamics and tone sections act on all of them, too
- **EQ Sketch**: draw the curve you want; bands appear while you draw
- **EQ Match**: learn a reference (side chain, or another ST EQ instance) and match your track to it, with detail,
  amount and band count
- **Analyzer**: pre, post and side chain, range, resolution, speed, tilt, Freeze (builds a maximum), collisions;
  **Spectrum Grab** (hover the spectrum, grab a peak); note snapping for new and dragged bands
- Character modes (Clean / Subtle / Warm), global bypass (latency compensated), output panel (gain with pan ring,
  left/right or mid/side pan, Gain Scale, Auto Gain, polarity), output meter; channel curves in colour
  (left white, right red, mid green, side blue)
- Automatic EQ scale: fits your bands, from 6 dB up, grows while you drag a node past the edge and shrinks back when
  there's room; or pick 3 / 6 / 12 / 30 dB, which grow as well when a band would leave the view
- Free window size: dragging the window gives the display more room while the band island keeps its size; Settings >
  Interface Size scales everything
- Presets, A/B (both leave the bypass as it is), undo / redo, copy / paste bands, native menus

## Mouse and keys

Cmd is Ctrl on Windows and Linux, and Alt is the Option key of a Mac.

| Action | Gesture |
|---|---|
| Create a band | double-click the display (far left / right = cuts, next to them = shelves, below the range = notch), or drag the curve (ends = shelves) |
| Move / gain | drag a dot (Shift = fine, Alt = lock axis); multiple selected bands move together |
| Q | drag the ends of the bracket on the island's scale, mouse wheel over a dot (cut filters: slope steps), or Cmd-drag a dot up or down (the selection stays as it is) |
| Frequency | drag the island's scale like a tape, or scroll on it (Shift = fine, and between notes); double-click to type |
| Gain by wheel | Cmd + wheel over a dot; with Alt the range goes the other way |
| Dynamic range | Alt + wheel, drag the range handle or scroll on it, or drag the ring around Gain |
| Range, trigger and depth handles | double-click to type, Cmd-click (or Alt-click) to reset, right-click for the parameter's menu |
| Threshold | drag the meter in the dynamics section (also in the tone section while *Dynamic* is on) or scroll on it; double-click to type, Cmd-click = automatic, right-click for its menu |
| Shape / stereo placement | click the island's tabs for the list or scroll on them; right-click for the parameter's menu |
| Invert the gain | Shift-Cmd-click a dot; all selected bands if it is one of them |
| Fine | hold Shift, for every drag and for the wheel |
| Select | click, Cmd-click to add, Shift-click for a range, drag a rectangle; Cmd-A all |
| Bypass / shape / slope | Alt-click / Cmd-Alt-click / Alt-Shift-click a dot |
| Type a value | double-click a dot or a knob (Hz, `2k`, notes like `A4`, `C#2+13`; gains also `2x`, `50%`; Tab for gain and Q) |
| Reset a knob | Cmd-click (or Alt-click) |
| Solo a band | hold the headphones in the parameter display; drag to move the band while listening. The island's headphones stay on until clicked again |
| Spectral band | Alt-Shift-double-click / drag the curve, or "Spectral Dynamics" in the band menu |
| Delete | Delete / Backspace, × on the band island |
| Copy / paste | Cmd-C / Cmd-V, or right-click |

## Build

Expects `../st-shell` next to this repo (otherwise fetched) and JUCE 9.0.5 in `../.st-deps/JUCE-9.0.5`.

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSTEQ_BUILD_TESTS=ON
cmake --build build
./build/tests/StEqPluginTests_artefacts/Release/StEqPluginTests                     # tests
./build/tests/StEqPluginTests_artefacts/Release/StEqPluginTests --snapshot /tmp/snaps  # UI renders
auval -v aufx Steq StAu
```

Release: `scripts/release.sh` (bump `project(... VERSION x.y.z)` first).

## Contributing

See the shared [contributor notes](https://github.com/davidstokarski/st-shell/blob/main/CONTRIBUTING.md) in ST Shell. All PRs to `main` need approval from @davidstokarski.

## License

Copyright © 2026 David Stokarski. ST EQ is free software under the
[GNU Affero General Public License, version 3](LICENSE) (`AGPL-3.0-only`), and so is every version published before the
license was added. Use it, change it and share it: whoever gets a copy from you, changed or not, gets the same
license and the source code. There is no warranty.

The license does not cover the names "ST EQ" and "Stokarski Studios" or the ST logo (its section 7e). Pass on unchanged
copies under them, but give a changed version a name and a logo of its own.

Built on [ST Shell](https://github.com/davidstokarski/st-shell) and [JUCE](https://juce.com) (both AGPL-3.0). All licenses of
parts by others:
[THIRD-PARTY-LICENSES.txt](https://github.com/davidstokarski/st-shell/blob/main/resources/licenses/THIRD-PARTY-LICENSES.txt).
