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

bool writeWavPcm16Mono(
    const std::string &path,
    const int16_t *samples,
    size_t sampleCount,
    int sampleRate);

} /* namespace headless */

#endif /* ENGINE_SIM_HEADLESS_WAV_IO_H */
