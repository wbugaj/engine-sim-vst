#include "wav_io.h"

#include <cstring>
#include <fstream>
#include <iterator>

namespace headless {

namespace {
    uint32_t readU32(const uint8_t *p) {
        return p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t(p[3]) << 24);
    }

    uint16_t readU16(const uint8_t *p) {
        return uint16_t(p[0] | (p[1] << 8));
    }

    void writeU32(std::ofstream &f, uint32_t v) {
        const uint8_t b[4] = {
            uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24) };
        f.write(reinterpret_cast<const char *>(b), 4);
    }

    void writeU16(std::ofstream &f, uint16_t v) {
        const uint8_t b[2] = { uint8_t(v), uint8_t(v >> 8) };
        f.write(reinterpret_cast<const char *>(b), 2);
    }
}

bool readWavPcm16(const std::string &path, WavData *out) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;

    std::vector<uint8_t> bytes(
        (std::istreambuf_iterator<char>(file)),
        std::istreambuf_iterator<char>());
    if (bytes.size() < 12) return false;
    if (std::memcmp(bytes.data(), "RIFF", 4) != 0) return false;
    if (std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) return false;

    bool haveFormat = false;
    uint16_t formatTag = 0, channels = 0, bitsPerSample = 0;
    uint32_t sampleRate = 0;

    size_t offset = 12;
    while (offset + 8 <= bytes.size()) {
        const uint32_t chunkSize = readU32(bytes.data() + offset + 4);
        if (offset + 8 + chunkSize > bytes.size()) return false;
        const uint8_t *chunk = bytes.data() + offset + 8;

        if (std::memcmp(bytes.data() + offset, "fmt ", 4) == 0 && chunkSize >= 16) {
            formatTag = readU16(chunk);
            channels = readU16(chunk + 2);
            sampleRate = readU32(chunk + 4);
            bitsPerSample = readU16(chunk + 14);
            haveFormat = true;

            // WAVE_FORMAT_EXTENSIBLE (0xFFFE) wraps the real format code in a
            // SubFormat GUID at fmt-chunk offset 24, whose first two bytes are
            // the format code proper. Many tools emit this even for plain
            // 16-bit stereo, and rejecting it meant IRs silently fell back to
            // an identity response -- losing the exhaust character entirely.
            if (formatTag == 0xFFFE) {
                if (chunkSize < 40) return false;
                const uint16_t cbSize = readU16(chunk + 16);
                if (cbSize < 22) return false;
                formatTag = readU16(chunk + 24);
            }
        }
        else if (std::memcmp(bytes.data() + offset, "data", 4) == 0) {
            if (!haveFormat || formatTag != 1 /* PCM */
                || bitsPerSample != 16 || channels == 0)
            {
                return false;
            }

            out->sampleRate = (int)sampleRate;
            out->channelCount = (int)channels;
            out->samples.resize(chunkSize / 2);
            std::memcpy(out->samples.data(), chunk, out->samples.size() * 2);
            return true;
        }

        offset += 8 + chunkSize + (chunkSize & 1); // chunks are word-aligned
    }

    return false;
}

bool writeWavPcm16Mono(
    const std::string &path,
    const int16_t *samples,
    size_t sampleCount,
    int sampleRate)
{
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;

    const uint32_t dataBytes = uint32_t(sampleCount * 2);
    const uint32_t byteRate = uint32_t(sampleRate) * 2;

    f.write("RIFF", 4);
    writeU32(f, 36 + dataBytes);
    f.write("WAVE", 4);

    f.write("fmt ", 4);
    writeU32(f, 16);
    writeU16(f, 1);          // PCM
    writeU16(f, 1);          // mono
    writeU32(f, uint32_t(sampleRate));
    writeU32(f, byteRate);
    writeU16(f, 2);          // block align
    writeU16(f, 16);         // bits per sample

    f.write("data", 4);
    writeU32(f, dataBytes);
    f.write(reinterpret_cast<const char *>(samples), dataBytes);

    return f.good();
}

bool extractChannel(const WavData &in, int channel, std::vector<int16_t> *out) {
    if (channel < 0 || channel >= in.channelCount || in.channelCount <= 0) {
        return false;
    }

    out->clear();
    out->reserve(in.samples.size() / (size_t)in.channelCount);
    for (size_t i = (size_t)channel; i < in.samples.size();
         i += (size_t)in.channelCount)
    {
        out->push_back(in.samples[i]);
    }

    return true;
}

} /* namespace headless */
