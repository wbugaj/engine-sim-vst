#include <gtest/gtest.h>

#include "../tools/headless/wav_io.h"

#include <cstdio>

TEST(WavIoTests, RoundtripMonoPcm16) {
    const int16_t samples[] = { 0, 1000, -1000, 32767, -32768, 42 };
    const std::string path = "wav_io_roundtrip_test.wav";

    ASSERT_TRUE(headless::writeWavPcm16Mono(path, samples, 6, 44100));

    headless::WavData data;
    ASSERT_TRUE(headless::readWavPcm16(path, &data));
    EXPECT_EQ(data.sampleRate, 44100);
    EXPECT_EQ(data.channelCount, 1);
    ASSERT_EQ(data.samples.size(), 6u);
    for (int i = 0; i < 6; ++i) {
        EXPECT_EQ(data.samples[i], samples[i]);
    }

    std::remove(path.c_str());
}

TEST(WavIoTests, RejectsMissingFile) {
    headless::WavData data;
    EXPECT_FALSE(headless::readWavPcm16("does_not_exist.wav", &data));
}

TEST(WavIoTests, RejectsGarbage) {
    const std::string path = "wav_io_garbage_test.wav";
    FILE *f = fopen(path.c_str(), "wb");
    fwrite("this is not a wav file at all...", 1, 32, f);
    fclose(f);

    headless::WavData data;
    EXPECT_FALSE(headless::readWavPcm16(path, &data));
    std::remove(path.c_str());
}

// Real impulse-response file from the repo (ctest runs in build/, so ../es/...).
TEST(WavIoTests, ReadsRepoImpulseResponse) {
    headless::WavData data;
    if (!headless::readWavPcm16("../es/sound-library/smooth/smooth_39.wav", &data)) {
        GTEST_SKIP() << "IR file not found relative to test CWD";
    }
    EXPECT_GT(data.sampleRate, 0);
    EXPECT_GE(data.channelCount, 1);
    EXPECT_GT(data.samples.size(), 0u);
}
