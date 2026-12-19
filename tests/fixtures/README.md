# State fixtures

Saved by the **released** ST EQ binaries (`dist/ST EQ 0.1.0`, `0.1.1`), hosted as VST3 and AU. Never regenerate them
with new code: they stand for the sessions people already have. `StateCompat.cpp` loads them (`StEqPluginTests --state-compat`).

| File | What |
|---|---|
| `<version>-<state>.vst3.gz` | the component chunk a VST3 host stores |
| `<version>-<state>.au.gz` | the `jucePluginState` data of the AU's ClassInfo |
| `<version>-user.stpreset.gz` | a user preset saved with the header's Save button |
| `released-params.csv` | every parameter: host ID, param ID, name, default, steps, text, choices, and its value after the old plug-in loaded each state (the same in 0.1.0 and 0.1.1) |
| `released-host.csv` | latency per state, the AU's parameter list |
| `released-<state>.f32.gz` | blocks 92..95 of 96 x 512 samples of noise at 48 kHz through that state, left then right (bit-identical in 0.1.0 and 0.1.1) |

States: `default`; `dense` (every parameter away from its default); `dense_audible` (the same idea, with a sound worth comparing);
`mix` (five bands, dynamic, spectral, linear phase); `preset_a` / `preset_b` (factory preset, A / B, a band selected);
`preset_saved`; `sweep000..100` (every parameter at that percentage of its range).

For a new release: build `capture/`, run it on the released binaries, add the new `<version>-*` files. If the parameter table
changed (parameters added at the end), keep the old one as it is: it lists what older sessions rely on.
