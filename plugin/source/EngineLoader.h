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
