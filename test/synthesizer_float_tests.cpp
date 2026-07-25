#include <gtest/gtest.h>

#include "../include/synthesizer.h"

#include <cmath>
#include <cstdlib>
#include <vector>

namespace {
    Synthesizer::Parameters testParameters() {
        Synthesizer::Parameters p;
        p.inputChannelCount = 1;
        p.inputBufferSize = 4096;
        p.audioBufferSize = 4096;
        p.inputSampleRate = 10000.0f;
        p.audioSampleRate = 44100.0f;

        // Silence both noise sources. renderAudio() calls rand() twice per
        // sample per channel; with airNoise and inputSampleNoise at zero those
        // draws no longer influence the output, which is what makes this test
        // reproducible without touching the global PRNG state.
        p.initialAudioParameters.airNoise = 0.0f;
        p.initialAudioParameters.inputSampleNoise = 0.0f;
        return p;
    }

    // Drives one synthesizer with a fixed input ramp and returns the float
    // samples it produces.
    std::vector<float> renderFloats(int sampleCount) {
        Synthesizer synth;
        synth.initialize(testParameters());

        const int16_t identity[1] = { 32767 };
        synth.initializeImpulseResponse(identity, 1, 1.0f, 0);

        for (int i = 0; i < sampleCount; ++i) {
            const double v = 1000.0 * std::sin(i * 0.05);
            synth.m_inputChannels[0].transferBuffer[i] = (float)v;
        }

        std::vector<float> out;
        out.reserve(sampleCount);
        for (int i = 0; i < sampleCount; ++i) {
            out.push_back(synth.renderAudioFloat(i));
        }

        synth.destroy();
        return out;
    }

    std::vector<int16_t> renderInts(int sampleCount) {
        Synthesizer synth;
        synth.initialize(testParameters());

        const int16_t identity[1] = { 32767 };
        synth.initializeImpulseResponse(identity, 1, 1.0f, 0);

        for (int i = 0; i < sampleCount; ++i) {
            const double v = 1000.0 * std::sin(i * 0.05);
            synth.m_inputChannels[0].transferBuffer[i] = (float)v;
        }

        std::vector<int16_t> out;
        out.reserve(sampleCount);
        for (int i = 0; i < sampleCount; ++i) {
            out.push_back(synth.renderAudio(i));
        }

        synth.destroy();
        return out;
    }
}

TEST(SynthesizerFloatTests, RenderIsReproducible) {
    // Guards the assumption the parity test rests on: with the noise sources
    // disabled, two identically-configured synthesizers agree exactly.
    const std::vector<float> a = renderFloats(512);
    const std::vector<float> b = renderFloats(512);

    ASSERT_EQ(a.size(), b.size());
    for (size_t i = 0; i < a.size(); ++i) {
        EXPECT_FLOAT_EQ(a[i], b[i]) << "at sample " << i;
    }
}

TEST(SynthesizerFloatTests, FloatAndIntPathsAgreeWithinQuantization) {
    const std::vector<float> f = renderFloats(512);
    const std::vector<int16_t> i16 = renderInts(512);

    ASSERT_EQ(f.size(), i16.size());
    for (size_t i = 0; i < f.size(); ++i) {
        // renderAudio() is renderAudioFloat() rounded and clamped, so the two
        // may differ by at most half a least-significant bit of int16.
        const float expected =
            std::max(-32768.0f, std::min(32767.0f, std::lround(f[i]) * 1.0f));
        EXPECT_NEAR((float)i16[i], expected, 0.5f) << "at sample " << i;
    }
}

TEST(SynthesizerFloatTests, OutputIsFiniteAndInInt16Scale) {
    const std::vector<float> f = renderFloats(2048);

    for (size_t i = 0; i < f.size(); ++i) {
        ASSERT_TRUE(std::isfinite(f[i])) << "non-finite output at sample " << i;
        // The AGC targets 30000, so output lives in int16 scale, not +-1.0.
        // A hard bound well outside the target catches a scale mistake.
        EXPECT_LT(std::abs(f[i]), 1.0e6f) << "at sample " << i;
        EXPECT_EQ(std::fpclassify(f[i]) == FP_SUBNORMAL, false)
            << "denormal output at sample " << i;
    }
}

TEST(SynthesizerFloatTests, Int16ScaleConstantNormalizesToUnitRange) {
    // The drain in the plugin divides by this constant to reach +-1.0.
    EXPECT_FLOAT_EQ(Synthesizer::Int16Scale, 32768.0f);
    EXPECT_NEAR(30000.0f / Synthesizer::Int16Scale, 0.9155f, 1E-3);
}
