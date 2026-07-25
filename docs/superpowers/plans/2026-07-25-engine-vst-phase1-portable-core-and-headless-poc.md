# Engine-Sim VST — Phase 1: Portable Core + Headless MIDI-to-Rev Proof of Concept

> **Amendment note:** executed with amendments — 6 pre-existing upstream test failures
> excluded from the gate (see `docs/building-macos.md`), a `brew install boost` prerequisite
> added for Piranha, and two CLI-local deviations in `tools/headless/main.cpp` (identity-IR
> fallback on IR-load failure; `delete simulator` removed to avoid a pre-existing
> `~Simulator()` assert, see task-5-report.md).

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make the engine-sim simulation core build and pass tests on macOS, then build a headless CLI instrument that plays a MIDI-note sequence by driving the simulated engine's RPM (capped at the engine's rev limit) and renders the result to a WAV file — proving the VST concept end-to-end before any plugin code exists.

**Architecture:** The simulation core (`engine-sim` static lib) is already platform-clean C++17; all Windows lock-in lives in the delta-studio app layer. We split the CMake build so the core + script interpreter + tests build without delta-studio (guarded so the Windows app build keeps working), then add a small `tools/headless/` module: a portable WAV reader/writer (replacing the Windows-only `ysWindowsAudioWaveFile` for impulse responses), a pure-logic `RevController` (MIDI note → target RPM with rev-limit cap, plus an Off/Cranking/Idle/Playing state machine), and a CLI that loads a `.mr` engine script, pins the crank to target RPM via the simulator's dynamometer-hold constraint, and renders audio single-threaded (no audio thread — the pattern already proven by `test/synthesizer_tests.cpp::SynthesizerSystemTestSingleThread`).

**Tech Stack:** C++17, CMake ≥3.10, googletest (already fetched via FetchContent), git submodules `simple-2d-constraint-solver` + `csv-io` + `piranha` (Piranha needs flex/bison ≥3 from Homebrew). No delta-studio, no JUCE yet.

## Global Constraints

- C++17 (`set(CMAKE_CXX_STANDARD 17)` already in root CMakeLists.txt — do not change).
- The Windows app build must remain intact: every change that removes/moves a delta-studio dependency must be guarded by the new `BUILD_APP` option, which defaults **ON on WIN32, OFF elsewhere**.
- Zero changes to simulation physics behavior. The only core-source edits allowed in this plan: delete one unused `#include` in `src/synthesizer.cpp`, add `include/portability.h`, include it in 4 filter headers, and add one one-line getter to `include/ignition_module.h`.
- New headless code lives in `tools/headless/`, namespace `headless`, and must not include any delta-studio or platform header.
- MIDI mapping formula (4-stroke, even-firing assumption): `firingFrequencyHz = rpm / 60 * cylinderCount / 2`, therefore `rpm = noteFrequencyHz * 120 / cylinderCount`, with `noteFrequencyHz = 440 * 2^((midiNote - 69) / 12)`.
- The note cap is the engine's **rev limiter** (script-configurable `rev_limit` on the `ignition_module` node); notes mapping above it are clamped to it (and a warning logged). Exceeding it would trigger the spark-cut limiter in `src/ignition_module.cpp:88-91` and destroy pitch.
- The CLI must be run from the repository root (the Piranha compiler resolves `es/` and the impulse-response WAV paths relative to CWD/script location).
- All build/test commands in this plan are for macOS (Apple clang, Homebrew). Configure with `-DBUILD_APP=OFF`.
- Commit after every task with a conventional-commit message. Execution should happen in an isolated worktree created via `superpowers:using-git-worktrees`.

## File Structure

| File | Status | Responsibility |
|---|---|---|
| `CMakeLists.txt` | Modify | `BUILD_APP` option; remove `delta-basic` from core lib; guard app + discord targets; add headless targets |
| `dependencies/submodules/CMakeLists.txt` | Modify | Guard `delta-studio` behind `BUILD_APP`, `piranha` behind `PIRANHA_ENABLED` |
| `include/portability.h` | Create | `__forceinline` shim for non-MSVC compilers |
| `include/jitter_filter.h`, `include/butterworth_low_pass_filter.h`, `include/low_pass_filter.h`, `include/preemphasis_filter.h` | Modify | Include the shim (each uses `__forceinline`) |
| `src/synthesizer.cpp` | Modify | Delete unused `#include "../include/delta.h"` (line 4) |
| `include/ignition_module.h` | Modify | Add `getRevLimit()` getter |
| `tools/headless/wav_io.h` / `.cpp` | Create | Minimal RIFF PCM16 WAV read/write, no dependencies |
| `tools/headless/rev_controller.h` / `.cpp` | Create | Pure-logic note→RPM mapping, rev-limit cap, note-sequence parser, Off/Cranking/Idle/Playing state machine |
| `tools/headless/main.cpp` | Create | CLI: compile `.mr` script → run sim → render note sequence → WAV + per-note RPM report |
| `test/wav_io_tests.cpp` | Create | WAV roundtrip + malformed-input + real-IR-file tests |
| `test/rev_controller_tests.cpp` | Create | Mapping, cap, parser, state-machine tests |

---

### Task 1: Portable core build on macOS (no scripting yet)

**Files:**
- Modify: `CMakeLists.txt` (lines 137-140, 194-204, 206, 277-300)
- Modify: `dependencies/submodules/CMakeLists.txt`
- Create: `include/portability.h`
- Modify: `include/jitter_filter.h`, `include/butterworth_low_pass_filter.h`, `include/low_pass_filter.h`, `include/preemphasis_filter.h`
- Modify: `src/synthesizer.cpp:4`

**Interfaces:**
- Consumes: nothing (first task).
- Produces: CMake option `BUILD_APP` (BOOL, default ON on WIN32 / OFF otherwise); targets `engine-sim` and `engine-sim-test` that configure and build on macOS with `-DBUILD_APP=OFF -DPIRANHA_ENABLED=OFF -DDISCORD_ENABLED=OFF`. All later tasks assume this configure line works.

- [ ] **Step 1: Initialize the required submodules (not delta-studio)**

```bash
cd /Users/wbugaj/dev/priv/engine-sim
git submodule update --init \
    dependencies/submodules/simple-2d-constraint-solver \
    dependencies/submodules/csv-io \
    dependencies/submodules/piranha
```

Expected: three submodules checked out; `dependencies/submodules/delta-studio` and `direct-to-video` remain empty.

- [ ] **Step 2: Add the `BUILD_APP` option to the root `CMakeLists.txt`**

Insert after line 5 (`option(DISCORD_ENABLED ...)`):

```cmake
if (WIN32)
    set(ENGINE_SIM_BUILD_APP_DEFAULT ON)
else ()
    set(ENGINE_SIM_BUILD_APP_DEFAULT OFF)
endif ()
option(BUILD_APP "Build the delta-studio desktop application" ${ENGINE_SIM_BUILD_APP_DEFAULT})
```

- [ ] **Step 3: Remove `delta-basic` from the core library and re-home it on the app**

In `CMakeLists.txt`, change the core link block (lines 137-140):

```cmake
target_link_libraries(engine-sim
    simple-2d-constraint-solver
    csv-io)
```

And change the app link block (lines 277-279):

```cmake
target_link_libraries(engine-sim-app
    engine-sim
    delta-basic
)
```

- [ ] **Step 4: Guard the app, discord, and DTV targets behind `BUILD_APP`**

Wrap `add_executable(engine-sim-app WIN32 ...)` (line 206) through the final `target_include_directories(engine-sim-app ...)` (line 300) — including the `if (DTV)`, `if (PIRANHA_ENABLED)` app-link blocks and the whole discord/discord-rpc section (lines 194-204 and 291-297) — in:

```cmake
if (BUILD_APP)
    # ... existing app + discord blocks unchanged ...
endif (BUILD_APP)
```

- [ ] **Step 5: Guard the submodule subdirectories**

Replace the delta-studio and piranha sections of `dependencies/submodules/CMakeLists.txt`:

```cmake
if (BUILD_APP)
    add_subdirectory(delta-studio)

    set_property(TARGET delta-basic PROPERTY FOLDER "delta")
    set_property(TARGET delta-basic-demo PROPERTY FOLDER "delta")
    set_property(TARGET delta-core PROPERTY FOLDER "delta")
    set_property(TARGET delta-physics PROPERTY FOLDER "delta")
endif (BUILD_APP)
```

```cmake
if (PIRANHA_ENABLED)
    add_subdirectory(piranha)

    set_property(TARGET piranha PROPERTY FOLDER "piranha")
    set_property(TARGET piranha_test PROPERTY FOLDER "piranha")
    set_property(TARGET piranha_reference_compiler PROPERTY FOLDER "piranha")
endif (PIRANHA_ENABLED)
```

Also guard the discord subdirectory in `dependencies/CMakeLists.txt`:

```cmake
if (BUILD_APP AND DISCORD_ENABLED)
    add_subdirectory(discord)
endif ()
```

- [ ] **Step 6: Create the portability shim**

Create `include/portability.h`:

```cpp
#ifndef ATG_ENGINE_SIM_PORTABILITY_H
#define ATG_ENGINE_SIM_PORTABILITY_H

#if !defined(_MSC_VER) && !defined(__forceinline)
#define __forceinline inline __attribute__((always_inline))
#endif

#endif /* ATG_ENGINE_SIM_PORTABILITY_H */
```

Add `#include "portability.h"` as the first project include in each of: `include/jitter_filter.h`, `include/butterworth_low_pass_filter.h`, `include/low_pass_filter.h`, `include/preemphasis_filter.h` (each uses `__forceinline`).

- [ ] **Step 7: Delete the unused delta include from the synthesizer**

In `src/synthesizer.cpp`, delete line 4: `#include "../include/delta.h"`. Keep the `#undef min` / `#undef max` lines — they are harmless.

- [ ] **Step 8: Configure and build core + tests**

```bash
brew install cmake   # if not present
cmake -B build -DBUILD_APP=OFF -DPIRANHA_ENABLED=OFF -DDISCORD_ENABLED=OFF -DDTV=OFF
cmake --build build --target engine-sim engine-sim-test -j
```

Expected: both targets build. If Apple clang reports additional MSVC-isms in **core** files, fix minimally and record each fix in the commit message. Known-likely categories: missing `#include <cstdint>`/`<cstring>`, signed/unsigned comparison warnings (leave warnings alone), `M_PI` (core defines its own constants — should not occur). Anything requiring more than a missing include or a cast: stop and report before changing behavior.

- [ ] **Step 9: Run the existing test suite**

```bash
ctest --test-dir build --output-on-failure
```

Expected: all gas-system, function, and synthesizer tests PASS on macOS.

- [ ] **Step 10: Commit**

```bash
git add CMakeLists.txt dependencies/CMakeLists.txt dependencies/submodules/CMakeLists.txt \
    include/portability.h include/jitter_filter.h include/butterworth_low_pass_filter.h \
    include/low_pass_filter.h include/preemphasis_filter.h src/synthesizer.cpp
git commit -m "build: make simulation core and tests build on macOS without delta-studio"
```

---

### Task 2: Script interpreter (Piranha) builds on macOS

**Files:**
- Modify: `CMakeLists.txt` (only if piranha's targets need flags forwarded)

**Interfaces:**
- Consumes: Task 1's configure line.
- Produces: target `engine-sim-script-interpreter` building on macOS with `-DPIRANHA_ENABLED=ON`; the class `es_script::Compiler` (from `scripting/include/compiler.h`) with `initialize()`, `compile(piranha::IrPath)`, `execute() -> Compiler::Output {engine, vehicle, transmission, simulatorParameters, applicationSettings}`, `destroy()` — Task 5 links against this exact API.

- [ ] **Step 1: Install flex/bison (macOS system bison 2.3 is too old for most grammars)**

```bash
brew install flex bison
```

- [ ] **Step 2: Configure with scripting enabled**

```bash
cmake -B build -DBUILD_APP=OFF -DPIRANHA_ENABLED=ON -DDISCORD_ENABLED=OFF -DDTV=OFF \
    -DBISON_EXECUTABLE="$(brew --prefix bison)/bin/bison" \
    -DFLEX_EXECUTABLE="$(brew --prefix flex)/bin/flex"
```

If piranha's CMake uses `find_package(BISON)`/`find_package(FLEX)` (the standard modules), the two `-D` cache entries above are exactly what those modules honor. If configure still picks up `/usr/bin/bison`, prepend instead: `PATH="$(brew --prefix bison)/bin:$(brew --prefix flex)/bin:$PATH" cmake -B build ...`.

- [ ] **Step 3: Build the interpreter**

```bash
cmake --build build --target engine-sim-script-interpreter -j
```

Expected: builds clean. **Risk note:** piranha is an unexplored submodule (it was not checked out during planning). If it fails with MSVC-isms, apply the same minimal-fix policy as Task 1 Step 8 — but make fixes inside the submodule only as a last resort, prefer `-D` flags; if a fix inside the submodule is unavoidable, fork/vendor decision goes back to the user. Small grammar/tooling issues (bison version flags) are expected and in scope.

- [ ] **Step 4: Smoke-test compilation of the shipped engine script**

There is no test harness for the compiler, so verify by building Task 5's CLI later; for now assert the target's symbols exist:

```bash
nm build/libengine-sim-script-interpreter.a | grep -c "es_script"
```

Expected: a nonzero count.

- [ ] **Step 5: Commit (only if files changed)**

```bash
git add -A
git commit -m "build: engine-sim-script-interpreter builds on macOS (piranha + brew flex/bison)"
```

---

### Task 3: Portable WAV I/O module (TDD)

**Files:**
- Create: `tools/headless/wav_io.h`, `tools/headless/wav_io.cpp`
- Create: `test/wav_io_tests.cpp`
- Modify: `CMakeLists.txt` (new `engine-sim-headless` lib; add test file + link to `engine-sim-test`)

**Interfaces:**
- Consumes: nothing from other tasks (dependency-free module).
- Produces (used verbatim by Task 5):
  - `headless::WavData { int sampleRate; int channelCount; std::vector<int16_t> samples; }`
  - `bool headless::readWavPcm16(const std::string &path, WavData *out)`
  - `bool headless::writeWavPcm16Mono(const std::string &path, const int16_t *samples, size_t sampleCount, int sampleRate)`

- [ ] **Step 1: Add the headless library and test wiring to `CMakeLists.txt`**

After the `engine-sim` target's `target_include_directories` (line 143), add:

```cmake
add_library(engine-sim-headless STATIC
    tools/headless/wav_io.cpp
    tools/headless/rev_controller.cpp

    tools/headless/wav_io.h
    tools/headless/rev_controller.h
)
```

(Note: `rev_controller.*` files are created in Task 4; create empty placeholder files in this step so the target links: `touch tools/headless/rev_controller.h tools/headless/rev_controller.cpp` with only an `#include` guard in the header.)

Extend the test target (lines 308-318):

```cmake
add_executable(engine-sim-test
    # Source files
    test/gas_system_tests.cpp
    test/function_test.cpp
    test/synthesizer_tests.cpp
    test/wav_io_tests.cpp
    test/rev_controller_tests.cpp
)

target_link_libraries(engine-sim-test
    gtest_main
    engine-sim
    engine-sim-headless
)
```

(Also `touch test/rev_controller_tests.cpp` — Task 4 fills it.)

- [ ] **Step 2: Write the failing tests**

Create `test/wav_io_tests.cpp`:

```cpp
#include <gtest/gtest.h>

#include "../tools/headless/wav_io.h"

#include <cstdio>

TEST(WavIoTests, RoundtripMonoPcm16) {
    const int16_t samples[] = { 0, 1000, -1000, 32767, -32768, 42 };
    const std::string path = "wav_io_roundtrip_test.wav";

    ASSERT_TRUE(headless::writeWavPcm16Mono(path, samples, 6, 44100));

    headless::WavData data;
    ASSERT_TRUE(headless::readWavPcm16(path, &data));
    EXPECT_EQ(data.sampleRate, 44100);
    EXPECT_EQ(data.channelCount, 1);
    ASSERT_EQ(data.samples.size(), 6u);
    for (int i = 0; i < 6; ++i) {
        EXPECT_EQ(data.samples[i], samples[i]);
    }

    std::remove(path.c_str());
}

TEST(WavIoTests, RejectsMissingFile) {
    headless::WavData data;
    EXPECT_FALSE(headless::readWavPcm16("does_not_exist.wav", &data));
}

TEST(WavIoTests, RejectsGarbage) {
    const std::string path = "wav_io_garbage_test.wav";
    FILE *f = fopen(path.c_str(), "wb");
    fwrite("this is not a wav file at all...", 1, 32, f);
    fclose(f);

    headless::WavData data;
    EXPECT_FALSE(headless::readWavPcm16(path, &data));
    std::remove(path.c_str());
}

// Real impulse-response file from the repo (ctest runs in build/, so ../es/...).
TEST(WavIoTests, ReadsRepoImpulseResponse) {
    headless::WavData data;
    if (!headless::readWavPcm16("../es/sound-library/smooth/smooth_39.wav", &data)) {
        GTEST_SKIP() << "IR file not found relative to test CWD";
    }
    EXPECT_GT(data.sampleRate, 0);
    EXPECT_GE(data.channelCount, 1);
    EXPECT_GT(data.samples.size(), 0u);
}
```

Create `tools/headless/wav_io.h`:

```cpp
#ifndef ENGINE_SIM_HEADLESS_WAV_IO_H
#define ENGINE_SIM_HEADLESS_WAV_IO_H

#include <cstdint>
#include <string>
#include <vector>

namespace headless {

struct WavData {
    int sampleRate = 0;
    int channelCount = 0;
    std::vector<int16_t> samples; // interleaved if multichannel
};

bool readWavPcm16(const std::string &path, WavData *out);

bool writeWavPcm16Mono(
    const std::string &path,
    const int16_t *samples,
    size_t sampleCount,
    int sampleRate);

} /* namespace headless */

#endif /* ENGINE_SIM_HEADLESS_WAV_IO_H */
```

- [ ] **Step 3: Run tests to verify they fail**

```bash
cmake --build build --target engine-sim-test -j 2>&1 | tail -5
```

Expected: FAIL to link (undefined `headless::readWavPcm16` / `writeWavPcm16Mono`).

- [ ] **Step 4: Implement `tools/headless/wav_io.cpp`**

```cpp
#include "wav_io.h"

#include <cstring>
#include <fstream>
#include <iterator>

namespace headless {

namespace {
    uint32_t readU32(const uint8_t *p) {
        return p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t(p[3]) << 24);
    }

    uint16_t readU16(const uint8_t *p) {
        return uint16_t(p[0] | (p[1] << 8));
    }

    void writeU32(std::ofstream &f, uint32_t v) {
        const uint8_t b[4] = {
            uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24) };
        f.write(reinterpret_cast<const char *>(b), 4);
    }

    void writeU16(std::ofstream &f, uint16_t v) {
        const uint8_t b[2] = { uint8_t(v), uint8_t(v >> 8) };
        f.write(reinterpret_cast<const char *>(b), 2);
    }
}

bool readWavPcm16(const std::string &path, WavData *out) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;

    std::vector<uint8_t> bytes(
        (std::istreambuf_iterator<char>(file)),
        std::istreambuf_iterator<char>());
    if (bytes.size() < 12) return false;
    if (std::memcmp(bytes.data(), "RIFF", 4) != 0) return false;
    if (std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) return false;

    bool haveFormat = false;
    uint16_t formatTag = 0, channels = 0, bitsPerSample = 0;
    uint32_t sampleRate = 0;

    size_t offset = 12;
    while (offset + 8 <= bytes.size()) {
        const uint32_t chunkSize = readU32(bytes.data() + offset + 4);
        if (offset + 8 + chunkSize > bytes.size()) return false;
        const uint8_t *chunk = bytes.data() + offset + 8;

        if (std::memcmp(bytes.data() + offset, "fmt ", 4) == 0 && chunkSize >= 16) {
            formatTag = readU16(chunk);
            channels = readU16(chunk + 2);
            sampleRate = readU32(chunk + 4);
            bitsPerSample = readU16(chunk + 14);
            haveFormat = true;
        }
        else if (std::memcmp(bytes.data() + offset, "data", 4) == 0) {
            if (!haveFormat || formatTag != 1 /* PCM */
                || bitsPerSample != 16 || channels == 0)
            {
                return false;
            }

            out->sampleRate = (int)sampleRate;
            out->channelCount = (int)channels;
            out->samples.resize(chunkSize / 2);
            std::memcpy(out->samples.data(), chunk, out->samples.size() * 2);
            return true;
        }

        offset += 8 + chunkSize + (chunkSize & 1); // chunks are word-aligned
    }

    return false;
}

bool writeWavPcm16Mono(
    const std::string &path,
    const int16_t *samples,
    size_t sampleCount,
    int sampleRate)
{
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;

    const uint32_t dataBytes = uint32_t(sampleCount * 2);
    const uint32_t byteRate = uint32_t(sampleRate) * 2;

    f.write("RIFF", 4);
    writeU32(f, 36 + dataBytes);
    f.write("WAVE", 4);

    f.write("fmt ", 4);
    writeU32(f, 16);
    writeU16(f, 1);          // PCM
    writeU16(f, 1);          // mono
    writeU32(f, uint32_t(sampleRate));
    writeU32(f, byteRate);
    writeU16(f, 2);          // block align
    writeU16(f, 16);         // bits per sample

    f.write("data", 4);
    writeU32(f, dataBytes);
    f.write(reinterpret_cast<const char *>(samples), dataBytes);

    return f.good();
}

} /* namespace headless */
```

- [ ] **Step 5: Run tests to verify they pass**

```bash
cmake --build build --target engine-sim-test -j && \
    ctest --test-dir build -R WavIoTests --output-on-failure
```

Expected: 4 tests PASS (or 3 PASS + 1 SKIP if the IR path differs — if skipped, adjust the relative path in the test to match the actual ctest working directory and re-run until it passes).

- [ ] **Step 6: Commit**

```bash
git add tools/headless/wav_io.h tools/headless/wav_io.cpp tools/headless/rev_controller.h \
    tools/headless/rev_controller.cpp test/wav_io_tests.cpp test/rev_controller_tests.cpp CMakeLists.txt
git commit -m "feat: portable WAV I/O for headless impulse-response loading and rendering"
```

---

### Task 4: RevController — MIDI note → RPM with rev-limit cap (TDD)

**Files:**
- Create (replace Task 3's placeholders): `tools/headless/rev_controller.h`, `tools/headless/rev_controller.cpp`
- Create (replace placeholder): `test/rev_controller_tests.cpp`
- Modify: `include/ignition_module.h` (one getter)

**Interfaces:**
- Consumes: nothing (pure logic; no engine-sim includes — keeps it unit-testable and reusable by the future VST voice).
- Produces (used verbatim by Task 5):
  - `headless::RevController` with `Config {int cylinderCount; double revLimitRpm; double idleRpm; double crankingExitRpm; double maxCrankTime;}`, `enum class State {Off, Cranking, Idle, Playing}`
  - Methods: `initialize(const Config&)`, `noteOn(int)`, `noteOff(int)`, `update(double measuredRpm, double dt)`, `state()`, `targetRpm()`, `starterEnabled()`, `ignitionEnabled()`, `throttle()` (returns speed-control `s` where **1.0 = wide open** — matches `Engine::setSpeedControl`), `highestPlayableNote()`
  - Statics: `noteFrequency(int midiNote)`, `noteToRpm(int midiNote, int cylinderCount)`
  - `struct NoteEvent { int note; double duration; }` (`note == -1` is a rest) and `bool parseNoteSequence(const std::string &text, std::vector<NoteEvent> *out)` for `"60:0.5,64:0.5,-:1.0"` syntax
  - `IgnitionModule::getRevLimit()` returning the limit in **rad/s** (engine-sim's native angular-velocity unit)

- [ ] **Step 1: Add the rev-limit getter to the core**

In `include/ignition_module.h`, next to the existing public members (`m_enabled` is at line 41), add:

```cpp
double getRevLimit() const { return m_revLimit; }
```

- [ ] **Step 2: Write the failing tests**

Create `test/rev_controller_tests.cpp` (replacing the placeholder):

```cpp
#include <gtest/gtest.h>

#include "../tools/headless/rev_controller.h"

using headless::RevController;
using headless::NoteEvent;
using headless::parseNoteSequence;

namespace {
    RevController makeController(int cylinders = 4, double revLimit = 7000.0) {
        RevController::Config config;
        config.cylinderCount = cylinders;
        config.revLimitRpm = revLimit;
        config.idleRpm = 1000.0;
        config.crankingExitRpm = 400.0;
        config.maxCrankTime = 3.0;

        RevController controller;
        controller.initialize(config);
        return controller;
    }
}

TEST(RevControllerTests, NoteFrequency) {
    EXPECT_NEAR(RevController::noteFrequency(69), 440.0, 1E-6);   // A4
    EXPECT_NEAR(RevController::noteFrequency(57), 220.0, 1E-6);   // A3
    EXPECT_NEAR(RevController::noteFrequency(60), 261.6256, 1E-3); // C4
}

TEST(RevControllerTests, NoteToRpmInvertsFiringFrequency) {
    // 4-stroke: f = rpm/60 * cyl/2  =>  rpm = f * 120 / cyl
    EXPECT_NEAR(RevController::noteToRpm(69, 4), 13200.0, 1E-6);  // 440 Hz on inline-4
    EXPECT_NEAR(RevController::noteToRpm(69, 8), 6600.0, 1E-6);   // 440 Hz on V8
    EXPECT_NEAR(RevController::noteToRpm(45, 4), 3300.0, 1E-3);   // A2 (110 Hz) on inline-4
}

TEST(RevControllerTests, HighestPlayableNoteRespectsRevLimit) {
    // V8, 7000 rpm limit: fMax = 7000*8/120 = 466.67 Hz -> A#4 (70) at 466.16 Hz fits
    RevController v8 = makeController(8, 7000.0);
    EXPECT_EQ(v8.highestPlayableNote(), 70);
}

TEST(RevControllerTests, TargetRpmClampsToRevLimitAndIdle) {
    RevController controller = makeController(4, 7000.0);
    controller.noteOn(69);                        // wants 13200 rpm
    controller.update(500.0, 0.1);                // exit cranking
    ASSERT_EQ(controller.state(), RevController::State::Playing);
    EXPECT_NEAR(controller.targetRpm(), 7000.0, 1E-6);  // clamped to rev limit

    controller.noteOff(69);
    EXPECT_NEAR(controller.targetRpm(), 1000.0, 1E-6);  // idle floor
}

TEST(RevControllerTests, StateMachineLifecycle) {
    RevController controller = makeController();
    EXPECT_EQ(controller.state(), RevController::State::Off);
    EXPECT_FALSE(controller.ignitionEnabled());

    controller.noteOn(45);
    EXPECT_EQ(controller.state(), RevController::State::Cranking);
    EXPECT_TRUE(controller.starterEnabled());
    EXPECT_TRUE(controller.ignitionEnabled());

    controller.update(50.0, 0.1);   // still below crankingExitRpm
    EXPECT_EQ(controller.state(), RevController::State::Cranking);

    controller.update(500.0, 0.1);  // caught
    EXPECT_EQ(controller.state(), RevController::State::Playing);
    EXPECT_FALSE(controller.starterEnabled());
    EXPECT_NEAR(controller.throttle(), 1.0, 1E-6);
    EXPECT_NEAR(controller.targetRpm(), 3300.0, 1E-3);

    controller.noteOff(45);
    EXPECT_EQ(controller.state(), RevController::State::Idle);
    EXPECT_NEAR(controller.throttle(), 0.0, 1E-6);

    controller.noteOn(57);          // engine already running: straight to Playing
    controller.update(1000.0, 0.01);
    EXPECT_EQ(controller.state(), RevController::State::Playing);
}

TEST(RevControllerTests, CrankingTimesOut) {
    RevController controller = makeController();
    controller.noteOn(45);
    for (int i = 0; i < 40; ++i) controller.update(10.0, 0.1);  // 4 s at 10 rpm
    EXPECT_NE(controller.state(), RevController::State::Cranking);
}

TEST(RevControllerTests, LastNotePriorityLegato) {
    RevController controller = makeController();
    controller.noteOn(45);
    controller.update(500.0, 0.1);
    controller.noteOn(57);
    EXPECT_NEAR(controller.targetRpm(), RevController::noteToRpm(57, 4), 1E-6);
    controller.noteOff(57);          // fall back to still-held first note
    EXPECT_EQ(controller.state(), RevController::State::Playing);
    EXPECT_NEAR(controller.targetRpm(), RevController::noteToRpm(45, 4), 1E-3);
}

TEST(RevControllerTests, ParsesNoteSequence) {
    std::vector<NoteEvent> events;
    ASSERT_TRUE(parseNoteSequence("60:0.5,64:0.25,-:1.0,67:2", &events));
    ASSERT_EQ(events.size(), 4u);
    EXPECT_EQ(events[0].note, 60);  EXPECT_NEAR(events[0].duration, 0.5, 1E-9);
    EXPECT_EQ(events[1].note, 64);  EXPECT_NEAR(events[1].duration, 0.25, 1E-9);
    EXPECT_EQ(events[2].note, -1);  EXPECT_NEAR(events[2].duration, 1.0, 1E-9);
    EXPECT_EQ(events[3].note, 67);  EXPECT_NEAR(events[3].duration, 2.0, 1E-9);
}

TEST(RevControllerTests, RejectsMalformedSequence) {
    std::vector<NoteEvent> events;
    EXPECT_FALSE(parseNoteSequence("60", &events));
    EXPECT_FALSE(parseNoteSequence("abc:1.0", &events));
    EXPECT_FALSE(parseNoteSequence("", &events));
}
```

- [ ] **Step 3: Run tests to verify they fail**

```bash
cmake --build build --target engine-sim-test -j 2>&1 | tail -5
```

Expected: FAIL to compile/link (RevController not defined).

- [ ] **Step 4: Implement the header**

Replace placeholder `tools/headless/rev_controller.h`:

```cpp
#ifndef ENGINE_SIM_HEADLESS_REV_CONTROLLER_H
#define ENGINE_SIM_HEADLESS_REV_CONTROLLER_H

#include <string>
#include <vector>

namespace headless {

struct NoteEvent {
    int note = -1;       // MIDI note number; -1 is a rest
    double duration = 0; // seconds
};

// Parses "60:0.5,64:0.25,-:1.0". Returns false on any malformed entry.
bool parseNoteSequence(const std::string &text, std::vector<NoteEvent> *out);

class RevController {
public:
    enum class State { Off, Cranking, Idle, Playing };

    struct Config {
        int cylinderCount = 4;
        double revLimitRpm = 7000.0;
        double idleRpm = 1000.0;
        double crankingExitRpm = 400.0;
        double maxCrankTime = 3.0; // seconds before giving up on the starter
    };

    void initialize(const Config &config);

    void noteOn(int midiNote);
    void noteOff(int midiNote);
    void update(double measuredRpm, double dt);

    State state() const { return m_state; }
    double targetRpm() const;
    bool starterEnabled() const { return m_state == State::Cranking; }
    bool ignitionEnabled() const { return m_state != State::Off; }
    double throttle() const { return m_state == State::Playing ? 1.0 : 0.0; }
    int highestPlayableNote() const;

    static double noteFrequency(int midiNote);
    static double noteToRpm(int midiNote, int cylinderCount);

private:
    Config m_config;
    State m_state = State::Off;
    std::vector<int> m_heldNotes; // ordered; back() has priority
    double m_crankTimer = 0.0;
};

} /* namespace headless */

#endif /* ENGINE_SIM_HEADLESS_REV_CONTROLLER_H */
```

- [ ] **Step 5: Implement `tools/headless/rev_controller.cpp`**

```cpp
#include "rev_controller.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace headless {

bool parseNoteSequence(const std::string &text, std::vector<NoteEvent> *out) {
    out->clear();
    if (text.empty()) return false;

    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find(',', start);
        if (end == std::string::npos) end = text.size();

        const std::string entry = text.substr(start, end - start);
        const size_t colon = entry.find(':');
        if (colon == std::string::npos || colon == 0 || colon + 1 >= entry.size()) {
            return false;
        }

        const std::string notePart = entry.substr(0, colon);
        const std::string durationPart = entry.substr(colon + 1);

        NoteEvent event;
        if (notePart == "-") {
            event.note = -1;
        }
        else {
            char *noteEnd = nullptr;
            event.note = (int)std::strtol(notePart.c_str(), &noteEnd, 10);
            if (noteEnd == nullptr || *noteEnd != '\0') return false;
            if (event.note < 0 || event.note > 127) return false;
        }

        char *durationEnd = nullptr;
        event.duration = std::strtod(durationPart.c_str(), &durationEnd);
        if (durationEnd == nullptr || *durationEnd != '\0') return false;
        if (event.duration <= 0) return false;

        out->push_back(event);

        if (end == text.size()) break;
        start = end + 1;
    }

    return !out->empty();
}

void RevController::initialize(const Config &config) {
    m_config = config;
    m_state = State::Off;
    m_heldNotes.clear();
    m_crankTimer = 0.0;
}

void RevController::noteOn(int midiNote) {
    m_heldNotes.push_back(midiNote);
    if (m_state == State::Off) {
        m_state = State::Cranking;
        m_crankTimer = 0.0;
    }
}

void RevController::noteOff(int midiNote) {
    auto it = std::find(m_heldNotes.rbegin(), m_heldNotes.rend(), midiNote);
    if (it != m_heldNotes.rend()) {
        m_heldNotes.erase(std::next(it).base());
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
}

double RevController::targetRpm() const {
    if (m_state == State::Playing && !m_heldNotes.empty()) {
        const double rpm = noteToRpm(m_heldNotes.back(), m_config.cylinderCount);
        return std::clamp(rpm, m_config.idleRpm, m_config.revLimitRpm);
    }

    return m_config.idleRpm;
}

int RevController::highestPlayableNote() const {
    const double maxFrequency =
        m_config.revLimitRpm * m_config.cylinderCount / 120.0;
    return (int)std::floor(69.0 + 12.0 * std::log2(maxFrequency / 440.0));
}

double RevController::noteFrequency(int midiNote) {
    return 440.0 * std::pow(2.0, (midiNote - 69) / 12.0);
}

double RevController::noteToRpm(int midiNote, int cylinderCount) {
    // 4-stroke firing frequency: f = rpm / 60 * cylinderCount / 2
    return noteFrequency(midiNote) * 120.0 / cylinderCount;
}

} /* namespace headless */
```

- [ ] **Step 6: Run tests to verify they pass**

```bash
cmake --build build --target engine-sim-test -j && \
    ctest --test-dir build -R RevControllerTests --output-on-failure
```

Expected: all 9 tests PASS.

- [ ] **Step 7: Commit**

```bash
git add tools/headless/rev_controller.h tools/headless/rev_controller.cpp \
    test/rev_controller_tests.cpp include/ignition_module.h
git commit -m "feat: MIDI note-to-RPM rev controller with rev-limit cap and engine state machine"
```

---

### Task 5: Headless CLI — render a note sequence through the simulated engine

**Files:**
- Create: `tools/headless/main.cpp`
- Modify: `CMakeLists.txt` (add `engine-sim-cli` target, guarded by `PIRANHA_ENABLED`)

**Interfaces:**
- Consumes: `es_script::Compiler` (Task 2), `headless::readWavPcm16`/`writeWavPcm16Mono` (Task 3), `headless::RevController`/`parseNoteSequence` (Task 4), `IgnitionModule::getRevLimit()` (Task 4), core APIs `Engine::createSimulator`, `Simulator::{startFrame,simulateStep,endFrame,readAudioOutput,synthesizer,m_dyno,m_starterMotor}`, `units::rpm`/`units::toRpm`.
- Produces: executable `engine-sim-cli <script.mr> <noteSequence> <out.wav>` printing a per-note RPM report. This is the deliverable that validates the whole VST concept.

- [ ] **Step 1: Add the CLI target to `CMakeLists.txt`**

Inside the existing `if (PIRANHA_ENABLED)` block (after the `engine-sim-script-interpreter` target definition), add:

```cmake
    add_executable(engine-sim-cli
        tools/headless/main.cpp
    )

    target_link_libraries(engine-sim-cli
        engine-sim
        engine-sim-headless
        engine-sim-script-interpreter
    )
```

- [ ] **Step 2: Implement `tools/headless/main.cpp`**

```cpp
#include "../../include/engine.h"
#include "../../include/simulator.h"
#include "../../include/units.h"
#include "../../scripting/include/compiler.h"

#include "rev_controller.h"
#include "wav_io.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace {

constexpr double FrameDt = 1.0 / 60.0;
constexpr int AudioSampleRate = 44100;

void applyControls(
    Simulator *simulator,
    Engine *engine,
    const headless::RevController &controller)
{
    simulator->m_starterMotor.m_enabled = controller.starterEnabled();
    engine->getIgnitionModule()->m_enabled = controller.ignitionEnabled();
    engine->setSpeedControl(controller.throttle());

    const bool dynoActive =
        controller.state() == headless::RevController::State::Playing
        || controller.state() == headless::RevController::State::Idle;
    simulator->m_dyno.m_enabled = dynoActive;
    simulator->m_dyno.m_hold = dynoActive;
    simulator->m_dyno.m_rotationSpeed = units::rpm(controller.targetRpm());
}

// Runs simulation frames until `output` holds at least `sampleTarget` samples.
void renderUntil(
    Simulator *simulator,
    Engine *engine,
    headless::RevController &controller,
    size_t sampleTarget,
    std::vector<int16_t> *output)
{
    std::vector<int16_t> buffer(8192);

    while (output->size() < sampleTarget) {
        controller.update(engine->getRpm(), FrameDt);
        applyControls(simulator, engine, controller);

        simulator->startFrame(FrameDt);
        while (simulator->simulateStep()) {
            // run all physics steps for this frame
        }
        simulator->endFrame();                      // flushes input block
        simulator->synthesizer().renderAudio();     // single-threaded DSP pass

        const int available =
            (int)simulator->synthesizer().m_audioBuffer.size();
        const int read = simulator->readAudioOutput(
            std::min(available, (int)buffer.size()), buffer.data());
        output->insert(output->end(), buffer.begin(), buffer.begin() + read);
    }
}

} /* anonymous namespace */

int main(int argc, char **argv) {
    if (argc != 4) {
        std::fprintf(stderr,
            "usage: %s <script.mr> <notes e.g. 45:1.0,52:0.5,-:0.5> <out.wav>\n"
            "note: run from the repository root so es/ and assets/ resolve\n",
            argv[0]);
        return 1;
    }

    std::vector<headless::NoteEvent> events;
    if (!headless::parseNoteSequence(argv[2], &events)) {
        std::fprintf(stderr, "error: could not parse note sequence '%s'\n", argv[2]);
        return 1;
    }

    es_script::Compiler compiler;
    compiler.initialize();
    if (!compiler.compile(argv[1])) {
        std::fprintf(stderr, "error: script compilation failed (see error_log.log)\n");
        return 1;
    }

    es_script::Compiler::Output scriptOutput = compiler.execute();
    Engine *engine = scriptOutput.engine;
    if (engine == nullptr || scriptOutput.vehicle == nullptr
        || scriptOutput.transmission == nullptr)
    {
        std::fprintf(stderr, "error: script did not produce engine/vehicle/transmission\n");
        return 1;
    }

    Simulator *simulator =
        engine->createSimulator(scriptOutput.vehicle, scriptOutput.transmission);
    simulator->setSimulationFrequency((int)engine->getSimulationFrequency());

    Synthesizer::AudioParameters audioParams =
        simulator->synthesizer().getAudioParameters();
    audioParams.inputSampleNoise = (float)engine->getInitialJitter();
    audioParams.airNoise = (float)engine->getInitialNoise();
    audioParams.dF_F_mix = (float)engine->getInitialHighFrequencyGain();
    simulator->synthesizer().setAudioParameters(audioParams);

    for (int i = 0; i < engine->getExhaustSystemCount(); ++i) {
        ImpulseResponse *response =
            engine->getExhaustSystem(i)->getImpulseResponse();
        headless::WavData ir;
        if (!headless::readWavPcm16(response->getFilename(), &ir)) {
            std::fprintf(stderr, "warning: could not load impulse response '%s'\n",
                response->getFilename().c_str());
            continue;
        }
        simulator->synthesizer().initializeImpulseResponse(
            ir.samples.data(), (unsigned int)ir.samples.size(),
            (float)response->getVolume(), i);
    }

    headless::RevController::Config config;
    config.cylinderCount = engine->getCylinderCount();
    config.revLimitRpm =
        units::toRpm(engine->getIgnitionModule()->getRevLimit());
    config.idleRpm = 1000.0;
    config.crankingExitRpm = 400.0;
    config.maxCrankTime = 3.0;

    headless::RevController controller;
    controller.initialize(config);

    std::printf("engine: %s | cylinders: %d | rev limit: %.0f rpm | highest note: %d\n",
        engine->getName().c_str(), config.cylinderCount, config.revLimitRpm,
        controller.highestPlayableNote());

    std::vector<int16_t> rendered;

    // Warm-up: crank with the first real note held until the engine is running.
    int firstNote = -1;
    for (const headless::NoteEvent &event : events) {
        if (event.note >= 0) { firstNote = event.note; break; }
    }
    if (firstNote >= 0) {
        controller.noteOn(firstNote);
        const size_t warmupLimit = rendered.size() + (size_t)(5.0 * AudioSampleRate);
        while (controller.state() != headless::RevController::State::Playing
            && rendered.size() < warmupLimit)
        {
            renderUntil(simulator, engine, controller,
                rendered.size() + AudioSampleRate / 60, &rendered);
        }
        controller.noteOff(firstNote);
    }

    // Timeline.
    for (const headless::NoteEvent &event : events) {
        if (event.note >= 0) controller.noteOn(event.note);

        const size_t target =
            rendered.size() + (size_t)(event.duration * AudioSampleRate);
        renderUntil(simulator, engine, controller, target, &rendered);

        if (event.note >= 0) {
            const double target_rpm = controller.targetRpm();
            const double achieved = engine->getRpm();
            const double errorPct =
                100.0 * std::abs(achieved - target_rpm) / target_rpm;
            std::printf("note %3d -> target %7.1f rpm | achieved %7.1f rpm | error %5.2f%%%s\n",
                event.note, target_rpm, achieved, errorPct,
                headless::RevController::noteToRpm(
                    event.note, config.cylinderCount) > config.revLimitRpm
                        ? "  [CLAMPED TO REV LIMIT]" : "");
            controller.noteOff(event.note);
        }
    }

    if (!headless::writeWavPcm16Mono(
        argv[3], rendered.data(), rendered.size(), AudioSampleRate))
    {
        std::fprintf(stderr, "error: could not write '%s'\n", argv[3]);
        return 1;
    }

    std::printf("wrote %zu samples (%.2f s) to %s\n",
        rendered.size(), rendered.size() / (double)AudioSampleRate, argv[3]);

    simulator->releaseSimulation();
    delete simulator;
    compiler.destroy();

    return 0;
}
```

Implementation notes baked into the code above (do not "simplify" them away):
- **No audio thread.** `renderAudio()` is called directly after `endFrame()` — the pattern from `test/synthesizer_tests.cpp:110-148`. `endFrame()` internally calls `endInputBlock()`, which satisfies `renderAudio()`'s wait predicate, so it never blocks.
- **Drain by actual availability.** `Simulator::readAudioOutput` zero-fills on underrun, so we query `synthesizer().m_audioBuffer.size()` (public — the class's `//protected:` is commented out at `include/synthesizer.h:95`) and request exactly that. This also keeps the output ring under `renderAudio()`'s 2000-sample high-water mark.
- **Durations are counted in emitted audio samples**, not frames — `startFrame()`'s latency controller (`src/simulator.cpp:64-93`) deliberately runs ±10% more/fewer physics steps per frame, so frame-counting would drift.
- **The dyno target is set every frame** (mirroring `src/engine_sim_application.cpp:857`) and there is deliberately no `[dynoMinSpeed, dynoMaxSpeed]` clamp — that clamp is app-layer policy, not simulator policy; our cap is the rev limiter instead.

- [ ] **Step 3: Build the CLI**

```bash
cmake --build build --target engine-sim-cli -j
```

Expected: builds and links clean.

- [ ] **Step 4: Render a scale within the engine's range and verify pitch tracking**

The shipped `assets/main.mr` loads a flat-4 Subaru EJ25 with `rev_limit: 6800 rpm` → playable up to note ~64 (E4, ~330 Hz → 4940 rpm on 4 cylinders... verify against the printed `highest note` line). From the repo root:

```bash
./build/engine-sim-cli assets/main.mr "45:1.5,50:1.0,54:1.0,57:1.5,-:0.5,45:2.0" out.wav
```

Expected:
- The per-note report prints `error` below **2.00%** for every non-clamped note (the dyno hold is a stiff velocity constraint; if error exceeds 2%, check that `m_dyno.m_enabled`/`m_hold` are true during Playing and that the note wasn't silently clamped).
- `out.wav` exists, is > 5 seconds, and is not silent (verify: `python3 -c "import wave,audioop; w=wave.open('out.wav'); f=w.readframes(w.getnframes()); print('rms', audioop.rms(f,2))"` → rms > 100).

- [ ] **Step 5: Listen**

```bash
afplay out.wav
```

Expected (subjective but load-bearing — this is the concept gate): starter crank, engine catches, pitch steps through the notes, drops to idle at the rest. Note the character of note *transitions* (instant RPM snap from the dyno constraint) — this observation feeds the Phase 2 glide design.

- [ ] **Step 6: Verify the rev-limit cap**

```bash
./build/engine-sim-cli assets/main.mr "69:1.0" out_capped.wav
```

Expected: report line shows `[CLAMPED TO REV LIMIT]` and achieved RPM ≈ the rev limit, **not** 13200 — and the audio must not contain limiter popping (if it does, the clamp margin needs to sit slightly below the limiter, e.g. `0.98 * revLimitRpm` in the CLI's config — make that adjustment if heard).

- [ ] **Step 7: Run the full test suite one last time**

```bash
ctest --test-dir build --output-on-failure
```

Expected: everything PASSes.

- [ ] **Step 8: Commit**

```bash
git add tools/headless/main.cpp CMakeLists.txt
git commit -m "feat: headless CLI renders MIDI note sequences through the engine simulation"
```

---

## Phase roadmap (separate follow-up plans — NOT part of this plan)

These get their own plans once the PoC's measurements exist; planning them now would require inventing numbers.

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

Original plan text, for the record: JUCE AudioProcessor wrapper; physics run synchronously inside `processBlock` (~`blockSize/hostRate × simFrequency` steps per block — PoC gives the real CPU cost per engine config); `Synthesizer` output converted to float at host sample rate (parameterize the hardcoded 44100 and the int16/AGC stage); replace the naive 10,000-tap time-domain convolution with FFT partitioned convolution; `RevController` becomes the (mono/legato) voice with a dyno-stiffness "glide" parameter blending toward `Governor`-based throttle tracking; `.mr` file chooser + hot reload as the patch mechanism; MIDI velocity → throttle, pitch bend → RPM offset. Key decision gates from the PoC: CPU per block, achieved-pitch error, subjective quality of dyno-hold note transitions.

**Phase 3 — Plugin UI (plan after Phase 2):** JUCE reimplementation of the gauge cluster aesthetic (tach with redline arc, throttle display, output-waveform oscilloscope, mixer knobs mapping to `Synthesizer::AudioParameters`); the engine cutaway view is optional and last.

**Deliberately deferred decisions:** repo layout for the plugin (subdirectory vs. separate repo consuming this one), polyphony (>1 sim instance), uneven-firing pitch-mapping modes, note-above-cap policy (clamp vs. ignore — PoC clamps; make it a plugin parameter later).

## Self-review notes

- Spec coverage: MIDI note → engine frequency ✓ (Task 4 mapping + Task 5 dyno drive), rev-limit cap configurable via engine script ✓ (cap read from the `ignition_module`'s `rev_limit` at runtime), engine configurable as "instrument tuning" ✓ (`.mr` script is the CLI input), "similar UI" and "the whole thing as a VST" → explicitly deferred to Phases 2–3 with rationale.
- Type consistency: `RevController` API used in Task 5 matches Task 4's header verbatim; `WavData`/`readWavPcm16` signatures match between Tasks 3 and 5; `getRevLimit()` added in Task 4 before first use in Task 5.
- Known unknowns are marked as risks with concrete contingencies (piranha build, IR test path, clamp margin) rather than silent assumptions.
