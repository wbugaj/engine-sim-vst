#include "../../include/engine.h"
#include "../../include/simulator.h"
#include "../../include/units.h"
#include "../../scripting/include/compiler.h"

#include "rev_controller.h"
#include "wav_io.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace {

constexpr double FrameDt = 1.0 / 60.0;
constexpr int AudioSampleRate = 44100;

void applyControls(
    Simulator *simulator,
    Engine *engine,
    const headless::RevController &controller)
{
    simulator->m_starterMotor.m_enabled = controller.starterEnabled();
    engine->getIgnitionModule()->m_enabled = controller.ignitionEnabled();
    engine->setSpeedControl(controller.throttle());

    const bool dynoActive =
        controller.state() == headless::RevController::State::Playing
        || controller.state() == headless::RevController::State::Idle;
    simulator->m_dyno.m_enabled = dynoActive;
    simulator->m_dyno.m_hold = dynoActive;
    simulator->m_dyno.m_rotationSpeed = units::rpm(controller.targetRpm());
}

// Runs simulation frames until `output` holds at least `sampleTarget` samples.
void renderUntil(
    Simulator *simulator,
    Engine *engine,
    headless::RevController &controller,
    size_t sampleTarget,
    std::vector<int16_t> *output)
{
    std::vector<int16_t> buffer(8192);

    while (output->size() < sampleTarget) {
        controller.update(engine->getRpm(), FrameDt);
        applyControls(simulator, engine, controller);

        simulator->startFrame(FrameDt);
        while (simulator->simulateStep()) {
            // run all physics steps for this frame
        }
        simulator->endFrame();                      // flushes input block
        simulator->synthesizer().renderAudio();     // single-threaded DSP pass

        const int available =
            (int)simulator->synthesizer().m_audioBuffer.size();
        const int read = simulator->readAudioOutput(
            std::min(available, (int)buffer.size()), buffer.data());
        output->insert(output->end(), buffer.begin(), buffer.begin() + read);
    }
}

} /* anonymous namespace */

int main(int argc, char **argv) {
    if (argc != 4) {
        std::fprintf(stderr,
            "usage: %s <script.mr> <notes e.g. 45:1.0,52:0.5,-:0.5> <out.wav>\n"
            "note: run from the repository root so es/ and assets/ resolve\n",
            argv[0]);
        return 1;
    }

    std::vector<headless::NoteEvent> events;
    if (!headless::parseNoteSequence(argv[2], &events)) {
        std::fprintf(stderr, "error: could not parse note sequence '%s'\n", argv[2]);
        return 1;
    }

    es_script::Compiler compiler;
    compiler.initialize();
    if (!compiler.compile(argv[1])) {
        std::fprintf(stderr, "error: script compilation failed (see error_log.log)\n");
        return 1;
    }

    es_script::Compiler::Output scriptOutput = compiler.execute();
    Engine *engine = scriptOutput.engine;
    if (engine == nullptr || scriptOutput.vehicle == nullptr
        || scriptOutput.transmission == nullptr)
    {
        std::fprintf(stderr, "error: script did not produce engine/vehicle/transmission\n");
        return 1;
    }

    Simulator *simulator =
        engine->createSimulator(scriptOutput.vehicle, scriptOutput.transmission);
    simulator->setSimulationFrequency((int)engine->getSimulationFrequency());

    Synthesizer::AudioParameters audioParams =
        simulator->synthesizer().getAudioParameters();
    audioParams.inputSampleNoise = (float)engine->getInitialJitter();
    audioParams.airNoise = (float)engine->getInitialNoise();
    audioParams.dF_F_mix = (float)engine->getInitialHighFrequencyGain();
    simulator->synthesizer().setAudioParameters(audioParams);

    for (int i = 0; i < engine->getExhaustSystemCount(); ++i) {
        ImpulseResponse *response =
            engine->getExhaustSystem(i)->getImpulseResponse();
        headless::WavData ir;
        if (!headless::readWavPcm16(response->getFilename(), &ir)) {
            std::fprintf(stderr, "warning: could not load impulse response '%s',"
                " using identity impulse response for channel %d\n",
                response->getFilename().c_str(), i);
            // An uninitialized ConvolutionFilter null-writes in
            // ConvolutionFilter::f() (this exact crash is why two upstream
            // SynthesizerTests segfault). Never leave a channel's filter
            // uninitialized -- fall back to an identity impulse response.
            const int16_t identity[1] = { 32767 };
            simulator->synthesizer().initializeImpulseResponse(
                identity, 1, (float)response->getVolume(), i);
            continue;
        }
        std::vector<int16_t> irChannel;
        if (!headless::extractChannel(ir, 0, &irChannel)) {
            std::fprintf(stderr, "warning: impulse response '%s' has no usable"
                " channel, using identity for channel %d\n",
                response->getFilename().c_str(), i);
            const int16_t identity[1] = { 32767 };
            simulator->synthesizer().initializeImpulseResponse(
                identity, 1, (float)response->getVolume(), i);
            continue;
        }
        if (ir.channelCount > 1) {
            std::fprintf(stderr, "note: impulse response '%s' has %d channels;"
                " using channel 0\n",
                response->getFilename().c_str(), ir.channelCount);
        }
        simulator->synthesizer().initializeImpulseResponse(
            irChannel.data(), (unsigned int)irChannel.size(),
            (float)response->getVolume(), i);
    }

    headless::RevController::Config config;
    config.cylinderCount = engine->getCylinderCount();
    config.revLimitRpm =
        units::toRpm(engine->getIgnitionModule()->getRevLimit());
    config.idleRpm = 1000.0;
    config.crankingExitRpm = 400.0;
    config.maxCrankTime = 3.0;

    headless::RevController controller;
    controller.initialize(config);

    std::printf("engine: %s | cylinders: %d | rev limit: %.0f rpm | highest note: %d\n",
        engine->getName().c_str(), config.cylinderCount, config.revLimitRpm,
        controller.highestPlayableNote());

    std::vector<int16_t> rendered;

    // Warm-up: crank with the first real note held until the engine is running.
    int firstNote = -1;
    for (const headless::NoteEvent &event : events) {
        if (event.note >= 0) { firstNote = event.note; break; }
    }
    if (firstNote >= 0) {
        controller.noteOn(firstNote);
        const size_t warmupLimit = rendered.size() + (size_t)(5.0 * AudioSampleRate);
        while (controller.state() != headless::RevController::State::Playing
            && rendered.size() < warmupLimit)
        {
            renderUntil(simulator, engine, controller,
                rendered.size() + AudioSampleRate / 60, &rendered);
        }
        controller.noteOff(firstNote);
    }

    // Timeline.
    for (const headless::NoteEvent &event : events) {
        if (event.note >= 0) controller.noteOn(event.note);

        const size_t target =
            rendered.size() + (size_t)(event.duration * AudioSampleRate);
        renderUntil(simulator, engine, controller, target, &rendered);

        if (event.note >= 0) {
            const double target_rpm = controller.targetRpm();
            const double achieved = engine->getRpm();
            const double errorPct =
                100.0 * std::abs(achieved - target_rpm) / target_rpm;
            std::printf("note %3d -> target %7.1f rpm | achieved %7.1f rpm | error %5.2f%%%s\n",
                event.note, target_rpm, achieved, errorPct,
                headless::RevController::noteToRpm(
                    event.note, config.cylinderCount) > config.revLimitRpm
                        ? "  [CLAMPED TO REV LIMIT]" : "");
            controller.noteOff(event.note);
        }
    }

    if (!headless::writeWavPcm16Mono(
        argv[3], rendered.data(), rendered.size(), AudioSampleRate))
    {
        std::fprintf(stderr, "error: could not write '%s'\n", argv[3]);
        return 1;
    }

    std::printf("wrote %zu samples (%.2f s) to %s\n",
        rendered.size(), rendered.size() / (double)AudioSampleRate, argv[3]);

    simulator->releaseSimulation();
    // Deliberately not `delete simulator;` here: ~Simulator() asserts that
    // m_system and m_dynoTorqueSamples are null, but releaseSimulation()/
    // destroy() in src/simulator.cpp never clear either field (a pre-existing
    // core bug -- src/ is out of scope for this task). The process exits
    // immediately after this point, so the OS reclaims the memory; running
    // the destructor here would only trip that assertion and abort with a
    // non-zero exit code after the WAV has already been written correctly.
    compiler.destroy();

    return 0;
}
