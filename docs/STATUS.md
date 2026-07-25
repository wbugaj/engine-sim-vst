# STATUS — resume here

> **How to resume:** read this file top to bottom, then `docs/building-macos.md`
> (build commands + the two test gates). Reconcile this file against `git log`
> before acting — **git is truth, this document is a claim.** If reality
> contradicts what's written here, fix this file in the same commit as the work
> and add a line to the decisions log.

## Current state

- **Phase:** 2 complete and merged (PR #2, squash commit `8dda815`). Phase 3 not started.
- **Next task:** ⛔ **BLOCKER — add a way to load a `.mr` file from the plugin UI.**
  The plugin cannot be auditioned in a DAW without it (see below).
- **Blocked on:** nothing — the blocker is actionable work, not a decision.

### Session handoff (2026-07-25)

Phase 2 shipped a working JUCE plugin: physics runs synchronously in `processBlock`,
MIDI notes drive engine RPM via the dynamometer-hold constraint, `.mr` scripts are the
patch format. Measured 0.02% pitch error, 25–33% of one core, 66 ms note latency.

**It has never been played by a human.** Every number comes from the CLI or an offline
console harness. `pluginval` has never run with a patch loaded, and the CPU safety valve
has never engaged. The first real DAW session is the actual acceptance test — and it is
blocked until the item below is done.

**First action for the next session:** fix the load-a-patch blocker, then play it in
Ableton Live 12 Lite or GarageBand (both AU and VST3 install to
`~/Library/Audio/Plug-Ins/` automatically via `COPY_PLUGIN_AFTER_BUILD`) using
`assets/main.mr`, and report how it feels.

## ⛔ Blocker: no way to load a patch

`createEditor()` returns a `juce::GenericAudioProcessorEditor`, which renders only the
five automatable parameters. The `.mr` path is deliberately **state**, not a parameter,
so it does not appear there. `loadScript()` is only reachable from `prepareToPlay`
(re-loading an already-set path) and `setStateInformation` (restoring a saved session).

Nothing can set that state the first time. Load the plugin today and you get silence
with no recourse.

This was a planning miss: "file chooser" was deferred to Phase 3 alongside the gauge
cluster, without noticing it is the *only* entry point for a patch. Task 14 used a
temporary hard-coded path to verify audio and deleted it before committing — correct for
shipping, but it leaves no door in.

**Fix:** a "Load Engine…" button, a label showing the current patch, and the load
error / loading state. The machinery exists — `loadScript()`, `currentScript()`,
`loadError()`, `isLoading()`. Message-thread only; must not touch the audio-thread
contracts listed below. Treat this as the **first increment of the Phase 3 editor**, not
a throwaway patch — you replace `GenericAudioProcessorEditor` in Phase 3 anyway, and
starting from "an editor that can load a patch" gives you something playable to iterate
the gauge cluster against.

## Phase progress

| Phase | State | Notes |
| --- | --- | --- |
| 1 — portable core + headless PoC | ✅ done | PR #1, `f08c78f`. macOS build, Piranha interpreter, `engine-sim-cli` |
| 2 — JUCE plugin | ✅ done | PR #2, `8dda815`. 30 commits, +7,644/−86 |
| 3 — plugin UI | ☐ not started | Blocked in practice by the patch-loading item above |

### Phase 3 scope (from the Phase 1 roadmap)

JUCE reimplementation of the gauge-cluster aesthetic: tach with redline arc, throttle
display, output-waveform oscilloscope, mixer knobs mapping to
`Synthesizer::AudioParameters`. Engine cutaway view is optional and last.

Also deferred into Phase 3 from the Phase 2 design: a dyno-stiffness **"character"**
control blending toward `Governor` throttle tracking — the authentic-inertia option that
was deferred in favour of the slew-limited glide, because relaxing the dyno constraint
degrades pitch accuracy.

## Verified measurements (Phase 2)

| Measure | Result | Source |
| --- | --- | --- |
| Pitch accuracy, MIDI 45 on 4-cyl | 109.975 Hz vs 110.0 expected — 0.02% error | offline harness, autocorrelation |
| CPU, Subaru EJ25 @ 44.1 kHz | 25–33% of one core (design projected ~44%) | offline harness |
| Note-on latency | 132.9 ms → **66.1 ms** after `setTargetSynthesizerLatency` | offline harness |
| Ferrari F136 CLI render | 1.18× → **2.17× realtime** | `engine-sim-cli`, Release |
| Gated `ctest` Release | **91/91** | `build-release` |
| Gated `ctest` Debug | **90/91** (one known vendored failure) | `build-debug` |
| `pluginval` strictness 5 | SUCCESS, AU + VST3 | no patch loaded |

**Read the caveat with the numbers:** the CLI uses a *different* render loop
(blocking `renderAudio`/`readAudioOutput`) than the plugin (`renderAudioSync` +
`SynthTap`), so the realtime multiples above do **not** validate the plugin's audio
path. That gap is exactly how ~100 ms of note latency survived every per-task review.

## Audio-thread contracts — do not break these

Each was a real defect found and fixed at cost. Anything reachable from `processBlock`
must not allocate, lock, do file I/O, or call `apvts.getRawParameterValue` (a string
lookup — use the cached `m_*` pointers).

1. **`~EngineVoice` must never run on the audio thread.** It takes the process-wide
   `es_script::Compiler::compileMutex()` — which a background load can hold for ~1 s —
   and frees megabytes. Retire voices via `EngineLoader::retireVoice()`; never
   `unique_ptr` assignment in `processBlock`.
2. **The CPU safety valve scales simulation *frequency*, never `dt`.** `startFrame`
   computes `steps = round(dt × simulationSpeed / timestep)`, so shrinking `dt` would
   slow simulated time and drop the pitch.
3. **`setValueNotifyingHost` is not RT-safe** — it takes a lock and calls listeners
   synchronously. Store an atomic on the audio thread; apply on the message-thread timer.
4. **`renderAudioSync` renders once per input block.** `RingBuffer::read()` does not
   advance `m_start` — only `endInputBlock()` does. The `m_inputSamplesRead` guard stops
   a second call re-rendering the same window into duplicated audio.
5. **Audio rate must be set before `loadSimulation()`**, which builds the `Synthesizer`.
   Use the four-argument `Engine::createSimulator(v, t, rate, bufSize)`; the two-argument
   form delegates with 44100 defaults for the CLI and Windows app. A
   `m_synthesizerInitialized` assert now guards late calls.
6. **`setAudioBufferSize` is an internal ring capacity, not a host block size.**
   `Synthesizer::renderAudio()` hardcodes a ~2000-sample fill target and
   `RingBuffer::write()` has no overflow guard.

## Open items (parked, none load-bearing)

| # | Item | Note |
| --- | --- | --- |
| 1 | `SynthTap::m_starvedSamples` is a plain `int` | Its accessor is documented for cross-thread UI reads. **Make it `std::atomic<int>` before Phase 3 binds a UI to it** — convention already followed by `m_leakedRetireCount` and `m_qualityScale`. Directly in Phase 3's path. |
| 2 | Starvation measured only at 512-sample blocks | 64/128 untested. |
| 3 | Compile phase has no cancellation point | A slow or mutex-contended compile can hit the 5 s `stopThread` timeout and be `pthread_cancel`'d while holding `compileMutex`, wedging all future loads in the host process. Recommended fix: raise the timeout to ~30 s — a slow teardown beats an unrecoverable killed thread. |
| 4 | Reload click | Single-sample discontinuity, 0.24–0.78 vs ~0.08 idle baseline. Fix is a short crossfade across the voice swap; belongs with a hot-swap UI. |
| 5 | `~EngineVoice` takes the process-wide `compileMutex` | Retiring a voice can stall the DAW message thread on another plugin instance's compile. Narrowing that mutex to the compile/execute window is the highest-value structural cleanup available. |
| 6 | CPU safety valve never engaged | Try `assets/engines/atg-video-2/08_ferrari_f136_v8.mr` at a small buffer to make it fire. |
| 7 | Pre-existing core leaks | Constraint-solver `SleSolver`, `PistonEngineSimulator::m_crankshaftLinks`, `JitterFilter` buffer, script-graph objects. Newly *visible* because the larger engine-graph leak was fixed. |
| 8 | Held notes and pitch bend are lost across a hot reload | The incoming voice's `RevController` starts with no notes. |
| 9 | `applyControls` is triplicated | `tools/headless/main.cpp`, `plugin/source/PluginProcessor.cpp`, `plugin/source/EngineVoice.cpp` — and has already diverged (`targetRpm()` in the CLI vs `glidedRpm()` in the other two). |

## Decisions log

Append-only. Records decisions so no session re-litigates them.

| Date | Decision | Why |
| --- | --- | --- |
| 2026-07-25 | **FFT partitioned convolution rejected on measurement, not deferred** | The naive 10,000-tap loop was slow *only* because a single floating-point accumulator blocked auto-vectorization. Eight independent accumulators gave 5.19× in portable C++ — no dependency, no platform `#ifdef`, and no added latency. Partitioned FFT would have forced the per-sample DSP chain to become block-based *and* added latency, to beat a dot product costing 2–10% of a core. |
| 2026-07-25 | Physics runs synchronously in `processBlock`, with a sample-rate safety valve | Lowest latency and simplest data flow. Physics measured ~34% of a core and flat across engines. Rejected: a decoupled sim thread + ring buffer (adds a buffer of latency). |
| 2026-07-25 | Plugin lives in this repo under `plugin/`, JUCE via `FetchContent` | One repo, one build; core changes (sample rate, float output, convolution) all touch `src/`. Rejected: a separate repo consuming this one. |
| 2026-07-25 | Glide slew-limits the dyno **target** RPM rather than relaxing the constraint | The dyno hold is what produces the 0.00% pitch error; keeping it stiff keeps steady-state pitch exact while glide controls portamento speed. The stiffness blend is deferred to Phase 3 as a "character" control. |
| 2026-07-25 | Engine runs from patch load; output gated to silence by note state | Every note is instantly responsive (cranking is paid on the loader thread). Rejected: an always-audible idle — awkward in a mix. Implementation initially shipped the rejected behaviour; corrected in the final review with an 8 ms fade gate. |
| 2026-07-25 | Fix the `Simulator` teardown bug rather than inherit Phase 1's leak workaround | `PistonEngineSimulator::destroy()` frees `m_system` but never chained to `Simulator::destroy()`, so the `Synthesizer` never got destroyed. A plugin reloading patches all session cannot absorb that. `leaks` dropped 238 KB → 99 KB per 5 reloads. |
| 2026-07-25 | A **Debug** `ctest` run is part of the gate contract | Release defines `NDEBUG`, so `assert()` compiles out and assert-based tests pass even when the code under test is broken — reverting a teardown fix still showed 5/5. The Debug gate caught a real vendored `GenericRigidBodySystem` bug on its first run. |
| 2026-07-25 | `BUILD_PLUGIN=ON` requires `PIRANHA_ENABLED=ON`, enforced with `FATAL_ERROR` | `.mr` compilation *is* the patch mechanism; a plugin built without it would compile and then be unable to load any engine. Failing loudly beats degrading silently. |
| 2026-07-25 | Polyphony stays deferred | Physics is ~34% of a core *per voice* and irreducible; a second voice would not fit alongside other plugins. |

## Environment

The Phase 2 worktree has been removed and its branch deleted (the work is in `master` as
squash commit `8dda815`; the unsquashed 30-commit history is restorable from PR #2's page
on GitHub if ever needed).

**JUCE is cached locally at `dependencies/juce`** — a clean git checkout pinned at tag
`8.0.15`, ~190 MB, gitignored. Build against it with `-DJUCE_DIR` so nothing re-fetches
it over the network:

```bash
cmake -B build-plugin -DCMAKE_BUILD_TYPE=Release -DBUILD_PLUGIN=ON \
    -DJUCE_DIR="$(pwd)/dependencies/juce" \
    -DBUILD_APP=OFF -DPIRANHA_ENABLED=ON -DDISCORD_ENABLED=OFF -DDTV=OFF \
    -DBISON_EXECUTABLE="$(brew --prefix bison)/bin/bison" \
    -DFLEX_EXECUTABLE="$(brew --prefix flex)/bin/flex"
cmake --build build-plugin --target EngineSimVST_AU EngineSimVST_VST3 EngineSimVST_Standalone -j
```

Omit `-DJUCE_DIR` and CMake falls back to `FetchContent` at tag 8.0.15 — correct, just
slower on a cold configure. Verified: configuring with `-DJUCE_DIR` completes clean and
pulls nothing from the network.

Submodules are initialized in the main checkout, and the piranha Boost patch applies
automatically at configure time (Phase 2, Task 1) — no manual `git apply` step.

## Process notes for the next session

The Phase 2 execution used `superpowers:brainstorming` → `writing-plans` →
`subagent-driven-development` (fresh implementer per task, spec+quality review after
each, fix loops with a 5-round cap). That worked: per-task review caught **three
Criticals and several Importants that were defects in the plan itself**, including a
`SynthTap` double-render that duplicated audio and a sample-rate ordering bug that made
an entire task's feature inert.

Two process lessons worth carrying:

1. **Tests must be seen to fail.** Three tests written into the plan could not have
   failed even with their feature deleted. Every fix round now requires breaking the
   feature, watching the test fail, and reverting. That is what caught the duplication.
2. **The execution ledger was gitignored** (`.superpowers/sdd/…/progress.md`), so it
   died with the worktree — which is why this file exists. Keep durable project state
   *committed*, and update it in the same commit as the work it describes.

## Session log

| Date | Session did |
| --- | --- |
| 2026-07-25 | Phase 1: portable macOS core + `engine-sim-cli` headless PoC. PR #1. |
| 2026-07-25 | Phase 2: feasibility gate, design, 15-task plan, subagent execution, final review + fix wave. PR #2. |
