#include <gtest/gtest.h>

#include "../include/synthesizer.h"
#include "../include/simulator.h"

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

        // Silence airNoise. renderAudio() calls rand() twice per sample per
        // channel; with airNoise at zero, r_mixed = airNoise * r + (1 -
        // airNoise) collapses to the constant 1, so the air-noise rand()
        // draw no longer influences the output. That is what makes this
        // test reproducible without touching the global PRNG state.
        p.initialAudioParameters.airNoise = 0.0f;
        // inputSampleNoise = 0 is defensive/parity-only here, not
        // load-bearing: it only reaches JitterFilter::setJitterScale via the
        // buffer-oriented renderAudio() overload, which these tests never
        // call, and JitterFilter::m_jitterScale already defaults to 0. Kept
        // set because later tests exercise the buffer path, where it does
        // matter.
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

    float maxAbs = 0.0f;
    for (size_t i = 0; i < f.size(); ++i) {
        ASSERT_TRUE(std::isfinite(f[i])) << "non-finite output at sample " << i;
        // The AGC targets 30000, so output lives in int16 scale, not +-1.0.
        // A hard bound well outside the target catches a scale mistake.
        EXPECT_LT(std::abs(f[i]), 1.0e6f) << "at sample " << i;
        EXPECT_EQ(std::fpclassify(f[i]) == FP_SUBNORMAL, false)
            << "denormal output at sample " << i;
        maxAbs = std::max(maxAbs, std::abs(f[i]));
    }

    // The upper bound alone does not guard the scale contract: a value near
    // 1.0 (i.e. renderAudioFloat() wrongly normalized to +-1.0 instead of
    // int16 scale) would sail through "< 1e6" trivially. The input here is
    // a deterministic sine driven through an identity impulse response with
    // the AGC targeting 30000, so the peak magnitude should land in the
    // thousands. This lower bound is what actually catches a
    // normalized-by-mistake return value.
    EXPECT_GT(maxAbs, 100.0f);
}

TEST(SynthesizerFloatTests, Int16ScaleConstantNormalizesToUnitRange) {
    // The drain in the plugin divides by this constant to reach +-1.0.
    EXPECT_FLOAT_EQ(Synthesizer::Int16Scale, 32768.0f);
    EXPECT_NEAR(30000.0f / Synthesizer::Int16Scale, 0.9155f, 1E-3);
}

namespace {
    // Concrete test implementation for abstract Simulator that exposes
    // buildSynthesizerParameters for unit testing the rate wiring.
    class TestSimulator : public Simulator {
    protected:
        void writeToSynthesizer() override {}
    public:
        // Expose the protected helper for test verification.
        Synthesizer::Parameters testBuildSynthesizerParameters(int inputChannelCount) const {
            return buildSynthesizerParameters(inputChannelCount);
        }
    };
}

TEST(SynthesizerFloatTests, SimulatorDefaultsToFortyFourOneHundred) {
    // Existing callers -- the CLI and the desktop app -- must see no change.
    TestSimulator simulator;
    EXPECT_DOUBLE_EQ(simulator.getAudioSampleRate(), 44100.0);
}

TEST(SynthesizerFloatTests, SimulatorAcceptsHostSampleRate) {
    TestSimulator simulator;
    simulator.setAudioSampleRate(48000.0);
    EXPECT_DOUBLE_EQ(simulator.getAudioSampleRate(), 48000.0);

    simulator.setAudioSampleRate(96000.0);
    EXPECT_DOUBLE_EQ(simulator.getAudioSampleRate(), 96000.0);
}

TEST(SynthesizerFloatTests, SimulatorWiresAudioSampleRateToSynthesizerParameters) {
    // Regression test: if initializeSynthesizer() accidentally reverts to
    // hardcoded 44100, this test fails. The default case exercises the
    // default-44100 path; this case hits the custom-rate path.
    TestSimulator simulator;
    simulator.setAudioSampleRate(48000.0);
    simulator.setAudioBufferSize(96000);

    const int testChannelCount = 3;
    const Synthesizer::Parameters params = simulator.testBuildSynthesizerParameters(testChannelCount);

    // Verify the rate was not hardcoded.
    EXPECT_FLOAT_EQ(params.audioSampleRate, 48000.0f);
    EXPECT_EQ(params.audioBufferSize, 96000);
    EXPECT_EQ(params.inputBufferSize, 96000);
}

TEST(SynthesizerFloatTests, SimulatorDefaults44100InSynthesizerParameters) {
    // Verify the default 44100 path works end-to-end.
    TestSimulator simulator;

    const int testChannelCount = 2;
    const Synthesizer::Parameters params = simulator.testBuildSynthesizerParameters(testChannelCount);

    EXPECT_FLOAT_EQ(params.audioSampleRate, 44100.0f);
    EXPECT_EQ(params.audioBufferSize, 44100);
    EXPECT_EQ(params.inputBufferSize, 44100);
}
