#include "EngineLoader.h"

namespace {
    // How often the message-thread reaper checks for a retired voice to free.
    // Retirement is a rare, user-driven event (switching patches), not a
    // per-block one, so this has no meaningful cost.
    constexpr int RetiredVoicePollMs = 250;

    // Used for both start() and ~EngineLoader(). See the comment on the
    // stopThread() return-value checks below for why this must stay
    // comfortably above a typical compile+crank, not be shortened casually.
    constexpr int StopThreadTimeoutMs = 5000;
}

EngineLoader::EngineLoader() : juce::Thread("engine-sim-loader") {
    startTimer(RetiredVoicePollMs);
}

EngineLoader::~EngineLoader() {
    stopTimer();

    if (!stopThread(StopThreadTimeoutMs)) {
        // JUCE escalates a stopThread() timeout to killThread(), which on
        // macOS is pthread_cancel(). That is not guaranteed to run C++ stack
        // unwinding (i.e. lock_guard/RAII destructors), so if run() was still
        // inside its compileMutex()-guarded section, that process-wide mutex
        // may now be locked forever -- for every EngineLoader instance in
        // this process, not just this one. Nothing at this level can un-wedge
        // a std::mutex; log it so a wedged session is diagnosable instead of
        // silently hanging every future load.
        juce::Logger::writeToLog(
            "EngineLoader: background thread did not stop within "
            + juce::String(StopThreadTimeoutMs)
            + "ms and was force-killed; compileMutex() may now be "
              "permanently locked for this process.");
    }

    // Whatever the thread published (or half-published) is no longer being
    // written to once stopThread() has returned, killed or not, so these
    // exchanges are safe regardless of which branch above was taken.
    delete m_ready.exchange(nullptr);
    delete m_retiring.exchange(nullptr);
}

void EngineLoader::start(
    const juce::File &script,
    const juce::File &assetRoot,
    double sampleRate,
    int maxBlockSize)
{
    if (!stopThread(StopThreadTimeoutMs)) {
        // Do not proceed. Two reasons: (1) if the previous run() was killed
        // mid-compile, compileMutex() may now be wedged forever, and
        // starting a new thread that immediately blocks trying to acquire
        // that same mutex would just add a second permanently-hung load on
        // top of the first; (2) even setting that aside, a killed thread's
        // unwind is not guaranteed, so we cannot be sure it is done reading
        // m_script/m_assetRoot/m_sampleRate/m_maxBlockSize below -- writing
        // them now would be a data race regardless of the mutex question.
        const juce::ScopedLock lock(m_errorLock);
        m_lastError =
            "Engine loader's previous background thread did not stop in "
            "time; refusing to start a new load to avoid racing it or "
            "compounding a possibly-wedged compiler lock.";
        juce::Logger::writeToLog("EngineLoader::start(): " + m_lastError);
        return;
    }

    m_script = script;
    m_assetRoot = assetRoot;
    m_sampleRate = sampleRate;
    m_maxBlockSize = maxBlockSize;

    // Drop any voice the audio thread never collected.
    delete m_ready.exchange(nullptr);

    m_loading.store(true);

    // Low, not the JUCE default: crankToIdle() runs ~1.5 s of saturated-core
    // physics (180 frames at ~2x realtime), concurrently with processBlock()
    // running physics for the still-playing voice on the audio thread. A
    // normal-priority loader thread competes with the audio thread for a
    // core, undermining the "previous voice keeps playing" guarantee this
    // whole hand-off exists to provide, especially on a busy session or a
    // low-core machine.
    startThread(juce::Thread::Priority::low);
}

std::unique_ptr<EngineVoice> EngineLoader::takeReadyVoice() {
    return std::unique_ptr<EngineVoice>(m_ready.exchange(nullptr));
}

void EngineLoader::retireVoice(std::unique_ptr<EngineVoice> voice) {
    EngineVoice *previous = m_retiring.exchange(voice.release());

    // `previous` should always be null: timerCallback() drains this slot
    // every RetiredVoicePollMs, far more often than a plugin session could
    // plausibly retire two voices back-to-back. If it is non-null anyway,
    // deleting it here would defeat the entire point of this function --
    // ~EngineVoice() is not audio-thread-safe -- so it is intentionally
    // leaked instead of freed. A bounded, rare, documented trade-off:
    // never block or free on the audio thread, even if it costs a leak.
    // This is signalled, not logged, from here: juce::Logger::writeToLog()
    // can allocate and do file I/O, neither of which belongs on the audio
    // thread even in an already-anomalous path. timerCallback() (message
    // thread) observes the counter and does the actual logging instead, so
    // the leak is still visible in Release builds without putting I/O on
    // this call stack.
    if (previous != nullptr) {
        m_leakedRetireCount.fetch_add(1, std::memory_order_relaxed);
    }
    jassert(previous == nullptr);
    juce::ignoreUnused(previous);
}

juce::String EngineLoader::lastError() const {
    const juce::ScopedLock lock(m_errorLock);
    return m_lastError;
}

void EngineLoader::timerCallback() {
    delete m_retiring.exchange(nullptr);

    // Message thread: safe to allocate and do file I/O here, unlike in
    // retireVoice() where this count is incremented. exchange(0) both reads
    // and resets atomically so a leak between this check and the next timer
    // tick is never double-reported (or silently dropped).
    const int leaked = m_leakedRetireCount.exchange(0, std::memory_order_relaxed);
    if (leaked > 0) {
        juce::Logger::writeToLog(
            "EngineLoader::retireVoice(): " + juce::String(leaked)
            + " previous retiring voice(s) had not yet been drained by the "
              "timer callback and were leaked rather than freed, since "
              "freeing them would have run ~EngineVoice() on the audio "
              "thread.");
    }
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
        // when the first note arrives. Cooperatively cancellable: polled
        // once per simulated (60 Hz) frame so a stop request is honoured in
        // about a frame instead of running the full 3 seconds, which is what
        // keeps stopThread()'s timeout (see start()/~EngineLoader()) from
        // ever being exceeded by this phase in practice -- the compile above
        // is the only remaining unboundable segment.
        voice->crankToIdle(3.0, [this] { return threadShouldExit(); });

        if (threadShouldExit()) {
            // Cancelled, not failed: leave `error` empty and just don't
            // publish. Falling through to getRpm() below would read a
            // partially-cranked engine and misreport it as a load failure.
            ok = false;
        }
        else if (voice->engine()->getRpm() < 100.0) {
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
