# Building on macOS (headless / portable core)

This covers building the simulation core, tests, script interpreter, and the
headless `engine-sim-cli` tool on macOS. It does **not** cover the
delta-studio desktop app (`engine-sim-app`), which remains Windows-only —
that target is guarded behind `BUILD_APP` and stays `OFF` by default on
non-Windows platforms.

## Prerequisites

```bash
brew install cmake flex bison boost
```

`boost` is required because `dependencies/submodules/piranha/CMakeLists.txt`
hard-requires `find_package(Boost 1.40 COMPONENTS filesystem REQUIRED)` when
`PIRANHA_ENABLED=ON`; it's easy to miss since the top-level `CMakeLists.txt`
doesn't mention it.

## 1. Initialize submodules

Only these three submodules are needed for the portable core + CLI.
`delta-studio` is deliberately **not** initialized — it's the Windows app
layer and isn't needed for anything covered by this document.

```bash
git submodule update --init dependencies/submodules/simple-2d-constraint-solver \
    dependencies/submodules/csv-io dependencies/submodules/piranha
```

The piranha Boost compatibility patch is applied automatically at CMake configure time
(see `dependencies/submodules/CMakeLists.txt`), including after any `git submodule update`
that resets the submodule's working tree. `dependencies/patches/README.md` explains why the
patch exists.

## 2. Configure

```bash
cmake -B build-release -DCMAKE_BUILD_TYPE=Release -DBUILD_APP=OFF -DPIRANHA_ENABLED=ON \
    -DDISCORD_ENABLED=OFF -DDTV=OFF \
    -DBISON_EXECUTABLE="$(brew --prefix bison)/bin/bison" \
    -DFLEX_EXECUTABLE="$(brew --prefix flex)/bin/flex"
```

The explicit `BISON_EXECUTABLE`/`FLEX_EXECUTABLE` overrides are required
because Homebrew's flex/bison are keg-only and not on `PATH` by default; CMake
would otherwise pick up the outdated flex/bison that ship with macOS.
`CMAKE_BUILD_TYPE=Release` matters beyond optimization: it defines `NDEBUG`,
which is load-bearing for the test gate below (see "Debug build gate").

## 3. Build

```bash
cmake --build build-release --target engine-sim engine-sim-test engine-sim-script-interpreter engine-sim-cli -j
```

## Known-failing test baseline (pre-existing upstream defects)

Running the full `ctest` suite unfiltered on macOS shows **6 of 96 tests
failing** (the suite has grown from the original 27 as Phase 2 work added
tests; the 6 pre-existing failures are unchanged). All 6 are pre-existing
upstream bugs, unrelated to macOS portability or any change in this branch —
they were never caught before because this repo's only CI (`.github/workflows/cmake.yml`) runs on
`windows-latest` in a `Release`/`NDEBUG` build and only *builds*; it has no
`ctest` step, so this test suite has apparently never been executed to
completion by anyone in an automated way.

| Test | Root cause (one line) |
|---|---|
| `GasSystemTests.PressureEquilibriumMaxFlow` | `pressureEquilibriumMaxFlow()` denominator uses the calling object's own `kineticEnergyPerMol()` for both terms where its own doc comment derives it should use the *other* system's — contradicts its own derivation |
| `GasSystemTests.PressureEquilibriumMaxFlowInfinite` | same root cause as above (same function) |
| `GasSystemTests.PressureEquilibriumMaxFlowInfiniteOverpressure` | same root cause as above (same function) |
| `FunctionTests.FunctionGaussianTest` | `Function::sampleGaussian()` numeric interpolation returns values far outside the test's own tolerance |
| `SynthesizerTests.SynthesizerSystemTestSingleThread` | genuine pre-existing off-by-one in the *test itself* (not the production code): `inputSamples = 64` drives exactly 64 samples through the synthesizer, but `outputSamples = 63` and the output buffer is allocated with only 63 elements; the final drain call becomes `readAudioOutput(outputSamples - totalSamples, ...)` = `readAudioOutput(-1, ...)`, an out-of-bounds call that aborts with a bus error |
| `SynthesizerTests.SynthesizerSystemTest` | genuine numeric mismatch (multi-sample-block variant): `output[i]` is `0` where `std::min(32767, (i - 16) * 10 * 8)` is expected — unrelated to the single-thread test's off-by-one, and not the same root cause |

(An earlier version of this table attributed both failures to a null-pointer
write in `ConvolutionFilter::f()`. That defect was real and was fixed during
Phase 2 work — `ConvolutionFilter` now guards zero-tap and uninitialized
filters — but fixing it did not make either `SynthesizerTests` failure above
disappear; they fail for the two independent reasons documented now.)

Gated invocation — excludes exactly these 6, everything else must pass:

```bash
ctest --test-dir build-release -E '^(GasSystemTests\.PressureEquilibriumMaxFlow|GasSystemTests\.PressureEquilibriumMaxFlowInfinite|GasSystemTests\.PressureEquilibriumMaxFlowInfiniteOverpressure|FunctionTests\.FunctionGaussianTest|SynthesizerTests\.SynthesizerSystemTestSingleThread|SynthesizerTests\.SynthesizerSystemTest)$' --output-on-failure
```

**Gate rule:** the gated run must be green (90 tests currently passing) and
no new failures may be added beyond the 6 listed above. If a change makes
the gated run go red, or makes the excluded 6 fail differently (e.g. a crash
instead of a numeric mismatch), treat that as a regression to investigate —
do not silently widen the exclusion regex.

### Debug build gate (required second run)

The Release run above is necessary but not sufficient. `build-release` is
configured `CMAKE_BUILD_TYPE=Release`, which defines `NDEBUG`, which compiles
every `assert()` call to nothing. Several tests — most notably everything in
`test/simulator_teardown_tests.cpp` — have no other failure signal: they call
a teardown path and rely entirely on an `assert()` inside destructors like
`~Simulator()` to detect a regression. Against the Release gate, reverting
one of those teardown fixes still shows `5/5 PASSED` — the regression is
completely invisible to the gate that is supposed to catch it. Any change
verified only against `build-release` can silently reintroduce an
assert-guarded bug and the gate will say nothing.

The gate contract therefore requires a second run against a Debug
configuration of the *same* gated `ctest` invocation:

```bash
cmake -B build-debug -DCMAKE_BUILD_TYPE=Debug -DBUILD_APP=OFF -DPIRANHA_ENABLED=ON \
    -DDISCORD_ENABLED=OFF -DDTV=OFF \
    -DBISON_EXECUTABLE="$(brew --prefix bison)/bin/bison" \
    -DFLEX_EXECUTABLE="$(brew --prefix flex)/bin/flex"
cmake --build build-debug --target engine-sim engine-sim-test engine-sim-script-interpreter engine-sim-cli -j
ctest --test-dir build-debug -E '^(GasSystemTests\.PressureEquilibriumMaxFlow|GasSystemTests\.PressureEquilibriumMaxFlowInfinite|GasSystemTests\.PressureEquilibriumMaxFlowInfiniteOverpressure|FunctionTests\.FunctionGaussianTest|SynthesizerTests\.SynthesizerSystemTestSingleThread|SynthesizerTests\.SynthesizerSystemTest)$' --output-on-failure
```

**Actual result as of this writing: 89/90 pass.** The one failure is real and
is documented here rather than hidden:

```
SimulatorTeardownTests.GenericSystemTypeTearsDownToo — Subprocess aborted
Assertion failed: (m_matrix == nullptr), function ~Matrix, file matrix.cpp, line 23.
```

Root cause: `atg_scs::GenericRigidBodySystem::~GenericRigidBodySystem()`
(vendored in `dependencies/submodules/simple-2d-constraint-solver`, untouched
by this branch) is an empty destructor — unlike its sibling
`OptimizedNsvRigidBodySystem::~OptimizedNsvRigidBodySystem()`, which
correctly calls `.destroy()` on every `Matrix` it owns, `GenericRigidBodySystem`
never calls `.destroy()` on any of the ~14 `Matrix` members in its `m_iv`
struct, nor does it free its `m_sleSolver`/`m_odeSolver` pointers. In Release
this is an invisible leak (it is one instance of the "pre-existing core leaks"
noted below); in Debug, `~Matrix()`'s own `assert(m_matrix == nullptr)` catches
it and aborts the process. This path is only reachable via
`Simulator::Parameters::systemType == SystemType::Generic`, which is not the
default (`NsvOptimized` is) and is not used by the CLI or the plugin, so it
does not affect the shipped product — but it is a second, independent,
naturally-occurring demonstration of exactly why this Debug run is part of
the gate: it caught a real defect that the Release run structurally cannot
see. This one failure is the current known Debug baseline, tracked the same
way the Release table above tracks its own baseline; any *additional* Debug
failure is a regression to investigate.

## Running the headless CLI

Must be run from the repository root (the Piranha compiler resolves `es/`
includes and impulse-response WAV paths relative to CWD/script location):

```bash
./build-release/engine-sim-cli assets/main.mr "45:1.5,50:1.0,54:1.0,57:1.5,-:0.5,45:2.0" out.wav
```

On this machine, the bundled `atg-video-2` engines render at roughly 2.0–2.3x
realtime in a Release build (Apple Silicon); see the Phase 2 plan's
convolution work for why this is now bound by a vectorizable dot product
rather than FFT partitioning.

## Building the JUCE plugin

The plugin is opt-in (`BUILD_PLUGIN` defaults `OFF`) and pulls JUCE **8.0.15**
via CMake `FetchContent`, so the first configure downloads several hundred
megabytes and takes a few minutes. `BUILD_PLUGIN=ON` requires
`PIRANHA_ENABLED=ON` — the plugin's only patch mechanism is `.mr` script
compilation, so a plugin built without the script interpreter could never
load an engine; CMake fails configure with an explanatory `FATAL_ERROR`
rather than build something useless.

```bash
cmake -B build-plugin -DCMAKE_BUILD_TYPE=Release -DBUILD_PLUGIN=ON \
    -DBUILD_APP=OFF -DPIRANHA_ENABLED=ON -DDISCORD_ENABLED=OFF -DDTV=OFF \
    -DBISON_EXECUTABLE="$(brew --prefix bison)/bin/bison" \
    -DFLEX_EXECUTABLE="$(brew --prefix flex)/bin/flex"
cmake --build build-plugin --target EngineSimVST_AU EngineSimVST_VST3 EngineSimVST_Standalone -j
```

To share one JUCE clone across build directories, pass
`-DFETCHCONTENT_BASE_DIR=$HOME/.cache/juce-fetch`. To build offline against a local JUCE,
pass `-DJUCE_DIR=/path/to/JUCE` instead.

`COPY_PLUGIN_AFTER_BUILD` installs the AU and VST3 into `~/Library/Audio/Plug-Ins/`.

### Validating

```bash
pluginval --strictness-level 5 --validate-in-process \
    --validate "$(find build-plugin -name '*.vst3' -maxdepth 6 | head -1)"
```

Result (re-run for this task): every test section completed, final line
`SUCCESS`, exit code 0. This run — like every pluginval run to date — exercises
the plugin with **no `.mr` script loaded**, since pluginval provides no host
state carrying a script path; it validates parameter automation, state
save/restore plumbing, and bus layout, not the loaded-patch or hot-reload code
paths (see "Known limitations").

### Using it

The `.mr` script is the patch. The plugin has no file chooser yet (that is Phase 3), so the
path is set by the host session state. The asset root defaults to the nearest ancestor
directory of the script that contains `es/` — for a script under `assets/engines/...` in this
repo, that is the repository root.

The engine starts and idles as soon as a patch loads, so the first note is instantly
responsive. Notes map to firing frequency: `rpm = noteFrequency * 120 / cylinderCount`, capped
at the Rev Limit parameter, which defaults to the loaded engine's own `rev_limit`.

### CPU

No live DAW host was available in the environment that built this plugin, so
host-meter CPU at a given buffer size has not actually been measured; the
figures below are carried over from an earlier task's console harness, which
drove the real `EngineSimAudioProcessor` end-to-end (not a live host) and
measured wall-clock render time against audio duration:

- Idle (patch loaded, no note held): ~33% of one core.
- Held note: ~25% of one core.

Measured for the Subaru EJ25 (4-cylinder) at 44.1 kHz, against the design's
~44% one-core projection for a heavier engine — comfortably under budget on
the engine actually measured, but **not confirmed on a real audio thread
under real driver/OS scheduling**, and not confirmed at all for a heavier
engine (V8/V12) that would exercise the safety valve harder. Convolution cost
is folded into the figures above; it accounts for roughly 1–10% of a core
depending on impulse-response length and exhaust count. If a block overruns,
the plugin lowers its simulation frequency rather than dropping audio, which
is designed to degrade timbre and pitch stability gracefully — but this path
has never actually engaged in any test run to date (see below). Polyphony is
not supported — a second engine would not fit.

### Known limitations

Recorded here rather than left implicit:

- **CPU safety valve is unverified under real overload.** `currentQualityScale()`
  has stayed at `1.0` in every test run to date; its debounce/oscillation-avoidance
  behavior under genuine sustained CPU pressure has been reviewed but never
  exercised end-to-end.
- **Hot-reloading a patch produces a measurable click.** Two independently-cranked
  `EngineVoice` instances have no phase relationship, so the incoming voice's
  first sample does not continue smoothly from the outgoing voice's last one.
  Measured single-sample discontinuity at the swap: 0.24–0.78 (waveform range
  ~±1), versus a ~0.08 maximum sample-to-sample jump in continuous idle audio.
  A short crossfade across the swap would be the natural fix; not implemented.
- **pluginval has never exercised a loaded patch** (see "Validating" above) —
  it cannot substitute for testing the actual engine-audio path.
- **No audible/interactive verification has been performed.** Every measurement
  in this document is numeric (RMS, autocorrelation pitch estimate, sample-jump
  detection), not heard, and not run on a live CoreAudio device.
- **Several pre-existing core leaks remain, not fixed in this phase:** the
  constraint-solver (`GenericRigidBodySystem`, concretely demonstrated by the
  Debug gate failure above), `JitterFilter`, and script-graph objects.
