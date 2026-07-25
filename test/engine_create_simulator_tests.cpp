#include <gtest/gtest.h>

#include "../include/engine.h"
#include "../include/simulator.h"
#include "../include/transmission.h"
#include "../include/vehicle.h"
#include "../scripting/include/compiler.h"

#include <cstdlib>
#include <fstream>
#include <mutex>
#include <string>

// Regression coverage for Engine::createSimulator()'s four-argument overload.
//
// Engine::createSimulator(vehicle, transmission) calls
// PistonEngineSimulator::loadSimulation() internally, which ends by calling
// initializeSynthesizer() -- there is no seam between construction and that
// call for a caller to apply a host audio rate. A plugin that called
// setAudioSampleRate()/setAudioBufferSize() *after* the two-argument
// createSimulator() returned (as EngineVoice::load() originally did) was
// silently building its entire DSP chain -- filter cutoffs, resampler,
// buffers -- at the Simulator default of 44100, regardless of what rate it
// requested. getAudioSampleRate() would report the requested rate; the
// Synthesizer would not reflect it. No crash, no test failure under the
// existing synthesizer_float_tests.cpp coverage, because those tests only
// exercise Simulator::buildSynthesizerParameters() in isolation (via
// TestSimulator), never the actual Engine::createSimulator() call sequence
// where the bug lives.
//
// This needs a real, script-compiled Engine/Vehicle/Transmission -- the bug
// is specifically about the order Engine::createSimulator() does its work
// in, not about the parameter-building helper already covered elsewhere.
namespace {

// assets/engines/*.mr files (e.g. the Ferrari F136 V8 used below) only
// *define* `public node main`; they are never invoked at file scope, unlike
// assets/main.mr, which does `import "engines/.../some_engine.mr"` then
// calls `main()`. Compiling one of these files directly (confirmed with
// engine-sim-cli) compiles cleanly but produces no engine, because `main` is
// declared and never instantiated. This wrapper reproduces the shape of
// assets/main.mr, minus the choice of engine, so the fixture actually runs.
//
// It resolves "themes/default.mr" and "engines/..." via symlinks into a temp
// directory rather than writing into the real assets/ tree, because piranha
// tries a path relative to the *importing file's own directory* before it
// ever consults setAssetRoot()'s search paths (see
// ScriptCompilerTests.AssetRootResolvesImportsWithoutRelyingOnCwd in
// script_compiler_tests.cpp) -- exactly how assets/main.mr itself resolves
// those two imports.
std::string writeFixtureWrapper() {
    const std::string dir = "/tmp/es-create-simulator-test-fixture";
    const std::string repoRoot = ENGINE_SIM_REPO_ROOT;

    std::system(("rm -rf " + dir).c_str());
    std::system(("mkdir -p " + dir).c_str());
    std::system(("ln -s " + repoRoot + "/assets/engines " + dir + "/engines").c_str());
    std::system(("ln -s " + repoRoot + "/assets/themes " + dir + "/themes").c_str());

    const std::string wrapperPath = dir + "/wrapper.mr";
    std::ofstream wrapper(wrapperPath);
    wrapper
        << "import \"engine_sim.mr\"\n"
        << "import \"themes/default.mr\"\n"
        << "import \"engines/atg-video-2/08_ferrari_f136_v8.mr\"\n"
        << "\n"
        << "use_default_theme()\n"
        << "main()\n";
    wrapper.close();

    return wrapperPath;
}

void removeFixtureWrapper() {
    std::system("rm -rf /tmp/es-create-simulator-test-fixture");
}

// Compiles the fixture and returns its Output. Caller must hold
// compileMutex() for the lifetime of `compiler` and must dispose of
// out.engine/out.vehicle/out.transmission (see disposeOutput()).
es_script::Compiler::Output compileFixture(es_script::Compiler *compiler) {
    const std::string wrapperPath = writeFixtureWrapper();

    compiler->setAssetRoot(ENGINE_SIM_REPO_ROOT);
    compiler->initialize();

    if (!compiler->compile(wrapperPath)) {
        removeFixtureWrapper();
        return es_script::Compiler::Output();
    }

    es_script::Compiler::Output out = compiler->execute();
    removeFixtureWrapper();
    return out;
}

// Mirrors EngineSimApplication::loadEngine()'s teardown sequence
// (src/engine_sim_application.cpp) / EngineVoice::~EngineVoice()
// (plugin/source/EngineVoice.cpp): simulator first, then vehicle and
// transmission, then engine->destroy() before deleting the engine itself.
void disposeOutput(Simulator *simulator, es_script::Compiler::Output *out) {
    if (simulator != nullptr) {
        simulator->releaseSimulation();
        delete simulator;
    }

    delete out->vehicle;
    delete out->transmission;

    if (out->engine != nullptr) {
        out->engine->destroy();
        delete out->engine;
    }
}

} // namespace

TEST(EngineCreateSimulatorTests,
     FourArgumentOverloadAppliesHostRateBeforeSynthesizerBuilds)
{
    const std::lock_guard<std::mutex> lock(es_script::Compiler::compileMutex());

    es_script::Compiler compiler;
    es_script::Compiler::Output out = compileFixture(&compiler);
    ASSERT_NE(out.engine, nullptr) << "fixture script failed to compile";
    ASSERT_NE(out.vehicle, nullptr);
    ASSERT_NE(out.transmission, nullptr);

    // The regression under test: the four-argument overload must apply the
    // rate/buffer size BEFORE loadSimulation() builds the Synthesizer, not
    // after. (Verified this fails when the fix is reverted -- see the task
    // report; the setters were temporarily moved to run after
    // loadSimulation() inside createSimulator(), which reproduced exactly
    // the EXPECT_FLOAT_EQ failure below, then reverted.)
    Simulator *simulator = out.engine->createSimulator(
        out.vehicle, out.transmission, 48000.0, 96000);

    ASSERT_TRUE(simulator->synthesizerInitialized());
    EXPECT_FLOAT_EQ(simulator->synthesizer().m_audioSampleRate, 48000.0f)
        << "Synthesizer was built with the wrong rate -- setAudioSampleRate() "
           "did not reach it before loadSimulation() ran";
    EXPECT_EQ(simulator->synthesizer().m_audioBufferSize, 96000)
        << "Synthesizer was built with the wrong buffer size -- "
           "setAudioBufferSize() did not reach it before loadSimulation() ran";

    disposeOutput(simulator, &out);
    compiler.destroy();
    es_script::Compiler::resetOutput();
}

TEST(EngineCreateSimulatorTests,
     TwoArgumentOverloadKeepsHistoricalFortyFourOneHundredDefault)
{
    // The CLI (tools/headless/main.cpp) and the desktop app
    // (src/engine_sim_application.cpp) call the two-argument form and must
    // see no behavioural change from adding the four-argument overload.
    const std::lock_guard<std::mutex> lock(es_script::Compiler::compileMutex());

    es_script::Compiler compiler;
    es_script::Compiler::Output out = compileFixture(&compiler);
    ASSERT_NE(out.engine, nullptr) << "fixture script failed to compile";
    ASSERT_NE(out.vehicle, nullptr);
    ASSERT_NE(out.transmission, nullptr);

    Simulator *simulator =
        out.engine->createSimulator(out.vehicle, out.transmission);

    ASSERT_TRUE(simulator->synthesizerInitialized());
    EXPECT_FLOAT_EQ(simulator->synthesizer().m_audioSampleRate, 44100.0f);
    EXPECT_EQ(simulator->synthesizer().m_audioBufferSize, 44100);

    disposeOutput(simulator, &out);
    compiler.destroy();
    es_script::Compiler::resetOutput();
}
