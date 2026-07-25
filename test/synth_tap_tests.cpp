#include <gtest/gtest.h>

#include "../include/synthesizer.h"
#include "../tools/headless/synth_tap.h"

#include <cmath>
#include <vector>

namespace {
    // Feeds the synthesizer's input ring buffer directly, standing in for the
    // physics steps that normally call writeInput().
    void pushInput(Synthesizer *synth, int samples) {
        for (int i = 0; i < samples; ++i) {
            const double v = 500.0 * std::sin(i * 0.03);
            synth->writeInput(&v);
        }
    }

    Synthesizer::Parameters tapParameters() {
        Synthesizer::Parameters p;
        p.inputChannelCount = 1;
        p.inputBufferSize = 8192;
        p.audioBufferSize = 8192;
        p.inputSampleRate = 10000.0f;
        p.audioSampleRate = 44100.0f;
        p.initialAudioParameters.airNoise = 0.0f;
        p.initialAudioParameters.inputSampleNoise = 0.0f;
        return p;
    }
}

TEST(SynthTapTests, RenderSyncTakesNoLockAndReturnsWhatItRendered) {
    Synthesizer synth;
    synth.initialize(tapParameters());
    const int16_t identity[1] = { 32767 };
    synth.initializeImpulseResponse(identity, 1, 1.0f, 0);

    // With no input available, a non-blocking render must return 0 rather than
    // wait -- this is the whole difference from renderAudio().
    std::vector<float> out(512, -99.0f);
    EXPECT_EQ(synth.renderAudioSync(512, out.data()), 0);

    pushInput(&synth, 200);
    const int n = synth.renderAudioSync(512, out.data());
    EXPECT_GT(n, 0);
    EXPECT_LE(n, 512);
    for (int i = 0; i < n; ++i) {
        EXPECT_TRUE(std::isfinite(out[i]));
        // renderAudioSync normalizes; renderAudioFloat does not.
        EXPECT_LT(std::abs(out[i]), 4.0f) << "at sample " << i;
    }

    synth.destroy();
}

TEST(SynthTapTests, DrainAlwaysDeliversExactlyTheRequestedCount) {
    Synthesizer synth;
    synth.initialize(tapParameters());
    const int16_t identity[1] = { 32767 };
    synth.initializeImpulseResponse(identity, 1, 1.0f, 0);

    headless::SynthTap tap;
    tap.initialize(&synth, 512);

    // Ask for an awkward block size repeatedly. The per-frame yield does not
    // divide evenly into it, so a naive implementation returns short blocks.
    const int blockSize = 373;
    std::vector<float> out((size_t)blockSize);

    for (int frame = 0; frame < 40; ++frame) {
        pushInput(&synth, 90);          // ~397 audio samples at 44100/10000
        synth.endInputBlock();
        tap.render(blockSize);
        const int got = tap.drain(out.data(), blockSize);

        ASSERT_EQ(got, blockSize) << "short block at frame " << frame;
        for (int i = 0; i < blockSize; ++i) {
            ASSERT_TRUE(std::isfinite(out[i]))
                << "non-finite at frame " << frame << " sample " << i;
        }
    }

    synth.destroy();
}

TEST(SynthTapTests, DrainPadsWithSilenceWhenStarved) {
    Synthesizer synth;
    synth.initialize(tapParameters());
    const int16_t identity[1] = { 32767 };
    synth.initializeImpulseResponse(identity, 1, 1.0f, 0);

    headless::SynthTap tap;
    tap.initialize(&synth, 512);

    // No input at all: the audio thread still needs a full block, and silence
    // is the only correct answer. Returning short would leave stale samples in
    // the host's buffer.
    std::vector<float> out(256, -99.0f);
    EXPECT_EQ(tap.starvedSamples(), 0) << "no drain() has run yet";
    tap.render(256);
    EXPECT_EQ(tap.drain(out.data(), 256), 256);
    for (int i = 0; i < 256; ++i) {
        EXPECT_FLOAT_EQ(out[i], 0.0f) << "at sample " << i;
    }

    // The counter is what makes a too-aggressive latency target (see the
    // final fix wave: Simulator::setTargetSynthesizerLatency) observable --
    // drain()'s silence padding is otherwise indistinguishable from real
    // silent audio, so without this the starvation above would go unnoticed.
    EXPECT_EQ(tap.starvedSamples(), 256);

    synth.destroy();
}

TEST(SynthTapTests, ResetClearsBufferedAudio) {
    Synthesizer synth;
    synth.initialize(tapParameters());
    const int16_t identity[1] = { 32767 };
    synth.initializeImpulseResponse(identity, 1, 1.0f, 0);

    headless::SynthTap tap;
    tap.initialize(&synth, 512);

    pushInput(&synth, 400);
    synth.endInputBlock();
    tap.render(64);
    EXPECT_GT(tap.available(), 0);

    // Starve the tap so there is a nonzero counter for reset() to clear.
    // Asking for more than is buffered guarantees a shortfall regardless of
    // exactly how much render(64) above happened to pull in.
    const int drainRequest = tap.available() + 100;
    std::vector<float> out((size_t)drainRequest, 0.0f);
    tap.drain(out.data(), drainRequest);
    ASSERT_GT(tap.starvedSamples(), 0);

    tap.reset();
    EXPECT_EQ(tap.available(), 0);
    EXPECT_EQ(tap.starvedSamples(), 0);

    synth.destroy();
}

TEST(SynthTapTests, RenderDoesNotDuplicateSamplesAcrossAShortFrame) {
    Synthesizer synth;
    synth.initialize(tapParameters());
    const int16_t identity[1] = { 32767 };
    synth.initializeImpulseResponse(identity, 1, 1.0f, 0);

    headless::SynthTap tap;
    tap.initialize(&synth, 512);

    // Push a small frame's worth of input -- 10 input samples, which at
    // 44100/10000 yields roughly 44 audio samples, far short of the 512
    // requested below. RingBuffer::read() does not advance m_start -- only
    // endInputBlock() does, via removeBeginning() -- so a naive
    // renderAudioSync that lacks the m_inputSamplesRead guard would re-read
    // this same unconsumed window on every iteration of SynthTap::render()'s
    // while loop, manufacturing duplicate audio until the FIFO filled to
    // `blockSize`. With the guard, render() gets exactly one productive call
    // and stops, leaving the shortfall for drain() to zero-pad.
    const int blockSize = 512;
    pushInput(&synth, 10);
    synth.endInputBlock();

    tap.render(blockSize);

    // The tap must not have manufactured extra samples from thin air by
    // re-rendering the same input window before the next endInputBlock().
    EXPECT_LT(tap.available(), blockSize);

    std::vector<float> out((size_t)blockSize, -99.0f);
    EXPECT_EQ(tap.drain(out.data(), blockSize), blockSize);

    synth.destroy();
}
