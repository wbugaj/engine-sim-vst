#pragma once

#include <juce_core/juce_core.h>

#include "../../include/engine.h"
#include "../../include/simulator.h"
#include "../../scripting/include/compiler.h"
#include "../../tools/headless/rev_controller.h"
#include "../../tools/headless/synth_tap.h"

#include <functional>
#include <memory>

// One engine instance: compiled script, simulator, voice logic and audio tap.
// Construction is expensive and happens on a background thread (EngineLoader);
// once loaded, every method here is cheap enough for the audio thread.
//
// ~EngineVoice() is NOT audio-thread-safe: it takes
// es_script::Compiler::compileMutex() and frees the whole Engine/Vehicle/
// Transmission object graph (per-cylinder and per-crankshaft arrays, exhaust
// systems, intake ports). A caller retiring a live voice must hand it to
// EngineLoader::retireVoice() rather than letting a unique_ptr assignment
// destroy it inline on the audio thread.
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
    // the audio. Background thread only. `shouldAbort` is polled once per
    // simulated (60 Hz) frame so a caller can cut the loop short instead of
    // running the full `seconds` duration -- EngineLoader needs this so a
    // stop request is honoured within a frame instead of within `seconds`,
    // keeping juce::Thread::stopThread()'s timeout from ever being exceeded
    // in the common case (see EngineLoader.cpp for why exceeding it is
    // dangerous, not just slow).
    void crankToIdle(double seconds, const std::function<bool()> &shouldAbort);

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

    // Plain `new`-allocated by the scripting actions (scripting/include/
    // actions.h: set_engine()/set_vehicle()/set_transmission()) and never
    // owned by the compiler or by PistonEngineSimulator -- destroy() there
    // explicitly disclaims ownership and only nulls its pointers. EngineVoice
    // is the only owner; ~EngineVoice() must free them.
    Vehicle *m_vehicle = nullptr;
    Transmission *m_transmission = nullptr;

    headless::RevController m_controller;
    headless::SynthTap m_tap;

    double m_revLimitRpm = 7000.0;
    int m_cylinderCount = 4;
    int m_baseSimulationFrequency = 10000;

    JUCE_DECLARE_NON_COPYABLE(EngineVoice)
};
