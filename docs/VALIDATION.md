# How the accuracy figures are made

The model is compared with recordings of two real units. This page says which figures are strictly independent, which are not, and
what none of them can tell.

## Two kinds of evaluation

- **Frozen.** Every number comes from the training recordings. Nothing is adjusted to the recordings that are scored. This is the
  independent result.
- **Matched static characteristics.** The threshold, ratio and knee are adjusted to the very recordings that are scored. The error that
  is left is mostly timing. It answers "is the release right?", but it is too favourable as an overall accuracy.

## Results

Gain-reduction error over 10 ms frames, on the test recordings.

| | Evaluation | All moments, RMS | After level drops, RMS |
|---|---|---|---|
| CL 1B, Manual timing (108 settings) | Frozen | **0.818 dB** | |
| Fix/2A against the LA-2A (16 settings) | Frozen | **0.885 dB** | **0.718 dB** |
| Fix/2A against the LA-2A (16 settings) | Matched | 0.677 dB | 0.537 dB |

"After level drops" are frames at least 10 dB quieter than the loudest of the half second before.

Fix/2A before and after its release was fitted (the 0.2.x downloads up to 0.2.2 have the old one):

| Release | Matched: all / after drops | Frozen: all / after drops |
|---|---|---|
| Old, designed from published figures | 0.861 / 0.912 dB | 1.102 / 1.074 dB |
| New, fitted photocell | 0.677 / 0.537 dB | 0.885 / 0.718 dB |

The matched figures were first published as 0.86 to 0.68 dB and 0.93 to 0.54 dB, without the word "matched". The first "after drops"
figure came from an earlier script; 0.912 dB is the present tool's.

### Fix/2A, frozen, in detail

79,108 frames; error = plugin minus hardware, in output level. A negative mean says the plugin holds slightly too much gain reduction.

| | Frames | RMS | Mean | Median | 95 % | Largest |
|---|---|---|---|---|---|---|
| All | 79,108 | 0.885 | -0.426 | 0.399 | 1.726 | 9.97 |
| After drops | 31,611 | 0.718 | -0.285 | 0.245 | 1.451 | 7.60 |
| Compress | 39,561 | 0.814 | -0.390 | 0.377 | 1.618 | 9.28 |
| Limit | 39,547 | 0.950 | -0.462 | 0.427 | 1.833 | 9.97 |
| Peak Reduction 3 | 10,054 | 0.377 | +0.035 | 0.088 | 0.925 | 2.25 |
| Peak Reduction 4 | 9,998 | 0.501 | -0.200 | 0.201 | 1.172 | 2.33 |
| Peak Reduction 5 | 9,937 | 0.621 | -0.338 | 0.341 | 1.272 | 2.94 |
| Peak Reduction 6 | 9,911 | 0.726 | -0.438 | 0.427 | 1.462 | 3.53 |
| Peak Reduction 7 | 9,852 | 0.799 | -0.483 | 0.504 | 1.570 | 5.18 |
| Peak Reduction 8 | 9,829 | 0.880 | -0.530 | 0.566 | 1.694 | 7.16 |
| Peak Reduction 9 | 9,781 | 1.149 | -0.650 | 0.664 | 2.238 | 9.47 |
| Peak Reduction 10 | 9,746 | 1.505 | -0.822 | 0.742 | 3.136 | 9.97 |
| 0 to 50 ms after a drop | 10,063 | 0.613 | -0.321 | 0.312 | 1.224 | 4.22 |
| 50 to 100 ms | 7,151 | 0.609 | -0.209 | 0.218 | 1.288 | 6.28 |
| 100 to 200 ms | 9,131 | 0.899 | -0.333 | 0.225 | 1.679 | 7.60 |
| 200 to 500 ms | 5,266 | 0.684 | -0.234 | 0.196 | 1.527 | 4.02 |

Median and 95 % are of the error's size. The tool also prints groups by depth of gain reduction, and where the largest errors are.
Those are sudden level jumps at Peak Reduction 10 in Limit: the plugin's fast branch has caught the peak while the hardware is still
building up its gain reduction. The fast branch is a choice of this mode, not a model of the LA-2A.

## Which recordings are used for what

| | Training | Test |
|---|---|---|
| CL 1B | First 134.4 s of every recording: all fitting | Last 60.8 s: scoring only |
| LA-2A, Peak Reduction 4, 5, 7, 8, 10 | 50 to 108 s: the photocell, thresholds, ratio and knee | Scoring only |
| LA-2A, Peak Reduction 3, 6, 9 | Held out of the photocell's fit; only their thresholds are set, for the frozen evaluation | Scoring only |

- The CL 1B score takes the unit's gain without compression from the scored recordings, one number per ratio. With the training
  recordings' numbers it is 0.8181 dB instead of 0.8183 dB.
- The LA-2A's test recordings were scored, matched, when the new release was finished. No choice was based on that. The frozen
  evaluation was written later; its numbers come from the training recordings only.
- Training and test are parts of the same programme, through the same units on the same day. "Independent" means unseen, not a
  different unit or a different laboratory.

## The frozen numbers

[`tools/fit/opto2a_frozen.txt`](../tools/fit/opto2a_frozen.txt) holds every number of the frozen Fix/2A evaluation, with the dataset's
version, the file's checksum, the recordings used, the method and the plugin version. The tool refuses the file if a number is missing or
unknown, or if its photocell isn't the shipped one. The frozen evaluation is in a file without any search
(`tools/fit/OptoReleaseScore.h`), and a test builds it without the search code, so it can't match anything by accident.

A group without observations is printed as `N/A (0 observations)` and left out of every total; it never counts as an error of zero.

## How certain the figures are

The 95 % interval of the Fix/2A error is 0.76 to 0.99 dB frozen and 0.62 to 0.73 dB matched. It comes from drawing 2-second pieces of
the programme again and again, all settings together. It covers the choice of programme, and nothing else. In particular it does **not**
cover:

- **Other units.** One CL 1B and one LA-2A were recorded. Two units of the same type can differ by more than these errors.
- **Slow recovery.** The recordings hold about 2 s of undisturbed release at most. What the photocell does after that follows from its
  equations, not from measurements.
- **Fixed and Fix/Man.** No usable measurements of these modes were found (searched December 2026). They follow the published times and
  are **specification-based**.
- **The 25 units.** Designed spreads of component values, not measurements.

## Known differences on bass, and what was tried

Mean harmonics between 30 and 130 Hz on the training recordings' loud sweep, in %:

| Attack / Release | Third: hardware | Third: plugin | Second: hardware | Second: plugin |
|---|---|---|---|---|
| Fastest / fastest | 4.54 | 3.91 | 1.18 | 1.22 |
| Fastest / middle | 0.48 | 0.48 | 1.20 | 0.95 |
| Middle / fastest | 4.39 | 3.28 | 0.71 | 0.79 |
| Middle / middle | 0.55 | 0.36 | 1.22 | 0.47 |
| Middle / slowest | 0.14 | 0.02 | 0.16 | 0.13 |

With the slowest Release the hardware makes only 0.14 to 0.16 % on the same signal. That is strong evidence that the missing harmonics
come from the gain moving within each cycle, not from the tubes or transformers by themselves, so a fixed amount of added harmonics
would be wrong. It isn't proof: see [what this leaves open](#what-this-leaves-open).

No single constant closes the gaps. Each was changed by about 20 %:

- A shorter opto release gives the missing third harmonic (3.92 %), but overshoots at the fastest Attack (4.84 %).
- A stronger difference between the detector's half cycles gives more second harmonic at the middle settings (0.76 %), but twice too much
  at the fastest (2.31 and 1.47 %).
- Faster Attack at the middle setting gives a little more of both (3.53 and 0.53 %), and worse onsets.

Two additions to the model were fitted again on a third of the training recordings, and compared with a new fit of the present model:

| | Present model, fitted again | Attack slows down for large jumps | Attack differs per half cycle |
|---|---|---|---|
| Combined training error | 1.378 | 1.309 | 1.377 |
| Onsets, first 30 ms (all training recordings) | 2.22 dB | 2.02 dB | 2.23 dB |
| Third harmonic, middle / fastest | 3.02 % | 2.68 % | 3.10 % |
| Second harmonic, middle / middle | 0.33 % | 0.34 % | 0.35 % |

The first improves the onsets, and moves the third harmonic further from the hardware. The second changes next to nothing. Both
together (1.332) are no better than the first alone.

Two mechanisms in which the gain reduction already present changes the speed were fitted the same way:

- **An attack that gets faster under compression**, as in a cell that is already lit. Fitted: 27 % faster per 10 dB. Combined training
  error 1.370; third harmonic at middle / fastest 3.12 %, second at middle / middle 0.35 %.
- **A cell whose own speed depends on its light.** Fitted: 21 % slower per 10 dB. Combined training error 1.377; 2.93 and 0.34 %.

Neither moves the harmonics towards the hardware by more than 0.1 points. Nothing was adopted. The test recordings weren't used for any of
this.

### The same bass with the gain held

`eburklangopto-fit data/converted bass` sends the recordings through the plugin's tubes and transformers twice: with the gain as the
detector moves it (live), and with its movement within a cycle taken out (held). In %, with the movement in dB from peak to peak, and
the error of the first 30 ms after onsets:

| Attack / Release | Second: hardware | live | held | Third: hardware | live | held | Gain movement | Onsets |
|---|---|---|---|---|---|---|---|---|
| Fastest / fastest | 1.18 | 1.23 | 0.15 | 4.54 | 3.96 | 0.26 | 1.52 dB | 2.48 dB |
| Fastest / middle | 1.20 | 0.95 | 0.14 | 0.48 | 0.49 | 0.03 | 0.35 dB | 2.17 dB |
| Fastest / slowest | 0.14 | 0.13 | 0.13 | 0.14 | 0.02 | 0.02 | 0.00 dB | 1.80 dB |
| Middle / fastest | 0.71 | 0.79 | 0.14 | 4.39 | 3.28 | 0.30 | 1.20 dB | 3.86 dB |
| Middle / middle | 1.22 | 0.47 | 0.14 | 0.55 | 0.36 | 0.03 | 0.20 dB | 1.83 dB |
| Middle / slowest | 0.16 | 0.13 | 0.13 | 0.14 | 0.02 | 0.02 | 0.00 dB | 1.11 dB |
| Slowest / fastest | 0.13 | 0.14 | 0.13 | 0.65 | 0.73 | 0.08 | 0.32 dB | 2.65 dB |
| Slowest / middle | 0.21 | 0.13 | 0.13 | 0.44 | 0.21 | 0.04 | 0.08 dB | 2.30 dB |
| Slowest / slowest | 0.15 | 0.13 | 0.13 | 0.13 | 0.03 | 0.02 | 0.01 dB | 1.38 dB |

The hardware's gain can't be held, but its slowest Release comes close, and there its second harmonic is the model's. So the most likely
cause is that the gain moves differently within the cycle. The hardware's third harmonic has a floor of
about 0.14 % that the model lacks (0.02 %). The setting with the largest gap in the third harmonic, middle / fastest, also has the
largest onset error, so a change there has to be judged by both. These are training recordings; no constant was changed.

The live figures differ from the first table by up to 0.05 points because that one leaves the tubes and transformers out.

### Size, phase, onsets and recovery together

The same command also compares the live model with the hardware in phase and over time. Phase is the harmonic's phase against the
fundamental, model minus hardware. Miss is what is left when the model's harmonic is subtracted from the hardware's with its phase, in %
of the fundamental. Recovery covers the 10 ms frames at least 6 dB below the loudest of the half second before.

| Attack / Release | Second: phase | miss | Third: phase | miss | Onsets | Recovery, RMS | Recovery, mean |
|---|---|---|---|---|---|---|---|
| Fastest / fastest | −6° | 0.70 | −19° | 2.22 | 2.48 dB | 1.41 dB | +0.27 dB |
| Fastest / middle | −5° | 0.59 | −6° | 0.31 | 2.17 dB | 2.00 dB | +0.21 dB |
| Fastest / slowest | −8° | 0.09 | +15° | 0.13 | 1.80 dB | 1.72 dB | −0.76 dB |
| Middle / fastest | −6° | 0.61 | −34° | 3.46 | 3.86 dB | 1.17 dB | +0.15 dB |
| Middle / middle | −20° | 0.96 | −39° | 0.48 | 1.83 dB | 1.61 dB | +0.32 dB |
| Middle / slowest | −7° | 0.10 | +8° | 0.13 | 1.11 dB | 1.39 dB | −0.43 dB |
| Slowest / fastest | −14° | 0.13 | −27° | 0.46 | 2.65 dB | 1.15 dB | −0.44 dB |
| Slowest / middle | −15° | 0.16 | −19° | 0.33 | 2.30 dB | 1.29 dB | −0.12 dB |
| Slowest / slowest | −5° | 0.08 | +50° | 0.13 | 1.38 dB | 1.34 dB | +0.53 dB |

At middle / fastest the sizes alone (4.39 and 3.28 %) make the third harmonic look about 1.1 points short. With its phase, 34° off, the
miss is 3.5 points. Raising the harmonic to the right size would therefore not make the waveform right. Recovery at that setting is among
the best, while its onsets are the worst, so the difference is more likely in how the gain falls than in how it returns. At the slowest
Release the third harmonic is so small that its phase says little.

### What this leaves open

The recordings hold only the input and output of the whole unit. Comparing with the slowest Release tests the stages that act on the audio
while the gain stands still. It can't test a stage that works only while the gain moves, such as control voltage leaking into the audio,
or a supply or stage loaded differently during gain changes. Such effects would look like gain movement here, and haven't been excluded.
A change to the detector would have to improve size, phase, onsets and recovery together, and none tried so far does.

## The research baseline

[`tools/fit/research_baseline.json`](../tools/fit/research_baseline.json) holds the CL 1B figures of this page for programs: the version
and commit, the recordings with their checksums and licence, how each figure is made, size and phase of the harmonics at every setting and
frequency, the known differences, and everything that was tried without success. It also says how far two runs may differ.

```bash
python3 tools/fit/baseline.py check                        # measures again and compares: about 5 seconds
python3 tools/fit/baseline.py compare -- --set r0=0.0034   # a candidate: what gets better, what gets worse
python3 tools/fit/baseline.py compare --target "first 30 ms after onsets" -- --set r0=0.0034
python3 tools/fit/baseline.py compare --final --target "first 30 ms after onsets" -- --set r0=0.0034
```

`compare` uses the training recordings only. `--target` names what the candidate is meant to improve, and `--final` is for a finished
candidate: it uses the test recordings once, and only if the training recordings already show the target improved and nothing worse.
Each comparison ends with one outcome:

| Outcome | Meaning | Exit code |
|---|---|---|
| IMPROVED, confirmed | The target is better on the training and the test recordings, and nothing judged is worse: the candidate meets the rule | 0 |
| IMPROVED, PROVISIONAL | Better on the training recordings only, or without a target, or in something the test recordings can't show | 6 |
| UNCHANGED | Nothing is worse, but the target isn't better by more than its margin | 3 |
| REGRESSED | Something is worse by more than its margin | 1 |
| INCOMPLETE | Something couldn't be measured, as with the circuit topology. What could be is still shown, for exploring | 4 |
| INVALID | The figures can't be used: not finite, missing, doubled, or from other recordings | 5 |

The example makes the third harmonic better and the onsets and the timing at another setting worse: that is the trade described above,
and the outcome is REGRESSED.

Five things that are easily taken for each other:

- **The figures can be reproduced** (`check`): the same model and recordings give the same numbers. That says nothing about how good they are.
- **Nothing got worse** (UNCHANGED): no measurement moved the wrong way by more than its margin. That isn't an improvement.
- **An improvement is shown** (IMPROVED): a target named in advance got better and nothing else worse. On the training recordings alone this is
  provisional, because the model was fitted to them.
- **The evidence is incomplete** (INCOMPLETE): part of the rule couldn't be checked, so the candidate is neither accepted nor rejected.
- **Independent hardware confirmation** needs recordings that took no part in fitting or choosing. The test recordings are that for the gain
  reduction over time and the onsets, of this one unit, and only as long as nobody chooses by them.

For the bass harmonics this has a limit. The test recordings have no loud bass sweep, so an improvement there can't be confirmed
independently with these recordings: the outcome stays provisional. It needs new measurements. The same goes for the compression curve on
steady tones, which is judged on the training recordings only.

The margins are chosen, not measured, and the outcome covers only what the script measures: it prints what it doesn't, such as distortion
limits and aliasing. Its own tests, `Tests/tools/baseline_tests.py`, run on made-up figures and need no recordings.

**Frequency response** is measured separately, on a rendered sweep (the file says how). Without compression the plugin is within 0.02 dB of
the hardware from 1 to 18 kHz, and 0.06 dB at 20 kHz. At the recordings' highest threshold, 0 dBu, it is up to 0.23 dB lower between 5 and
12.5 kHz on the rising sweep. That isn't the filters: the model already compresses that sweep a little more than the hardware does.

## Numerical accuracy of the photocell

`Tests/dsp/PhotocellReferenceTests.cpp` solves the same equations with a fourth-order Runge-Kutta method and an exact inversion. The
plugin stays within 0.07 dB of that, at the moment of an onset, and within 0.01 dB RMS, at 44.1 to 88.2 kHz.

## Repeating it

The recordings aren't in this repository: see [DATASET_SOURCE.md](DATASET_SOURCE.md).

```bash
build/eburklangopto-fit data/converted eval --split test --seconds 61
build/eburklangopto-fit data/converted bass
python3 tools/fit/baseline.py check
build/eburklangopto-fit <LA-2A data> opto2a frozen tools/fit/opto2a_frozen.txt
build/eburklangopto-fit <LA-2A data> opto2a matched test
```

The numbers of the frozen evaluation are made again with:

```bash
build/eburklangopto-fit <LA-2A data> opto2a freeze <new manifest> "<version>"
```
