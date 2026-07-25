#ifndef ENGINE_SIM_HEADLESS_SYNTH_TAP_H
#define ENGINE_SIM_HEADLESS_SYNTH_TAP_H

#include <vector>

class Synthesizer;

namespace headless {

// Turns the Synthesizer's variable per-frame yield into exactly-N blocks.
//
// A frame does not produce dt * audioSampleRate samples: writeInput() carries a
// fractional sim-rate-to-audio-rate offset worth +-1 sample, and
// Simulator::startFrame() runs a latency servo that nudges the physics step
// count by +-10%. An audio callback cannot accept that variance, so the surplus
// is buffered here and shortfalls are padded with silence.
//
// Single-threaded by contract: the same thread must drive the simulation and
// call render()/drain(). Allocation happens only in initialize().
class SynthTap {
public:
    void initialize(Synthesizer *synth, int maxBlockSize);

    // Pulls from the synthesizer until at least `samples` are buffered, or the
    // synthesizer runs dry. Never blocks.
    void render(int samples);

    // Copies exactly `samples` into `out`, padding with silence if starved.
    // Returns `samples` always -- the return exists for assertions.
    int drain(float *out, int samples);

    int available() const { return m_count; }
    void reset();

    // Total samples drain() has had to pad with silence because the FIFO ran
    // dry, since initialize() or the last reset(). Diagnostic only: a
    // too-aggressive latency target (see Simulator::setTargetSynthesizerLatency)
    // shows up here as a nonzero, growing count instead of going unnoticed --
    // drain()'s silence padding is otherwise indistinguishable from real
    // audio.
    int starvedSamples() const { return m_starvedSamples; }

private:
    Synthesizer *m_synth = nullptr;
    std::vector<float> m_fifo;      // ring buffer
    std::vector<float> m_scratch;   // renderAudioSync destination
    int m_read = 0;
    int m_count = 0;
    int m_starvedSamples = 0;
};

} /* namespace headless */

#endif /* ENGINE_SIM_HEADLESS_SYNTH_TAP_H */
