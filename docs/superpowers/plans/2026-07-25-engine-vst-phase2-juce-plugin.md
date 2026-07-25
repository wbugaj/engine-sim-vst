# Engine-Sim VST — Phase 2: JUCE Plugin Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Turn the Phase 1 headless PoC into a playable JUCE instrument plugin — a mono/legato engine-sound instrument whose pitch is the engine's firing frequency, driven by MIDI, with `.mr` engine scripts as the patch format and physics running synchronously inside `processBlock`.

**Architecture:** The `engine-sim` static library stays zero-dependency C++17 and gains small additive changes (vectorized convolution, float output, a lock-free render path, host sample rate). A new `plugin/` target consumes it and fetches JUCE via CMake. `RevController` in the existing `engine-sim-headless` library becomes the plugin voice; `engine-sim-cli` stays the fast test harness so every core change is verified without a host.

**Tech Stack:** C++17, CMake ≥3.10, googletest (already via FetchContent), JUCE 7 (via FetchContent), submodules `simple-2d-constraint-solver` + `csv-io` + `piranha`. No delta-studio.

**Design spec:** `docs/superpowers/specs/2026-07-25-engine-vst-phase2-juce-plugin-design.md` — read it before starting. It contains the feasibility measurements that justify these choices.

## Global Constraints

- C++17 (`set(CMAKE_CXX_STANDARD 17)` already in root `CMakeLists.txt` — do not change).
- The `engine-sim` core library must remain **dependency-free**: no JUCE, no Accelerate, no platform `#ifdef`. JUCE may only be referenced from `plugin/`.
- The Windows app build must remain intact. Every new target is guarded by an option defaulting `OFF` on non-Windows; `BUILD_APP` semantics are unchanged.
- The existing `int16_t` audio path must stay behaviorally identical. `engine-sim-cli` output before and after every core change must match within tolerance (see Task 2 Step 7).
- **Gate rule:** the gated `ctest` invocation from `docs/building-macos.md` must stay green with no new failures and no widening of the 6-test exclusion regex. Baseline is 35 passing; new tests add to that count. The regex may only be *narrowed* (Task 2 may legitimately narrow it — see that task).
- All commands are macOS (Apple clang, Homebrew). Release configure line:
  ```bash
  cmake -B build-release -DCMAKE_BUILD_TYPE=Release \
      -DBUILD_APP=OFF -DPIRANHA_ENABLED=ON -DDISCORD_ENABLED=OFF -DDTV=OFF \
      -DBISON_EXECUTABLE="$(brew --prefix bison)/bin/bison" \
      -DFLEX_EXECUTABLE="$(brew --prefix flex)/bin/flex"
  ```
- Convolution and float-audio tests use **tolerances, never bit-exactness**: reordered floating-point accumulation differs from a serial sum by ~1.7e-4 to 4.3e-4 relative.
- `engine-sim-cli` must be run from the repository root (Piranha resolves `es/` relative to CWD until Task 7).
- Commit after every task with a conventional-commit message.

## File Structure

| File | Status | Responsibility |
|---|---|---|
| `CMakeLists.txt` | Modify | piranha patch automation; `BUILD_PLUGIN` option; new test files |
| `include/convolution_filter.h`, `src/convolution_filter.cpp` | Modify | contiguous double-buffered shift register + 8 independent accumulators |
| `include/synthesizer.h`, `src/synthesizer.cpp` | Modify | `renderAudioFloat`, non-blocking `renderAudioSync`, `readAudioOutputFloat` |
| `include/simulator.h`, `src/simulator.cpp` | Modify | audio sample rate from a setter; free the synthesizer and dyno samples on teardown |
| `src/piston_engine_simulator.cpp` | Modify | chain `destroy()` to `Simulator::destroy()` so the synthesizer is freed |
| `test/simulator_teardown_tests.cpp` | Create | release-then-delete is safe, idempotent, leak-free |
| `tools/headless/wav_io.h`, `.cpp` | Modify | `WAVE_FORMAT_EXTENSIBLE`; deinterleave multi-channel to channel 0 |
| `tools/headless/rev_controller.h`, `.cpp` | Modify | glide slew, velocity→throttle, pitch bend, parameterized rev limit, always-running mode |
| `scripting/include/compiler.h`, `scripting/src/compiler.cpp` | Modify | configurable asset root + error-log path; reset the `s_output` singleton; serialize compilation |
| `plugin/CMakeLists.txt` | Create | FetchContent JUCE, `juce_add_plugin`, link `engine-sim` |
| `plugin/source/Parameters.h` | Create | parameter IDs, ranges, defaults in one place |
| `tools/headless/synth_tap.{h,cpp}` | Create | lock-free exact-N float drain of `Synthesizer` — lives in `engine-sim-headless`, not `plugin/`, so it needs no JUCE and `engine-sim-test` can test it |
| `plugin/source/EngineVoice.{h,cpp}` | Create | owns Engine+Simulator+SynthTap; applies controls; renders float |
| `plugin/source/EngineLoader.{h,cpp}` | Create | off-thread compile + crank to idle + atomic publish |
| `plugin/source/PluginProcessor.{h,cpp}` | Create | `juce::AudioProcessor`: parameters, `processBlock`, state I/O |
| `test/convolution_filter_tests.cpp` | Create | vectorized filter vs reference dot product |
| `test/synthesizer_float_tests.cpp` | Create | float/int16 parity, no NaN/denormal |
| `test/synth_tap_tests.cpp` | Create | exact-N delivery across frame jitter |
| `test/wav_io_tests.cpp` | Modify | extensible format, multi-channel deinterleave |
| `test/rev_controller_tests.cpp` | Modify | glide, velocity, bend, parameterized limit |
| `docs/building-macos.md` | Modify | drop the manual patch step; add plugin build + pluginval |

## Task sequence and dependencies

Fifteen tasks. **Tasks 1–9** touch only the core, CLI and tests, and are fully verifiable with
`ctest` + `engine-sim-cli` — no JUCE needed. **Tasks 10–15** build the plugin and depend on 1–9.

Execute strictly in numerical order. Several tasks are *logically* independent, but Tasks 2, 3,
5, 6, 7, 9 all edit `CMakeLists.txt` and Tasks 11–14 all extend `PluginProcessor`, so concurrent
implementers would conflict. The ordering constraints that genuinely matter:

- Task 1 first: a clean configure unblocks everything else.
- Task 5 consumes `renderAudioFloat` and `Int16Scale`, so it needs Tasks 3 and 4.
- Task 9 must precede Task 11, whose `~EngineVoice()` deletes the simulator.
- Task 15 is last.

Each of Tasks 2–9 ends by re-rendering the same CLI sequence and comparing against the previous
task's output, so a core regression is caught by the task that caused it rather than at the end.
The reference render is created in Task 2 Step 1 as `/tmp/conv-before.wav`, and every later task
compares against `/tmp/conv-after.wav`.

---

### Task 1: Automate the piranha Boost patch at configure time

Removes the manual patch step that `docs/building-macos.md` currently requires after every
`git submodule update`. Follows the existing convention in
`dependencies/submodules/CMakeLists.txt`: fix vendored submodules from CMake with a comment
explaining why, never by committing edits into the pinned submodule.

**Files:**
- Modify: `dependencies/submodules/CMakeLists.txt` (inside the existing `if (PIRANHA_ENABLED)` block, before `add_subdirectory(piranha)`)
- Modify: `docs/building-macos.md` (delete the manual "2. Apply the piranha/Boost compatibility patch" section, renumber the following sections)

**Interfaces:**
- Consumes: nothing.
- Produces: a clean `cmake -B <dir>` configure that needs no manual `git apply`. All later tasks assume a fresh configure works without it.

- [ ] **Step 1: Prove the current state needs the patch**

Reset the submodule to unpatched, then confirm configure fails:

```bash
git -C dependencies/submodules/piranha checkout -- src/path.cpp
rm -rf /tmp/es-patch-check
cmake -B /tmp/es-patch-check -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_APP=OFF -DPIRANHA_ENABLED=ON -DDISCORD_ENABLED=OFF -DDTV=OFF \
    -DBISON_EXECUTABLE="$(brew --prefix bison)/bin/bison" \
    -DFLEX_EXECUTABLE="$(brew --prefix flex)/bin/flex" > /dev/null 2>&1
cmake --build /tmp/es-patch-check --target piranha -j 2>&1 | grep -c "is_complete"
```

Expected: a non-zero count — `src/path.cpp` calls `is_complete()`, which modern Boost removed.

- [ ] **Step 2: Add the idempotent patch-apply step to CMake**

In `dependencies/submodules/CMakeLists.txt`, inside `if (PIRANHA_ENABLED)`, **above**
`add_subdirectory(piranha)`:

```cmake
    # piranha (vendored submodule, pinned commit) calls
    # boost::filesystem::path::is_complete() in src/path.cpp, which Boost
    # removed in 1.71 (2019); Homebrew ships a much newer Boost. The fix lives
    # in dependencies/patches/ rather than in the submodule's history because
    # the submodule pin is deliberately not bumped -- which means it has to be
    # re-applied after every `git submodule update` that resets the working
    # tree. Doing it here makes a fresh configure self-sufficient.
    #
    # `git apply --reverse --check` succeeding means the patch is ALREADY
    # applied, so this is a no-op on repeat configures. It also no-ops on
    # Boost < 1.71, where the unpatched source is correct and `--check` on the
    # forward direction still succeeds -- applying it there is harmless because
    # is_absolute() exists in both.
    find_package(Git QUIET)
    if (GIT_FOUND)
        set(ES_PIRANHA_PATCH
            "${CMAKE_SOURCE_DIR}/dependencies/patches/piranha-boost-modern.patch")
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" apply --reverse --check "${ES_PIRANHA_PATCH}"
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/piranha"
            RESULT_VARIABLE ES_PIRANHA_PATCH_ALREADY_APPLIED
            OUTPUT_QUIET ERROR_QUIET)
        if (NOT ES_PIRANHA_PATCH_ALREADY_APPLIED EQUAL 0)
            execute_process(
                COMMAND "${GIT_EXECUTABLE}" apply "${ES_PIRANHA_PATCH}"
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/piranha"
                RESULT_VARIABLE ES_PIRANHA_PATCH_RESULT
                ERROR_VARIABLE ES_PIRANHA_PATCH_ERROR)
            if (NOT ES_PIRANHA_PATCH_RESULT EQUAL 0)
                message(FATAL_ERROR
                    "Failed to apply ${ES_PIRANHA_PATCH} to the piranha submodule.\n"
                    "Is the submodule initialized? Try:\n"
                    "  git submodule update --init dependencies/submodules/piranha\n"
                    "git said: ${ES_PIRANHA_PATCH_ERROR}")
            endif ()
            message(STATUS "Applied piranha Boost compatibility patch")
        endif ()
    else ()
        message(WARNING
            "git not found; cannot auto-apply the piranha Boost patch. If the "
            "build fails on boost::filesystem::path::is_complete(), apply "
            "dependencies/patches/piranha-boost-modern.patch by hand.")
    endif ()
```

- [ ] **Step 3: Verify a fresh configure now patches and builds**

```bash
git -C dependencies/submodules/piranha checkout -- src/path.cpp
rm -rf /tmp/es-patch-check
cmake -B /tmp/es-patch-check -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_APP=OFF -DPIRANHA_ENABLED=ON -DDISCORD_ENABLED=OFF -DDTV=OFF \
    -DBISON_EXECUTABLE="$(brew --prefix bison)/bin/bison" \
    -DFLEX_EXECUTABLE="$(brew --prefix flex)/bin/flex" 2>&1 | grep "piranha Boost"
cmake --build /tmp/es-patch-check --target piranha -j 2>&1 | tail -3
```

Expected: `-- Applied piranha Boost compatibility patch`, then `piranha` builds clean.

- [ ] **Step 4: Verify idempotency**

Configure a second time without resetting the submodule:

```bash
cmake -B /tmp/es-patch-check 2>&1 | grep -c "piranha Boost"
git -C dependencies/submodules/piranha diff --stat src/path.cpp
```

Expected: count `0` (no re-apply message), and the diff still shows exactly one changed file
with 1 insertion / 1 deletion — not applied twice.

- [ ] **Step 5: Update the build docs**

In `docs/building-macos.md`, delete the whole `## 2. Apply the piranha/Boost compatibility
patch` section and renumber `## 3. Configure` → `## 2. Configure` and `## 4. Build` →
`## 3. Build`. In the `## 1. Initialize submodules` section, append:

```markdown
The piranha Boost compatibility patch is applied automatically at CMake configure time
(see `dependencies/submodules/CMakeLists.txt`), including after any `git submodule update`
that resets the submodule's working tree. `dependencies/patches/README.md` explains why the
patch exists.
```

- [ ] **Step 6: Confirm the gate is unaffected and commit**

```bash
cmake --build build-release --target engine-sim engine-sim-test engine-sim-script-interpreter engine-sim-cli -j
ctest --test-dir build-release -E '^(GasSystemTests\.PressureEquilibriumMaxFlow|GasSystemTests\.PressureEquilibriumMaxFlowInfinite|GasSystemTests\.PressureEquilibriumMaxFlowInfiniteOverpressure|FunctionTests\.FunctionGaussianTest|SynthesizerTests\.SynthesizerSystemTestSingleThread|SynthesizerTests\.SynthesizerSystemTest)$' --output-on-failure | tail -3
rm -rf /tmp/es-patch-check
```

Expected: `100% tests passed out of 35`.

```bash
git add dependencies/submodules/CMakeLists.txt docs/building-macos.md
git commit -m "build: apply the piranha Boost patch automatically at configure time"
```

---

### Task 2: Vectorized convolution filter

The single biggest CPU win: 5.19× on the filter, taking the Ferrari F136 worst case from 85%
to ~44% of one core. The current loop is slow **only** because a single accumulator creates a
serial floating-point dependency chain that blocks auto-vectorization (float addition is not
associative, so the compiler may not legally reorder the reduction). Eight independent
accumulators fix it in portable C++.

Also adds two guards that matter for a plugin: a zero-tap or uninitialized filter currently
does undefined behavior (`% 0`) or a null write. That null write is the documented root cause
of two of the six excluded upstream test failures, so this task may legitimately **narrow**
the exclusion regex — see Step 8.

**Files:**
- Modify: `include/convolution_filter.h`
- Modify: `src/convolution_filter.cpp`
- Create: `test/convolution_filter_tests.cpp`
- Modify: `CMakeLists.txt` (add the new test file to the `engine-sim-test` target, after `test/rev_controller_tests.cpp`)

**Interfaces:**
- Consumes: nothing.
- Produces: `ConvolutionFilter` with unchanged public API — `void initialize(int samples)`, `float f(float sample)`, `void destroy()`, `int getSampleCount() const`, `float *getImpulseResponse()`. Callers need no changes. Task 5 relies on `f()` being safe when `initialize()` was never called.

- [ ] **Step 1: Capture a pre-change reference render for the regression check**

```bash
./build-release/engine-sim-cli assets/main.mr "45:2.0,52:2.0,57:2.0" /tmp/conv-before.wav | tail -4
```

Expected: three notes at 0.00% pitch error. Keep `/tmp/conv-before.wav`; Step 7 compares
against it.

- [ ] **Step 2: Write the failing tests**

Create `test/convolution_filter_tests.cpp`:

```cpp
#include <gtest/gtest.h>

#include "../include/convolution_filter.h"

#include <cmath>
#include <random>
#include <vector>

namespace {
    // Straightforward, obviously-correct reference: out[n] = sum_k ir[k] * in[n-k].
    // Deliberately naive -- it exists to disagree with the optimized filter if the
    // optimized one is wrong, so it must not share any of its cleverness.
    std::vector<float> referenceConvolve(
        const std::vector<float> &ir,
        const std::vector<float> &input)
    {
        std::vector<float> out(input.size(), 0.0f);
        for (size_t n = 0; n < input.size(); ++n) {
            double acc = 0.0; // double accumulation: this is the trusted answer
            for (size_t k = 0; k < ir.size() && k <= n; ++k) {
                acc += (double)ir[k] * (double)input[n - k];
            }
            out[n] = (float)acc;
        }
        return out;
    }

    std::vector<float> runFilter(
        const std::vector<float> &ir,
        const std::vector<float> &input)
    {
        ConvolutionFilter filter;
        filter.initialize((int)ir.size());
        for (size_t i = 0; i < ir.size(); ++i) {
            filter.getImpulseResponse()[i] = ir[i];
        }

        std::vector<float> out;
        out.reserve(input.size());
        for (float s : input) out.push_back(filter.f(s));

        filter.destroy();
        return out;
    }
}

TEST(ConvolutionFilterTests, IdentityImpulseResponsePassesSignalThrough) {
    // ir = [1] means out[n] == in[n].
    const std::vector<float> ir = { 1.0f };
    const std::vector<float> in = { 0.5f, -0.25f, 1.0f, 0.0f, -1.0f };

    const std::vector<float> out = runFilter(ir, in);

    ASSERT_EQ(out.size(), in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        EXPECT_NEAR(out[i], in[i], 1E-6) << "at sample " << i;
    }
}

TEST(ConvolutionFilterTests, DelayImpulseResponseShiftsSignal) {
    // ir = [0, 0, 1] delays by exactly two samples.
    const std::vector<float> ir = { 0.0f, 0.0f, 1.0f };
    const std::vector<float> in = { 1.0f, 2.0f, 3.0f, 4.0f, 5.0f };

    const std::vector<float> out = runFilter(ir, in);

    EXPECT_NEAR(out[0], 0.0f, 1E-6);
    EXPECT_NEAR(out[1], 0.0f, 1E-6);
    EXPECT_NEAR(out[2], 1.0f, 1E-6);
    EXPECT_NEAR(out[3], 2.0f, 1E-6);
    EXPECT_NEAR(out[4], 3.0f, 1E-6);
}

// Tap counts straddling the 8-wide unroll boundary: the scalar tail and the
// wrap-around bookkeeping are exactly where an off-by-one would hide.
class ConvolutionFilterTapCount : public ::testing::TestWithParam<int> {};

TEST_P(ConvolutionFilterTapCount, MatchesReferenceConvolution) {
    const int taps = GetParam();

    std::mt19937 rng(4242);
    std::uniform_real_distribution<float> dist(-1.0f, 1.0f);

    std::vector<float> ir((size_t)taps);
    for (float &v : ir) v = dist(rng) * 0.01f;

    // Longer than the IR so the shift register wraps several times.
    std::vector<float> in((size_t)taps * 3 + 5);
    for (float &v : in) v = dist(rng);

    const std::vector<float> expected = referenceConvolve(ir, in);
    const std::vector<float> actual = runFilter(ir, in);

    ASSERT_EQ(actual.size(), expected.size());

    // Tolerance, not bit-exactness: eight independent accumulators sum in a
    // different order than the reference, which is a legitimate ~1e-4 relative
    // difference (and is in fact more accurate than a serial sum).
    double peak = 0.0;
    for (float v : expected) peak = std::max(peak, (double)std::abs(v));
    const double tolerance = std::max(1E-5, peak * 1E-3);

    for (size_t i = 0; i < expected.size(); ++i) {
        EXPECT_NEAR(actual[i], expected[i], tolerance) << "at sample " << i;
    }
}

INSTANTIATE_TEST_SUITE_P(
    AroundUnrollBoundary,
    ConvolutionFilterTapCount,
    ::testing::Values(1, 2, 7, 8, 9, 15, 16, 17, 100, 1000));

TEST(ConvolutionFilterTests, LongImpulseResponseMatchesReference) {
    // The real IRs are 5636 and 10000 taps; cover that magnitude explicitly.
    const int taps = 10000;

    std::mt19937 rng(99);
    std::uniform_real_distribution<float> dist(-1.0f, 1.0f);

    std::vector<float> ir((size_t)taps);
    for (float &v : ir) v = dist(rng) * 0.01f;
    std::vector<float> in(12000);
    for (float &v : in) v = dist(rng);

    const std::vector<float> expected = referenceConvolve(ir, in);
    const std::vector<float> actual = runFilter(ir, in);

    double peak = 0.0;
    for (float v : expected) peak = std::max(peak, (double)std::abs(v));
    const double tolerance = std::max(1E-5, peak * 1E-3);

    for (size_t i = 0; i < expected.size(); ++i) {
        EXPECT_NEAR(actual[i], expected[i], tolerance) << "at sample " << i;
    }
}

TEST(ConvolutionFilterTests, UninitializedFilterIsSafe) {
    // Upstream's ConvolutionFilter::f() writes through a null m_shiftRegister
    // when initialize() was never called -- the documented root cause of two
    // excluded SynthesizerTests segfaults. A plugin must never crash the host,
    // so an unconfigured filter has to be silent, not fatal.
    ConvolutionFilter filter;
    EXPECT_EQ(filter.getSampleCount(), 0);
    EXPECT_FLOAT_EQ(filter.f(1.0f), 0.0f);
    EXPECT_FLOAT_EQ(filter.f(-1.0f), 0.0f);
}

TEST(ConvolutionFilterTests, ZeroTapFilterIsSafe) {
    // initializeImpulseResponse() computes min(10000, clippedLength), which is
    // 0 for an all-quiet IR file. The old modulo-by-sampleCount was undefined
    // behavior in that case.
    ConvolutionFilter filter;
    filter.initialize(0);
    EXPECT_FLOAT_EQ(filter.f(1.0f), 0.0f);
    filter.destroy();
}
```

- [ ] **Step 3: Register the test file and confirm the new tests fail**

In `CMakeLists.txt`, in the `add_executable(engine-sim-test ...)` list, add after
`test/rev_controller_tests.cpp`:

```cmake
    test/convolution_filter_tests.cpp
```

Then:

```bash
cmake -B build-release && cmake --build build-release --target engine-sim-test -j
ctest --test-dir build-release -R 'ConvolutionFilter' --output-on-failure 2>&1 | tail -20
```

Expected: `ConvolutionFilterTests.UninitializedFilterIsSafe` and
`ConvolutionFilterTests.ZeroTapFilterIsSafe` **crash or fail** (null write / modulo by zero).
The reference-comparison tests should pass already — the current filter is correct, just slow.
That is the point: these tests pin down correctness *before* the optimization, so they can
prove the optimization preserved it.

- [ ] **Step 4: Change the header to document the doubled shift register**

In `include/convolution_filter.h`, replace the `protected:` block and mark `destroy()`
`override` (which also silences the existing `-Winconsistent-missing-override` warning):

```cpp
        void initialize(int samples);
        virtual float f(float sample) override;
        virtual void destroy() override;

        int getSampleCount() const { return m_sampleCount; }
        float *getImpulseResponse() { return m_impulseResponse; }

    protected:
        // 2 * m_sampleCount floats. Every input sample is written twice, at
        // m_shiftOffset and m_shiftOffset + m_sampleCount, so the newest-first
        // history window is always contiguous and the dot product is one flat
        // loop with no wrap-around branch.
        float *m_shiftRegister;
        int m_shiftOffset;

        float *m_impulseResponse;
        int m_sampleCount;
```

- [ ] **Step 5: Implement the vectorized filter**

In `src/convolution_filter.cpp`, replace `initialize` and `f` (leave the constructor,
destructor, and `destroy` as they are — `destroy` already `delete[]`s both arrays and nulls
them, which is still correct):

```cpp
void ConvolutionFilter::initialize(int samples) {
    m_sampleCount = samples;
    m_shiftOffset = 0;

    if (samples <= 0) {
        // An all-quiet impulse response yields a clipped length of 0. Allocate
        // nothing and let f() short-circuit rather than doing arithmetic
        // modulo zero.
        m_shiftRegister = nullptr;
        m_impulseResponse = nullptr;
        return;
    }

    m_shiftRegister = new float[(size_t)samples * 2];
    m_impulseResponse = new float[(size_t)samples];

    memset(m_shiftRegister, 0, sizeof(float) * (size_t)samples * 2);
    memset(m_impulseResponse, 0, sizeof(float) * (size_t)samples);
}

float ConvolutionFilter::f(float sample) {
    if (m_shiftRegister == nullptr || m_sampleCount <= 0) {
        // Never configured, or configured with an empty impulse response.
        return 0.0f;
    }

    // Walk the write cursor backwards so that, reading forward from it,
    // index i is the sample from i steps ago -- which is what pairs with
    // m_impulseResponse[i]. The mirrored second half of the buffer makes that
    // forward read contiguous even across the wrap.
    if (m_shiftOffset == 0) m_shiftOffset = m_sampleCount;
    --m_shiftOffset;

    m_shiftRegister[m_shiftOffset] = sample;
    m_shiftRegister[m_shiftOffset + m_sampleCount] = sample;

    const float *__restrict s = m_shiftRegister + m_shiftOffset;
    const float *__restrict h = m_impulseResponse;

    // Eight INDEPENDENT accumulators. This is the entire optimization, and the
    // reason is subtle: floating-point addition is not associative, so with a
    // single accumulator the compiler is not allowed to reorder the reduction
    // and every iteration waits on the previous one's latency. Eight partial
    // sums break that chain and let clang emit vector FMAs. Measured 5.19x
    // versus the original loop at 10000 taps; a contiguous window alone,
    // keeping one accumulator, measured only 1.01x. Do not "simplify" this
    // back into a single accumulator.
    float a0 = 0, a1 = 0, a2 = 0, a3 = 0, a4 = 0, a5 = 0, a6 = 0, a7 = 0;

    const int unrolled = m_sampleCount & ~7;
    int i = 0;
    for (; i < unrolled; i += 8) {
        a0 += h[i + 0] * s[i + 0];
        a1 += h[i + 1] * s[i + 1];
        a2 += h[i + 2] * s[i + 2];
        a3 += h[i + 3] * s[i + 3];
        a4 += h[i + 4] * s[i + 4];
        a5 += h[i + 5] * s[i + 5];
        a6 += h[i + 6] * s[i + 6];
        a7 += h[i + 7] * s[i + 7];
    }

    float tail = 0;
    for (; i < m_sampleCount; ++i) {
        tail += h[i] * s[i];
    }

    return ((a0 + a1) + (a2 + a3)) + ((a4 + a5) + (a6 + a7)) + tail;
}
```

- [ ] **Step 6: Run the tests to verify they pass**

```bash
cmake --build build-release --target engine-sim-test -j
ctest --test-dir build-release -R 'ConvolutionFilter' --output-on-failure 2>&1 | tail -6
```

Expected: all `ConvolutionFilter*` tests PASS, including the two safety tests that failed in
Step 3.

- [ ] **Step 7: Verify the audio is unchanged and measure the speedup**

```bash
cmake --build build-release --target engine-sim-cli -j
./build-release/engine-sim-cli assets/main.mr "45:2.0,52:2.0,57:2.0" /tmp/conv-after.wav | tail -4
```

Expected: identical per-note lines to Step 1 — 0.00% pitch error on all three notes.

Compare the rendered audio (correlation, not equality — accumulation order changed):

```bash
python3 -c "
import wave, array, math
def rd(p):
    w = wave.open(p); a = array.array('h'); a.frombytes(w.readframes(w.getnframes())); return a
a, b = rd('/tmp/conv-before.wav'), rd('/tmp/conv-after.wav')
n = min(len(a), len(b))
print('samples:', len(a), len(b))
num = sum(a[i]*b[i] for i in range(n))
da = math.sqrt(sum(a[i]*a[i] for i in range(n))); db = math.sqrt(sum(b[i]*b[i] for i in range(n)))
print('correlation: %.6f' % (num/(da*db)))
peak = max(abs(a[i]-b[i]) for i in range(n))
print('peak abs diff: %d (of 32767)' % peak)
"
```

Expected: correlation > 0.999. A small peak difference is fine and expected; a correlation
below 0.99 means the filter is wrong — stop and debug rather than proceeding.

Now measure the speedup on the worst-case engine:

```bash
printf 'import "engine_sim.mr"\nimport "themes/default.mr"\nimport "engines/atg-video-2/08_ferrari_f136_v8.mr"\n\nuse_default_theme()\nmain()\n' > assets/bench_f136.mr
/usr/bin/time -p ./build-release/engine-sim-cli assets/bench_f136.mr "50:4.0,57:4.0,62:4.0" /tmp/f136.wav 2>&1 | grep -E "^wrote|^real"
rm -f assets/bench_f136.mr
```

Expected: previously 14.79 s of audio took 12.52 s wall (1.18× realtime). Now roughly
**2.2–2.5× realtime**. If it is still near 1.2×, the loop did not vectorize — check that
`CMAKE_BUILD_TYPE=Release` is actually set on `build-release` before investigating further.

- [ ] **Step 8: Check whether the two excluded segfault tests now pass**

`ConvolutionFilter::f()` no longer writes through a null pointer, which is the documented
root cause of `SynthesizerTests.SynthesizerSystemTest` and
`SynthesizerTests.SynthesizerSystemTestSingleThread`. They may now pass.

```bash
ctest --test-dir build-release -R '^SynthesizerTests\.' --output-on-failure 2>&1 | tail -15
```

- **If both now PASS:** that is a real improvement. **Narrow** the exclusion regex in
  `docs/building-macos.md` by deleting those two entries from both the table and the gated
  `ctest` command, and update the stated baseline from 35 to its new value. Note in the table
  that the fix came from this task.
- **If they still fail:** leave the regex exactly as it is. Confirm they fail with a *numeric*
  mismatch and not a crash — the gate rule forbids the excluded tests changing failure mode.
  If either now crashes differently, stop and investigate before committing.

Either way, run the full gated suite:

```bash
ctest --test-dir build-release -E '^(GasSystemTests\.PressureEquilibriumMaxFlow|GasSystemTests\.PressureEquilibriumMaxFlowInfinite|GasSystemTests\.PressureEquilibriumMaxFlowInfiniteOverpressure|FunctionTests\.FunctionGaussianTest|SynthesizerTests\.SynthesizerSystemTestSingleThread|SynthesizerTests\.SynthesizerSystemTest)$' --output-on-failure | tail -3
```

Expected: 100% passing, count ≥ 45 (35 baseline + the new convolution tests).

- [ ] **Step 9: Commit**

```bash
git add include/convolution_filter.h src/convolution_filter.cpp \
    test/convolution_filter_tests.cpp CMakeLists.txt
# add docs/building-macos.md too if Step 8 narrowed the exclusion regex
git commit -m "perf: vectorize ConvolutionFilter with independent accumulators (5.19x)"
```

---

### Task 3: Float audio output from the Synthesizer

`Synthesizer::renderAudio(int)` already computes the final sample as a `float` (`v_leveled`)
and only rounds/clamps to `int16_t` on the very last line. Splitting that last line off gives
float output for free while leaving the int16 path byte-identical.

**Scale warning for later tasks:** `renderAudioFloat` returns the sample in **int16 scale**
(nominally ±32768), not normalized ±1.0, because the AGC (`LevelingFilter`, `p_target` =
30000) works in that scale and moving it would change the sound the user already approved.
Normalization to ±1.0 happens once, at the drain in Task 5. Do not divide twice.

**Files:**
- Modify: `include/synthesizer.h` (add the declaration and the scale constant)
- Modify: `src/synthesizer.cpp` (split `renderAudio(int)`)
- Create: `test/synthesizer_float_tests.cpp`
- Modify: `CMakeLists.txt` (add the new test file to `engine-sim-test`)

**Interfaces:**
- Consumes: nothing.
- Produces: `float Synthesizer::renderAudioFloat(int inputSample)` returning an int16-scaled float, and `static constexpr float Synthesizer::Int16Scale = 32768.0f`. Task 5 calls `renderAudioFloat` and divides by `Int16Scale`.

- [ ] **Step 1: Write the failing test**

Create `test/synthesizer_float_tests.cpp`:

```cpp
#include <gtest/gtest.h>

#include "../include/synthesizer.h"

#include <cmath>
#include <cstdlib>
#include <vector>

namespace {
    Synthesizer::Parameters testParameters() {
        Synthesizer::Parameters p;
        p.inputChannelCount = 1;
        p.inputBufferSize = 4096;
        p.audioBufferSize = 4096;
        p.inputSampleRate = 10000.0f;
        p.audioSampleRate = 44100.0f;

        // Silence both noise sources. renderAudio() calls rand() twice per
        // sample per channel; with airNoise and inputSampleNoise at zero those
        // draws no longer influence the output, which is what makes this test
        // reproducible without touching the global PRNG state.
        p.initialAudioParameters.airNoise = 0.0f;
        p.initialAudioParameters.inputSampleNoise = 0.0f;
        return p;
    }

    // Drives one synthesizer with a fixed input ramp and returns the float
    // samples it produces.
    std::vector<float> renderFloats(int sampleCount) {
        Synthesizer synth;
        synth.initialize(testParameters());

        const int16_t identity[1] = { 32767 };
        synth.initializeImpulseResponse(identity, 1, 1.0f, 0);

        for (int i = 0; i < sampleCount; ++i) {
            const double v = 1000.0 * std::sin(i * 0.05);
            synth.m_inputChannels[0].transferBuffer[i] = (float)v;
        }

        std::vector<float> out;
        out.reserve(sampleCount);
        for (int i = 0; i < sampleCount; ++i) {
            out.push_back(synth.renderAudioFloat(i));
        }

        synth.destroy();
        return out;
    }

    std::vector<int16_t> renderInts(int sampleCount) {
        Synthesizer synth;
        synth.initialize(testParameters());

        const int16_t identity[1] = { 32767 };
        synth.initializeImpulseResponse(identity, 1, 1.0f, 0);

        for (int i = 0; i < sampleCount; ++i) {
            const double v = 1000.0 * std::sin(i * 0.05);
            synth.m_inputChannels[0].transferBuffer[i] = (float)v;
        }

        std::vector<int16_t> out;
        out.reserve(sampleCount);
        for (int i = 0; i < sampleCount; ++i) {
            out.push_back(synth.renderAudio(i));
        }

        synth.destroy();
        return out;
    }
}

TEST(SynthesizerFloatTests, RenderIsReproducible) {
    // Guards the assumption the parity test rests on: with the noise sources
    // disabled, two identically-configured synthesizers agree exactly.
    const std::vector<float> a = renderFloats(512);
    const std::vector<float> b = renderFloats(512);

    ASSERT_EQ(a.size(), b.size());
    for (size_t i = 0; i < a.size(); ++i) {
        EXPECT_FLOAT_EQ(a[i], b[i]) << "at sample " << i;
    }
}

TEST(SynthesizerFloatTests, FloatAndIntPathsAgreeWithinQuantization) {
    const std::vector<float> f = renderFloats(512);
    const std::vector<int16_t> i16 = renderInts(512);

    ASSERT_EQ(f.size(), i16.size());
    for (size_t i = 0; i < f.size(); ++i) {
        // renderAudio() is renderAudioFloat() rounded and clamped, so the two
        // may differ by at most half a least-significant bit of int16.
        const float expected =
            std::max(-32768.0f, std::min(32767.0f, std::lround(f[i]) * 1.0f));
        EXPECT_NEAR((float)i16[i], expected, 0.5f) << "at sample " << i;
    }
}

TEST(SynthesizerFloatTests, OutputIsFiniteAndInInt16Scale) {
    const std::vector<float> f = renderFloats(2048);

    for (size_t i = 0; i < f.size(); ++i) {
        ASSERT_TRUE(std::isfinite(f[i])) << "non-finite output at sample " << i;
        // The AGC targets 30000, so output lives in int16 scale, not +-1.0.
        // A hard bound well outside the target catches a scale mistake.
        EXPECT_LT(std::abs(f[i]), 1.0e6f) << "at sample " << i;
        EXPECT_EQ(std::fpclassify(f[i]) == FP_SUBNORMAL, false)
            << "denormal output at sample " << i;
    }
}

TEST(SynthesizerFloatTests, Int16ScaleConstantNormalizesToUnitRange) {
    // The drain in the plugin divides by this constant to reach +-1.0.
    EXPECT_FLOAT_EQ(Synthesizer::Int16Scale, 32768.0f);
    EXPECT_NEAR(30000.0f / Synthesizer::Int16Scale, 0.9155f, 1E-3);
}
```

- [ ] **Step 2: Register the test and confirm it fails**

In `CMakeLists.txt`, add to `add_executable(engine-sim-test ...)`:

```cmake
    test/synthesizer_float_tests.cpp
```

```bash
cmake -B build-release && cmake --build build-release --target engine-sim-test -j 2>&1 | tail -20
```

Expected: **compile failure** — `renderAudioFloat` and `Int16Scale` are not members of
`Synthesizer`.

- [ ] **Step 3: Declare the new members**

In `include/synthesizer.h`, in the `public:` section next to the existing
`int16_t renderAudio(int inputOffset);` declaration:

```cpp
        // Scale of the internal audio pipeline. The AGC (LevelingFilter) works
        // in int16 units with a target of 30000, so renderAudioFloat() returns
        // values in that range, NOT normalized to +-1.0. Divide by this to
        // normalize; do it exactly once.
        static constexpr float Int16Scale = 32768.0f;

        int16_t renderAudio(int inputOffset);

        // The same sample renderAudio() returns, before rounding and clamping
        // to int16. In int16 scale -- see Int16Scale.
        float renderAudioFloat(int inputSample);
```

- [ ] **Step 4: Split the implementation**

In `src/synthesizer.cpp`, rename the existing `int16_t Synthesizer::renderAudio(int inputSample)`
to `float Synthesizer::renderAudioFloat(int inputSample)`, and change its final five lines
from the round/clamp/return to just returning the leveled value:

```cpp
    signal = m_antialiasing.fast_f(signal);

    m_levelingFilter.p_target = m_audioParameters.levelerTarget;
    return m_levelingFilter.f(signal) * m_audioParameters.volume;
}

int16_t Synthesizer::renderAudio(int inputSample) {
    const float v_leveled = renderAudioFloat(inputSample);

    int r_int = std::lround(v_leveled);
    if (r_int > INT16_MAX) {
        r_int = INT16_MAX;
    }
    else if (r_int < INT16_MIN) {
        r_int = INT16_MIN;
    }

    return static_cast<int16_t>(r_int);
}
```

Everything above the `signal = m_antialiasing.fast_f(signal);` line stays exactly as it is.

- [ ] **Step 5: Run the tests to verify they pass**

```bash
cmake --build build-release --target engine-sim-test -j
ctest --test-dir build-release -R 'SynthesizerFloat' --output-on-failure 2>&1 | tail -8
```

Expected: all four `SynthesizerFloatTests` PASS.

- [ ] **Step 6: Verify the int16 path is untouched and commit**

```bash
cmake --build build-release --target engine-sim-cli -j
./build-release/engine-sim-cli assets/main.mr "45:2.0,52:2.0,57:2.0" /tmp/float-after.wav | tail -4
cmp /tmp/conv-after.wav /tmp/float-after.wav && echo "IDENTICAL" || echo "DIFFERS -- investigate"
```

Expected: `IDENTICAL`. This refactor moved a rounding step into a wrapper without changing any
arithmetic, so the rendered WAV must be byte-for-byte the same as Task 2 Step 7's output. If
it differs, the split was not behavior-preserving — find out why before continuing.

```bash
ctest --test-dir build-release -E '^(GasSystemTests\.PressureEquilibriumMaxFlow|GasSystemTests\.PressureEquilibriumMaxFlowInfinite|GasSystemTests\.PressureEquilibriumMaxFlowInfiniteOverpressure|FunctionTests\.FunctionGaussianTest|SynthesizerTests\.SynthesizerSystemTestSingleThread|SynthesizerTests\.SynthesizerSystemTest)$' --output-on-failure | tail -3
git add include/synthesizer.h src/synthesizer.cpp test/synthesizer_float_tests.cpp CMakeLists.txt
git commit -m "feat: expose float audio output from Synthesizer"
```

---

### Task 4: Host sample rate instead of hardcoded 44100

`Synthesizer::Parameters` already carries `audioSampleRate`, and `Synthesizer::writeInput`
already resamples from the simulation rate to it. The only thing standing between the core and
arbitrary host sample rates is three hardcoded literals in `Simulator::initializeSynthesizer`.

**Files:**
- Modify: `include/simulator.h` (add setters + fields)
- Modify: `src/simulator.cpp:204-212` (`initializeSynthesizer`)
- Modify: `test/synthesizer_float_tests.cpp` (add a rate test)

**Interfaces:**
- Consumes: nothing.
- Produces: `void Simulator::setAudioSampleRate(double)`, `double Simulator::getAudioSampleRate() const`, `void Simulator::setAudioBufferSize(int)`. Both default to 44100 so existing callers are unchanged. **Must be called before `loadSimulation()`**, which is what invokes `initializeSynthesizer()`. Task 11 calls these.

- [ ] **Step 1: Write the failing test**

Append to `test/synthesizer_float_tests.cpp`:

```cpp
#include "../include/simulator.h"

TEST(SynthesizerFloatTests, SimulatorDefaultsToFortyFourOneHundred) {
    // Existing callers -- the CLI and the desktop app -- must see no change.
    Simulator simulator;
    EXPECT_DOUBLE_EQ(simulator.getAudioSampleRate(), 44100.0);
}

TEST(SynthesizerFloatTests, SimulatorAcceptsHostSampleRate) {
    Simulator simulator;
    simulator.setAudioSampleRate(48000.0);
    EXPECT_DOUBLE_EQ(simulator.getAudioSampleRate(), 48000.0);

    simulator.setAudioSampleRate(96000.0);
    EXPECT_DOUBLE_EQ(simulator.getAudioSampleRate(), 96000.0);
}
```

- [ ] **Step 2: Run to verify it fails**

```bash
cmake --build build-release --target engine-sim-test -j 2>&1 | tail -10
```

Expected: compile failure — no member `getAudioSampleRate` in `Simulator`.

- [ ] **Step 3: Add the setters to the header**

In `include/simulator.h`, next to the existing `setSimulationFrequency` declarations:

```cpp
    // Audio output rate handed to the Synthesizer. Defaults to 44100 so the
    // CLI and the desktop app are unaffected. A plugin sets this to the host's
    // rate. MUST be set before loadSimulation(), which is what builds the
    // Synthesizer.
    void setAudioSampleRate(double sampleRate) { m_audioSampleRate = sampleRate; }
    double getAudioSampleRate() const { return m_audioSampleRate; }

    void setAudioBufferSize(int samples) { m_audioBufferSize = samples; }
    int getAudioBufferSize() const { return m_audioBufferSize; }
```

And in the `private:` field list, next to `int m_simulationFrequency;`:

```cpp
    double m_audioSampleRate;
    int m_audioBufferSize;
```

- [ ] **Step 4: Initialize the fields and use them**

In `src/simulator.cpp`, in the `Simulator::Simulator()` constructor body, add:

```cpp
    m_audioSampleRate = 44100.0;
    m_audioBufferSize = 44100;
```

Then replace `Simulator::initializeSynthesizer()` (lines 204-212):

```cpp
void Simulator::initializeSynthesizer() {
    Synthesizer::Parameters synthParams;
    synthParams.audioBufferSize = m_audioBufferSize;
    synthParams.audioSampleRate = static_cast<float>(m_audioSampleRate);
    synthParams.inputBufferSize = m_audioBufferSize;
    synthParams.inputChannelCount = m_engine->getExhaustSystemCount();
    synthParams.inputSampleRate = static_cast<float>(getSimulationFrequency());
    m_synthesizer.initialize(synthParams);
}
```

- [ ] **Step 5: Run the tests to verify they pass**

```bash
cmake --build build-release --target engine-sim-test -j
ctest --test-dir build-release -R 'SynthesizerFloatTests.Simulator' --output-on-failure 2>&1 | tail -6
```

Expected: both new tests PASS.

- [ ] **Step 6: Verify the default path is unchanged and commit**

```bash
cmake --build build-release --target engine-sim-cli -j
./build-release/engine-sim-cli assets/main.mr "45:2.0,52:2.0,57:2.0" /tmp/rate-after.wav | tail -4
cmp /tmp/conv-after.wav /tmp/rate-after.wav && echo "IDENTICAL" || echo "DIFFERS -- investigate"
ctest --test-dir build-release -E '^(GasSystemTests\.PressureEquilibriumMaxFlow|GasSystemTests\.PressureEquilibriumMaxFlowInfinite|GasSystemTests\.PressureEquilibriumMaxFlowInfiniteOverpressure|FunctionTests\.FunctionGaussianTest|SynthesizerTests\.SynthesizerSystemTestSingleThread|SynthesizerTests\.SynthesizerSystemTest)$' --output-on-failure | tail -3
```

Expected: `IDENTICAL` (the default is still 44100), gated suite green.

```bash
git add include/simulator.h src/simulator.cpp test/synthesizer_float_tests.cpp
git commit -m "feat: make Simulator audio sample rate configurable for host rates"
```

---

### Task 5: Lock-free synchronous render path + SynthTap

The blocker for synchronous physics: `Synthesizer::renderAudio()` waits on a
`std::condition_variable` and `readAudioOutput()` takes a mutex. Neither is acceptable on an
audio thread. This task adds a parallel non-blocking entry point and leaves the threaded path
completely untouched so the desktop app and the existing `SynthesizerTests` keep working.

`SynthTap` wraps it and guarantees exactly-N delivery. That guarantee is needed because the
samples produced per frame are **not** `dt × audioSampleRate`: `Synthesizer::writeInput`
carries a fractional sim-rate→audio-rate offset (±1 sample), and `Simulator::startFrame` runs a
latency servo that deliberately nudges the step count by ±10% to steer
`Synthesizer::getLatency()` toward its target. `SynthTap` absorbs both in a FIFO.

**Location note:** `SynthTap` goes in `tools/headless/` (the `engine-sim-headless` library),
not `plugin/source/`, because it needs no JUCE and this way `engine-sim-test` can test it
directly. This supersedes the `plugin/source/SynthTap.{h,cpp}` row in the File Structure table.

**Files:**
- Modify: `include/synthesizer.h`, `src/synthesizer.cpp` (add `renderAudioSync`)
- Create: `tools/headless/synth_tap.h`, `tools/headless/synth_tap.cpp`
- Create: `test/synth_tap_tests.cpp`
- Modify: `CMakeLists.txt` (add `synth_tap.cpp`/`.h` to `engine-sim-headless`; add the test to `engine-sim-test`)

**Interfaces:**
- Consumes: `Synthesizer::renderAudioFloat` and `Synthesizer::Int16Scale` (Task 3).
- Produces:
  - `int Synthesizer::renderAudioSync(int maxSamples, float *out)` — non-blocking; renders up to `maxSamples` normalized (±1.0) floats into `out`; returns the count written.
  - `headless::SynthTap` with `void initialize(Synthesizer *synth, int maxBlockSize)`, `void render(int samples)`, `int drain(float *out, int samples)`, `int available() const`, `void reset()`.
  - Task 12 calls `render(n)` then `drain(out, n)`.

- [ ] **Step 1: Write the failing tests**

Create `test/synth_tap_tests.cpp`:

```cpp
#include <gtest/gtest.h>

#include "../include/synthesizer.h"
#include "../tools/headless/synth_tap.h"

#include <cmath>
#include <vector>

namespace {
    // Feeds the synthesizer's input ring buffer directly, standing in for the
    // physics steps that normally call writeInput().
    void pushInput(Synthesizer *synth, int samples) {
        for (int i = 0; i < samples; ++i) {
            const double v = 500.0 * std::sin(i * 0.03);
            synth->writeInput(&v);
        }
    }

    Synthesizer::Parameters tapParameters() {
        Synthesizer::Parameters p;
        p.inputChannelCount = 1;
        p.inputBufferSize = 8192;
        p.audioBufferSize = 8192;
        p.inputSampleRate = 10000.0f;
        p.audioSampleRate = 44100.0f;
        p.initialAudioParameters.airNoise = 0.0f;
        p.initialAudioParameters.inputSampleNoise = 0.0f;
        return p;
    }
}

TEST(SynthTapTests, RenderSyncTakesNoLockAndReturnsWhatItRendered) {
    Synthesizer synth;
    synth.initialize(tapParameters());
    const int16_t identity[1] = { 32767 };
    synth.initializeImpulseResponse(identity, 1, 1.0f, 0);

    // With no input available, a non-blocking render must return 0 rather than
    // wait -- this is the whole difference from renderAudio().
    std::vector<float> out(512, -99.0f);
    EXPECT_EQ(synth.renderAudioSync(512, out.data()), 0);

    pushInput(&synth, 200);
    const int n = synth.renderAudioSync(512, out.data());
    EXPECT_GT(n, 0);
    EXPECT_LE(n, 512);
    for (int i = 0; i < n; ++i) {
        EXPECT_TRUE(std::isfinite(out[i]));
        // renderAudioSync normalizes; renderAudioFloat does not.
        EXPECT_LT(std::abs(out[i]), 4.0f) << "at sample " << i;
    }

    synth.destroy();
}

TEST(SynthTapTests, DrainAlwaysDeliversExactlyTheRequestedCount) {
    Synthesizer synth;
    synth.initialize(tapParameters());
    const int16_t identity[1] = { 32767 };
    synth.initializeImpulseResponse(identity, 1, 1.0f, 0);

    headless::SynthTap tap;
    tap.initialize(&synth, 512);

    // Ask for an awkward block size repeatedly. The per-frame yield does not
    // divide evenly into it, so a naive implementation returns short blocks.
    const int blockSize = 373;
    std::vector<float> out((size_t)blockSize);

    for (int frame = 0; frame < 40; ++frame) {
        pushInput(&synth, 90);          // ~397 audio samples at 44100/10000
        synth.endInputBlock();
        tap.render(blockSize);
        const int got = tap.drain(out.data(), blockSize);

        ASSERT_EQ(got, blockSize) << "short block at frame " << frame;
        for (int i = 0; i < blockSize; ++i) {
            ASSERT_TRUE(std::isfinite(out[i]))
                << "non-finite at frame " << frame << " sample " << i;
        }
    }

    synth.destroy();
}

TEST(SynthTapTests, DrainPadsWithSilenceWhenStarved) {
    Synthesizer synth;
    synth.initialize(tapParameters());
    const int16_t identity[1] = { 32767 };
    synth.initializeImpulseResponse(identity, 1, 1.0f, 0);

    headless::SynthTap tap;
    tap.initialize(&synth, 512);

    // No input at all: the audio thread still needs a full block, and silence
    // is the only correct answer. Returning short would leave stale samples in
    // the host's buffer.
    std::vector<float> out(256, -99.0f);
    tap.render(256);
    EXPECT_EQ(tap.drain(out.data(), 256), 256);
    for (int i = 0; i < 256; ++i) {
        EXPECT_FLOAT_EQ(out[i], 0.0f) << "at sample " << i;
    }

    synth.destroy();
}

TEST(SynthTapTests, ResetClearsBufferedAudio) {
    Synthesizer synth;
    synth.initialize(tapParameters());
    const int16_t identity[1] = { 32767 };
    synth.initializeImpulseResponse(identity, 1, 1.0f, 0);

    headless::SynthTap tap;
    tap.initialize(&synth, 512);

    pushInput(&synth, 400);
    synth.endInputBlock();
    tap.render(64);
    EXPECT_GT(tap.available(), 0);

    tap.reset();
    EXPECT_EQ(tap.available(), 0);

    synth.destroy();
}
```

- [ ] **Step 2: Register both new files and confirm the tests fail**

In `CMakeLists.txt`, add to `add_library(engine-sim-headless STATIC ...)`:

```cmake
    tools/headless/synth_tap.cpp
    tools/headless/synth_tap.h
```

and to `add_executable(engine-sim-test ...)`:

```cmake
    test/synth_tap_tests.cpp
```

Then link the headless library into the test target. Find the existing
`target_link_libraries(engine-sim-test ...)` call and confirm `engine-sim-headless` is
already listed (it is — `CMakeLists.txt:356`). Then:

```bash
cmake -B build-release && cmake --build build-release --target engine-sim-test -j 2>&1 | tail -10
```

Expected: compile failure — no `synth_tap.h`, no `renderAudioSync`.

- [ ] **Step 3: Add `renderAudioSync` to the Synthesizer**

In `include/synthesizer.h`, below the `renderAudioFloat` declaration:

```cpp
        // Non-blocking counterpart to renderAudio(). Renders up to maxSamples
        // into `out` as NORMALIZED floats (+-1.0, already divided by
        // Int16Scale) and returns how many it wrote, which is 0 when no input
        // is available. Takes no lock and never waits, so it is safe on an
        // audio thread.
        //
        // Callers must drive writeInput() / endInputBlock() / renderAudioSync()
        // from a single thread. NEVER combine this with
        // startAudioRenderingThread() -- the two would race on m_processed and
        // on the input ring buffers.
        int renderAudioSync(int maxSamples, float *out);
```

In `src/synthesizer.cpp`, add after `Synthesizer::renderAudio()` (the block version):

```cpp
int Synthesizer::renderAudioSync(int maxSamples, float *out) {
    if (m_inputChannelCount == 0 || m_inputChannels == nullptr) return 0;

    // transferBuffer holds m_inputBufferSize floats; never read past it.
    const int capacity = std::min(maxSamples, m_inputBufferSize);
    const int available = (int)m_inputChannels[0].data.size();
    const int n = std::min(capacity, available);
    if (n <= 0) return 0;

    for (int i = 0; i < m_inputChannelCount; ++i) {
        m_inputChannels[i].data.read(n, m_inputChannels[i].transferBuffer);
    }

    // Same handshake the threaded path uses: mark the samples consumed and let
    // the next endInputBlock() (via Simulator::endFrame()) remove them. Doing
    // the removal here instead would double-consume.
    m_inputSamplesRead = n;
    m_processed = true;

    for (int i = 0; i < m_inputChannelCount; ++i) {
        m_filters[i].airNoiseLowPass.setCutoffFrequency(
            static_cast<float>(m_audioParameters.airNoiseFrequencyCutoff),
            m_audioSampleRate);
        m_filters[i].jitterFilter.setJitterScale(
            m_audioParameters.inputSampleNoise);
    }

    // Deliberately bypasses m_audioBuffer: the threaded path caps it at 2000
    // samples, which would silently truncate larger host blocks.
    const float normalize = 1.0f / Int16Scale;
    for (int i = 0; i < n; ++i) {
        out[i] = renderAudioFloat(i) * normalize;
    }

    return n;
}
```

- [ ] **Step 4: Implement SynthTap**

Create `tools/headless/synth_tap.h`:

```cpp
#ifndef ENGINE_SIM_HEADLESS_SYNTH_TAP_H
#define ENGINE_SIM_HEADLESS_SYNTH_TAP_H

#include <vector>

class Synthesizer;

namespace headless {

// Turns the Synthesizer's variable per-frame yield into exactly-N blocks.
//
// A frame does not produce dt * audioSampleRate samples: writeInput() carries a
// fractional sim-rate-to-audio-rate offset worth +-1 sample, and
// Simulator::startFrame() runs a latency servo that nudges the physics step
// count by +-10%. An audio callback cannot accept that variance, so the surplus
// is buffered here and shortfalls are padded with silence.
//
// Single-threaded by contract: the same thread must drive the simulation and
// call render()/drain(). Allocation happens only in initialize().
class SynthTap {
public:
    void initialize(Synthesizer *synth, int maxBlockSize);

    // Pulls from the synthesizer until at least `samples` are buffered, or the
    // synthesizer runs dry. Never blocks.
    void render(int samples);

    // Copies exactly `samples` into `out`, padding with silence if starved.
    // Returns `samples` always -- the return exists for assertions.
    int drain(float *out, int samples);

    int available() const { return m_count; }
    void reset();

private:
    Synthesizer *m_synth = nullptr;
    std::vector<float> m_fifo;      // ring buffer
    std::vector<float> m_scratch;   // renderAudioSync destination
    int m_read = 0;
    int m_count = 0;
};

} /* namespace headless */

#endif /* ENGINE_SIM_HEADLESS_SYNTH_TAP_H */
```

Create `tools/headless/synth_tap.cpp`:

```cpp
#include "synth_tap.h"

#include "../../include/synthesizer.h"

#include <algorithm>
#include <cstring>

namespace headless {

void SynthTap::initialize(Synthesizer *synth, int maxBlockSize) {
    m_synth = synth;

    // Four blocks of slack: one for the block being served, plus headroom for
    // the latency servo's overshoot, which can hand back ~10% extra per frame.
    const int capacity = std::max(1024, maxBlockSize * 4);
    m_fifo.assign((size_t)capacity, 0.0f);
    m_scratch.assign((size_t)capacity, 0.0f);
    m_read = 0;
    m_count = 0;
}

void SynthTap::render(int samples) {
    if (m_synth == nullptr) return;

    const int capacity = (int)m_fifo.size();

    while (m_count < samples) {
        const int room = capacity - m_count;
        if (room <= 0) break;

        const int rendered =
            m_synth->renderAudioSync(std::min(room, (int)m_scratch.size()),
                                     m_scratch.data());
        if (rendered <= 0) break;  // dry -- drain() pads the rest

        int writeIndex = m_read + m_count;
        if (writeIndex >= capacity) writeIndex -= capacity;

        const int firstChunk = std::min(rendered, capacity - writeIndex);
        std::memcpy(m_fifo.data() + writeIndex, m_scratch.data(),
                    sizeof(float) * (size_t)firstChunk);
        if (rendered > firstChunk) {
            std::memcpy(m_fifo.data(), m_scratch.data() + firstChunk,
                        sizeof(float) * (size_t)(rendered - firstChunk));
        }

        m_count += rendered;
    }
}

int SynthTap::drain(float *out, int samples) {
    const int capacity = (int)m_fifo.size();
    const int fromFifo = std::min(samples, m_count);

    if (fromFifo > 0) {
        const int firstChunk = std::min(fromFifo, capacity - m_read);
        std::memcpy(out, m_fifo.data() + m_read,
                    sizeof(float) * (size_t)firstChunk);
        if (fromFifo > firstChunk) {
            std::memcpy(out + firstChunk, m_fifo.data(),
                        sizeof(float) * (size_t)(fromFifo - firstChunk));
        }

        m_read += fromFifo;
        if (m_read >= capacity) m_read -= capacity;
        m_count -= fromFifo;
    }

    if (fromFifo < samples) {
        std::memset(out + fromFifo, 0,
                    sizeof(float) * (size_t)(samples - fromFifo));
    }

    return samples;
}

void SynthTap::reset() {
    std::fill(m_fifo.begin(), m_fifo.end(), 0.0f);
    m_read = 0;
    m_count = 0;
}

} /* namespace headless */
```

- [ ] **Step 5: Run the tests to verify they pass**

```bash
cmake --build build-release --target engine-sim-test -j
ctest --test-dir build-release -R 'SynthTap' --output-on-failure 2>&1 | tail -8
```

Expected: all four `SynthTapTests` PASS. If `DrainAlwaysDeliversExactlyTheRequestedCount`
fails with a short block, the FIFO capacity is too small for the latency servo's overshoot —
raise the multiplier in `initialize` and note the observed surplus in a comment.

- [ ] **Step 6: Verify the threaded path still works and commit**

The existing `SynthesizerTests` exercise `renderAudio()`/`readAudioOutput()`. They must be
unaffected — this task only added a parallel path.

```bash
ctest --test-dir build-release -E '^(GasSystemTests\.PressureEquilibriumMaxFlow|GasSystemTests\.PressureEquilibriumMaxFlowInfinite|GasSystemTests\.PressureEquilibriumMaxFlowInfiniteOverpressure|FunctionTests\.FunctionGaussianTest|SynthesizerTests\.SynthesizerSystemTestSingleThread|SynthesizerTests\.SynthesizerSystemTest)$' --output-on-failure | tail -3
./build-release/engine-sim-cli assets/main.mr "45:2.0,52:2.0,57:2.0" /tmp/tap-after.wav | tail -4
cmp /tmp/conv-after.wav /tmp/tap-after.wav && echo "IDENTICAL" || echo "DIFFERS -- investigate"
```

Expected: gated suite green, `IDENTICAL` (the CLI still uses the int16 threaded-style path).

```bash
git add include/synthesizer.h src/synthesizer.cpp \
    tools/headless/synth_tap.h tools/headless/synth_tap.cpp \
    test/synth_tap_tests.cpp CMakeLists.txt
git commit -m "feat: lock-free synchronous render path and exact-N SynthTap"
```

---

### Task 6: WAV reader — extensible format and multi-channel impulse responses

Two Phase 1 deferred items, both real defects confirmed against the shipped assets.
`readWavPcm16` rejects `formatTag != 1`, so any `WAVE_FORMAT_EXTENSIBLE` (`0xFFFE`) IR fails to
load — and the CLI's fallback on failure is an identity impulse response, i.e. the exhaust
character silently disappears. Separately, `WavData::channelCount` is reported but the samples
stay interleaved, and the caller hands them to `initializeImpulseResponse` verbatim, so a
stereo IR is convolved as interleaved garbage at twice the length.

**Files:**
- Modify: `tools/headless/wav_io.h` (add `extractChannel`)
- Modify: `tools/headless/wav_io.cpp` (accept `0xFFFE`; implement `extractChannel`)
- Modify: `tools/headless/main.cpp` (use `extractChannel` before `initializeImpulseResponse`)
- Modify: `test/wav_io_tests.cpp`

**Interfaces:**
- Consumes: existing `headless::WavData { int sampleRate; int channelCount; std::vector<int16_t> samples; }` and `bool headless::readWavPcm16(const std::string &, WavData *)`.
- Produces: `bool headless::extractChannel(const WavData &in, int channel, std::vector<int16_t> *out)` — returns false if `channel` is out of range. `readWavPcm16` keeps returning interleaved samples (honest about the file); deinterleaving is the caller's explicit step. Task 11 calls both.

- [ ] **Step 1: Write the failing tests**

Append to `test/wav_io_tests.cpp`:

```cpp
namespace {
    // Builds a WAVE_FORMAT_EXTENSIBLE file by hand: 40-byte fmt chunk whose
    // SubFormat GUID declares PCM. This is what many tools emit for anything
    // above 2 channels or 16 bits, and increasingly for plain stereo too.
    std::vector<uint8_t> makeExtensibleWav(
        const std::vector<int16_t> &samples,
        int channels,
        int sampleRate)
    {
        std::vector<uint8_t> out;
        auto u32 = [&out](uint32_t v) {
            out.push_back((uint8_t)v);         out.push_back((uint8_t)(v >> 8));
            out.push_back((uint8_t)(v >> 16)); out.push_back((uint8_t)(v >> 24));
        };
        auto u16 = [&out](uint16_t v) {
            out.push_back((uint8_t)v); out.push_back((uint8_t)(v >> 8));
        };
        auto tag = [&out](const char *s) {
            for (int i = 0; i < 4; ++i) out.push_back((uint8_t)s[i]);
        };

        const uint32_t dataBytes = (uint32_t)(samples.size() * 2);

        tag("RIFF"); u32(4 + (8 + 40) + (8 + dataBytes)); tag("WAVE");

        tag("fmt "); u32(40);
        u16(0xFFFE);                              // WAVE_FORMAT_EXTENSIBLE
        u16((uint16_t)channels);
        u32((uint32_t)sampleRate);
        u32((uint32_t)(sampleRate * channels * 2));
        u16((uint16_t)(channels * 2));            // block align
        u16(16);                                  // bits per sample
        u16(22);                                  // cbSize
        u16(16);                                  // valid bits per sample
        u32(channels == 1 ? 0x4 : 0x3);           // channel mask
        // SubFormat GUID: KSDATAFORMAT_SUBTYPE_PCM
        u16(0x0001); u16(0x0000); u32(0x00100000);
        const uint8_t rest[8] = { 0x80, 0x00, 0x00, 0xAA,
                                  0x00, 0x38, 0x9B, 0x71 };
        for (uint8_t b : rest) out.push_back(b);

        tag("data"); u32(dataBytes);
        for (int16_t s : samples) u16((uint16_t)s);

        return out;
    }

    std::string writeTempFile(const std::vector<uint8_t> &bytes, const char *name) {
        const std::string path = std::string("/tmp/") + name;
        std::ofstream f(path, std::ios::binary);
        f.write(reinterpret_cast<const char *>(bytes.data()), (std::streamsize)bytes.size());
        f.close();
        return path;
    }
}

TEST(WavIoTests, AcceptsWaveFormatExtensible) {
    const std::vector<int16_t> samples = { 100, -200, 300, -400, 500 };
    const std::string path =
        writeTempFile(makeExtensibleWav(samples, 1, 44100), "es-extensible-mono.wav");

    headless::WavData data;
    ASSERT_TRUE(headless::readWavPcm16(path, &data))
        << "WAVE_FORMAT_EXTENSIBLE with a PCM SubFormat GUID must be accepted";
    EXPECT_EQ(data.sampleRate, 44100);
    EXPECT_EQ(data.channelCount, 1);
    ASSERT_EQ(data.samples.size(), samples.size());
    for (size_t i = 0; i < samples.size(); ++i) {
        EXPECT_EQ(data.samples[i], samples[i]) << "at sample " << i;
    }
}

TEST(WavIoTests, RejectsExtensibleWithNonPcmSubFormat) {
    // Same header but the SubFormat GUID says IEEE float. The reader only
    // understands PCM16, so this must fail rather than reinterpret the bytes.
    std::vector<uint8_t> bytes =
        makeExtensibleWav({ 1, 2, 3, 4 }, 1, 44100);
    // The SubFormat GUID's leading format code sits at fmt-chunk offset 24,
    // which is byte 12 (RIFF) + 8 (chunk header) + 24 = 44.
    bytes[44] = 0x03;  // KSDATAFORMAT_SUBTYPE_IEEE_FLOAT
    const std::string path = writeTempFile(bytes, "es-extensible-float.wav");

    headless::WavData data;
    EXPECT_FALSE(headless::readWavPcm16(path, &data));
}

TEST(WavIoTests, ReadsInterleavedStereoFaithfully) {
    // L R L R L R -- the reader reports what the file contains; it does not
    // silently downmix.
    const std::vector<int16_t> interleaved = { 10, -10, 20, -20, 30, -30 };
    const std::string path =
        writeTempFile(makeExtensibleWav(interleaved, 2, 48000), "es-stereo.wav");

    headless::WavData data;
    ASSERT_TRUE(headless::readWavPcm16(path, &data));
    EXPECT_EQ(data.channelCount, 2);
    EXPECT_EQ(data.sampleRate, 48000);
    ASSERT_EQ(data.samples.size(), interleaved.size());
}

TEST(WavIoTests, ExtractChannelDeinterleaves) {
    headless::WavData data;
    data.sampleRate = 48000;
    data.channelCount = 2;
    data.samples = { 10, -10, 20, -20, 30, -30 };

    std::vector<int16_t> left;
    ASSERT_TRUE(headless::extractChannel(data, 0, &left));
    ASSERT_EQ(left.size(), 3u);
    EXPECT_EQ(left[0], 10);
    EXPECT_EQ(left[1], 20);
    EXPECT_EQ(left[2], 30);

    std::vector<int16_t> right;
    ASSERT_TRUE(headless::extractChannel(data, 1, &right));
    ASSERT_EQ(right.size(), 3u);
    EXPECT_EQ(right[0], -10);
    EXPECT_EQ(right[1], -20);
    EXPECT_EQ(right[2], -30);
}

TEST(WavIoTests, ExtractChannelIsIdentityForMono) {
    headless::WavData data;
    data.sampleRate = 44100;
    data.channelCount = 1;
    data.samples = { 1, 2, 3, 4, 5 };

    std::vector<int16_t> mono;
    ASSERT_TRUE(headless::extractChannel(data, 0, &mono));
    EXPECT_EQ(mono, data.samples);
}

TEST(WavIoTests, ExtractChannelRejectsOutOfRange) {
    headless::WavData data;
    data.sampleRate = 44100;
    data.channelCount = 2;
    data.samples = { 1, 2, 3, 4 };

    std::vector<int16_t> out;
    EXPECT_FALSE(headless::extractChannel(data, 2, &out));
    EXPECT_FALSE(headless::extractChannel(data, -1, &out));
}
```

Ensure `test/wav_io_tests.cpp` has `#include <fstream>` and `#include <cstdint>` at the top;
add them if missing.

- [ ] **Step 2: Run to verify the tests fail**

```bash
cmake --build build-release --target engine-sim-test -j 2>&1 | tail -10
```

Expected: compile failure — `extractChannel` does not exist.

- [ ] **Step 3: Declare `extractChannel`**

In `tools/headless/wav_io.h`, below the `readWavPcm16` declaration:

```cpp
// Copies one channel out of interleaved WavData::samples. readWavPcm16 returns
// exactly what the file holds -- interleaved -- because a convolution filter
// needs a single channel and silently downmixing would hide a wrong-IR bug.
// Returns false if `channel` is outside [0, in.channelCount).
bool extractChannel(const WavData &in, int channel, std::vector<int16_t> *out);
```

- [ ] **Step 4: Accept the extensible format and implement `extractChannel`**

In `tools/headless/wav_io.cpp`, replace the format validation inside the `"data"` branch. The
current check is:

```cpp
            if (!haveFormat || formatTag != 1 /* PCM */
                || bitsPerSample != 16 || channels == 0)
            {
                return false;
            }
```

Replace it with a check against a resolved format code. First, in the `"fmt "` branch, after
`bitsPerSample = readU16(chunk + 14);`, add:

```cpp
            // WAVE_FORMAT_EXTENSIBLE (0xFFFE) wraps the real format code in a
            // SubFormat GUID at fmt-chunk offset 24, whose first two bytes are
            // the format code proper. Many tools emit this even for plain
            // 16-bit stereo, and rejecting it meant IRs silently fell back to
            // an identity response -- losing the exhaust character entirely.
            if (formatTag == 0xFFFE) {
                if (chunkSize < 40) return false;
                const uint16_t cbSize = readU16(chunk + 16);
                if (cbSize < 22) return false;
                formatTag = readU16(chunk + 24);
            }
```

The existing `formatTag != 1` check then works unchanged, because `formatTag` now holds the
resolved code. Leave that check exactly as it is.

Then append the new function, before the closing `} /* namespace headless */`:

```cpp
bool extractChannel(const WavData &in, int channel, std::vector<int16_t> *out) {
    if (channel < 0 || channel >= in.channelCount || in.channelCount <= 0) {
        return false;
    }

    out->clear();
    out->reserve(in.samples.size() / (size_t)in.channelCount);
    for (size_t i = (size_t)channel; i < in.samples.size();
         i += (size_t)in.channelCount)
    {
        out->push_back(in.samples[i]);
    }

    return true;
}
```

- [ ] **Step 5: Use it in the CLI**

In `tools/headless/main.cpp`, in the impulse-response loop, replace the success path
(`simulator->synthesizer().initializeImpulseResponse(ir.samples.data(), ...)`) with:

```cpp
        std::vector<int16_t> irChannel;
        if (!headless::extractChannel(ir, 0, &irChannel)) {
            std::fprintf(stderr, "warning: impulse response '%s' has no usable"
                " channel, using identity for channel %d\n",
                response->getFilename().c_str(), i);
            const int16_t identity[1] = { 32767 };
            simulator->synthesizer().initializeImpulseResponse(
                identity, 1, (float)response->getVolume(), i);
            continue;
        }
        if (ir.channelCount > 1) {
            std::fprintf(stderr, "note: impulse response '%s' has %d channels;"
                " using channel 0\n",
                response->getFilename().c_str(), ir.channelCount);
        }
        simulator->synthesizer().initializeImpulseResponse(
            irChannel.data(), (unsigned int)irChannel.size(),
            (float)response->getVolume(), i);
```

- [ ] **Step 6: Run the tests to verify they pass**

```bash
cmake --build build-release --target engine-sim-test engine-sim-cli -j
ctest --test-dir build-release -R 'WavIo' --output-on-failure 2>&1 | tail -10
```

Expected: all `WavIoTests` PASS, including the pre-existing ones.

- [ ] **Step 7: Verify the shipped assets still load identically and commit**

The EJ25's IR is mono PCM, so extracting channel 0 must be a no-op:

```bash
./build-release/engine-sim-cli assets/main.mr "45:2.0,52:2.0,57:2.0" /tmp/wav-after.wav 2>&1 | tail -5
cmp /tmp/conv-after.wav /tmp/wav-after.wav && echo "IDENTICAL" || echo "DIFFERS -- investigate"
```

Expected: no `warning:` or `note:` lines about the impulse response, and `IDENTICAL`.

```bash
ctest --test-dir build-release -E '^(GasSystemTests\.PressureEquilibriumMaxFlow|GasSystemTests\.PressureEquilibriumMaxFlowInfinite|GasSystemTests\.PressureEquilibriumMaxFlowInfiniteOverpressure|FunctionTests\.FunctionGaussianTest|SynthesizerTests\.SynthesizerSystemTestSingleThread|SynthesizerTests\.SynthesizerSystemTest)$' --output-on-failure | tail -3
git add tools/headless/wav_io.h tools/headless/wav_io.cpp tools/headless/main.cpp test/wav_io_tests.cpp
git commit -m "fix: accept WAVE_FORMAT_EXTENSIBLE and deinterleave multi-channel impulse responses"
```

---

### Task 7: Script compiler — asset root, error log path, and singleton safety

Three problems block `.mr` loading from a plugin:

1. `scripting/src/compiler.cpp:25-27` adds CWD-relative search paths (`"es/"`, `"../es/"`,
   `"../../es/"`). A plugin's CWD is the host's — often `/`.
2. `compiler.cpp:35` writes `error_log.log` into the CWD. A plugin must not litter a host's
   working directory.
3. **`Compiler::Output *Compiler::s_output` is a process-wide singleton that `destroy()` never
   resets.** Two plugin instances compiling concurrently would corrupt each other's output, and
   a failed reload would hand back the *previous* engine pointer as though it had succeeded.

Impulse-response paths need no change: `ImpulseResponseNode::generate` already resolves them
against the declaring `.mr` file's parent path, so they follow the asset root automatically.

**Files:**
- Modify: `scripting/include/compiler.h`
- Modify: `scripting/src/compiler.cpp`
- Create: `test/script_compiler_tests.cpp`
- Modify: `CMakeLists.txt` (add the test to `engine-sim-test`, guarded by `PIRANHA_ENABLED`)

**Interfaces:**
- Consumes: nothing.
- Produces on `es_script::Compiler`:
  - `void setAssetRoot(const std::string &absolutePath)` — replaces the default CWD-relative search paths. Must be called before `initialize()`.
  - `void setErrorLogPath(const std::string &path)` — where `compile()` writes diagnostics. Default keeps `"error_log.log"`.
  - `static void resetOutput()` — clears the `s_output` singleton so a failed compile cannot return a stale engine.
  - `static std::mutex &compileMutex()` — process-wide lock every caller must hold across `initialize()`/`compile()`/`execute()`/`destroy()`.
  - Task 11 uses all four.

- [ ] **Step 1: Write the failing tests**

Create `test/script_compiler_tests.cpp`:

```cpp
#include <gtest/gtest.h>

#include "../scripting/include/compiler.h"

#include <fstream>
#include <string>

TEST(ScriptCompilerTests, ErrorLogPathIsConfigurable) {
    const std::string logPath = "/tmp/es-test-error-log.log";
    std::remove(logPath.c_str());

    std::lock_guard<std::mutex> lock(es_script::Compiler::compileMutex());

    es_script::Compiler compiler;
    compiler.setErrorLogPath(logPath);
    compiler.setAssetRoot("/tmp/es-nonexistent-assets");
    compiler.initialize();

    // Compiling a file that does not exist must fail and must write its
    // diagnostics to the configured path, not to the current directory.
    EXPECT_FALSE(compiler.compile("/tmp/es-definitely-not-a-script.mr"));

    std::ifstream log(logPath);
    EXPECT_TRUE(log.good()) << "expected a log at " << logPath;

    compiler.destroy();
    es_script::Compiler::resetOutput();
}

TEST(ScriptCompilerTests, ResetOutputClearsTheSingleton) {
    std::lock_guard<std::mutex> lock(es_script::Compiler::compileMutex());

    // Force the singleton into existence and dirty it.
    es_script::Compiler::Output *first = es_script::Compiler::output();
    ASSERT_NE(first, nullptr);
    first->engine = reinterpret_cast<Engine *>(0xDEADBEEF);

    es_script::Compiler::resetOutput();

    es_script::Compiler::Output *second = es_script::Compiler::output();
    ASSERT_NE(second, nullptr);
    EXPECT_EQ(second->engine, nullptr)
        << "a stale engine pointer would make a failed reload look successful";
    EXPECT_EQ(second->vehicle, nullptr);
    EXPECT_EQ(second->transmission, nullptr);

    es_script::Compiler::resetOutput();
}

TEST(ScriptCompilerTests, AssetRootResolvesImportsWithoutRelyingOnCwd) {
    // Build a tiny two-file script tree outside the repo, then compile it from
    // a CWD that has no relationship to it. This is exactly the situation a
    // plugin is in.
    const std::string root = "/tmp/es-asset-root-test";
    system(("rm -rf " + root + " && mkdir -p " + root).c_str());
    {
        std::ofstream lib(root + "/lib.mr");
        lib << "private import \"nonexistent_to_keep_this_minimal.mr\"\n";
    }

    std::lock_guard<std::mutex> lock(es_script::Compiler::compileMutex());

    es_script::Compiler compiler;
    compiler.setAssetRoot(root);
    compiler.setErrorLogPath("/tmp/es-asset-root-test-log.log");
    compiler.initialize();

    // The point of this test is that setAssetRoot() replaced the CWD-relative
    // search paths rather than appending to them: the compiler must look inside
    // `root`. A missing import still fails the compile, but the failure must be
    // about the import, not about lib.mr itself being unfindable.
    const bool compiled = compiler.compile(root + "/lib.mr");
    EXPECT_FALSE(compiled) << "the deliberately missing import should fail";

    std::ifstream log("/tmp/es-asset-root-test-log.log");
    std::string contents((std::istreambuf_iterator<char>(log)),
                          std::istreambuf_iterator<char>());
    EXPECT_EQ(contents.find("Can't find file"), std::string::npos)
        << "lib.mr itself should have been found; log said:\n" << contents;

    compiler.destroy();
    es_script::Compiler::resetOutput();
}
```

- [ ] **Step 2: Register the test and confirm it fails**

In `CMakeLists.txt`, the `engine-sim-test` target must only get this file when scripting is
enabled. Add inside the existing `if (PIRANHA_ENABLED)` block a `target_sources` call rather
than editing the `add_executable` list:

```cmake
    target_sources(engine-sim-test PRIVATE test/script_compiler_tests.cpp)
    target_link_libraries(engine-sim-test engine-sim-script-interpreter)
```

Place it after `engine-sim-script-interpreter` is defined. Then:

```bash
cmake -B build-release && cmake --build build-release --target engine-sim-test -j 2>&1 | tail -12
```

Expected: compile failure — no `setAssetRoot`, `setErrorLogPath`, `resetOutput`, or
`compileMutex`.

- [ ] **Step 3: Declare the new members**

In `scripting/include/compiler.h`, add `#include <mutex>` and `#include <string>` to the
includes, then in the `public:` section:

```cpp
        // Directory that search paths for `import` are resolved against. A
        // plugin's CWD is the host's, so the default CWD-relative paths cannot
        // work there. Call before initialize(); an empty value keeps the
        // legacy CWD-relative behaviour the CLI and the desktop app rely on.
        void setAssetRoot(const std::string &absolutePath) { m_assetRoot = absolutePath; }

        // Where compile() writes diagnostics. Defaults to "error_log.log" in
        // the CWD, which is fine for the CLI and unacceptable for a plugin.
        void setErrorLogPath(const std::string &path) { m_errorLogPath = path; }

        // Output is a process-wide singleton that destroy() does NOT clear.
        // Reset it between compiles, or a failed compile hands back the
        // previous run's engine pointer as though it had succeeded.
        static void resetOutput();

        // Compilation touches that singleton and piranha's global allocator, so
        // it is not reentrant. Every caller must hold this across the whole
        // initialize()/compile()/execute()/destroy() sequence.
        static std::mutex &compileMutex();
```

And in `private:`:

```cpp
        std::string m_assetRoot;
        std::string m_errorLogPath = "error_log.log";
```

- [ ] **Step 4: Implement them**

In `scripting/src/compiler.cpp`, add after the existing `s_output` definition:

```cpp
void es_script::Compiler::resetOutput() {
    delete s_output;
    s_output = nullptr;
}

std::mutex &es_script::Compiler::compileMutex() {
    static std::mutex mutex;
    return mutex;
}
```

Replace the three `addSearchPath` calls in `initialize()`:

```cpp
    if (m_assetRoot.empty()) {
        // Legacy CWD-relative behaviour: the CLI runs from the repository root
        // and the desktop app from its build directory.
        m_compiler->addSearchPath("../../es/");
        m_compiler->addSearchPath("../es/");
        m_compiler->addSearchPath("es/");
    }
    else {
        std::string root = m_assetRoot;
        if (!root.empty() && root.back() != '/') root += '/';
        m_compiler->addSearchPath(root);
        m_compiler->addSearchPath(root + "es/");
    }
```

And in `compile()`, replace `std::ofstream file("error_log.log", std::ios::out);` with:

```cpp
    std::ofstream file(m_errorLogPath, std::ios::out);
```

- [ ] **Step 5: Run the tests to verify they pass**

```bash
cmake --build build-release --target engine-sim-test -j
ctest --test-dir build-release -R 'ScriptCompiler' --output-on-failure 2>&1 | tail -12
```

Expected: all three `ScriptCompilerTests` PASS.

- [ ] **Step 6: Verify the CLI is unaffected and commit**

The CLI never calls `setAssetRoot`, so it keeps the CWD-relative paths.

```bash
cmake --build build-release --target engine-sim-cli -j
./build-release/engine-sim-cli assets/main.mr "45:2.0,52:2.0,57:2.0" /tmp/script-after.wav | tail -4
cmp /tmp/conv-after.wav /tmp/script-after.wav && echo "IDENTICAL" || echo "DIFFERS -- investigate"
ctest --test-dir build-release -E '^(GasSystemTests\.PressureEquilibriumMaxFlow|GasSystemTests\.PressureEquilibriumMaxFlowInfinite|GasSystemTests\.PressureEquilibriumMaxFlowInfiniteOverpressure|FunctionTests\.FunctionGaussianTest|SynthesizerTests\.SynthesizerSystemTestSingleThread|SynthesizerTests\.SynthesizerSystemTest)$' --output-on-failure | tail -3
git add scripting/include/compiler.h scripting/src/compiler.cpp test/script_compiler_tests.cpp CMakeLists.txt
git commit -m "feat: configurable script asset root and error log; reset the Output singleton"
```

---

### Task 8: RevController becomes the plugin voice

Adds everything the plugin needs from the voice: glide, velocity→throttle, pitch bend, a
runtime-settable rev limit, and an always-running start mode. All pure logic, all testable
without JUCE.

**Design decisions to preserve:**
- `targetRpm()` keeps its current meaning — the commanded RPM for the held note. Existing tests
  depend on it. The new `glidedRpm()` is the slew-limited value the dyno constraint is actually
  set to, and equals `targetRpm()` when glide is zero.
- Glide is defined as **the time to sweep the full idle→rev-limit span**, so the slew rate is
  `(revLimitRpm - idleRpm) / glideSeconds` RPM per second. This makes the control predictable
  and independent of which two notes you happen to be moving between.
- Always-running mode (the approved engine-start behaviour) means `initialize()` leaves the
  state machine in `Cranking` rather than `Off`, so the engine is already at idle before the
  first note.

**Files:**
- Modify: `tools/headless/rev_controller.h`
- Modify: `tools/headless/rev_controller.cpp`
- Modify: `test/rev_controller_tests.cpp`

**Interfaces:**
- Consumes: nothing.
- Produces on `headless::RevController`:
  - `Config` gains `bool alwaysRunning = false;` and `double glideSeconds = 0.0;`
  - `void noteOn(int midiNote, float velocity = 1.0f)` — velocity in [0,1]; the existing single-argument call sites keep compiling
  - `void setGlideSeconds(double)`, `void setRevLimitRpm(double)`, `void setPitchBendSemitones(double)`, `void setVelocityToThrottleDepth(double)`
  - `double glidedRpm() const`, `double targetRpm() const` (unchanged meaning), `double throttle() const` (now velocity-scaled)
  - Task 12 calls all of these.

- [ ] **Step 1: Write the failing tests**

Append to `test/rev_controller_tests.cpp`:

```cpp
namespace {
    // Drives the controller to the Playing state the way the plugin does:
    // always-running, so it cranks at construction rather than on first note.
    RevController makeRunningController(
        int cylinders = 4,
        double revLimit = 7000.0,
        double glideSeconds = 0.0)
    {
        RevController::Config config;
        config.cylinderCount = cylinders;
        config.revLimitRpm = revLimit;
        config.idleRpm = 1000.0;
        config.crankingExitRpm = 400.0;
        config.maxCrankTime = 3.0;
        config.alwaysRunning = true;
        config.glideSeconds = glideSeconds;

        RevController controller;
        controller.initialize(config);
        // One update above the cranking exit speed leaves Cranking for Idle.
        controller.update(800.0, 0.01);
        return controller;
    }
}

TEST(RevControllerTests, AlwaysRunningStartsCrankingWithoutANote) {
    RevController::Config config;
    config.cylinderCount = 4;
    config.revLimitRpm = 7000.0;
    config.idleRpm = 1000.0;
    config.crankingExitRpm = 400.0;
    config.maxCrankTime = 3.0;
    config.alwaysRunning = true;

    RevController controller;
    controller.initialize(config);

    // The engine must already be turning before any MIDI arrives, so the first
    // note is not delayed by a 1-2 second crank.
    EXPECT_EQ(controller.state(), RevController::State::Cranking);
    EXPECT_TRUE(controller.starterEnabled());

    controller.update(800.0, 0.01);
    EXPECT_EQ(controller.state(), RevController::State::Idle);
    EXPECT_FALSE(controller.starterEnabled());
}

TEST(RevControllerTests, DefaultConfigStillStartsOff) {
    // The CLI relies on cranking being triggered by the first note.
    RevController controller = makeController();
    EXPECT_EQ(controller.state(), RevController::State::Off);
}

TEST(RevControllerTests, GlideZeroSnapsImmediately) {
    RevController controller = makeRunningController(4, 7000.0, 0.0);
    controller.noteOn(45);                     // 3300 rpm on an inline-4
    controller.update(1000.0, 0.01);

    EXPECT_NEAR(controller.targetRpm(), 3300.0, 1E-3);
    EXPECT_NEAR(controller.glidedRpm(), 3300.0, 1E-3);
}

TEST(RevControllerTests, GlideRampsAtFullSpanPerGlideTime) {
    // glide = 1 s means the full idle..revLimit span (1000..7000 = 6000 rpm)
    // takes one second, i.e. 6000 rpm/s.
    RevController controller = makeRunningController(4, 7000.0, 1.0);
    controller.noteOn(45);                     // target 3300 rpm

    // Starting at idle (1000), reaching 3300 needs 2300 rpm => ~0.3833 s.
    EXPECT_NEAR(controller.glidedRpm(), 1000.0, 1E-3);

    controller.update(1000.0, 0.1);            // +600 rpm
    EXPECT_NEAR(controller.glidedRpm(), 1600.0, 1.0);

    controller.update(1600.0, 0.1);            // +600 rpm
    EXPECT_NEAR(controller.glidedRpm(), 2200.0, 1.0);

    // Long enough to arrive, and it must not overshoot.
    controller.update(2200.0, 5.0);
    EXPECT_NEAR(controller.glidedRpm(), 3300.0, 1E-3);
    EXPECT_NEAR(controller.targetRpm(), 3300.0, 1E-3);
}

TEST(RevControllerTests, GlideRampsDownwardToo) {
    RevController controller = makeRunningController(4, 7000.0, 1.0);
    controller.noteOn(57);                     // 6600 rpm
    controller.update(1000.0, 10.0);           // settle at the top
    ASSERT_NEAR(controller.glidedRpm(), 6600.0, 1E-3);

    controller.noteOff(57);
    controller.noteOn(45);                     // 3300 rpm
    controller.update(6600.0, 0.1);            // -600 rpm
    EXPECT_NEAR(controller.glidedRpm(), 6000.0, 1.0);

    controller.update(6000.0, 10.0);
    EXPECT_NEAR(controller.glidedRpm(), 3300.0, 1E-3);
}

TEST(RevControllerTests, VelocityScalesThrottle) {
    RevController controller = makeRunningController();
    controller.setVelocityToThrottleDepth(1.0);

    controller.noteOn(45, 1.0f);
    controller.update(1000.0, 0.01);
    EXPECT_NEAR(controller.throttle(), 1.0, 1E-6);

    controller.noteOff(45);
    controller.noteOn(45, 0.5f);
    controller.update(1000.0, 0.01);
    EXPECT_NEAR(controller.throttle(), 0.5, 1E-6);
}

TEST(RevControllerTests, VelocityDepthZeroIgnoresVelocity) {
    RevController controller = makeRunningController();
    controller.setVelocityToThrottleDepth(0.0);

    controller.noteOn(45, 0.1f);
    controller.update(1000.0, 0.01);
    EXPECT_NEAR(controller.throttle(), 1.0, 1E-6)
        << "with depth 0 the throttle must ignore velocity entirely";
}

TEST(RevControllerTests, ThrottleIsClosedWhenIdle) {
    RevController controller = makeRunningController();
    EXPECT_NEAR(controller.throttle(), 0.0, 1E-6);
}

TEST(RevControllerTests, PitchBendOffsetsTargetRpm) {
    RevController controller = makeRunningController(4, 12000.0, 0.0);
    controller.setPitchBendSemitones(0.0);
    controller.noteOn(45);
    controller.update(1000.0, 0.01);
    const double base = controller.targetRpm();
    EXPECT_NEAR(base, 3300.0, 1E-3);

    // +12 semitones doubles the firing frequency, hence the RPM.
    controller.setPitchBendSemitones(12.0);
    controller.update(base, 0.01);
    EXPECT_NEAR(controller.targetRpm(), 6600.0, 1E-1);

    // -12 semitones halves it.
    controller.setPitchBendSemitones(-12.0);
    controller.update(base, 0.01);
    EXPECT_NEAR(controller.targetRpm(), 1650.0, 1E-1);
}

TEST(RevControllerTests, PitchBendStillRespectsRevLimit) {
    RevController controller = makeRunningController(4, 7000.0, 0.0);
    controller.noteOn(57);                     // 6600 rpm, just under the limit
    controller.setPitchBendSemitones(12.0);    // would ask for 13200
    controller.update(1000.0, 0.01);

    EXPECT_NEAR(controller.targetRpm(), 7000.0, 1E-3)
        << "bend must not push past the rev limiter";
}

TEST(RevControllerTests, RevLimitIsSettableAtRuntime) {
    RevController controller = makeRunningController(4, 7000.0, 0.0);
    controller.noteOn(57);                     // 6600 rpm
    controller.update(1000.0, 0.01);
    EXPECT_NEAR(controller.targetRpm(), 6600.0, 1E-3);

    controller.setRevLimitRpm(5000.0);
    controller.update(1000.0, 0.01);
    EXPECT_NEAR(controller.targetRpm(), 5000.0, 1E-3);

    // The playable range tracks the new limit too.
    EXPECT_LT(controller.highestPlayableNote(), 57);
}
```

- [ ] **Step 2: Run to verify the tests fail**

```bash
cmake --build build-release --target engine-sim-test -j 2>&1 | tail -12
```

Expected: compile failure — no `alwaysRunning`, `glideSeconds`, `glidedRpm`,
`setVelocityToThrottleDepth`, `setPitchBendSemitones`, `setRevLimitRpm`, and `noteOn` takes
one argument.

- [ ] **Step 3: Extend the header**

In `tools/headless/rev_controller.h`, replace the `Config` struct and the public API block:

```cpp
    struct Config {
        int cylinderCount = 4;
        double revLimitRpm = 7000.0;
        double idleRpm = 1000.0;
        double crankingExitRpm = 400.0;
        double maxCrankTime = 3.0; // seconds before giving up on the starter

        // When true, initialize() starts the starter immediately instead of
        // waiting for the first note, so the engine is already idling when MIDI
        // arrives. The plugin sets this; the CLI does not.
        bool alwaysRunning = false;

        // Seconds to sweep the whole idleRpm..revLimitRpm span. 0 snaps
        // instantly (Phase 1 behaviour). Expressing glide over the full span
        // rather than per-interval keeps portamento speed independent of which
        // two notes are involved.
        double glideSeconds = 0.0;
    };

    void initialize(const Config &config);

    void noteOn(int midiNote, float velocity = 1.0f);
    void noteOff(int midiNote);
    void update(double measuredRpm, double dt);

    void setGlideSeconds(double seconds) { m_config.glideSeconds = seconds; }
    void setRevLimitRpm(double rpm) { m_config.revLimitRpm = rpm; }
    void setPitchBendSemitones(double semitones) { m_pitchBendSemitones = semitones; }
    void setVelocityToThrottleDepth(double depth) { m_velocityDepth = depth; }

    State state() const { return m_state; }

    // Commanded RPM for the held note, including pitch bend and the rev-limit
    // clamp. Not slew-limited -- see glidedRpm().
    double targetRpm() const;

    // The slew-limited RPM the dyno-hold constraint should be set to. Equals
    // targetRpm() once glide has caught up, and always when glideSeconds is 0.
    double glidedRpm() const { return m_glidedRpm; }

    bool starterEnabled() const { return m_state == State::Cranking; }
    bool ignitionEnabled() const { return m_state != State::Off; }
    double throttle() const;
    int highestPlayableNote() const;

    static double noteFrequency(int midiNote);
    static double noteToRpm(int midiNote, int cylinderCount);

private:
    struct HeldNote {
        int note = -1;
        float velocity = 1.0f;
    };

    Config m_config;
    State m_state = State::Off;
    std::vector<HeldNote> m_heldNotes; // ordered; back() has priority
    double m_crankTimer = 0.0;
    double m_glidedRpm = 0.0;
    double m_pitchBendSemitones = 0.0;
    double m_velocityDepth = 1.0;
};
```

- [ ] **Step 4: Implement the changes**

In `tools/headless/rev_controller.cpp`, replace `initialize`, `noteOn`, `noteOff`, `update`,
`targetRpm`, and add `throttle`:

```cpp
void RevController::initialize(const Config &config) {
    m_config = config;
    m_heldNotes.clear();
    m_crankTimer = 0.0;
    m_glidedRpm = config.idleRpm;
    m_pitchBendSemitones = 0.0;
    m_velocityDepth = 1.0;

    // Always-running mode cranks straight away so the first note is not stuck
    // behind a 1-2 second start-up.
    m_state = config.alwaysRunning ? State::Cranking : State::Off;
}

void RevController::noteOn(int midiNote, float velocity) {
    HeldNote held;
    held.note = midiNote;
    held.velocity = velocity;
    m_heldNotes.push_back(held);

    if (m_state == State::Off) {
        m_state = State::Cranking;
        m_crankTimer = 0.0;
    }
}

void RevController::noteOff(int midiNote) {
    for (auto it = m_heldNotes.rbegin(); it != m_heldNotes.rend(); ++it) {
        if (it->note == midiNote) {
            m_heldNotes.erase(std::next(it).base());
            break;
        }
    }

    if (m_heldNotes.empty() && m_state == State::Playing) {
        m_state = State::Idle;
    }
}

void RevController::update(double measuredRpm, double dt) {
    switch (m_state) {
    case State::Cranking:
        m_crankTimer += dt;
        if (measuredRpm >= m_config.crankingExitRpm
            || m_crankTimer >= m_config.maxCrankTime)
        {
            m_state = m_heldNotes.empty() ? State::Idle : State::Playing;
        }
        break;
    case State::Idle:
        if (!m_heldNotes.empty()) m_state = State::Playing;
        break;
    case State::Playing:
        if (m_heldNotes.empty()) m_state = State::Idle;
        break;
    case State::Off:
        break;
    }

    // Advance the glide slew toward the commanded target.
    const double target = targetRpm();
    if (m_config.glideSeconds <= 0.0 || dt <= 0.0) {
        m_glidedRpm = target;
        return;
    }

    const double span =
        std::max(1.0, m_config.revLimitRpm - m_config.idleRpm);
    const double maxDelta = (span / m_config.glideSeconds) * dt;
    const double delta = target - m_glidedRpm;

    if (std::abs(delta) <= maxDelta) m_glidedRpm = target;
    else m_glidedRpm += (delta > 0 ? maxDelta : -maxDelta);
}

double RevController::targetRpm() const {
    if (m_state == State::Playing && !m_heldNotes.empty()) {
        const double bent =
            noteFrequency(m_heldNotes.back().note)
            * std::pow(2.0, m_pitchBendSemitones / 12.0)
            * 120.0 / m_config.cylinderCount;
        return std::clamp(
            bent,
            m_config.idleRpm,
            std::max(m_config.revLimitRpm, m_config.idleRpm));
    }

    return m_config.idleRpm;
}

double RevController::throttle() const {
    if (m_state != State::Playing || m_heldNotes.empty()) return 0.0;

    // depth 0 ignores velocity entirely; depth 1 maps velocity straight to
    // throttle. In between, velocity lifts the throttle off a floor.
    const double velocity = (double)m_heldNotes.back().velocity;
    return 1.0 - m_velocityDepth * (1.0 - velocity);
}
```

Remove the now-redundant inline `throttle()` definition from the header if you left one there,
and confirm `<algorithm>` and `<cmath>` are still included in the `.cpp` (they are).

`highestPlayableNote()` already reads `m_config.revLimitRpm`, so `setRevLimitRpm` makes it
track automatically — no change needed there.

- [ ] **Step 5: Run the tests to verify they pass**

```bash
cmake --build build-release --target engine-sim-test -j
ctest --test-dir build-release -R 'RevController' --output-on-failure 2>&1 | tail -12
```

Expected: all `RevControllerTests` PASS — the pre-existing ones as well, since `targetRpm()`
kept its meaning and `noteOn`'s velocity argument defaults.

- [ ] **Step 6: Verify the CLI is unaffected and commit**

The CLI does not set `alwaysRunning` or glide, so its behaviour is unchanged.

```bash
cmake --build build-release --target engine-sim-cli -j
./build-release/engine-sim-cli assets/main.mr "45:2.0,52:2.0,57:2.0" /tmp/rev-after.wav | tail -4
cmp /tmp/conv-after.wav /tmp/rev-after.wav && echo "IDENTICAL" || echo "DIFFERS -- investigate"
ctest --test-dir build-release -E '^(GasSystemTests\.PressureEquilibriumMaxFlow|GasSystemTests\.PressureEquilibriumMaxFlowInfinite|GasSystemTests\.PressureEquilibriumMaxFlowInfiniteOverpressure|FunctionTests\.FunctionGaussianTest|SynthesizerTests\.SynthesizerSystemTestSingleThread|SynthesizerTests\.SynthesizerSystemTest)$' --output-on-failure | tail -3
git add tools/headless/rev_controller.h tools/headless/rev_controller.cpp test/rev_controller_tests.cpp
git commit -m "feat: glide, velocity, pitch bend and runtime rev limit in RevController"
```

---

### Task 9: Fix Simulator teardown so a plugin can free a voice

`~Simulator()` asserts `m_system == nullptr` and `m_dynoTorqueSamples == nullptr`, which is why
Phase 1's CLI deliberately skips `delete simulator`. Reading the actual teardown shows the bug is
narrower — and worse — than that workaround implies:

- `PistonEngineSimulator::destroy()` **does** free and null `m_system` correctly.
- But it **never calls `Simulator::destroy()`**, so `Synthesizer::destroy()` never runs and
  `m_dynoTorqueSamples` is never freed. The leaked Synthesizer is the expensive part: per exhaust
  channel it holds a `2 × taps` shift register and a `taps` impulse response (up to 10,000 floats
  each), plus input and audio ring buffers.
- That unfreed `m_dynoTorqueSamples` is the sole remaining assert blocking `delete simulator`.

A CLI that exits can ignore this. A plugin that reloads patches all session cannot: every load
would leak a Synthesizer. Fixing it lets Task 11's `EngineVoice` destructor simply
`delete m_simulator`, and lets the CLI drop its workaround.

**Files:**
- Modify: `src/simulator.cpp` (`Simulator::destroy()`)
- Modify: `src/piston_engine_simulator.cpp` (`PistonEngineSimulator::destroy()`)
- Modify: `tools/headless/main.cpp` (remove the `delete simulator` workaround)
- Create: `test/simulator_teardown_tests.cpp`
- Modify: `CMakeLists.txt` (add the test to `engine-sim-test`)

**Interfaces:**
- Consumes: nothing.
- Produces: `Simulator::releaseSimulation()` followed by `delete simulator` is safe and leak-free. Task 11's `~EngineVoice()` relies on this.

- [ ] **Step 1: Write the failing test**

Create `test/simulator_teardown_tests.cpp`:

```cpp
#include <gtest/gtest.h>

#include "../include/piston_engine_simulator.h"
#include "../include/simulator.h"

// These tests construct a Simulator without a loaded engine, which is enough to
// exercise the allocation done by initialize() and the teardown done by
// destroy(). A full engine needs the script compiler, which is covered
// elsewhere; the leak and the assert both live in this path.

TEST(SimulatorTeardownTests, DestroyClearsTheFieldsTheDestructorAsserts) {
    // ~Simulator() asserts both of these are null. Nothing used to null
    // m_dynoTorqueSamples, so `delete simulator` always aborted -- which is why
    // the Phase 1 CLI leaked its simulator on purpose.
    PistonEngineSimulator *simulator = new PistonEngineSimulator;

    Simulator::Parameters params;
    params.systemType = Simulator::SystemType::NsvOptimized;
    simulator->initialize(params);

    ASSERT_NE(simulator->getSystem(), nullptr);

    simulator->destroy();

    EXPECT_EQ(simulator->getSystem(), nullptr)
        << "m_system must be null after destroy()";

    // If either assert is still unsatisfied this delete aborts the test binary,
    // which is exactly the failure we are fixing.
    delete simulator;
}

TEST(SimulatorTeardownTests, ReleaseSimulationThenDeleteIsSafe) {
    // The sequence a plugin actually uses when retiring a voice.
    PistonEngineSimulator *simulator = new PistonEngineSimulator;

    Simulator::Parameters params;
    params.systemType = Simulator::SystemType::NsvOptimized;
    simulator->initialize(params);

    simulator->releaseSimulation();
    delete simulator;
}

TEST(SimulatorTeardownTests, DestroyIsIdempotent) {
    // releaseSimulation() already calls destroy(); a destructor or an explicit
    // second call must not double-free.
    PistonEngineSimulator *simulator = new PistonEngineSimulator;

    Simulator::Parameters params;
    params.systemType = Simulator::SystemType::NsvOptimized;
    simulator->initialize(params);

    simulator->destroy();
    simulator->destroy();
    simulator->destroy();

    delete simulator;
}

TEST(SimulatorTeardownTests, RepeatedLoadAndTeardownDoesNotGrowUnbounded) {
    // Stands in for a plugin session that loads many patches. This does not
    // measure memory -- it asserts the cycle completes without aborting, which
    // is the regression that matters. Run under a leak checker for the rest.
    for (int i = 0; i < 25; ++i) {
        PistonEngineSimulator *simulator = new PistonEngineSimulator;

        Simulator::Parameters params;
        params.systemType = Simulator::SystemType::NsvOptimized;
        simulator->initialize(params);
        simulator->releaseSimulation();

        delete simulator;
    }
}

TEST(SimulatorTeardownTests, GenericSystemTypeTearsDownToo) {
    PistonEngineSimulator *simulator = new PistonEngineSimulator;

    Simulator::Parameters params;
    params.systemType = Simulator::SystemType::Generic;
    simulator->initialize(params);
    simulator->destroy();

    EXPECT_EQ(simulator->getSystem(), nullptr);
    delete simulator;
}
```

- [ ] **Step 2: Register the test and run it to verify it fails**

In `CMakeLists.txt`, add to `add_executable(engine-sim-test ...)`:

```cmake
    test/simulator_teardown_tests.cpp
```

```bash
cmake -B build-release && cmake --build build-release --target engine-sim-test -j
ctest --test-dir build-release -R 'SimulatorTeardown' --output-on-failure 2>&1 | tail -20
```

Expected: the tests **abort** on the `assert(m_dynoTorqueSamples == nullptr)` in `~Simulator()`.
An assertion failure that kills the test binary is the expected starting state — note which
tests reported before the abort, because a hard abort can mask later tests in the same binary.

- [ ] **Step 3: Free the dyno torque samples in `Simulator::destroy()`**

In `src/simulator.cpp`, replace `Simulator::destroy()`:

```cpp
void Simulator::destroy() {
    m_synthesizer.destroy();

    // Allocated in initialize(); nothing used to free it, so ~Simulator()'s
    // assert(m_dynoTorqueSamples == nullptr) could never be satisfied and
    // `delete simulator` always aborted. Guarded and nulled so a second
    // destroy() -- releaseSimulation() calls this too -- cannot double-free.
    delete[] m_dynoTorqueSamples;
    m_dynoTorqueSamples = nullptr;
    m_lastDynoTorqueSample = 0;
}
```

- [ ] **Step 4: Make the subclass call the base**

`PistonEngineSimulator::destroy()` overrides `Simulator::destroy()` and never chains to it, so
the Synthesizer was never destroyed. In `src/piston_engine_simulator.cpp`, at the **end** of
`PistonEngineSimulator::destroy()`, after `m_delayFilters = nullptr;`:

```cpp
    // Chain to the base: this override previously replaced Simulator::destroy()
    // entirely, so Synthesizer::destroy() never ran and every simulator leaked
    // its audio buffers, filters and impulse-response arrays -- up to 10,000
    // floats per exhaust channel, twice over for the shift register.
    Simulator::destroy();
```

Do not remove anything already in that function — it correctly frees `m_system` and the
constraint arrays.

- [ ] **Step 5: Run the tests to verify they pass**

```bash
cmake --build build-release --target engine-sim-test -j
ctest --test-dir build-release -R 'SimulatorTeardown' --output-on-failure 2>&1 | tail -10
```

Expected: all five `SimulatorTeardownTests` PASS with no aborts.

- [ ] **Step 6: Drop the CLI workaround**

In `tools/headless/main.cpp`, replace the `simulator->releaseSimulation();` line and the long
comment that follows it (explaining why `delete simulator` was skipped) with:

```cpp
    simulator->releaseSimulation();
    delete simulator;
```

- [ ] **Step 7: Verify the CLI still renders identically and commit**

```bash
cmake --build build-release --target engine-sim-cli -j
./build-release/engine-sim-cli assets/main.mr "45:2.0,52:2.0,57:2.0" /tmp/teardown-after.wav | tail -4
echo "cli exit status: $?"
cmp /tmp/conv-after.wav /tmp/teardown-after.wav && echo "IDENTICAL" || echo "DIFFERS -- investigate"
```

Expected: exit status 0 (no abort from the destructor), the same three notes at 0.00% error, and
`IDENTICAL`.

Optionally confirm the leak is actually gone:

```bash
leaks --atExit -- ./build-release/engine-sim-cli assets/main.mr "45:1.0" /tmp/leakcheck.wav 2>&1 | grep -E "leaks for|total leaked" | tail -3
```

Expected: substantially fewer leaked bytes than before the fix. Some leaks remain — the script
compiler's node graph and piranha's allocator are out of scope for this task — so do not chase
zero.

```bash
ctest --test-dir build-release -E '^(GasSystemTests\.PressureEquilibriumMaxFlow|GasSystemTests\.PressureEquilibriumMaxFlowInfinite|GasSystemTests\.PressureEquilibriumMaxFlowInfiniteOverpressure|FunctionTests\.FunctionGaussianTest|SynthesizerTests\.SynthesizerSystemTestSingleThread|SynthesizerTests\.SynthesizerSystemTest)$' --output-on-failure | tail -3
git add src/simulator.cpp src/piston_engine_simulator.cpp tools/headless/main.cpp \
    test/simulator_teardown_tests.cpp CMakeLists.txt
git commit -m "fix: free the synthesizer and dyno samples on simulator teardown"
```

---

### Task 10: Plugin build skeleton — JUCE via FetchContent, builds and loads

Gets an empty-but-valid instrument plugin building and passing `pluginval` before any engine
code is wired in, so that later tasks debug audio rather than build systems.

**Files:**
- Modify: `CMakeLists.txt` (add the `BUILD_PLUGIN` option and `add_subdirectory(plugin)`)
- Create: `plugin/CMakeLists.txt`
- Create: `plugin/source/PluginProcessor.h`, `plugin/source/PluginProcessor.cpp`
- Modify: `.gitignore` (ignore the JUCE FetchContent cache if it lands in-tree)

**Interfaces:**
- Consumes: the `engine-sim`, `engine-sim-headless`, and `engine-sim-script-interpreter` targets.
- Produces: CMake option `BUILD_PLUGIN` (BOOL, default OFF); target `EngineSimVST` producing AU, VST3 and Standalone; class `EngineSimAudioProcessor : public juce::AudioProcessor`. Tasks 11–12 extend this class.

- [ ] **Step 1: Pin a concrete JUCE version**

Do not guess a tag. Query the real ones and take the newest stable 8.0.x:

```bash
git ls-remote --tags --refs https://github.com/juce-framework/JUCE.git \
  | awk -F/ '{print $NF}' | grep -E '^8\.[0-9]+\.[0-9]+$' | sort -V | tail -3
```

Use the last line of that output as `JUCE_VERSION` in the next step, and write the exact value
in — no variables left to resolve later. If the network is unavailable, `brew install juce` and
set `-DJUCE_DIR=$(brew --prefix juce)` instead, then skip FetchContent.

- [ ] **Step 2: Add the option to the root CMakeLists.txt**

In `CMakeLists.txt`, next to the existing `option(BUILD_APP ...)`:

```cmake
# The JUCE plugin is opt-in: it pulls a large dependency and is not needed to
# build or test the simulation core.
option(BUILD_PLUGIN "Build the JUCE audio plugin" OFF)
```

At the end of the file:

```cmake
if (BUILD_PLUGIN)
    add_subdirectory(plugin)
endif (BUILD_PLUGIN)
```

- [ ] **Step 3: Write plugin/CMakeLists.txt**

Create `plugin/CMakeLists.txt`, substituting the tag from Step 1 for `8.0.4`:

```cmake
include(FetchContent)

# JUCE is fetched rather than vendored: it is ~500 MB of submodule that only
# this optional target needs. Override FETCHCONTENT_BASE_DIR to share one clone
# between build directories, or set JUCE_DIR to use a local install offline.
if (DEFINED JUCE_DIR)
    add_subdirectory(${JUCE_DIR} juce EXCLUDE_FROM_ALL)
else ()
    FetchContent_Declare(JUCE
        GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
        GIT_TAG        8.0.4
        GIT_SHALLOW    TRUE)
    FetchContent_MakeAvailable(JUCE)
endif ()

juce_add_plugin(EngineSimVST
    PLUGIN_MANUFACTURER_CODE  EsVs
    PLUGIN_CODE               EsV1
    FORMATS                   AU VST3 Standalone
    PRODUCT_NAME              "Engine Sim"
    COMPANY_NAME              "engine-sim"
    IS_SYNTH                  TRUE
    NEEDS_MIDI_INPUT          TRUE
    NEEDS_MIDI_OUTPUT         FALSE
    IS_MIDI_EFFECT            FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS FALSE
    COPY_PLUGIN_AFTER_BUILD   TRUE)

target_sources(EngineSimVST PRIVATE
    source/PluginProcessor.cpp
    source/PluginProcessor.h)

target_compile_features(EngineSimVST PRIVATE cxx_std_17)

target_compile_definitions(EngineSimVST PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0
    # No editor of its own yet; Phase 3 replaces this with a real UI.
    JUCE_DISPLAY_SPLASH_SCREEN=0)

target_link_libraries(EngineSimVST PRIVATE
    engine-sim
    engine-sim-headless
    engine-sim-script-interpreter
    juce::juce_audio_utils
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_lto_flags)
```

- [ ] **Step 4: Write the minimal processor**

Create `plugin/source/PluginProcessor.h`:

```cpp
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

class EngineSimAudioProcessor : public juce::AudioProcessor {
public:
    EngineSimAudioProcessor();
    ~EngineSimAudioProcessor() override;

    void prepareToPlay(double sampleRate, int maximumExpectedSamplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported(const BusesLayout &layouts) const override;

    void processBlock(juce::AudioBuffer<float> &, juce::MidiBuffer &) override;

    juce::AudioProcessorEditor *createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "Engine Sim"; }

    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String &) override {}

    void getStateInformation(juce::MemoryBlock &) override;
    void setStateInformation(const void *, int) override;

private:
    double m_hostSampleRate = 44100.0;
    int m_maxBlockSize = 512;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(EngineSimAudioProcessor)
};
```

Create `plugin/source/PluginProcessor.cpp`:

```cpp
#include "PluginProcessor.h"

EngineSimAudioProcessor::EngineSimAudioProcessor()
    : AudioProcessor(BusesProperties()
        .withOutput("Output", juce::AudioChannelSet::stereo(), true))
{
}

EngineSimAudioProcessor::~EngineSimAudioProcessor() = default;

void EngineSimAudioProcessor::prepareToPlay(
    double sampleRate, int maximumExpectedSamplesPerBlock)
{
    m_hostSampleRate = sampleRate;
    m_maxBlockSize = maximumExpectedSamplesPerBlock;
}

void EngineSimAudioProcessor::releaseResources() {
}

bool EngineSimAudioProcessor::isBusesLayoutSupported(
    const BusesLayout &layouts) const
{
    // The engine is a single-channel source; mono and stereo outputs are both
    // fine and the same signal is written to every channel.
    const juce::AudioChannelSet &out = layouts.getMainOutputChannelSet();
    return out == juce::AudioChannelSet::mono()
        || out == juce::AudioChannelSet::stereo();
}

void EngineSimAudioProcessor::processBlock(
    juce::AudioBuffer<float> &buffer, juce::MidiBuffer &)
{
    juce::ScopedNoDenormals noDenormals;
    buffer.clear();
}

juce::AudioProcessorEditor *EngineSimAudioProcessor::createEditor() {
    // Phase 3 replaces this with the gauge-cluster UI.
    return new juce::GenericAudioProcessorEditor(*this);
}

void EngineSimAudioProcessor::getStateInformation(juce::MemoryBlock &) {
}

void EngineSimAudioProcessor::setStateInformation(const void *, int) {
}

juce::AudioProcessor *JUCE_CALLTYPE createPluginFilter() {
    return new EngineSimAudioProcessor();
}
```

- [ ] **Step 5: Build it**

```bash
cmake -B build-plugin -DCMAKE_BUILD_TYPE=Release -DBUILD_PLUGIN=ON \
    -DBUILD_APP=OFF -DPIRANHA_ENABLED=ON -DDISCORD_ENABLED=OFF -DDTV=OFF \
    -DBISON_EXECUTABLE="$(brew --prefix bison)/bin/bison" \
    -DFLEX_EXECUTABLE="$(brew --prefix flex)/bin/flex"
cmake --build build-plugin --target EngineSimVST_AU EngineSimVST_VST3 -j 2>&1 | tail -15
```

Expected: both formats link. The first configure downloads JUCE and takes several minutes.

- [ ] **Step 6: Validate the empty plugin loads**

```bash
brew install --cask pluginval 2>/dev/null || brew install pluginval 2>/dev/null || \
  echo "install pluginval manually from https://github.com/Tracktion/pluginval/releases"
VST3=$(find build-plugin -name "*.vst3" -maxdepth 6 | head -1)
echo "validating $VST3"
pluginval --strictness-level 5 --validate-in-process --validate "$VST3" 2>&1 | tail -20
```

Expected: `ALL TESTS PASSED`. An empty processor that clears its buffer must pass cleanly; if it
does not, fix it now — every later failure would otherwise be ambiguous.

- [ ] **Step 7: Ignore build artifacts and commit**

Add to `.gitignore`:

```
build-plugin/
```

```bash
git add .gitignore CMakeLists.txt plugin/
git commit -m "build: JUCE plugin skeleton with AU/VST3/Standalone targets"
```

---

### Task 11: EngineLoader — off-thread compile, crank to idle, atomic publish

Compiling a `.mr` takes ~1 s and cranking to idle takes 1–2 s of simulated time. Neither may
happen on the audio thread. This task builds the voice off-thread and hands it over by an atomic
pointer swap, so audio never stalls and the previous patch keeps playing until the new one is
ready.

**Files:**
- Create: `plugin/source/EngineVoice.h`, `plugin/source/EngineVoice.cpp`
- Create: `plugin/source/EngineLoader.h`, `plugin/source/EngineLoader.cpp`
- Modify: `plugin/CMakeLists.txt` (add the new sources)

**Interfaces:**
- Consumes: `Simulator::setAudioSampleRate` / `setAudioBufferSize` (Task 4); `headless::SynthTap` (Task 5); `headless::readWavPcm16` / `extractChannel` (Task 6); `es_script::Compiler::setAssetRoot` / `setErrorLogPath` / `resetOutput` / `compileMutex` (Task 7); `headless::RevController` with `Config::alwaysRunning` (Task 8).
- Produces:
  - `EngineVoice` with `bool load(const juce::File &script, const juce::File &assetRoot, double sampleRate, int maxBlockSize, juce::String *error)`, `void crankToIdle(double seconds)`, `headless::RevController &controller()`, `Simulator *simulator()`, `Engine *engine()`, `headless::SynthTap &tap()`, `double revLimitRpm() const`, `int cylinderCount() const`.
  - `EngineLoader` with `void start(const juce::File &script, const juce::File &assetRoot, double sampleRate, int maxBlockSize)`, `std::unique_ptr<EngineVoice> takeReadyVoice()`, `bool isLoading() const`, `juce::String lastError() const`.
  - Task 12 calls `takeReadyVoice()` from `processBlock` and the voice accessors.

- [ ] **Step 1: Write EngineVoice**

Create `plugin/source/EngineVoice.h`:

```cpp
#pragma once

#include <juce_core/juce_core.h>

#include "../../include/engine.h"
#include "../../include/simulator.h"
#include "../../scripting/include/compiler.h"
#include "../../tools/headless/rev_controller.h"
#include "../../tools/headless/synth_tap.h"

#include <memory>

// One engine instance: compiled script, simulator, voice logic and audio tap.
// Construction is expensive and happens on a background thread (EngineLoader);
// once loaded, every method here is cheap enough for the audio thread.
class EngineVoice {
public:
    EngineVoice();
    ~EngineVoice();

    // Compiles `script`, builds the simulator at `sampleRate`, and loads impulse
    // responses. Returns false and fills `error` on failure. Background thread
    // only -- the caller must hold es_script::Compiler::compileMutex().
    bool load(
        const juce::File &script,
        const juce::File &assetRoot,
        double sampleRate,
        int maxBlockSize,
        juce::String *error);

    // Runs the starter until the engine catches and settles at idle, discarding
    // the audio. Background thread only.
    void crankToIdle(double seconds);

    headless::RevController &controller() { return m_controller; }
    headless::SynthTap &tap() { return m_tap; }
    Simulator *simulator() { return m_simulator; }
    Engine *engine() { return m_engine; }

    double revLimitRpm() const { return m_revLimitRpm; }
    int cylinderCount() const { return m_cylinderCount; }
    int baseSimulationFrequency() const { return m_baseSimulationFrequency; }

private:
    std::unique_ptr<es_script::Compiler> m_compiler;
    Simulator *m_simulator = nullptr;
    Engine *m_engine = nullptr;

    headless::RevController m_controller;
    headless::SynthTap m_tap;

    double m_revLimitRpm = 7000.0;
    int m_cylinderCount = 4;
    int m_baseSimulationFrequency = 10000;

    JUCE_DECLARE_NON_COPYABLE(EngineVoice)
};
```

Create `plugin/source/EngineVoice.cpp`:

```cpp
#include "EngineVoice.h"

#include "../../include/units.h"

#include <vector>

EngineVoice::EngineVoice() = default;

EngineVoice::~EngineVoice() {
    if (m_simulator != nullptr) {
        // Safe to delete because Task 9 made destroy() chain to
        // Simulator::destroy() and free m_dynoTorqueSamples. Before that fix
        // this aborted on an assert, which is why Phase 1's CLI leaked its
        // simulator on purpose. A plugin reloads patches all session, so the
        // leak was not survivable here.
        m_simulator->releaseSimulation();
        delete m_simulator;
        m_simulator = nullptr;
    }

    if (m_compiler != nullptr) {
        const std::lock_guard<std::mutex> lock(es_script::Compiler::compileMutex());
        m_compiler->destroy();
        m_compiler.reset();
        es_script::Compiler::resetOutput();
    }
}

bool EngineVoice::load(
    const juce::File &script,
    const juce::File &assetRoot,
    double sampleRate,
    int maxBlockSize,
    juce::String *error)
{
    // The Output singleton is process-wide and destroy() does not clear it, so a
    // stale engine pointer from a previous load would look like success here.
    es_script::Compiler::resetOutput();

    m_compiler = std::make_unique<es_script::Compiler>();
    m_compiler->setAssetRoot(assetRoot.getFullPathName().toStdString());
    m_compiler->setErrorLogPath(
        juce::File::getSpecialLocation(juce::File::tempDirectory)
            .getChildFile("engine-sim-vst-script-errors.log")
            .getFullPathName().toStdString());
    m_compiler->initialize();

    if (!m_compiler->compile(script.getFullPathName().toStdString())) {
        *error = "Script compilation failed: " + script.getFileName();
        return false;
    }

    es_script::Compiler::Output out = m_compiler->execute();
    if (out.engine == nullptr || out.vehicle == nullptr
        || out.transmission == nullptr)
    {
        *error = "Script produced no engine: " + script.getFileName();
        return false;
    }

    m_engine = out.engine;
    m_simulator = m_engine->createSimulator(out.vehicle, out.transmission);

    m_baseSimulationFrequency = (int)m_engine->getSimulationFrequency();
    m_simulator->setSimulationFrequency(m_baseSimulationFrequency);

    // Must precede loadSimulation(), which is what builds the Synthesizer.
    m_simulator->setAudioSampleRate(sampleRate);
    m_simulator->setAudioBufferSize((int)sampleRate);

    Synthesizer::AudioParameters audioParams =
        m_simulator->synthesizer().getAudioParameters();
    audioParams.inputSampleNoise = (float)m_engine->getInitialJitter();
    audioParams.airNoise = (float)m_engine->getInitialNoise();
    audioParams.dF_F_mix = (float)m_engine->getInitialHighFrequencyGain();
    m_simulator->synthesizer().setAudioParameters(audioParams);

    for (int i = 0; i < m_engine->getExhaustSystemCount(); ++i) {
        ImpulseResponse *response =
            m_engine->getExhaustSystem(i)->getImpulseResponse();

        headless::WavData ir;
        std::vector<int16_t> channel;
        const bool ok =
            headless::readWavPcm16(response->getFilename(), &ir)
            && headless::extractChannel(ir, 0, &channel)
            && !channel.empty();

        if (!ok) {
            // An uninitialized ConvolutionFilter used to null-write; Task 2 made
            // that safe, but a silent channel is still wrong, so fall back to an
            // identity response rather than no response.
            const int16_t identity[1] = { 32767 };
            m_simulator->synthesizer().initializeImpulseResponse(
                identity, 1, (float)response->getVolume(), i);
            continue;
        }

        m_simulator->synthesizer().initializeImpulseResponse(
            channel.data(), (unsigned int)channel.size(),
            (float)response->getVolume(), i);
    }

    headless::RevController::Config config;
    config.cylinderCount = m_engine->getCylinderCount();
    config.revLimitRpm =
        units::toRpm(m_engine->getIgnitionModule()->getRevLimit());
    config.idleRpm = 1000.0;
    config.crankingExitRpm = 400.0;
    config.maxCrankTime = 3.0;
    config.alwaysRunning = true;   // engine idles before the first note
    config.glideSeconds = 0.0;
    m_controller.initialize(config);

    m_revLimitRpm = config.revLimitRpm;
    m_cylinderCount = config.cylinderCount;

    m_tap.initialize(&m_simulator->synthesizer(), maxBlockSize);

    return true;
}

void EngineVoice::crankToIdle(double seconds) {
    if (m_simulator == nullptr || m_engine == nullptr) return;

    const double frameDt = 1.0 / 60.0;
    const int frames = (int)(seconds / frameDt);

    for (int i = 0; i < frames; ++i) {
        m_controller.update(m_engine->getRpm(), frameDt);

        m_simulator->m_starterMotor.m_enabled = m_controller.starterEnabled();
        m_engine->getIgnitionModule()->m_enabled = m_controller.ignitionEnabled();
        m_engine->setSpeedControl(m_controller.throttle());

        const bool dynoActive =
            m_controller.state() == headless::RevController::State::Playing
            || m_controller.state() == headless::RevController::State::Idle;
        m_simulator->m_dyno.m_enabled = dynoActive;
        m_simulator->m_dyno.m_hold = dynoActive;
        m_simulator->m_dyno.m_rotationSpeed =
            units::rpm(m_controller.glidedRpm());

        m_simulator->startFrame(frameDt);
        while (m_simulator->simulateStep()) { /* run the frame */ }
        m_simulator->endFrame();

        // Render and discard: this fills the DSP filter state so the first real
        // block is not a burst of transients, and keeps the input ring from
        // overflowing during the crank.
        m_tap.render(2048);
        m_tap.reset();
    }
}
```

- [ ] **Step 2: Write EngineLoader**

Create `plugin/source/EngineLoader.h`:

```cpp
#pragma once

#include <juce_core/juce_core.h>

#include "EngineVoice.h"

#include <atomic>
#include <memory>

// Builds an EngineVoice on a background thread and publishes it for the audio
// thread to pick up. The audio thread only ever does an atomic exchange, so a
// slow or failed load never interrupts the voice already playing.
class EngineLoader : private juce::Thread {
public:
    EngineLoader();
    ~EngineLoader() override;

    void start(
        const juce::File &script,
        const juce::File &assetRoot,
        double sampleRate,
        int maxBlockSize);

    // Audio-thread safe. Returns the finished voice exactly once, or nullptr.
    std::unique_ptr<EngineVoice> takeReadyVoice();

    bool isLoading() const { return m_loading.load(); }
    juce::String lastError() const;

private:
    void run() override;

    juce::File m_script, m_assetRoot;
    double m_sampleRate = 44100.0;
    int m_maxBlockSize = 512;

    std::atomic<bool> m_loading { false };
    std::atomic<EngineVoice *> m_ready { nullptr };

    juce::CriticalSection m_errorLock;
    juce::String m_lastError;

    JUCE_DECLARE_NON_COPYABLE(EngineLoader)
};
```

Create `plugin/source/EngineLoader.cpp`:

```cpp
#include "EngineLoader.h"

EngineLoader::EngineLoader() : juce::Thread("engine-sim-loader") {}

EngineLoader::~EngineLoader() {
    stopThread(5000);
    delete m_ready.exchange(nullptr);
}

void EngineLoader::start(
    const juce::File &script,
    const juce::File &assetRoot,
    double sampleRate,
    int maxBlockSize)
{
    stopThread(5000);

    m_script = script;
    m_assetRoot = assetRoot;
    m_sampleRate = sampleRate;
    m_maxBlockSize = maxBlockSize;

    // Drop any voice the audio thread never collected.
    delete m_ready.exchange(nullptr);

    m_loading.store(true);
    startThread();
}

std::unique_ptr<EngineVoice> EngineLoader::takeReadyVoice() {
    return std::unique_ptr<EngineVoice>(m_ready.exchange(nullptr));
}

juce::String EngineLoader::lastError() const {
    const juce::ScopedLock lock(m_errorLock);
    return m_lastError;
}

void EngineLoader::run() {
    auto voice = std::make_unique<EngineVoice>();
    juce::String error;

    bool ok;
    {
        // Compilation is not reentrant: it mutates the Compiler::Output
        // singleton and piranha's global allocator.
        const std::lock_guard<std::mutex> lock(
            es_script::Compiler::compileMutex());
        ok = voice->load(m_script, m_assetRoot, m_sampleRate, m_maxBlockSize,
                         &error);
    }

    if (ok && !threadShouldExit()) {
        // Crank here, off the audio thread, so the engine is already idling
        // when the first note arrives. Bounded: a failure to catch within this
        // window is a load error, not a stall.
        voice->crankToIdle(3.0);

        if (voice->engine()->getRpm() < 100.0) {
            ok = false;
            error = "Engine failed to start within 3 s: "
                + m_script.getFileName();
        }
    }

    {
        const juce::ScopedLock lock(m_errorLock);
        m_lastError = ok ? juce::String() : error;
    }

    if (ok && !threadShouldExit()) {
        delete m_ready.exchange(voice.release());
    }

    m_loading.store(false);
}
```

- [ ] **Step 3: Register the sources and build**

In `plugin/CMakeLists.txt`, extend `target_sources(EngineSimVST PRIVATE ...)`:

```cmake
    source/EngineVoice.cpp
    source/EngineVoice.h
    source/EngineLoader.cpp
    source/EngineLoader.h
```

```bash
cmake --build build-plugin --target EngineSimVST_VST3 -j 2>&1 | tail -15
```

Expected: links clean. Nothing calls the loader yet, so behaviour is unchanged.

- [ ] **Step 4: Commit**

```bash
git add plugin/
git commit -m "feat: off-thread engine loader with atomic voice hand-off"
```

---

### Task 12: Parameters

All five automatable parameters in one place, exposed through an
`AudioProcessorValueTreeState` so Task 14 gets state save/load almost for free and Phase 3's UI
has something to bind to.

**Files:**
- Create: `plugin/source/Parameters.h`
- Modify: `plugin/source/PluginProcessor.h`, `plugin/source/PluginProcessor.cpp`
- Modify: `plugin/CMakeLists.txt`

**Interfaces:**
- Consumes: nothing.
- Produces: namespace `params` with `juce::AudioProcessorValueTreeState::ParameterLayout createLayout()` and the ID constants `glide`, `revLimit`, `velocityDepth`, `bendRange`, `outputGain`. `EngineSimAudioProcessor::apvts` is a public member. Task 13 reads the raw parameter pointers; Task 14 serializes `apvts.state`.

- [ ] **Step 1: Write Parameters.h**

Create `plugin/source/Parameters.h`:

```cpp
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

namespace params {

// Parameter IDs. Changing any of these breaks saved host sessions.
inline constexpr const char *glide         = "glide";
inline constexpr const char *revLimit      = "revLimit";
inline constexpr const char *velocityDepth = "velocityDepth";
inline constexpr const char *bendRange     = "bendRange";
inline constexpr const char *outputGain    = "outputGain";

inline juce::AudioProcessorValueTreeState::ParameterLayout createLayout() {
    std::vector<std::unique_ptr<juce::RangedAudioParameter>> p;

    // Time to sweep the whole idle..rev-limit span. 0 reproduces Phase 1's
    // instant dyno snap, which the user approved as the baseline.
    p.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { glide, 1 }, "Glide",
        juce::NormalisableRange<float>(0.0f, 500.0f, 1.0f), 0.0f,
        juce::AudioParameterFloatAttributes().withLabel("ms")));

    // Note cap. Defaults to 7000 but Task 14 resets it to the loaded engine's
    // own rev_limit, since that is the value that keeps pitch intact.
    p.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { revLimit, 1 }, "Rev Limit",
        juce::NormalisableRange<float>(1000.0f, 12000.0f, 10.0f), 7000.0f,
        juce::AudioParameterFloatAttributes().withLabel("rpm")));

    p.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { velocityDepth, 1 }, "Velocity to Throttle",
        juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f), 1.0f));

    p.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { bendRange, 1 }, "Pitch Bend Range",
        juce::NormalisableRange<float>(0.0f, 12.0f, 1.0f), 2.0f,
        juce::AudioParameterFloatAttributes().withLabel("semitones")));

    p.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { outputGain, 1 }, "Output Gain",
        juce::NormalisableRange<float>(-24.0f, 24.0f, 0.1f), 0.0f,
        juce::AudioParameterFloatAttributes().withLabel("dB")));

    return { p.begin(), p.end() };
}

} /* namespace params */
```

- [ ] **Step 2: Hold the state in the processor**

In `plugin/source/PluginProcessor.h`, add `#include "Parameters.h"`, then a public member and
cached raw pointers:

```cpp
    juce::AudioProcessorValueTreeState apvts;

private:
    // Cached in the constructor: getRawParameterValue does a string lookup, which
    // must not happen per block.
    std::atomic<float> *m_glide = nullptr;
    std::atomic<float> *m_revLimit = nullptr;
    std::atomic<float> *m_velocityDepth = nullptr;
    std::atomic<float> *m_bendRange = nullptr;
    std::atomic<float> *m_outputGain = nullptr;
```

In `plugin/source/PluginProcessor.cpp`, extend the constructor:

```cpp
EngineSimAudioProcessor::EngineSimAudioProcessor()
    : AudioProcessor(BusesProperties()
        .withOutput("Output", juce::AudioChannelSet::stereo(), true))
    , apvts(*this, nullptr, "state", params::createLayout())
{
    m_glide         = apvts.getRawParameterValue(params::glide);
    m_revLimit      = apvts.getRawParameterValue(params::revLimit);
    m_velocityDepth = apvts.getRawParameterValue(params::velocityDepth);
    m_bendRange     = apvts.getRawParameterValue(params::bendRange);
    m_outputGain    = apvts.getRawParameterValue(params::outputGain);
}
```

- [ ] **Step 3: Register and build**

Add `source/Parameters.h` to `target_sources` in `plugin/CMakeLists.txt`, then:

```bash
cmake --build build-plugin --target EngineSimVST_VST3 EngineSimVST_Standalone -j 2>&1 | tail -8
```

Expected: links clean.

- [ ] **Step 4: Verify the parameters appear and commit**

```bash
VST3=$(find build-plugin -name "*.vst3" -maxdepth 6 | head -1)
pluginval --strictness-level 5 --validate-in-process --validate "$VST3" 2>&1 | tail -12
```

Expected: `ALL TESTS PASSED`. pluginval exercises parameter get/set, automation and
out-of-range values, so this is a real check that the ranges are sane.

```bash
git add plugin/
git commit -m "feat: plugin parameters for glide, rev limit, velocity, bend and gain"
```

---

### Task 13: processBlock — voice swap, sample-accurate MIDI, CPU safety valve

The heart of the plugin. Physics runs synchronously here, MIDI is applied at exact sample
offsets by splitting the block, and a self-measuring safety valve degrades physics granularity
rather than dropping audio.

**Two correctness traps to avoid:**
1. The safety valve must scale the **simulation frequency**, never `dt`. `startFrame` computes
   `steps = round(dt × simulationSpeed / timestep)`, so shrinking `dt` would advance *simulated
   time* more slowly and drop the pitch. Elapsed time stays truthful; only step size degrades.
2. A sub-block can be as short as 1 sample, which rounds to 0 physics steps. Enforce a minimum
   sub-block length and defer MIDI events that land inside it to the next boundary.

**Files:**
- Modify: `plugin/source/PluginProcessor.h`, `plugin/source/PluginProcessor.cpp`

**Interfaces:**
- Consumes: `EngineVoice`, `EngineLoader` (Task 11); the cached parameter pointers (Task 12); `headless::RevController::setGlideSeconds` / `setRevLimitRpm` / `setPitchBendSemitones` / `setVelocityToThrottleDepth` / `glidedRpm` (Task 8); `SynthTap::render` / `drain` (Task 5).
- Produces: a working instrument. `double currentQualityScale() const` is exposed read-only for Phase 3's UI.

- [ ] **Step 1: Declare the new members**

In `plugin/source/PluginProcessor.h`, add includes for `EngineLoader.h`, then:

```cpp
    // Read-only view of the safety valve, for Phase 3's UI.
    double currentQualityScale() const { return m_qualityScale.load(); }

private:
    // Smallest sub-block worth simulating. A 1-sample sub-block rounds to zero
    // physics steps, so MIDI events closer together than this are applied at the
    // next boundary instead.
    static constexpr int MinSubBlock = 32;

    void renderSubBlock(float *out, int numSamples);
    void applyControls();
    void updateQualityScale(double blockSeconds, double elapsedSeconds);

    EngineLoader m_loader;
    std::unique_ptr<EngineVoice> m_voice;

    std::atomic<double> m_qualityScale { 1.0 };
    int m_appliedSimFrequency = 0;
    std::vector<float> m_monoScratch;
```

- [ ] **Step 2: Implement processBlock and its helpers**

In `plugin/source/PluginProcessor.cpp`, add `#include "../../include/units.h"` and
`#include <chrono>`, then replace `prepareToPlay`, `releaseResources` and `processBlock`:

```cpp
void EngineSimAudioProcessor::prepareToPlay(
    double sampleRate, int maximumExpectedSamplesPerBlock)
{
    m_hostSampleRate = sampleRate;
    m_maxBlockSize = maximumExpectedSamplesPerBlock;
    m_monoScratch.assign((size_t)juce::jmax(1, maximumExpectedSamplesPerBlock), 0.0f);

    // The engine was built for a specific sample rate, so a rate change means a
    // reload. Task 14 stores the script path; until then there may be no voice.
    m_voice.reset();
    m_qualityScale.store(1.0);
    m_appliedSimFrequency = 0;
}

void EngineSimAudioProcessor::releaseResources() {
    m_voice.reset();
}

void EngineSimAudioProcessor::applyControls() {
    EngineVoice *voice = m_voice.get();
    headless::RevController &controller = voice->controller();
    Simulator *simulator = voice->simulator();
    Engine *engine = voice->engine();

    simulator->m_starterMotor.m_enabled = controller.starterEnabled();
    engine->getIgnitionModule()->m_enabled = controller.ignitionEnabled();
    engine->setSpeedControl(controller.throttle());

    const bool dynoActive =
        controller.state() == headless::RevController::State::Playing
        || controller.state() == headless::RevController::State::Idle;
    simulator->m_dyno.m_enabled = dynoActive;
    simulator->m_dyno.m_hold = dynoActive;

    // glidedRpm(), not targetRpm(): the slew-limited value is what produces
    // portamento while keeping the dyno constraint stiff enough for exact pitch.
    simulator->m_dyno.m_rotationSpeed = units::rpm(controller.glidedRpm());
}

void EngineSimAudioProcessor::renderSubBlock(float *out, int numSamples) {
    if (numSamples <= 0) return;

    EngineVoice *voice = m_voice.get();
    const double dt = numSamples / m_hostSampleRate;

    voice->controller().update(voice->engine()->getRpm(), dt);
    applyControls();

    // dt is the true elapsed time and is never scaled -- see the header note.
    voice->simulator()->startFrame(dt);
    while (voice->simulator()->simulateStep()) { /* run the frame */ }
    voice->simulator()->endFrame();

    voice->tap().render(numSamples);
    voice->tap().drain(out, numSamples);
}

void EngineSimAudioProcessor::updateQualityScale(
    double blockSeconds, double elapsedSeconds)
{
    if (blockSeconds <= 0.0) return;

    const double load = elapsedSeconds / blockSeconds;
    double scale = m_qualityScale.load();

    // Hysteresis: setSimulationFrequency feeds Synthesizer::setInputSampleRate,
    // which takes a mutex when the value actually changes, so the scale must
    // move rarely rather than every block.
    if (load > 0.75) scale *= 0.9;
    else if (load < 0.4) scale *= 1.05;

    scale = juce::jlimit(0.5, 1.0, scale);
    m_qualityScale.store(scale);

    const int target =
        juce::jmax(1000, (int)(m_voice->baseSimulationFrequency() * scale));
    if (target != m_appliedSimFrequency) {
        m_voice->simulator()->setSimulationFrequency(target);
        m_appliedSimFrequency = target;
    }
}

void EngineSimAudioProcessor::processBlock(
    juce::AudioBuffer<float> &buffer, juce::MidiBuffer &midi)
{
    juce::ScopedNoDenormals noDenormals;

    const int numSamples = buffer.getNumSamples();
    buffer.clear();

    // Pick up a voice the loader finished. Atomic exchange only -- no allocation
    // and no lock on the audio thread. The old voice is destroyed here, which
    // does free memory; that is acceptable because it happens once per patch
    // load, not per block. (If it ever shows up as a glitch, hand the retiring
    // voice back to the loader thread to delete.)
    if (auto ready = m_loader.takeReadyVoice()) {
        m_voice = std::move(ready);
        m_appliedSimFrequency = 0;
        m_qualityScale.store(1.0);
    }

    if (m_voice == nullptr || numSamples == 0) return;

    if ((int)m_monoScratch.size() < numSamples) {
        // The host handed us a bigger block than it promised. Grow once and
        // accept the one-off allocation rather than truncating the block.
        m_monoScratch.assign((size_t)numSamples, 0.0f);
    }

    headless::RevController &controller = m_voice->controller();
    controller.setGlideSeconds(m_glide->load() / 1000.0);
    controller.setRevLimitRpm(m_revLimit->load());
    controller.setVelocityToThrottleDepth(m_velocityDepth->load());

    const auto start = std::chrono::steady_clock::now();

    int cursor = 0;
    for (const juce::MidiMessageMetadata metadata : midi) {
        const int offset = juce::jlimit(0, numSamples, metadata.samplePosition);

        // Only split when there is enough room for the physics to advance.
        if (offset - cursor >= MinSubBlock) {
            renderSubBlock(m_monoScratch.data() + cursor, offset - cursor);
            cursor = offset;
        }

        const juce::MidiMessage message = metadata.getMessage();
        if (message.isNoteOn()) {
            controller.noteOn(message.getNoteNumber(), message.getFloatVelocity());
        }
        else if (message.isNoteOff()) {
            controller.noteOff(message.getNoteNumber());
        }
        else if (message.isAllNotesOff() || message.isAllSoundOff()) {
            for (int note = 0; note < 128; ++note) controller.noteOff(note);
        }
        else if (message.isPitchWheel()) {
            const double normalized =
                (message.getPitchWheelValue() - 8192) / 8192.0;
            controller.setPitchBendSemitones(normalized * m_bendRange->load());
        }
    }

    renderSubBlock(m_monoScratch.data() + cursor, numSamples - cursor);

    const double elapsed =
        std::chrono::duration<double>(
            std::chrono::steady_clock::now() - start).count();
    updateQualityScale(numSamples / m_hostSampleRate, elapsed);

    const float gain =
        juce::Decibels::decibelsToGain(m_outputGain->load(), -24.0f);
    for (int channel = 0; channel < buffer.getNumChannels(); ++channel) {
        buffer.copyFrom(channel, 0, m_monoScratch.data(), numSamples, gain);
    }
}
```

- [ ] **Step 3: Build and validate**

```bash
cmake --build build-plugin --target EngineSimVST_VST3 EngineSimVST_Standalone -j 2>&1 | tail -10
VST3=$(find build-plugin -name "*.vst3" -maxdepth 6 | head -1)
pluginval --strictness-level 5 --validate-in-process --validate "$VST3" 2>&1 | tail -15
```

Expected: `ALL TESTS PASSED`. With no `.mr` loaded there is still no voice, so pluginval sees a
silent-but-valid instrument. Task 14 gives it something to play.

- [ ] **Step 4: Commit**

```bash
git add plugin/
git commit -m "feat: synchronous physics in processBlock with sample-accurate MIDI and a CPU safety valve"
```

---

### Task 14: Patch loading, state save/load, and reload

Makes the plugin actually play something. The `.mr` file path is plugin state rather than an
automatable parameter, and re-pointing at a file (including the same one) triggers a reload.

**Files:**
- Modify: `plugin/source/PluginProcessor.h`, `plugin/source/PluginProcessor.cpp`

**Interfaces:**
- Consumes: `EngineLoader::start` (Task 11); `apvts` (Task 12).
- Produces: `void loadScript(const juce::File &)`, `juce::File currentScript() const`, `juce::String loadError() const`, `void setAssetRoot(const juce::File &)`, `juce::File assetRoot() const`. Phase 3's UI calls `loadScript` from a file chooser.

- [ ] **Step 1: Declare the members**

In `plugin/source/PluginProcessor.h`, public:

```cpp
    // Compiles and swaps in a new patch. Returns immediately; the load happens
    // on a background thread and the current voice keeps playing until it is
    // ready. Safe to call from the message thread or a UI callback.
    void loadScript(const juce::File &script);

    juce::File currentScript() const;
    juce::File assetRoot() const;
    void setAssetRoot(const juce::File &root);

    // Empty when the last load succeeded or none has been attempted.
    juce::String loadError() const { return m_loader.lastError(); }
    bool isLoading() const { return m_loader.isLoading(); }
```

private:

```cpp
    juce::CriticalSection m_pathLock;
    juce::File m_scriptFile;
    juce::File m_assetRoot;
```

- [ ] **Step 2: Implement loading and state**

In `plugin/source/PluginProcessor.cpp`:

```cpp
void EngineSimAudioProcessor::setAssetRoot(const juce::File &root) {
    const juce::ScopedLock lock(m_pathLock);
    m_assetRoot = root;
}

juce::File EngineSimAudioProcessor::assetRoot() const {
    const juce::ScopedLock lock(m_pathLock);
    return m_assetRoot;
}

juce::File EngineSimAudioProcessor::currentScript() const {
    const juce::ScopedLock lock(m_pathLock);
    return m_scriptFile;
}

void EngineSimAudioProcessor::loadScript(const juce::File &script) {
    juce::File root;
    {
        const juce::ScopedLock lock(m_pathLock);
        m_scriptFile = script;
        root = m_assetRoot;
    }

    if (!script.existsAsFile()) return;

    // Default the asset root to the script's own directory's parent when the
    // host has not told us otherwise. Engine scripts live in assets/ and import
    // from es/, both under the repository root, so the script's grandparent is
    // the usual answer for assets/engines/<set>/<engine>.mr.
    if (root == juce::File()) {
        root = script.getParentDirectory();
        for (int i = 0; i < 3 && root.getChildFile("es").isDirectory() == false; ++i) {
            root = root.getParentDirectory();
        }
        const juce::ScopedLock lock(m_pathLock);
        m_assetRoot = root;
    }

    m_loader.start(script, root, m_hostSampleRate, m_maxBlockSize);
}

void EngineSimAudioProcessor::getStateInformation(juce::MemoryBlock &destData) {
    auto state = apvts.copyState();

    // The script path is state, not an automatable parameter: hosts cannot
    // automate a file and interpolating between two engines is meaningless.
    state.setProperty("scriptPath", currentScript().getFullPathName(), nullptr);
    state.setProperty("assetRoot", assetRoot().getFullPathName(), nullptr);

    if (auto xml = state.createXml()) copyXmlToBinary(*xml, destData);
}

void EngineSimAudioProcessor::setStateInformation(const void *data, int sizeInBytes) {
    auto xml = getXmlFromBinary(data, sizeInBytes);
    if (xml == nullptr) return;

    auto state = juce::ValueTree::fromXml(*xml);
    if (!state.isValid()) return;

    const juce::String scriptPath = state.getProperty("scriptPath", "").toString();
    const juce::String rootPath = state.getProperty("assetRoot", "").toString();

    apvts.replaceState(state);

    if (rootPath.isNotEmpty()) setAssetRoot(juce::File(rootPath));
    if (scriptPath.isNotEmpty()) loadScript(juce::File(scriptPath));
}
```

- [ ] **Step 3: Reload on sample-rate change**

`prepareToPlay` currently drops the voice, because the engine's `Synthesizer` was built for a
specific rate. Make it re-trigger the load so a rate change recovers by itself. At the end of
`prepareToPlay`:

```cpp
    // The Synthesizer is built for one audio rate, so a rate change needs a
    // rebuild rather than a reconfigure.
    const juce::File script = currentScript();
    if (script.existsAsFile()) loadScript(script);
```

- [ ] **Step 4: Adopt the engine's own rev limit after a load**

A note above the engine's `rev_limit` destroys pitch via the spark-cut limiter, so the parameter
should start at the engine's real value rather than the generic 7000 default. In `processBlock`,
inside the `if (auto ready = m_loader.takeReadyVoice())` block, after `m_voice = std::move(ready)`:

```cpp
        // Adopt the loaded engine's own rev limit. Done here rather than on the
        // loader thread because setValueNotifyingHost must not race the swap.
        if (auto *p = apvts.getParameter(params::revLimit)) {
            const float limit = (float)m_voice->revLimitRpm();
            p->setValueNotifyingHost(p->convertTo0to1(limit));
        }
```

- [ ] **Step 5: Build and play it**

```bash
cmake --build build-plugin --target EngineSimVST_Standalone EngineSimVST_VST3 -j 2>&1 | tail -8
```

Launch the standalone build, then in its audio settings pick an output device. It has no file
chooser yet (Phase 3), so drive it from a host, or add a temporary hard-coded load to confirm
audio: in the constructor, after the parameter caching, temporarily add

```cpp
    loadScript(juce::File("/Users/wbugaj/dev/priv/engine-sim/.claude/worktrees/engine-vst-phase2/assets/main.mr"));
```

build, run the standalone, play MIDI notes, confirm the engine idles at startup and notes are
instantly responsive. **Then delete that line** before committing — a hard-coded absolute path
must not ship.

- [ ] **Step 6: Validate and commit**

```bash
VST3=$(find build-plugin -name "*.vst3" -maxdepth 6 | head -1)
pluginval --strictness-level 5 --validate-in-process --validate "$VST3" 2>&1 | tail -15
```

Expected: `ALL TESTS PASSED`, including the state save/restore round-trip pluginval performs.

```bash
git add plugin/
git commit -m "feat: .mr patch loading, hot reload and plugin state persistence"
```

---

### Task 15: End-to-end validation and documentation

Confirms the projections from the feasibility gate hold in a real host, and records how to build
and run everything.

**Files:**
- Modify: `docs/building-macos.md`
- Modify: `docs/superpowers/plans/2026-07-25-engine-vst-phase1-portable-core-and-headless-poc.md` (mark the Phase 2 roadmap entry done, note the FFT decision reversal)

**Interfaces:**
- Consumes: everything.
- Produces: documentation only.

- [ ] **Step 1: Confirm the full gated suite**

```bash
cmake --build build-release --target engine-sim engine-sim-test engine-sim-script-interpreter engine-sim-cli -j
ctest --test-dir build-release -E '^(GasSystemTests\.PressureEquilibriumMaxFlow|GasSystemTests\.PressureEquilibriumMaxFlowInfinite|GasSystemTests\.PressureEquilibriumMaxFlowInfiniteOverpressure|FunctionTests\.FunctionGaussianTest|SynthesizerTests\.SynthesizerSystemTestSingleThread|SynthesizerTests\.SynthesizerSystemTest)$' --output-on-failure | tail -5
```

Expected: 100% passing. Record the count — it should be roughly 35 baseline + ~30 new. If Task 2
Step 8 narrowed the exclusion regex, use the narrowed one here and in the docs.

- [ ] **Step 2: Re-measure CPU against the gate's projection**

```bash
for E in atg-video-2/01_subaru_ej25_eh atg-video-2/08_ferrari_f136_v8 atg-video-2/07_gm_ls; do
  N=$(basename $E)
  printf 'import "engine_sim.mr"\nimport "themes/default.mr"\nimport "engines/%s.mr"\n\nuse_default_theme()\nmain()\n' "$E" > assets/bench_$N.mr
  echo "=== $N ==="
  { /usr/bin/time -p ./build-release/engine-sim-cli assets/bench_$N.mr "45:3.0,52:3.0,57:3.0" /tmp/b_$N.wav ; } 2>&1 | grep -E "^wrote|^real"
  rm -f assets/bench_$N.mr
done
```

Expected, versus the pre-optimization gate numbers: EJ25 was 2.07× realtime → now ~2.7×; GM LS
was 1.43× → now ~2.4×; Ferrari F136 was 1.18× → now ~2.3×. If the F136 is still below 1.5×,
the convolution change did not take effect in this build — investigate before documenting.

- [ ] **Step 3: Measure real host CPU**

Load the VST3 in a host at 44.1 kHz with a 512-sample buffer, load
`assets/engines/atg-video-2/08_ferrari_f136_v8.mr`, hold a note, and read the host's CPU meter.

Expected: roughly 40–50% of one core, matching the design's 44% projection. Record the actual
figure. Then drop the buffer to 128 samples and confirm the safety valve engages — audio should
degrade in timbre rather than crackle, and `currentQualityScale()` should fall below 1.0.

- [ ] **Step 4: Document the plugin build**

Append to `docs/building-macos.md`:

```markdown
## Building the JUCE plugin

The plugin is opt-in and pulls JUCE via CMake `FetchContent`, so the first configure
downloads several hundred megabytes and takes a few minutes.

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

### Using it

The `.mr` script is the patch. The plugin has no file chooser yet (that is Phase 3), so the
path is set by the host session state. The asset root defaults to the nearest ancestor
directory of the script that contains `es/` — for a script under `assets/engines/...` in this
repo, that is the repository root.

The engine starts and idles as soon as a patch loads, so the first note is instantly
responsive. Notes map to firing frequency: `rpm = noteFrequency * 120 / cylinderCount`, capped
at the Rev Limit parameter, which defaults to the loaded engine's own `rev_limit`.

### CPU

Physics runs synchronously in `processBlock` at roughly 34% of one core, independent of engine
choice; convolution adds 1–10% depending on impulse-response length and exhaust count. If a
block overruns, the plugin lowers its simulation frequency rather than dropping audio, which
degrades timbre and pitch stability gracefully. Polyphony is not supported — a second engine
would not fit.
```

- [ ] **Step 5: Close out the Phase 1 roadmap entry**

In `docs/superpowers/plans/2026-07-25-engine-vst-phase1-portable-core-and-headless-poc.md`,
under "Phase roadmap", replace the Phase 2 paragraph's opening with a completion note and record
the reversal, so nobody re-litigates it later:

```markdown
**Phase 2 — JUCE plugin: COMPLETE.** See
`docs/superpowers/specs/2026-07-25-engine-vst-phase2-juce-plugin-design.md` and
`docs/superpowers/plans/2026-07-25-engine-vst-phase2-juce-plugin.md`.

One prediction in this roadmap was wrong and was reversed on measurement: FFT partitioned
convolution was **not** needed and was rejected on merit. The naive 10,000-tap loop was slow
only because a single floating-point accumulator created a serial dependency that blocked
auto-vectorization; eight independent accumulators gave 5.19× in portable C++ with no new
dependency and, critically, no added latency. Partitioned FFT convolution would have forced
the per-sample DSP chain to become block-based *and* added latency, to beat a dot product that
now costs 1–10% of a core.
```

- [ ] **Step 6: Final commit**

```bash
git add docs/
git commit -m "docs: plugin build, validation and CPU guidance; close the Phase 2 roadmap entry"
```

---

## Self-review notes

**Spec coverage.** Every design-spec section maps to a task: repo layout + JUCE FetchContent →
Task 10; the six core changes → Tasks 2 (convolution), 3 (float output), 4 (sample rate), 5
(lock-free path), 7 (asset root + error log); `processBlock` data flow + sub-block MIDI + safety
valve → Task 13; `SynthTap` FIFO and the latency-servo interaction → Task 5; engine start and
patch loading → Tasks 11 and 13; the five parameters → Task 12; glide → Task 8; all four
folded-in Phase 1 deferred items → Tasks 1 (piranha patch), 6 (extensible WAV + multi-channel
IR), 11 (cranking timeout as a load error); testing → each task's own steps plus Task 15.

**Beyond the spec.** Task 7 also handles the `Compiler::s_output` singleton, discovered while
reading the code for this plan: it is process-wide, `destroy()` never resets it, and a failed
reload would otherwise return the previous engine pointer as though it had succeeded. Task 2 also
guards zero-tap and uninitialized convolution filters, which may make two of the six excluded
upstream test failures pass — handled explicitly in Task 2 Step 8 rather than left to chance.

**Type consistency.** `renderAudioFloat` returns int16-scaled float and `renderAudioSync`
returns normalized float; the `Int16Scale` constant is defined in Task 3 and consumed in Task 5,
and the "divide exactly once" rule is stated in both. `targetRpm()` keeps its Phase 1 meaning
throughout while `glidedRpm()` is the new slew-limited value — Task 8 defines both and Task 13
uses `glidedRpm()` for the dyno. `SynthTap::initialize/render/drain/available/reset` as declared
in Task 5 match the calls in Tasks 11 and 12. `EngineVoice::load` and `EngineLoader::start`
signatures match between Tasks 11, 12 and 13. `params::` ID constants defined in Task 12 are used
in Tasks 13 and 13.

**Known risks carried from the spec.** The two most likely to bite: `SynthTap`'s FIFO capacity
versus the latency servo's overshoot (Task 5 Step 5 says what to do if a short block appears),
and whether real host CPU matches the CLI projection (Task 15 Step 3 measures it; the safety
valve is the contingency). Task 13 destroys the retiring voice on the audio thread, which frees
memory — acceptable at once per patch load, with the fix noted inline if it ever glitches.
