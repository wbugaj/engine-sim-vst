#ifndef ATG_ENGINE_SIM_SIMULATOR_H
#define ATG_ENGINE_SIM_SIMULATOR_H

#include "engine.h"
#include "transmission.h"
#include "vehicle.h"
#include "synthesizer.h"
#include "dynamometer.h"
#include "starter_motor.h"
#include "derivative_filter.h"
#include "vehicle_drag_constraint.h"
#include "delay_filter.h"
#include "engine.h"

#include <cassert>
#include <chrono>

class Simulator {
public:
    enum class SystemType {
        NsvOptimized,
        Generic
    };

    struct Parameters {
        SystemType systemType = SystemType::NsvOptimized;
    };

    static constexpr int DynoTorqueSamples = 512;

public:
    Simulator();
    virtual ~Simulator();

    virtual void initialize(const Parameters &params);
    void loadSimulation(Engine *engine, Vehicle *vehicle, Transmission *transmission);
    void releaseSimulation();

    virtual void startFrame(double dt);
    bool simulateStep();
    virtual double getTotalExhaustFlow() const;
    int readAudioOutput(int samples, int16_t *target);
    virtual void endFrame();
    virtual void destroy();

    void startAudioRenderingThread();
    void endAudioRenderingThread();

    int getFrameIterationCount() const { return m_steps; }

    Synthesizer &synthesizer() { return m_synthesizer; }

    Engine *getEngine() const { return m_engine; }
    Transmission *getTransmission() const { return m_transmission; }
    Vehicle *getVehicle() const { return m_vehicle; }
    atg_scs::RigidBodySystem *getSystem() { return m_system; }

    void setSimulationFrequency(int frequency) { m_simulationFrequency = frequency; }
    int getSimulationFrequency() const { return m_simulationFrequency; }

    // Audio output rate handed to the Synthesizer. Defaults to 44100 so the
    // CLI and the desktop app are unaffected. A plugin sets this to the host's
    // rate. MUST be set before loadSimulation(), which is what invokes
    // initializeSynthesizer() on the derived PistonEngineSimulator --
    // Engine::createSimulator()'s four-argument overload is the only
    // correctly-ordered entry point; call setters through it, not directly
    // around the two-argument overload. The assert below is what makes a
    // reordering mistake here loud (in a Debug build) instead of a silent,
    // permanent 44100 -- see synthesizerInitialized().
    void setAudioSampleRate(double sampleRate) {
        assert(!m_synthesizerInitialized &&
            "setAudioSampleRate() called after the Synthesizer was already "
            "built; it must precede loadSimulation() / "
            "Engine::createSimulator(...4-arg)");
        m_audioSampleRate = sampleRate;
    }
    double getAudioSampleRate() const { return m_audioSampleRate; }

    // Internal buffering capacity in samples for the synthesizer. Defaults to
    // 44100. IMPORTANT: this is NOT the host's per-callback block size; it is
    // the internal ring buffer capacity. renderAudio() targets ~2000 samples,
    // so this must stay well above that floor to avoid aliasing. MUST be set
    // before loadSimulation(), which invokes initializeSynthesizer() on the
    // derived PistonEngineSimulator. See setAudioSampleRate() above.
    void setAudioBufferSize(int samples) {
        assert(!m_synthesizerInitialized &&
            "setAudioBufferSize() called after the Synthesizer was already "
            "built; it must precede loadSimulation() / "
            "Engine::createSimulator(...4-arg)");
        m_audioBufferSize = samples;
    }
    int getAudioBufferSize() const { return m_audioBufferSize; }

    // True once initializeSynthesizer() has built the Synthesizer from the
    // rate/buffer settings above. A prior review flagged the ordering risk
    // above as worth closing permanently; this is that seam -- it makes the
    // mistake assertable (via the setters) and, independent of assertions,
    // queryable/testable from outside the class without a loaded engine.
    bool synthesizerInitialized() const { return m_synthesizerInitialized; }

    double getTimestep() const { return 1.0 / m_simulationFrequency; }

    void setTargetSynthesizerLatency(double latency) { m_targetSynthesizerLatency = latency; }
    double getTargetSynthesizerLatency() const { return m_targetSynthesizerLatency; }
    double getSynthesizerInputLatency() const { return m_synthesizer.getLatency(); }
    double getSynthesizerInputLatencyTarget() const;

    void setSimulationSpeed(double simSpeed) { m_simulationSpeed = simSpeed; }
    double getSimulationSpeed() const { return m_simulationSpeed; }
    int getCurrentIteration() const { return m_currentIteration; }
    double getAverageProcessingTime() const { return m_physicsProcessingTime; }

    int simulationSteps() const { return m_steps; }

    virtual double getFilteredDynoTorque() const;
    virtual double getDynoPower() const;
    virtual double getAverageOutputSignal() const;

    double filteredEngineSpeed() const { return m_filteredEngineSpeed; }

    Dynamometer m_dyno;
    StarterMotor m_starterMotor;

protected:
    void initializeSynthesizer();

    // Builds the Synthesizer parameters from the configured rates. Split out of
    // initializeSynthesizer() so the rate wiring is unit-testable without a
    // loaded engine -- otherwise nothing catches a regression to hardcoded
    // 44100, since the default path renders identically either way.
    Synthesizer::Parameters buildSynthesizerParameters(int inputChannelCount) const;

    virtual void simulateStep_();
    virtual void writeToSynthesizer() = 0;

    atg_scs::RigidBodySystem *m_system;

private:
    void updateFilteredEngineSpeed(double dt);

private:
    atg_scs::RigidBody m_vehicleMass;
    VehicleDragConstraint m_vehicleDrag;

    Synthesizer m_synthesizer;

    std::chrono::steady_clock::time_point m_simulationStart;
    std::chrono::steady_clock::time_point m_simulationEnd;
    int m_currentIteration;

    Engine *m_engine;
    Transmission *m_transmission;
    Vehicle *m_vehicle;

    double m_physicsProcessingTime;

    int m_simulationFrequency;

    double m_audioSampleRate;
    int m_audioBufferSize;
    bool m_synthesizerInitialized;

    double m_targetSynthesizerLatency;
    double m_simulationSpeed;

    double *m_dynoTorqueSamples;
    int m_lastDynoTorqueSample;

    double m_filteredEngineSpeed;

    int m_steps;
};

#endif /* ATG_ENGINE_SIM_SIMULATOR_H */
