#include <gtest/gtest.h>

#include "../include/convolution_filter.h"

#include <cmath>
#include <random>
#include <vector>

namespace {
    // Straightforward, obviously-correct reference: out[n] = sum_k ir[k] * in[n-k].
    // Deliberately naive -- it exists to disagree with the optimized filter if the
    // optimized one is wrong, so it must not share any of its cleverness.
    std::vector<float> referenceConvolve(
        const std::vector<float> &ir,
        const std::vector<float> &input)
    {
        std::vector<float> out(input.size(), 0.0f);
        for (size_t n = 0; n < input.size(); ++n) {
            double acc = 0.0; // double accumulation: this is the trusted answer
            for (size_t k = 0; k < ir.size() && k <= n; ++k) {
                acc += (double)ir[k] * (double)input[n - k];
            }
            out[n] = (float)acc;
        }
        return out;
    }

    std::vector<float> runFilter(
        const std::vector<float> &ir,
        const std::vector<float> &input)
    {
        ConvolutionFilter filter;
        filter.initialize((int)ir.size());
        for (size_t i = 0; i < ir.size(); ++i) {
            filter.getImpulseResponse()[i] = ir[i];
        }

        std::vector<float> out;
        out.reserve(input.size());
        for (float s : input) out.push_back(filter.f(s));

        filter.destroy();
        return out;
    }
}

TEST(ConvolutionFilterTests, IdentityImpulseResponsePassesSignalThrough) {
    // ir = [1] means out[n] == in[n].
    const std::vector<float> ir = { 1.0f };
    const std::vector<float> in = { 0.5f, -0.25f, 1.0f, 0.0f, -1.0f };

    const std::vector<float> out = runFilter(ir, in);

    ASSERT_EQ(out.size(), in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        EXPECT_NEAR(out[i], in[i], 1E-6) << "at sample " << i;
    }
}

TEST(ConvolutionFilterTests, DelayImpulseResponseShiftsSignal) {
    // ir = [0, 0, 1] delays by exactly two samples.
    const std::vector<float> ir = { 0.0f, 0.0f, 1.0f };
    const std::vector<float> in = { 1.0f, 2.0f, 3.0f, 4.0f, 5.0f };

    const std::vector<float> out = runFilter(ir, in);

    EXPECT_NEAR(out[0], 0.0f, 1E-6);
    EXPECT_NEAR(out[1], 0.0f, 1E-6);
    EXPECT_NEAR(out[2], 1.0f, 1E-6);
    EXPECT_NEAR(out[3], 2.0f, 1E-6);
    EXPECT_NEAR(out[4], 3.0f, 1E-6);
}

// Tap counts straddling the 8-wide unroll boundary: the scalar tail and the
// wrap-around bookkeeping are exactly where an off-by-one would hide.
class ConvolutionFilterTapCount : public ::testing::TestWithParam<int> {};

TEST_P(ConvolutionFilterTapCount, MatchesReferenceConvolution) {
    const int taps = GetParam();

    std::mt19937 rng(4242);
    std::uniform_real_distribution<float> dist(-1.0f, 1.0f);

    std::vector<float> ir((size_t)taps);
    for (float &v : ir) v = dist(rng) * 0.01f;

    // Longer than the IR so the shift register wraps several times.
    std::vector<float> in((size_t)taps * 3 + 5);
    for (float &v : in) v = dist(rng);

    const std::vector<float> expected = referenceConvolve(ir, in);
    const std::vector<float> actual = runFilter(ir, in);

    ASSERT_EQ(actual.size(), expected.size());

    // Tolerance, not bit-exactness: eight independent accumulators sum in a
    // different order than the reference, which is a legitimate ~1e-4 relative
    // difference (and is in fact more accurate than a serial sum).
    double peak = 0.0;
    for (float v : expected) peak = std::max(peak, (double)std::abs(v));
    const double tolerance = std::max(1E-5, peak * 1E-3);

    for (size_t i = 0; i < expected.size(); ++i) {
        EXPECT_NEAR(actual[i], expected[i], tolerance) << "at sample " << i;
    }
}

INSTANTIATE_TEST_SUITE_P(
    AroundUnrollBoundary,
    ConvolutionFilterTapCount,
    ::testing::Values(1, 2, 7, 8, 9, 15, 16, 17, 100, 1000));

TEST(ConvolutionFilterTests, LongImpulseResponseMatchesReference) {
    // The real IRs are 5636 and 10000 taps; cover that magnitude explicitly.
    const int taps = 10000;

    std::mt19937 rng(99);
    std::uniform_real_distribution<float> dist(-1.0f, 1.0f);

    std::vector<float> ir((size_t)taps);
    for (float &v : ir) v = dist(rng) * 0.01f;
    std::vector<float> in(12000);
    for (float &v : in) v = dist(rng);

    const std::vector<float> expected = referenceConvolve(ir, in);
    const std::vector<float> actual = runFilter(ir, in);

    double peak = 0.0;
    for (float v : expected) peak = std::max(peak, (double)std::abs(v));
    const double tolerance = std::max(1E-5, peak * 1E-3);

    for (size_t i = 0; i < expected.size(); ++i) {
        EXPECT_NEAR(actual[i], expected[i], tolerance) << "at sample " << i;
    }
}

TEST(ConvolutionFilterTests, UninitializedFilterIsSafe) {
    // Upstream's ConvolutionFilter::f() writes through a null m_shiftRegister
    // when initialize() was never called -- the documented root cause of two
    // excluded SynthesizerTests segfaults. A plugin must never crash the host,
    // so an unconfigured filter has to be silent, not fatal.
    ConvolutionFilter filter;
    EXPECT_EQ(filter.getSampleCount(), 0);
    EXPECT_FLOAT_EQ(filter.f(1.0f), 0.0f);
    EXPECT_FLOAT_EQ(filter.f(-1.0f), 0.0f);
}

TEST(ConvolutionFilterTests, ZeroTapFilterIsSafe) {
    // initializeImpulseResponse() computes min(10000, clippedLength), which is
    // 0 for an all-quiet IR file. The old modulo-by-sampleCount was undefined
    // behavior in that case.
    ConvolutionFilter filter;
    filter.initialize(0);
    EXPECT_FLOAT_EQ(filter.f(1.0f), 0.0f);
    filter.destroy();
}
