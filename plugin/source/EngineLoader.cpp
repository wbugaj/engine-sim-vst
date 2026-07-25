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
