# Engine-Sim VST — Phase 2: JUCE Plugin (design)

**Status:** design approved, ready for planning
**Predecessor:** `docs/superpowers/plans/2026-07-25-engine-vst-phase1-portable-core-and-headless-poc.md` (merged, PR #1)

## Goal

Turn the Phase 1 headless proof of concept into a playable JUCE instrument plugin: a
mono/legato engine-sound instrument whose pitch is the engine's firing frequency, driven by
MIDI, with the `.mr` engine script as the patch format. Physics run synchronously inside
`processBlock`. No UI beyond the JUCE generic parameter editor — the gauge-cluster UI is
Phase 3.

## Feasibility gate (measured, not assumed)

All numbers from a Release build (`-DCMAKE_BUILD_TYPE=Release`, Apple clang, arm64),
`engine-sim-cli` rendering note sequences, one voice. Phase 1's unoptimized baseline was
0.43× realtime.

| Engine | cyl | sim Hz | exhaust ch | IR taps | ×realtime | CPU of 1 core |
|---|---|---|---|---|---|---|
| Honda TRX520 | 1 | 40 000 | 1 | — | 2.10× | 48% |
| Subaru EJ25 EH | 4 | 20 000 | 1 | 5 636 | 2.07× | 48% |
| Merlin V-1650-9 V12 | 12 | 7 000 | 2 | — | 1.48× | 68% |
| GM LS | 8 | 10 000 | 2 | — | 1.43× | 70% |
| Ferrari F136 V8 | 8 | 10 000 | 2 | 10 000 | **1.18×** | **85%** |

Every configuration exceeds realtime, so **synchronous physics in `processBlock` is
feasible**. Sampling-profiler breakdown of the best and worst cases:

| | EJ25 (1 ch × 5 636 taps) | F136 (2 ch × 10 000 taps) |
|---|---|---|
| Physics (`Simulator::simulateStep`) | 34% of a core | 34% of a core |
| `ConvolutionFilter::f` | 14% of a core | **50% of a core** |

Physics cost is ~34% of one core and essentially flat across engines — higher
`simulation_frequency` trades off against cylinder count. The variable cost is convolution,
scaling linearly in `channels × taps`. The CPU risk is the impulse response, not the physics.

### FFT partitioned convolution is not needed — and would be worse

The Phase 1 roadmap assumed the naive 10 000-tap time-domain convolution had to become FFT
partitioned convolution "before anything else". Measurement says otherwise. The current
`ConvolutionFilter::f()` fails to vectorize **solely because of the serial floating-point
accumulator dependency** — floating-point addition is not associative, so the compiler may
not reorder the reduction. Independent accumulators fix it, in portable C++:

| Variant | CPU of 1 core (10 000 taps, 1 ch) | Speedup | Portable |
|---|---|---|---|
| current | 23.9% | 1.0× | — |
| contiguous window, same serial sum | 23.8% | 1.01× | yes |
| 4 independent accumulators | 8.4% | 2.85× | yes |
| **8 independent accumulators** | **4.6%** | **5.19×** | **yes** |
| `vDSP_dotpr` (Accelerate) | 2.0% | 12.18× | Apple only |

8-way unrolling is the chosen fix: **no new dependency, no platform `#ifdef`, no JUCE
leaking into the core, and the Windows app build is unaffected.** It puts the F136 worst
case at **34% physics + 10% convolution = 44% of one core (≈2.3× realtime)**.

Partitioned FFT convolution is rejected on merit, not just cost: it is block-based, so it
would force the per-sample DSP chain in `Synthesizer::renderAudio(int)` to be restructured,
and it **adds latency** — a real defect in a playable instrument — to beat a dot product
that now costs 2–10% of a core. `vDSP_dotpr` / `juce::FloatVectorOperations::innerProduct`
remain documented as a further ~2.4× if a future engine ever needs it.

Numerical note: reordered accumulation differs from the serial sum by ~1.7e-4 to 4.3e-4
relative (and is *more* accurate). Convolution tests must use tolerances, never
bit-exactness.

## Architecture

The core stays a zero-dependency C++17 static library. The plugin is a new target that
consumes it. JUCE is fetched by CMake, not vendored.

```
engine-sim/
  CMakeLists.txt              + BUILD_PLUGIN option (default OFF)
  include/ src/               core — small, guarded changes (below)
  scripting/                  patch-root + error-log path made configurable
  tools/headless/             CLI stays the fast test harness
  plugin/
    CMakeLists.txt            FetchContent JUCE, juce_add_plugin, links engine-sim
    source/
      PluginProcessor.{h,cpp} juce::AudioProcessor: parameters, processBlock, state I/O
      EngineVoice.{h,cpp}     owns Engine+Simulator+SynthTap; MIDI→controls; float render
      EngineLoader.{h,cpp}    compiles .mr off-thread, hands over via atomic swap
      SynthTap.{h,cpp}        lock-free, exact-N float drain of Synthesizer
      Parameters.h            parameter IDs, ranges, defaults in one place
```

`RevController` needs no relocation: `engine-sim-headless` is already a static library
target (`CMakeLists.txt:158-164`) holding `rev_controller.cpp` and `wav_io.cpp`, both pure
logic with no platform dependencies. The plugin links that target, exactly as
`engine-sim-cli` does. The CLI keeps exercising the same code, which is what keeps the test
suite meaningful.

### Component responsibilities

| Unit | Does | Depends on |
|---|---|---|
| `PluginProcessor` | JUCE lifecycle, parameter tree, state save/load, sub-block MIDI split | JUCE, `EngineVoice`, `EngineLoader` |
| `EngineVoice` | one engine instance; applies controls; renders float audio for N samples | core, `RevController`, `SynthTap` |
| `RevController` | note→target RPM, rev-limit cap, glide slew, velocity→throttle, bend | nothing |
| `SynthTap` | drains exactly N float samples from `Synthesizer` without locks | core |
| `EngineLoader` | compiles a `.mr`, cranks to idle, publishes a ready `EngineVoice` | core, scripting |

Each is testable without JUCE except `PluginProcessor`.

## Core changes

Every change is additive or behavior-preserving. The existing int16 path, the CLI, the
Windows app build, and the 35-test gate must all be unaffected.

| File | Change | Why |
|---|---|---|
| `src/convolution_filter.cpp`, `include/convolution_filter.h` | contiguous double-buffered shift register (2×N floats) + 8 independent accumulators | the 5.19× win; removes the dominant CPU cost |
| `src/synthesizer.cpp`, `include/synthesizer.h` | add `float renderAudioFloat(int)`; existing `int16_t renderAudio(int)` becomes a round+clamp wrapper over it | float output at host rate; int16 output stays bit-identical apart from the pre-existing round |
| `src/synthesizer.cpp`, `include/synthesizer.h` | add non-blocking `renderAudioSync(int n)` and `readAudioOutputFloat(int, float*)` | `renderAudio()` waits on `m_cv0` and `readAudioOutput` takes `m_lock0` — a condition-variable wait and a mutex are both unacceptable in `processBlock`. The existing threaded path is left untouched for the app. |
| `src/simulator.cpp:206-208` | `audioSampleRate` / `audioBufferSize` / `inputBufferSize` from a setter instead of hardcoded `44100` | host sample rate. `Synthesizer::Parameters` already carries the field and `writeInput` already resamples sim rate → audio rate, so this is plumbing only. |
| `scripting/src/compiler.cpp:25-27` | search paths `"es/"`, `"../es/"`, `"../../es/"` become a configurable asset root | a plugin's CWD is the host's, so CWD-relative paths cannot work |
| `scripting/src/compiler.cpp:35` | `error_log.log` path configurable | same reason; must not write into a host's working directory |

Impulse-response paths need **no** change: `ImpulseResponseNode::generate` already resolves
them relative to the declaring `.mr` file's parent path, so they inherit the asset root
automatically.

### Deliberately out of scope for core changes

`Synthesizer::renderAudio(int)` calls `rand()` twice per sample per channel and computes an
unused `r_0`. Both are pre-existing and only marginally RT-relevant; noted, not fixed, to
keep the diff honest. If profiling after the plugin exists shows `rand()` mattering, it
becomes its own change.

## Data flow: processBlock

Sample-accurate MIDI by splitting the block at event boundaries:

```
processBlock(buffer, midi):
    if (EngineLoader has a ready voice) swap it in        # atomic exchange, no alloc, no lock
    if (no voice) { buffer.clear(); return; }

    for each MIDI event in order:
        renderSubBlock(out + cursor, event.offset - cursor)
        apply event to RevController                     # noteOn / noteOff / velocity / bend
    renderSubBlock(out + cursor, blockEnd - cursor)

renderSubBlock(out, n):
    dt = n / hostSampleRate                              # true elapsed time — never scaled
    controller.update(engine.getRpm(), dt)               # advances the glide slew
    applyControls(simulator, engine, controller)         # dyno hold, ignition, throttle
    simulator.startFrame(dt)
    while (simulator.simulateStep()) {}
    simulator.endFrame()
    synthTap.render(n)                                   # lock-free
    synthTap.drainFloat(out, n)                          # exactly n samples
```

`SynthTap` owns a small FIFO because the audio samples produced per frame are **not** exactly
`dt × audioSampleRate`, for two reasons. `Synthesizer::writeInput` accumulates a fractional
sim-rate→audio-rate offset, giving ±1 sample of jitter. More significantly,
`Simulator::startFrame` (`src/simulator.cpp`) runs a **latency servo**: it nudges the step
count by ±10% to drive `Synthesizer::getLatency()` toward
`getSynthesizerInputLatencyTarget()`, so the requested and actual step counts differ by
design. The FIFO absorbs both so `processBlock` always delivers exactly `n` samples and never
returns a short block. `setTargetSynthesizerLatency` must be set to a small
plugin-appropriate value during `prepareToPlay`, since its default is tuned for the desktop
app's ~16 ms render frames.

### CPU safety valve

`processBlock` measures its own wall time against the block period. On sustained overrun it
reduces `qualityScale`, which scales the **simulation frequency**
(`setSimulationFrequency(baseFrequency × qualityScale)`) — fewer, larger physics steps
covering the same elapsed time. On sustained headroom it recovers toward 1.0.

Scaling `dt` instead would be a bug, not an optimization: `startFrame` computes
`steps = round(dt × simulationSpeed / timestep)`, so shrinking `dt` would advance *simulated
time* more slowly and drop the pitch. Elapsed time must stay truthful; only step granularity
may degrade. `Simulator` already propagates the change to the resampler via
`setInputSampleRate(m_simulationFrequency × m_simulationSpeed)`, so no extra plumbing is
needed.

This trades physics accuracy — and therefore timbre and pitch stability — for headroom,
gracefully, instead of dropping audio. The scale is clamped to a floor (initial value 0.5)
below which fidelity is not worth preserving, and its current value is exposed read-only so
Phase 3's UI can show it.

Because physics is ~34% of a core and irreducible per voice, **polyphony stays deferred** —
a second voice would not fit alongside other plugins in a session.

### Engine start and patch loading

Compiling a `.mr` takes on the order of a second and cranking to idle takes 1–2 s of
simulated time. Neither can happen on the audio thread.

`EngineLoader` runs on a background thread: compile the script, build the `Simulator`, load
impulse responses, crank with the starter until the engine catches, settle at idle, then
publish the finished `EngineVoice` for `processBlock` to swap in atomically. The engine is
therefore **already turning at idle before the first note arrives**, so every note is
instantly responsive. Output is gated by note state — silence when no note is held.

This resolves Phase 1's deferred cranking-timeout question: cranking runs on the loader
thread with a timeout, and failure to catch is a **load error** surfaced through the
plugin's state, not a silent stall. The previous voice keeps playing until a new one is
ready, so a failed or slow reload never interrupts audio. Reload is the patch mechanism:
pointing at a `.mr` file (or re-pointing at the same one) triggers a load.

## Parameters

| Parameter | Range | Default | Effect |
|---|---|---|---|
| Glide | 0–500 ms | 0 ms | slew-rate limit on the dyno target RPM |
| Rev limit | 1 000–12 000 rpm | engine's script `rev_limit` | note cap; notes above it clamp |
| Velocity → throttle | 0–100% | 100% | how much note velocity scales throttle |
| Pitch-bend range | 0–12 semitones | 2 | bend → RPM offset |
| Output gain | −24…+24 dB | 0 dB | post-AGC trim |

`.mr` file path is plugin state, not an automatable parameter. Mixer knobs over
`Synthesizer::AudioParameters` are Phase 3.

### Glide

Glide slew-limits the dyno-hold constraint's **target** RPM rather than relaxing the
constraint. The dyno hold is what produced Phase 1's 0.00% pitch error, so keeping it stiff
keeps steady-state pitch exact while glide controls portamento speed. Blending dyno
stiffness toward `Governor` throttle tracking — which would model real rotational inertia at
the cost of pitch accuracy — is deferred to Phase 3 as a separate "character" control, to be
auditioned against a UI.

## Folded-in Phase 1 deferred items

| Item | Resolution |
|---|---|
| `WAVE_FORMAT_EXTENSIBLE` in the WAV reader | `readWavPcm16` rejects `formatTag != 1`; accept `0xFFFE` by validating the `fmt ` extension's SubFormat GUID (`cbSize ≥ 22`, GUID prefix `0x0001`) |
| Multi-channel IR handling | `readWavPcm16` reports `channelCount` but returns interleaved samples that the consumer passes to `initializeImpulseResponse` verbatim — a stereo IR is read as interleaved garbage at 2× length. Fix: deinterleave and use channel 0, warning on >1 channel. |
| Cranking-timeout semantics | resolved above: bounded crank on the loader thread; timeout is a reported load error |
| Piranha patch-apply automation | CMake applies `dependencies/patches/piranha-boost-modern.patch` idempotently at configure time (no-op when already applied or when Boost < 1.71), removing the manual step from `docs/building-macos.md` |

## Testing

The CLI stays the fast harness — it exercises the same core paths without a host.

| Test | Covers |
|---|---|
| `convolution_filter_tests` (new) | vectorized filter vs. a reference dot product, tolerance ~1e-3 relative; impulse and step responses; tap counts around the unroll boundary (7, 8, 9, 10 000) |
| `synthesizer_float_tests` (new) | `renderAudioFloat` vs. `renderAudio` parity within the int16 quantization step; no NaN/denormal output |
| `rev_controller_tests` (extend) | glide slew shape and endpoints, velocity→throttle, pitch-bend offset, rev-limit clamp at the new parameterized limit |
| `wav_io_tests` (extend) | `WAVE_FORMAT_EXTENSIBLE` accepted; stereo IR deinterleaved to channel 0 |
| `synth_tap_tests` (new) | always returns exactly N samples across frame-boundary jitter; no allocation after construction |
| CLI regression | render the EJ25 sequence before and after the convolution change; pitch error stays 0.00% and output correlates within tolerance |

**Gate rule (unchanged from Phase 1):** the gated `ctest` invocation in
`docs/building-macos.md` must stay green — currently 35 passing — with no new failures and
no widening of the 6-test exclusion regex. New tests add to that count.

Plugin validation: build AU + VST3, run `pluginval` at strictness 5, and confirm CPU in a
host matches the projected 44% of a core worst case at 44.1 kHz / 512-sample blocks.

## Risks

| Risk | Contingency |
|---|---|
| `Synthesizer`'s lock-free path is harder to separate than it looks (state shared with the threaded path) | fall back to giving the plugin its own `Synthesizer` subclass, or a copy of the render loop, rather than mutating the shared one |
| Sub-block splitting interacts badly with `Simulator::startFrame` at very small `n` (a 1-sample sub-block may round to 0 physics steps) | enforce a minimum sub-block length, accumulating MIDI events that fall inside it; quantize MIDI to that grid |
| JUCE `FetchContent` is a large download and slows a cold configure | cache via `FETCHCONTENT_BASE_DIR`; document an offline `JUCE_DIR` override |
| Measured CPU in a real host exceeds the CLI projection (host overhead, denormals, different block sizes) | the safety valve already degrades gracefully; if insufficient, revisit the decoupled sim-thread + ring-buffer option that was considered and rejected for this phase |
| `startFrame`'s ±10% latency servo oscillates or starves at small block sizes, since it was tuned for the app's ~16 ms frames | set `setTargetSynthesizerLatency` from the host block size in `prepareToPlay`; if it still oscillates, bypass the servo for the plugin path by computing the step count directly and holding the input FIFO depth with `SynthTap` instead |
| AGC (`LevelingFilter`, target 30 000) behaves differently when notes gate on and off, pumping between silence and notes | AGC is inside the preserved audio path, so character matches Phase 1; if pumping appears, freeze the leveler's peak estimate while output is gated |

## Explicitly still deferred

Polyphony (>1 sim instance); uneven-firing pitch-mapping modes; note-above-cap policy as a
choice (clamp remains hardcoded); dyno-stiffness "character" blend; the gauge-cluster UI and
`AudioParameters` mixer knobs (all Phase 3); replacing `rand()` in the per-sample DSP;
FFT partitioned convolution (rejected on merit above, not merely postponed).
