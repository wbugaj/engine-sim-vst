#include "PluginProcessor.h"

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

// Nothing to serialize yet: no parameters, no loaded .mr path. A later task
// implements both together once there is state to save; keep them symmetric.
void EngineSimAudioProcessor::getStateInformation(juce::MemoryBlock &) {
}

void EngineSimAudioProcessor::setStateInformation(const void *, int) {
}

juce::AudioProcessor *JUCE_CALLTYPE createPluginFilter() {
    return new EngineSimAudioProcessor();
}
