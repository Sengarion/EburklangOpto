# How Eburklang Opto works

## Signal path

```
input > Input Drive > input transformer > opto cell > Gain > triode stage > push-pull stage > output transformer > Mix > Output
                                  |            ^
                                  +> detector > threshold, ratio, timing
```

Everything from the input transformer to the output transformer, including the detector, runs at the oversampled rate.

- **Input Drive** pushes the input transformer. It adds colour only: the detector compensates for it, so the amount of compression
  stays the same.
- **Gain** comes before the tubes, so make-up gain also sets how hard they work.
- **Heat** isn't part of the hardware that was studied. It adds colour that follows the gain reduction, and is off by default.
- **Oversampling** adds 0, 49, 61 or 65 samples of latency (Off, 2x, 4x, 8x), which the host compensates. A change
  takes effect when playback has stopped, never in the middle of it. An input that is monitored live meanwhile goes on without a gap.
  The panel shows OVERSAMPLING PENDING until the change is finished: let it disappear before you export. An export started sooner is
  complete and in time, but may be made with the former setting from start to end.

## Timing modes

| Mode | Behaviour |
|---|---|
| Fixed | 1 ms attack, 50 ms release |
| Manual | Your Attack and Release |
| Fix/Man | The stronger of the two above at any moment: fast peaks are caught, the rest follows your settings |
| Fix/2A | The stronger of Fixed and a two-stage opto release: about half the gain reduction is back in 60 ms, then a slow tail. The tail grows during the first second of compression |

## What is fitted, and what isn't

| Part | Basis |
|---|---|
| Threshold curve and ratio | Fitted to recordings of a real unit ([credits](../CREDITS.md)) |
| Manual attack and release | Fitted to the same recordings; 0.82 dB RMS error in the gain reduction on passages kept out of the fit ([details](VALIDATION.md)) |
| Fixed timing, Fix/Man | The published times and the manual's description; not compared with hardware |
| Frequency response | Published figures, with the top end fitted to the recorded sweeps |
| Harmonic distortion | Circuit models, calibrated to the published limits |
| Fix/2A's two-stage release | A photocell model fitted to recordings of a classic opto leveller (LA-2A), another unit than the rest is fitted to; 0.89 dB RMS error on passages kept out of the fit ([details](VALIDATION.md)) |
| The 25 units | Designed, plausible component spreads; not measurements of 25 real units |

The CL 1B recordings cover one unit, in Manual timing with Gain at 0 dB.

## Code

[ARCHITECTURE.md](ARCHITECTURE.md) has the rules the code follows. In short:

- `Source/dsp/`: the model, in plain C++20 without JUCE. Each stage is written once and runs on `double` (tests, fitting) or on two
  channels at a time (the plugin).
- `Source/`: the plugin and its interface.
- `tools/fit/`, `tools/dataset/`: fitting to the dataset, which you need to download yourself.
- `Tests/`: expected values come from specifications and theory, not from the code under test.
