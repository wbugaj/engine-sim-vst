#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_events/juce_events.h>

#include "EngineLoader.h"
#include "Parameters.h"

// Privately inherits juce::Timer to poll for a rev-limit adoption the audio
// thread has queued (see m_pendingRevLimitAdoption below) and apply it on the
// message thread, where calling setValueNotifyingHost() is actually safe.
class EngineSimAudioProcessor : public juce::AudioProcessor, private juce::Timer {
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

    // Persists both the apvts parameters and the loaded script/asset-root
    // paths. The two are saved and restored together so they never drift out
    // of sync (see loadScript() for why the path is state, not a parameter).
    void getStateInformation(juce::MemoryBlock &) override;
    void setStateInformation(const void *, int) override;

    juce::AudioProcessorValueTreeState apvts;

    // Read-only view of the safety valve, for Phase 3's UI.
    double currentQualityScale() const { return m_qualityScale.load(); }

    // Read-only view of SynthTap's starve counter (see synth_tap.h). Tightening
    // Simulator's synthesizer-latency target trades latency for starvation
    // risk; this is how that risk is monitored -- it should stay at zero
    // during normal playback. For Phase 3's UI and for diagnostics/tests.
    int starvedSamples() const {
        return m_voice != nullptr ? m_voice->tap().starvedSamples() : 0;
    }

    // Compiles and swaps in a new patch. Returns immediately; the load happens
    // on a background thread and the current voice keeps playing until it is
    // ready. Safe to call from the message thread or a UI callback.
    void loadScript(const juce::File &script);

    juce::File currentScript() const;
    juce::File assetRoot() const;
    void setAssetRoot(const juce::File &root);

    // Empty when the last load succeeded or none has been attempted. Covers
    // both a compile/crank failure from the loader and a failure that never
    // reached the loader at all (e.g. a nonexistent path) -- see m_pathError.
    juce::String loadError() const;
    bool isLoading() const { return m_loader.isLoading(); }

private:
    void timerCallback() override; // juce::Timer: applies a pending rev-limit adoption.

    // Smallest sub-block worth simulating. A 1-sample sub-block rounds to zero
    // physics steps, so MIDI events closer together than this are applied at
    // the next boundary instead.
    static constexpr int MinSubBlock = 32;

    // Debounce for the quality-scale safety valve: how many consecutive
    // blocks must land on the same side of the load band before the scale
    // actually moves. See updateQualityScale() for why a single over/under
    // block is not enough evidence of a sustained trend.
    static constexpr int QualityScaleDebounceBlocks = 8;

    // Fade duration applied when gating output on note-held state (see
    // renderSubBlock()). The engine keeps running -- and, via the AGC
    // leveler, keeps producing a far-from-quiet signal -- even with no note
    // held, so a hard mute/unmute would click. 5-10 ms is short enough to
    // feel instant on a note-on/note-off but long enough to not click.
    static constexpr double NoteGateFadeSeconds = 0.008;

    void renderSubBlock(float *out, int numSamples);
    void applyControls();
    void updateQualityScale(double blockSeconds, double elapsedSeconds);

    // Cached in the constructor: getRawParameterValue does a string lookup, which
    // must not happen per block.
    std::atomic<float> *m_glide = nullptr;
    std::atomic<float> *m_revLimit = nullptr;
    std::atomic<float> *m_velocityDepth = nullptr;
    std::atomic<float> *m_bendRange = nullptr;
    std::atomic<float> *m_outputGain = nullptr;

    double m_hostSampleRate = 44100.0;
    int m_maxBlockSize = 512;

    EngineLoader m_loader;
    std::unique_ptr<EngineVoice> m_voice;

    juce::CriticalSection m_pathLock;
    juce::File m_scriptFile;
    juce::File m_assetRoot;

    // Set when loadScript() is given a path that fails before ever reaching
    // the loader (currently just "does not exist"). EngineLoader::lastError()
    // only covers failures the loader itself observes, so a rejection this
    // early needs its own error surface -- otherwise it is swallowed with
    // nothing for loadError() to report, and m_scriptFile is never updated to
    // the bad path in the first place, so it can't poison saved state either.
    juce::String m_pathError;

    // The sample rate and block-size ceiling the CURRENT voice (or the
    // in-flight load replacing it) was actually built for -- set only when
    // loadScript() actually starts a load, not on every prepareToPlay() call.
    // prepareToPlay() compares its incoming values against these to decide
    // whether a rebuild is genuinely needed; see the comment there.
    double m_loadedSampleRate = 0.0;
    int m_loadedBlockSize = 0;

    // Set by processBlock() (audio thread) right after a voice swap, with the
    // newly-loaded engine's own rev_limit. A lock-free atomic store is the
    // only thing that thread is allowed to do here: setValueNotifyingHost()
    // takes a CriticalSection and synchronously calls every parameter
    // listener -- including the plugin wrapper's host-forwarding -- so it
    // must run on the message thread instead. timerCallback() consumes this.
    // Negative means nothing pending; valid rev limits are always positive.
    std::atomic<float> m_pendingRevLimitAdoption { -1.0f };

    std::atomic<double> m_qualityScale { 1.0 };
    int m_appliedSimFrequency = 0;
    std::vector<float> m_monoScratch;

    // Output-gate envelope: 0 = silent, 1 = full level. Ramped by
    // m_noteGateStep (per-sample, computed from NoteGateFadeSeconds and the
    // host sample rate in prepareToPlay()) toward 1 while the controller is
    // in State::Playing and toward 0 otherwise. Audio-thread only.
    float m_noteGate = 0.0f;
    float m_noteGateStep = 1.0f;

    // Consecutive-block counters driving the debounce above. Audio-thread
    // only, so plain ints suffice -- no atomics needed.
    int m_highLoadStreak = 0;
    int m_lowLoadStreak = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(EngineSimAudioProcessor)
};
