#include "EngineVoice.h"

#include "../../include/units.h"
#include "../../tools/headless/wav_io.h"

#include <algorithm>
#include <vector>

EngineVoice::EngineVoice() = default;

EngineVoice::~EngineVoice() {
    if (m_simulator != nullptr) {
        // Safe to delete because Task 9 made destroy() chain to
        // Simulator::destroy() and free m_dynoTorqueSamples. Before that fix
        // this aborted on an assert, which is why Phase 1's CLI leaked its
        // simulator on purpose. A plugin reloads patches all session, so the
        // leak was not survivable here.
        m_simulator->releaseSimulation();
        delete m_simulator;
        m_simulator = nullptr;
    }

    // Engine/Vehicle/Transmission are plain `new`-allocated by the scripting
    // actions and never freed by the simulator -- PistonEngineSimulator::
    // destroy() explicitly disclaims ownership, only nulling its pointers.
    // Mirrors EngineSimApplication::loadEngine()'s teardown sequence
    // (src/engine_sim_application.cpp): simulator first, then vehicle and
    // transmission, then engine->destroy() before deleting the engine itself.
    // Each is independently null-checked because load() can fail (and return
    // false) after only some of these were assigned.
    delete m_vehicle;
    m_vehicle = nullptr;

    delete m_transmission;
    m_transmission = nullptr;

    if (m_engine != nullptr) {
        m_engine->destroy();
        delete m_engine;
        m_engine = nullptr;
    }

    if (m_compiler != nullptr) {
        const std::lock_guard<std::mutex> lock(es_script::Compiler::compileMutex());
        m_compiler->destroy();
        m_compiler.reset();
        es_script::Compiler::resetOutput();
    }
}

bool EngineVoice::load(
    const juce::File &script,
    const juce::File &assetRoot,
    double sampleRate,
    int maxBlockSize,
    juce::String *error)
{
    // The Output singleton is process-wide and destroy() does not clear it, so a
    // stale engine pointer from a previous load would look like success here.
    es_script::Compiler::resetOutput();

    m_compiler = std::make_unique<es_script::Compiler>();
    m_compiler->setAssetRoot(assetRoot.getFullPathName().toStdString());
    m_compiler->setErrorLogPath(
        juce::File::getSpecialLocation(juce::File::tempDirectory)
            .getChildFile("engine-sim-vst-script-errors.log")
            .getFullPathName().toStdString());
    m_compiler->initialize();

    if (!m_compiler->compile(script.getFullPathName().toStdString())) {
        *error = "Script compilation failed: " + script.getFileName();
        return false;
    }

    es_script::Compiler::Output out = m_compiler->execute();

    // Take ownership of whatever came back -- even if incomplete -- before
    // checking it. out.engine can be non-null while out.vehicle or
    // out.transmission is null; returning false without storing a non-null
    // engine anywhere would leak it, since nothing else owns it. With the
    // assignment unconditional, the destructor tears down whichever of
    // these ended up non-null.
    m_engine = out.engine;
    m_vehicle = out.vehicle;
    m_transmission = out.transmission;

    if (m_engine == nullptr || m_vehicle == nullptr || m_transmission == nullptr) {
        *error = "Script produced no engine: " + script.getFileName();
        return false;
    }

    // The two-argument createSimulator() loads the simulation (and, with it,
    // builds the Synthesizer) internally, before a caller ever gets a chance
    // to set the audio rate -- there is no seam to intervene. This
    // four-argument overload applies sampleRate/(int)sampleRate before
    // loadSimulation() runs, which is the only place they can still matter.
    m_simulator = m_engine->createSimulator(
        m_vehicle, m_transmission, sampleRate, (int)sampleRate);

    m_baseSimulationFrequency = (int)m_engine->getSimulationFrequency();
    m_simulator->setSimulationFrequency(m_baseSimulationFrequency);

    // The 0.1 s default is a desktop-app value tuned for ~16 ms render frames.
    // Here SynthTap's FIFO absorbs the servo's +-10% jitter, so the input ring
    // only needs a couple of blocks of slack -- otherwise the servo parks ~100 ms
    // of audio in the ring and every note is late by that much.
    m_simulator->setTargetSynthesizerLatency(
        std::max(512.0, 2.0 * maxBlockSize) / sampleRate);

    Synthesizer::AudioParameters audioParams =
        m_simulator->synthesizer().getAudioParameters();
    audioParams.inputSampleNoise = (float)m_engine->getInitialJitter();
    audioParams.airNoise = (float)m_engine->getInitialNoise();
    audioParams.dF_F_mix = (float)m_engine->getInitialHighFrequencyGain();
    m_simulator->synthesizer().setAudioParameters(audioParams);

    for (int i = 0; i < m_engine->getExhaustSystemCount(); ++i) {
        ImpulseResponse *response =
            m_engine->getExhaustSystem(i)->getImpulseResponse();

        headless::WavData ir;
        std::vector<int16_t> channel;
        const bool ok =
            headless::readWavPcm16(response->getFilename(), &ir)
            && headless::extractChannel(ir, 0, &channel)
            && !channel.empty();

        if (!ok) {
            // An uninitialized ConvolutionFilter used to null-write; Task 2 made
            // that safe, but a silent channel is still wrong, so fall back to an
            // identity response rather than no response.
            const int16_t identity[1] = { 32767 };
            m_simulator->synthesizer().initializeImpulseResponse(
                identity, 1, (float)response->getVolume(), i);
            continue;
        }

        m_simulator->synthesizer().initializeImpulseResponse(
            channel.data(), (unsigned int)channel.size(),
            (float)response->getVolume(), i);
    }

    headless::RevController::Config config;
    config.cylinderCount = m_engine->getCylinderCount();
    config.revLimitRpm =
        units::toRpm(m_engine->getIgnitionModule()->getRevLimit());
    config.idleRpm = 1000.0;
    config.crankingExitRpm = 400.0;
    config.maxCrankTime = 3.0;
    config.alwaysRunning = true;   // engine idles before the first note
    config.glideSeconds = 0.0;
    m_controller.initialize(config);

    m_revLimitRpm = config.revLimitRpm;
    m_cylinderCount = config.cylinderCount;

    m_tap.initialize(&m_simulator->synthesizer(), maxBlockSize);

    return true;
}

void EngineVoice::crankToIdle(double seconds, const std::function<bool()> &shouldAbort) {
    if (m_simulator == nullptr || m_engine == nullptr) return;

    const double frameDt = 1.0 / 60.0;
    const int frames = (int)(seconds / frameDt);

    for (int i = 0; i < frames; ++i) {
        if (shouldAbort()) return;

        m_controller.update(m_engine->getRpm(), frameDt);

        m_simulator->m_starterMotor.m_enabled = m_controller.starterEnabled();
        m_engine->getIgnitionModule()->m_enabled = m_controller.ignitionEnabled();
        m_engine->setSpeedControl(m_controller.throttle());

        const bool dynoActive =
            m_controller.state() == headless::RevController::State::Playing
            || m_controller.state() == headless::RevController::State::Idle;
        m_simulator->m_dyno.m_enabled = dynoActive;
        m_simulator->m_dyno.m_hold = dynoActive;
        m_simulator->m_dyno.m_rotationSpeed =
            units::rpm(m_controller.glidedRpm());

        m_simulator->startFrame(frameDt);
        while (m_simulator->simulateStep()) { /* run the frame */ }
        m_simulator->endFrame();

        // Render and discard: this fills the DSP filter state so the first real
        // block is not a burst of transients, and keeps the input ring from
        // overflowing during the crank.
        m_tap.render(2048);
        m_tap.reset();
    }
}
