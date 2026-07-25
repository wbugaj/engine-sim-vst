#pragma once

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>

#include "EngineVoice.h"

#include <atomic>
#include <memory>

// Builds an EngineVoice on a background thread and publishes it for the audio
// thread to pick up. The audio thread only ever does an atomic exchange, so a
// slow or failed load never interrupts the voice already playing.
//
// Also owns the far side of that hand-off: retireVoice() lets the audio
// thread get rid of the voice it is replacing without running
// ~EngineVoice() itself (see EngineVoice.h) -- that destructor takes
// compileMutex() and frees a whole Engine/Vehicle/Transmission object graph,
// neither of which is safe or bounded-time on the audio thread. A juce::Timer
// (message thread) drains it shortly afterwards instead.
class EngineLoader : private juce::Thread, private juce::Timer {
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

    // Audio-thread safe: one atomic exchange, no lock, no delete here (see the
    // class comment). Hand the voice being replaced here instead of letting a
    // unique_ptr assignment destroy it inline.
    void retireVoice(std::unique_ptr<EngineVoice> voice);

    bool isLoading() const { return m_loading.load(); }
    juce::String lastError() const;

private:
    void run() override;         // juce::Thread: builds and cranks a voice.
    void timerCallback() override; // juce::Timer: drains a retired voice.

    juce::File m_script, m_assetRoot;
    double m_sampleRate = 44100.0;
    int m_maxBlockSize = 512;

    std::atomic<bool> m_loading { false };
    std::atomic<EngineVoice *> m_ready { nullptr };

    // Voices handed to retireVoice(), awaiting disposal by timerCallback().
    std::atomic<EngineVoice *> m_retiring { nullptr };

    // Counts voices leaked by retireVoice() because m_retiring was still
    // occupied (see the comment there). Incremented on the audio thread with
    // a plain atomic add -- no I/O -- and drained and logged from
    // timerCallback() on the message thread, which is where doing the actual
    // juce::Logger::writeToLog() (allocation + file I/O) is safe.
    std::atomic<int> m_leakedRetireCount { 0 };

    juce::CriticalSection m_errorLock;
    juce::String m_lastError;

    JUCE_DECLARE_NON_COPYABLE(EngineLoader)
};
