#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

namespace params {

// Parameter IDs. Changing any of these breaks saved host sessions.
inline constexpr const char *glide         = "glide";
inline constexpr const char *revLimit      = "revLimit";
inline constexpr const char *velocityDepth = "velocityDepth";
inline constexpr const char *bendRange     = "bendRange";
inline constexpr const char *outputGain    = "outputGain";

// Shared with PluginProcessor's rev-limit adoption logic: a load only adopts
// the newly-loaded engine's own rev_limit into this parameter when the
// parameter is still at this default, so a user's deliberate customization
// (including one restored from saved state) is never silently overwritten.
inline constexpr float revLimitDefaultRpm = 7000.0f;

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
        juce::NormalisableRange<float>(1000.0f, 12000.0f, 10.0f), revLimitDefaultRpm,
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
