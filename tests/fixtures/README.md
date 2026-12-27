# State fixtures

Saved by the **released** ST EQ binaries (`dist/ST EQ 0.1.0`, `0.1.1`, and the 0.2.9 release build), hosted as VST3 and AU. Never regenerate them
with new code: they stand for the sessions people already have. `StateCompat.cpp` loads them (`StEqPluginTests --state-compat`).

| File | What |
|---|---|
| `<version>-<state>.vst3.gz` | the component chunk a VST3 host stores |
| `<version>-<state>.au.gz` | the `jucePluginState` data of the AU's ClassInfo |
| `<version>-user.stpreset.gz` | a user preset saved with the header's Save button |
| `released-params.csv` | every parameter: host ID, param ID, name, default, steps, text, choices, and its value after the old plug-in loaded each state (the same in 0.1.0 and 0.1.1) |
| `released-host.csv` | latency per state, the AU's parameter list |
| `released-<state>.f32.gz` | blocks 92..95 of 96 x 512 samples of noise at 48 kHz through that state, left then right (bit-identical in 0.1.0 and 0.1.1). `dense_audible` with band 11 bypassed, see below |

0.2.9 added parameters (`analog_cuts`, `bell_slopes`), so it has its own tables and sounds: `0.2.9-params.csv`, `0.2.9-host.csv`,
`0.2.9-<state>.f32.gz`. Versions 0.2.0 to 0.2.8 have the parameters of 0.1.x and no fixtures of their own.

States: `default`; `dense` (every parameter away from its default); `dense_audible` (the same idea, with a sound worth comparing);
`mix` (five bands, dynamic, spectral, linear phase); `preset_a` / `preset_b` (factory preset, A / B, a band selected);
`preset_saved`; `sweep000..100` (every parameter at that percentage of its range); from 0.2.9 on `steep` (bells of 24 to 96 dB/oct, analog cuts).

The sound of `dense_audible` was recorded a second time from the released binaries, with "Band 11 Bypass" switched on after the
session was loaded: that band is a notch at 21.7 kHz, and st-shell designs bands next to Nyquist differently (closer to the
analog curve) since its commit e365af7. `testSound` bypasses the same band. The session files themselves are unchanged. To record it:

```bash
CFFIXED_USER_HOME=<empty folder> capture --sound "dist/ST EQ 0.1.1/ST EQ.vst3" 0.1.1-dense_audible.vst3.gz released-dense_audible.f32.gz "Band 11 Bypass"
```

For a new release: build `capture/`, run it on the released binaries, add the new `<version>-*` files (all but
the editor picture; gzip the preset) and a `Release` in `StateCompat.cpp`. If the parameter table
changed (parameters added at the end), keep the old one as it is: it lists what older sessions rely on.
