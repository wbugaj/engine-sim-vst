#include <gtest/gtest.h>

#include "../include/piston_engine_simulator.h"
#include "../include/simulator.h"

// NOTE: these tests only detect a regression to the teardown fix in a build
// with assertions enabled. The project's gated `ctest` runs against
// build-release (CMAKE_BUILD_TYPE=Release), which compiles with -DNDEBUG, so
// assert() -- the only failure signal for most of these tests -- compiles to
// nothing there. Reverting the fix still shows 5/5 PASSED under that gate.
// To actually verify this file, configure and build a Debug tree and run it
// directly:
//   cmake -B build-debug-verify -DCMAKE_BUILD_TYPE=Debug -DPIRANHA_ENABLED=OFF \
//       -DDISCORD_ENABLED=OFF -DBUILD_APP=OFF
//   cmake --build build-debug-verify --target engine-sim-test -j
//   ./build-debug-verify/engine-sim-test --gtest_filter='SimulatorTeardownTests.*'

// These tests construct a Simulator without a loaded engine, which is enough to
// exercise the allocation done by initialize() and the teardown done by
// destroy(). A full engine needs the script compiler, which is covered
// elsewhere; the leak and the assert both live in this path.

TEST(SimulatorTeardownTests, DestroyClearsTheFieldsTheDestructorAsserts) {
    // ~Simulator() asserts both of these are null. Nothing used to null
    // m_dynoTorqueSamples, so `delete simulator` always aborted -- which is why
    // the Phase 1 CLI leaked its simulator on purpose.
    PistonEngineSimulator *simulator = new PistonEngineSimulator;

    Simulator::Parameters params;
    params.systemType = Simulator::SystemType::NsvOptimized;
    simulator->initialize(params);

    ASSERT_NE(simulator->getSystem(), nullptr);

    simulator->destroy();

    EXPECT_EQ(simulator->getSystem(), nullptr)
        << "m_system must be null after destroy()";

    // If either assert is still unsatisfied this delete aborts the test binary,
    // which is exactly the failure we are fixing.
    delete simulator;
}

TEST(SimulatorTeardownTests, ReleaseSimulationThenDeleteIsSafe) {
    // The sequence a plugin actually uses when retiring a voice.
    PistonEngineSimulator *simulator = new PistonEngineSimulator;

    Simulator::Parameters params;
    params.systemType = Simulator::SystemType::NsvOptimized;
    simulator->initialize(params);

    simulator->releaseSimulation();
    delete simulator;
}

TEST(SimulatorTeardownTests, DestroyIsIdempotent) {
    // releaseSimulation() already calls destroy(); a destructor or an explicit
    // second call must not double-free.
    PistonEngineSimulator *simulator = new PistonEngineSimulator;

    Simulator::Parameters params;
    params.systemType = Simulator::SystemType::NsvOptimized;
    simulator->initialize(params);

    simulator->destroy();
    simulator->destroy();
    simulator->destroy();

    delete simulator;
}

TEST(SimulatorTeardownTests, RepeatedLoadAndTeardownDoesNotGrowUnbounded) {
    // Stands in for a plugin session that loads many patches. This does not
    // measure memory -- it asserts the cycle completes without aborting, which
    // is the regression that matters. Run under a leak checker for the rest.
    for (int i = 0; i < 25; ++i) {
        PistonEngineSimulator *simulator = new PistonEngineSimulator;

        Simulator::Parameters params;
        params.systemType = Simulator::SystemType::NsvOptimized;
        simulator->initialize(params);
        simulator->releaseSimulation();

        delete simulator;
    }
}

TEST(SimulatorTeardownTests, GenericSystemTypeTearsDownToo) {
    PistonEngineSimulator *simulator = new PistonEngineSimulator;

    Simulator::Parameters params;
    params.systemType = Simulator::SystemType::Generic;
    simulator->initialize(params);
    simulator->destroy();

    EXPECT_EQ(simulator->getSystem(), nullptr);
    delete simulator;
}
