#include <gtest/gtest.h>

#include "../tools/headless/wav_io.h"

#include <cstdint>
#include <cstdio>
#include <fstream>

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

TEST(WavIoTests, RejectsTruncatedChunk) {
    const std::string path = "wav_io_truncated_chunk_test.wav";
    FILE *f = fopen(path.c_str(), "wb");

    // Write valid RIFF/WAVE header (12 bytes)
    fwrite("RIFF", 1, 4, f);
    const uint8_t size_bytes[4] = { 0x20, 0x00, 0x00, 0x00 }; // size = 32
    fwrite(size_bytes, 1, 4, f);
    fwrite("WAVE", 1, 4, f);

    // Write a chunk header claiming 1000 bytes when only ~4 bytes remain
    fwrite("data", 1, 4, f);
    const uint8_t chunk_size[4] = { 0xE8, 0x03, 0x00, 0x00 }; // chunkSize = 1000
    fwrite(chunk_size, 1, 4, f);

    // File now has 12 + 8 = 20 bytes, but declared chunk size is 1000
    // This triggers the bounds check at wav_io.cpp:198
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

namespace {
    // Builds a WAVE_FORMAT_EXTENSIBLE file by hand: 40-byte fmt chunk whose
    // SubFormat GUID declares PCM. This is what many tools emit for anything
    // above 2 channels or 16 bits, and increasingly for plain stereo too.
    std::vector<uint8_t> makeExtensibleWav(
        const std::vector<int16_t> &samples,
        int channels,
        int sampleRate)
    {
        std::vector<uint8_t> out;
        auto u32 = [&out](uint32_t v) {
            out.push_back((uint8_t)v);         out.push_back((uint8_t)(v >> 8));
            out.push_back((uint8_t)(v >> 16)); out.push_back((uint8_t)(v >> 24));
        };
        auto u16 = [&out](uint16_t v) {
            out.push_back((uint8_t)v); out.push_back((uint8_t)(v >> 8));
        };
        auto tag = [&out](const char *s) {
            for (int i = 0; i < 4; ++i) out.push_back((uint8_t)s[i]);
        };

        const uint32_t dataBytes = (uint32_t)(samples.size() * 2);

        tag("RIFF"); u32(4 + (8 + 40) + (8 + dataBytes)); tag("WAVE");

        tag("fmt "); u32(40);
        u16(0xFFFE);                              // WAVE_FORMAT_EXTENSIBLE
        u16((uint16_t)channels);
        u32((uint32_t)sampleRate);
        u32((uint32_t)(sampleRate * channels * 2));
        u16((uint16_t)(channels * 2));            // block align
        u16(16);                                  // bits per sample
        u16(22);                                  // cbSize
        u16(16);                                  // valid bits per sample
        u32(channels == 1 ? 0x4 : 0x3);           // channel mask
        // SubFormat GUID: KSDATAFORMAT_SUBTYPE_PCM
        u16(0x0001); u16(0x0000); u32(0x00100000);
        const uint8_t rest[8] = { 0x80, 0x00, 0x00, 0xAA,
                                  0x00, 0x38, 0x9B, 0x71 };
        for (uint8_t b : rest) out.push_back(b);

        tag("data"); u32(dataBytes);
        for (int16_t s : samples) u16((uint16_t)s);

        return out;
    }

    std::string writeTempFile(const std::vector<uint8_t> &bytes, const char *name) {
        const std::string path = std::string("/tmp/") + name;
        std::ofstream f(path, std::ios::binary);
        f.write(reinterpret_cast<const char *>(bytes.data()), (std::streamsize)bytes.size());
        f.close();
        return path;
    }
}

TEST(WavIoTests, AcceptsWaveFormatExtensible) {
    const std::vector<int16_t> samples = { 100, -200, 300, -400, 500 };
    const std::string path =
        writeTempFile(makeExtensibleWav(samples, 1, 44100), "es-extensible-mono.wav");

    headless::WavData data;
    ASSERT_TRUE(headless::readWavPcm16(path, &data))
        << "WAVE_FORMAT_EXTENSIBLE with a PCM SubFormat GUID must be accepted";
    EXPECT_EQ(data.sampleRate, 44100);
    EXPECT_EQ(data.channelCount, 1);
    ASSERT_EQ(data.samples.size(), samples.size());
    for (size_t i = 0; i < samples.size(); ++i) {
        EXPECT_EQ(data.samples[i], samples[i]) << "at sample " << i;
    }
}

TEST(WavIoTests, RejectsExtensibleWithNonPcmSubFormat) {
    // Same header but the SubFormat GUID says IEEE float. The reader only
    // understands PCM16, so this must fail rather than reinterpret the bytes.
    std::vector<uint8_t> bytes =
        makeExtensibleWav({ 1, 2, 3, 4 }, 1, 44100);
    // The SubFormat GUID's leading format code sits at fmt-chunk offset 24,
    // which is byte 12 (RIFF) + 8 (chunk header) + 24 = 44.
    bytes[44] = 0x03;  // KSDATAFORMAT_SUBTYPE_IEEE_FLOAT
    const std::string path = writeTempFile(bytes, "es-extensible-float.wav");

    headless::WavData data;
    EXPECT_FALSE(headless::readWavPcm16(path, &data));
}

TEST(WavIoTests, ReadsInterleavedStereoFaithfully) {
    // L R L R L R -- the reader reports what the file contains; it does not
    // silently downmix.
    const std::vector<int16_t> interleaved = { 10, -10, 20, -20, 30, -30 };
    const std::string path =
        writeTempFile(makeExtensibleWav(interleaved, 2, 48000), "es-stereo.wav");

    headless::WavData data;
    ASSERT_TRUE(headless::readWavPcm16(path, &data));
    EXPECT_EQ(data.channelCount, 2);
    EXPECT_EQ(data.sampleRate, 48000);
    ASSERT_EQ(data.samples.size(), interleaved.size());
}

TEST(WavIoTests, ExtractChannelDeinterleaves) {
    headless::WavData data;
    data.sampleRate = 48000;
    data.channelCount = 2;
    data.samples = { 10, -10, 20, -20, 30, -30 };

    std::vector<int16_t> left;
    ASSERT_TRUE(headless::extractChannel(data, 0, &left));
    ASSERT_EQ(left.size(), 3u);
    EXPECT_EQ(left[0], 10);
    EXPECT_EQ(left[1], 20);
    EXPECT_EQ(left[2], 30);

    std::vector<int16_t> right;
    ASSERT_TRUE(headless::extractChannel(data, 1, &right));
    ASSERT_EQ(right.size(), 3u);
    EXPECT_EQ(right[0], -10);
    EXPECT_EQ(right[1], -20);
    EXPECT_EQ(right[2], -30);
}

TEST(WavIoTests, ExtractChannelIsIdentityForMono) {
    headless::WavData data;
    data.sampleRate = 44100;
    data.channelCount = 1;
    data.samples = { 1, 2, 3, 4, 5 };

    std::vector<int16_t> mono;
    ASSERT_TRUE(headless::extractChannel(data, 0, &mono));
    EXPECT_EQ(mono, data.samples);
}

TEST(WavIoTests, ExtractChannelRejectsOutOfRange) {
    headless::WavData data;
    data.sampleRate = 44100;
    data.channelCount = 2;
    data.samples = { 1, 2, 3, 4 };

    std::vector<int16_t> out;
    EXPECT_FALSE(headless::extractChannel(data, 2, &out));
    EXPECT_FALSE(headless::extractChannel(data, -1, &out));
}
