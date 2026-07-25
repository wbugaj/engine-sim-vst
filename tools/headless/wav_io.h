#ifndef ENGINE_SIM_HEADLESS_WAV_IO_H
#define ENGINE_SIM_HEADLESS_WAV_IO_H

#include <cstdint>
#include <string>
#include <vector>

namespace headless {

struct WavData {
    int sampleRate = 0;
    int channelCount = 0;
    std::vector<int16_t> samples; // interleaved if multichannel
};

bool readWavPcm16(const std::string &path, WavData *out);

// Copies one channel out of interleaved WavData::samples. readWavPcm16 returns
// exactly what the file holds -- interleaved -- because a convolution filter
// needs a single channel and silently downmixing would hide a wrong-IR bug.
// Returns false if `channel` is outside [0, in.channelCount).
bool extractChannel(const WavData &in, int channel, std::vector<int16_t> *out);

bool writeWavPcm16Mono(
    const std::string &path,
    const int16_t *samples,
    size_t sampleCount,
    int sampleRate);

} /* namespace headless */

#endif /* ENGINE_SIM_HEADLESS_WAV_IO_H */
