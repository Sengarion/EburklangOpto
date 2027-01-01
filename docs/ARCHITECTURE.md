# Architecture and rules

For anyone who reads or changes the code. [HOW_IT_WORKS.md](HOW_IT_WORKS.md) describes the model itself, and the
[wiki](https://github.com/Sengarion/EburklangOpto/wiki) has the equations and constants.

## Layout

| Folder | Holds |
|---|---|
| `Source/dsp/` | The model: plain C++20, no JUCE |
| `Source/` | The plugin around it: parameters, oversampling pipelines, state, interface |
| `Tests/dsp/`, `Tests/plugin/` | Tests of the model without JUCE, and of the whole plugin |
| `Tests/tools/` | Tests of `tools/fit/baseline.py`, on made-up figures |
| `tools/fit/`, `tools/dataset/` | Fitting the model to the recordings |
| `tools/release/` | Packing, validating and licence notices |

`Source/dsp/` has no JUCE include paths in its test build, so a JUCE include there doesn't compile. This keeps the tests fast and the
model usable elsewhere.

## Two versions of every stage

The stages are templates. They run on `double` (tests and fitting) or on `Pair`, two channels in one register (the plugin). Both
come from the same equations. The plugin runs each stage as a short loop of its own; merging the loops makes them slower.

`Pair` is built on Clang's vector types, so the plugin needs Clang on every system (clang-cl on Windows). Never put one in a `std::array`, or in a class that goes into one, without `alignas(Pair)`:
Microsoft's library lowers the alignment, which crashes on Windows only (see `Source/dsp/Pair.h`).

## Rules on the audio thread

1. No allocation, no waiting for a lock, no blocking call. `ZeroAllocationTests` checks the first. Everything is allocated in
   `prepareToPlay`.
2. After `prepareToPlay`, only the audio thread touches the engine. The message thread leaves it notes: `reset()` and a change of
   Oversampling for a host that has stopped calling are carried out by the next block. `prepareToPlay` holds a lock that the audio
   thread only tries, against hosts that process meanwhile although they mustn't; only then a block is silent.
3. Audio is processed in chunks of at most 512 samples, whatever the host's block size.
4. Every recursive state is flushed once per block, so silence ends at exactly zero and never in denormal numbers.
5. A non-finite input sample becomes zero. If the model itself gives a non-finite value, the pipeline resets and that chunk is silent.
   NaN or infinity never reaches the host.
6. Parameters are read, and meters are written, through atomics.
   In CLAP, a block is cut at every parameter event, so automation begins at its exact sample (`AutomationTimingTest`). The wrapper's
   resolution must stay at 1: with a larger one it applies events before their time. In VST3, JUCE takes over the last value of each
   block at the block's start.
7. Bypass and channel linking are faded.

Don't build with `-ffast-math`: the non-finite checks depend on normal floating-point rules.

## Sample rates and oversampling

- Filters are designed in Hz at the processing rate, with their frequency at most 0.45 times that rate.
- The processing rate stays at or below 384 kHz, so at high sample rates a high oversampling choice uses a lower factor.
- Every oversampling pipeline within that limit exists from `prepareToPlay` on; one runs, and during a change two. They use the half-band filters that JUCE designs, and
  have JUCE's latency.
- The factor changes only while no audio is processed for a playing transport, because it changes the latency. The envelope carries
  over.
- If the host keeps calling the plugin with the transport stopped, an input may be monitored live, so the change may not be heard
  (`Handoff` in `PluginProcessor.h`, `TransitionTests`). For 0.2 seconds the next pipeline runs along unheard, so its filters fill.
  Then it takes over the envelope once more, and the two outputs crossfade over 20 ms. For the crossfade they must be in step: if the
  next pipeline is the later one, the present output first slides back by the difference, and if it is the earlier one, its output
  starts late and slides forward over another 0.2 seconds (`SlidingDelay`). Mix, Level Match and bypass are worked out for each
  pipeline at its own latency. The new latency is reported at the end. A choice made meanwhile waits for its turn. There is no extra
  latency before or after.
- An offline render runs on one factor from start to end, the one whose latency the host was last told, and reports no latency: a host
  may restart the plugin for that, in the middle of the file. A change that was still going on is undone and carried out after the
  render. CLAP hosts may load a project's state after preparing the plugin; before the first block, the state's factor therefore
  applies and is reported at once (`TransitionTests`, `OfflineRenderTest`).
  After a change in an open project, an export has the new factor once the change is finished, and the former one throughout if it
  starts before that (`ExportAfterChangeTest`).
- What a host sets or loads between preparing the plugin and its first block counts from the first sample: see
  [the first block](#the-first-block).
- `tools/hosts/reaper_check.py` checks the finished plugins inside REAPER on macOS, with REAPER settings of its own: offline renders,
  reopened projects, automation, bypass and sample rates. A reopened project must render the same file (difference at most -140 dB),
  with the audio device running and closed. An automated gain step must land at its own sample in CLAP (filter ringing and 4 samples of
  tolerance allowed), and at the start of the host's block in VST3.
- If the host stops calling, the next block starts on the new factor at once. It counts as stopped after two of its longest blocks and
  0.1 seconds more, or a whole second more when the last block was still playing: a host that works ahead can be quiet for a while in
  the middle of playback.
- A host that gives no transport never says that it has stopped, so every block counts as playing there. The plugin asks such a host
  for a restart, once per new choice, and the change happens in `prepareToPlay`. Until then, delay and reported latency both stay as
  they were. This works in CLAP; JUCE's VST3 wrapper reports a missing transport as a stopped one.

## The first block

Hosts prepare a plugin first and then load the project's state or set its controls. `prepareToPlay` therefore can't know the values that
will play. If smoothed controls start at its values, the first 20 ms of a render glide from the defaults to the project's settings.

The rule: **until a block with samples has come, there is nothing to glide from and nothing to interrupt.** It takes four small pieces,
all in `PluginProcessor.cpp`, and nothing that has to be shared between plugins:

1. **A flag for the audio thread.** `firstBlock` is set by `prepareToPlay` and by every full reset, and cleared by the first block with
   samples. Only code that holds the engine touches it.
2. **The same full reset on that block.** `resetState()` reads the parameters as they are now, puts every ramp at its target, and clears
   filters, delays and detector. `reset()` only leaves a note (`resetPending`), and the next block does the same work. So there is one
   way to begin, and it allocates nothing. Bypass starts at its target too.
3. **A way for the message thread to know.** `processCalls` counts blocks with samples. If it still is what it was at `prepareToPlay`, a
   state that arrives now may choose another oversampling factor at once and report its latency, because no sound is interrupted.
4. **Blocks without samples don't count.** Some hosts send them to hand over parameters, also before the state. They return before
   anything else, so they end neither the first block nor a pause.

From the second block on, nothing changes: every control glides as usual, and oversampling waits for a stop. To check it in another
plugin, compare two instances to the bit: one that had the settings when it was prepared, and one that got them afterwards, with every
factor, mono and stereo, offline and not, with and without empty blocks in between (`TransitionTests`: "before the first block").
In CLAP, an event at sample 0 of the first block applies at once, and a later one glides from its own sample (`AutomationTimingTest`).

## Levels

0 dBFS is +22 dBu, so 0 VU (+4 dBu) is -18 dBFS. The audio path works in volts. The threshold is the input level that gives 1 dB of gain
reduction.

## Choices that may look odd

- **Feed-forward detection.** The hardware's detector taps its attenuator network. That network is in the code
  (`Topology::Network`), but it fits the recordings less well: 0.93 dB against 0.82 dB error.
- **No opto memory in Manual timing.** The recordings show none, so the fitted amount is zero. Fix/2A has a photocell of its own
  (`TwoStageOpto`), fitted to another unit, which does remember.
- **Fix/2A's photocell runs at 44.1 to 88.2 kHz** at any oversampling, and only while that mode is on. It is the costliest part of the
  control path and answers in milliseconds. Switching to the mode starts it as if the current gain reduction had been held for long.
- **A change of Timing starts from what is heard.** `TimingModeFade` mixes the modes by weight, so a change in the middle of another
  goes on from the present mixture. A pipeline that takes over after an oversampling change copies the fade too.
- **Drive doesn't change the compression.** The detector compensates for it.
- **The transformers' top end is left out without oversampling** at 44.1 and 48 kHz: the pole lies above what the rate can represent.

## Frozen for compatibility

Sessions and automation depend on these, so they never change: the plugin's names and codes, parameter IDs, the order of choices,
version hints and the table of 25 units (`Source/dsp/UnitVariations.h`). New parameters are appended with a higher version hint.
A parameter's text must convert back to the same value.

## Tests

`Tests/clap/` holds a small CLAP host that checks what the host is told, and when (macOS only).

Expected values come from specifications, published figures or theory, never from running the code under test. The shipped model is
Tolerance 0, so tests of the model use `Tests/plugin/FittedProcessor.h`.

A change is ready when the build has no warnings outside `_deps`, all tests pass, and pluginval (strictness 10) and clap-validator
report no failures or warnings.

## Fitting

The fitted constants come from `eburklangopto-fit` (dynamics) and `tools/dataset/fit_static.py` (threshold curve), run on public recordings
that aren't in this repository; [DATASET_SOURCE.md](DATASET_SOURCE.md) says where to get them. Change these constants only by fitting
again, and compare the error on the test part:

```bash
build/eburklangopto-fit data/converted eval --split test --seconds 61
```

The shipped model scores 0.8183 dB. All its figures are in `tools/fit/research_baseline.json`, with what was tried without success, and
`tools/fit/baseline.py` repeats them and compares a candidate ([VALIDATION.md](VALIDATION.md#the-research-baseline)). After a change of the
constants, write them again (`baseline.py write`); a test fails until then.

Fix/2A's photocell is fitted to the LA-2A recordings of the same dataset. Only the release is wanted from them, so the threshold per
dial position and the ratio and knee per mode are matched first, and the fit leaves dial positions 3, 6 and 9 out. Two evaluations:

```bash
build/eburklangopto-fit <LA-2A data> opto2a frozen tools/fit/opto2a_frozen.txt   # independent: every number from the training part
build/eburklangopto-fit <LA-2A data> opto2a matched                              # threshold, ratio and knee matched to what is scored
```

Frozen, the test part scores 0.885 dB, and 0.718 dB in the moments after the level drops. Always say which of the two a figure is.
[VALIDATION.md](VALIDATION.md) has the method, the results, the known differences and the limits. After a change of the photocell, write
the frozen numbers again (`opto2a freeze`). Never fit to the test part; the tool refuses it.

The original recordings are Python pickles, which can run code when loaded: use only
`tools/dataset/convert.py`, which refuses everything but plain arrays.
