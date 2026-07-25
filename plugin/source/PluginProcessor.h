#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include "Parameters.h"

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

    // Placeholders: no parameters or loaded .mr path exist yet to persist.
    // A later task implements both together once there is state to save;
    // keep them symmetric so save/restore never drifts out of sync.
    void getStateInformation(juce::MemoryBlock &) override;
    void setStateInformation(const void *, int) override;

    juce::AudioProcessorValueTreeState apvts;

private:
    // Cached in the constructor: getRawParameterValue does a string lookup, which
    // must not happen per block.
    std::atomic<float> *m_glide = nullptr;
    std::atomic<float> *m_revLimit = nullptr;
    std::atomic<float> *m_velocityDepth = nullptr;
    std::atomic<float> *m_bendRange = nullptr;
    std::atomic<float> *m_outputGain = nullptr;

    double m_hostSampleRate = 44100.0;
    int m_maxBlockSize = 512;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(EngineSimAudioProcessor)
};
