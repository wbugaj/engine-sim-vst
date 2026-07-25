#include "synth_tap.h"

#include "../../include/synthesizer.h"

#include <algorithm>
#include <cstring>

namespace headless {

void SynthTap::initialize(Synthesizer *synth, int maxBlockSize) {
    m_synth = synth;

    // Four blocks of slack: one for the block being served, plus headroom for
    // the latency servo's overshoot, which can hand back ~10% extra per frame.
    const int capacity = std::max(1024, maxBlockSize * 4);
    m_fifo.assign((size_t)capacity, 0.0f);
    m_scratch.assign((size_t)capacity, 0.0f);
    m_read = 0;
    m_count = 0;
    m_starvedSamples = 0;
}

void SynthTap::render(int samples) {
    if (m_synth == nullptr) return;

    const int capacity = (int)m_fifo.size();

    while (m_count < samples) {
        const int room = capacity - m_count;
        if (room <= 0) break;

        const int rendered =
            m_synth->renderAudioSync(std::min(room, (int)m_scratch.size()),
                                     m_scratch.data());
        if (rendered <= 0) break;  // dry -- drain() pads the rest

        int writeIndex = m_read + m_count;
        if (writeIndex >= capacity) writeIndex -= capacity;

        const int firstChunk = std::min(rendered, capacity - writeIndex);
        std::memcpy(m_fifo.data() + writeIndex, m_scratch.data(),
                    sizeof(float) * (size_t)firstChunk);
        if (rendered > firstChunk) {
            std::memcpy(m_fifo.data(), m_scratch.data() + firstChunk,
                        sizeof(float) * (size_t)(rendered - firstChunk));
        }

        m_count += rendered;
    }
}

int SynthTap::drain(float *out, int samples) {
    const int capacity = (int)m_fifo.size();
    const int fromFifo = std::min(samples, m_count);

    if (fromFifo > 0) {
        const int firstChunk = std::min(fromFifo, capacity - m_read);
        std::memcpy(out, m_fifo.data() + m_read,
                    sizeof(float) * (size_t)firstChunk);
        if (fromFifo > firstChunk) {
            std::memcpy(out + firstChunk, m_fifo.data(),
                        sizeof(float) * (size_t)(fromFifo - firstChunk));
        }

        m_read += fromFifo;
        if (m_read >= capacity) m_read -= capacity;
        m_count -= fromFifo;
    }

    if (fromFifo < samples) {
        std::memset(out + fromFifo, 0,
                    sizeof(float) * (size_t)(samples - fromFifo));
        m_starvedSamples += (samples - fromFifo);
    }

    return samples;
}

void SynthTap::reset() {
    std::fill(m_fifo.begin(), m_fifo.end(), 0.0f);
    m_read = 0;
    m_count = 0;
    m_starvedSamples = 0;
}

} /* namespace headless */
