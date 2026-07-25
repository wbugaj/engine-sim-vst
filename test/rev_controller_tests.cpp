#include <gtest/gtest.h>

#include "../tools/headless/rev_controller.h"

using headless::RevController;
using headless::NoteEvent;
using headless::parseNoteSequence;

namespace {
    RevController makeController(int cylinders = 4, double revLimit = 7000.0) {
        RevController::Config config;
        config.cylinderCount = cylinders;
        config.revLimitRpm = revLimit;
        config.idleRpm = 1000.0;
        config.crankingExitRpm = 400.0;
        config.maxCrankTime = 3.0;

        RevController controller;
        controller.initialize(config);
        return controller;
    }
}

TEST(RevControllerTests, NoteFrequency) {
    EXPECT_NEAR(RevController::noteFrequency(69), 440.0, 1E-6);   // A4
    EXPECT_NEAR(RevController::noteFrequency(57), 220.0, 1E-6);   // A3
    EXPECT_NEAR(RevController::noteFrequency(60), 261.6256, 1E-3); // C4
}

TEST(RevControllerTests, NoteToRpmInvertsFiringFrequency) {
    // 4-stroke: f = rpm/60 * cyl/2  =>  rpm = f * 120 / cyl
    EXPECT_NEAR(RevController::noteToRpm(69, 4), 13200.0, 1E-6);  // 440 Hz on inline-4
    EXPECT_NEAR(RevController::noteToRpm(69, 8), 6600.0, 1E-6);   // 440 Hz on V8
    EXPECT_NEAR(RevController::noteToRpm(45, 4), 3300.0, 1E-3);   // A2 (110 Hz) on inline-4
}

TEST(RevControllerTests, HighestPlayableNoteRespectsRevLimit) {
    // V8, 7000 rpm limit: fMax = 7000*8/120 = 466.67 Hz -> A#4 (70) at 466.16 Hz fits
    RevController v8 = makeController(8, 7000.0);
    EXPECT_EQ(v8.highestPlayableNote(), 70);
}

TEST(RevControllerTests, TargetRpmClampsToRevLimitAndIdle) {
    RevController controller = makeController(4, 7000.0);
    controller.noteOn(69);                        // wants 13200 rpm
    controller.update(500.0, 0.1);                // exit cranking
    ASSERT_EQ(controller.state(), RevController::State::Playing);
    EXPECT_NEAR(controller.targetRpm(), 7000.0, 1E-6);  // clamped to rev limit

    controller.noteOff(69);
    EXPECT_NEAR(controller.targetRpm(), 1000.0, 1E-6);  // idle floor
}

TEST(RevControllerTests, StateMachineLifecycle) {
    RevController controller = makeController();
    EXPECT_EQ(controller.state(), RevController::State::Off);
    EXPECT_FALSE(controller.ignitionEnabled());

    controller.noteOn(45);
    EXPECT_EQ(controller.state(), RevController::State::Cranking);
    EXPECT_TRUE(controller.starterEnabled());
    EXPECT_TRUE(controller.ignitionEnabled());

    controller.update(50.0, 0.1);   // still below crankingExitRpm
    EXPECT_EQ(controller.state(), RevController::State::Cranking);

    controller.update(500.0, 0.1);  // caught
    EXPECT_EQ(controller.state(), RevController::State::Playing);
    EXPECT_FALSE(controller.starterEnabled());
    EXPECT_NEAR(controller.throttle(), 1.0, 1E-6);
    EXPECT_NEAR(controller.targetRpm(), 3300.0, 1E-3);

    controller.noteOff(45);
    EXPECT_EQ(controller.state(), RevController::State::Idle);
    EXPECT_NEAR(controller.throttle(), 0.0, 1E-6);

    controller.noteOn(57);          // engine already running: straight to Playing
    controller.update(1000.0, 0.01);
    EXPECT_EQ(controller.state(), RevController::State::Playing);
}

TEST(RevControllerTests, CrankingTimesOut) {
    RevController controller = makeController();
    controller.noteOn(45);
    for (int i = 0; i < 40; ++i) controller.update(10.0, 0.1);  // 4 s at 10 rpm
    EXPECT_NE(controller.state(), RevController::State::Cranking);
}

TEST(RevControllerTests, LastNotePriorityLegato) {
    RevController controller = makeController();
    controller.noteOn(45);
    controller.update(500.0, 0.1);
    controller.noteOn(57);
    EXPECT_NEAR(controller.targetRpm(), RevController::noteToRpm(57, 4), 1E-6);
    controller.noteOff(57);          // fall back to still-held first note
    EXPECT_EQ(controller.state(), RevController::State::Playing);
    EXPECT_NEAR(controller.targetRpm(), RevController::noteToRpm(45, 4), 1E-3);
}

TEST(RevControllerTests, ParsesNoteSequence) {
    std::vector<NoteEvent> events;
    ASSERT_TRUE(parseNoteSequence("60:0.5,64:0.25,-:1.0,67:2", &events));
    ASSERT_EQ(events.size(), 4u);
    EXPECT_EQ(events[0].note, 60);  EXPECT_NEAR(events[0].duration, 0.5, 1E-9);
    EXPECT_EQ(events[1].note, 64);  EXPECT_NEAR(events[1].duration, 0.25, 1E-9);
    EXPECT_EQ(events[2].note, -1);  EXPECT_NEAR(events[2].duration, 1.0, 1E-9);
    EXPECT_EQ(events[3].note, 67);  EXPECT_NEAR(events[3].duration, 2.0, 1E-9);
}

TEST(RevControllerTests, RejectsMalformedSequence) {
    std::vector<NoteEvent> events;
    EXPECT_FALSE(parseNoteSequence("60", &events));
    EXPECT_FALSE(parseNoteSequence("abc:1.0", &events));
    EXPECT_FALSE(parseNoteSequence("", &events));
}

namespace {
    // Drives the controller to the Playing state the way the plugin does:
    // always-running, so it cranks at construction rather than on first note.
    RevController makeRunningController(
        int cylinders = 4,
        double revLimit = 7000.0,
        double glideSeconds = 0.0)
    {
        RevController::Config config;
        config.cylinderCount = cylinders;
        config.revLimitRpm = revLimit;
        config.idleRpm = 1000.0;
        config.crankingExitRpm = 400.0;
        config.maxCrankTime = 3.0;
        config.alwaysRunning = true;
        config.glideSeconds = glideSeconds;

        RevController controller;
        controller.initialize(config);
        // One update above the cranking exit speed leaves Cranking for Idle.
        controller.update(800.0, 0.01);
        return controller;
    }
}

TEST(RevControllerTests, AlwaysRunningStartsCrankingWithoutANote) {
    RevController::Config config;
    config.cylinderCount = 4;
    config.revLimitRpm = 7000.0;
    config.idleRpm = 1000.0;
    config.crankingExitRpm = 400.0;
    config.maxCrankTime = 3.0;
    config.alwaysRunning = true;

    RevController controller;
    controller.initialize(config);

    // The engine must already be turning before any MIDI arrives, so the first
    // note is not delayed by a 1-2 second crank.
    EXPECT_EQ(controller.state(), RevController::State::Cranking);
    EXPECT_TRUE(controller.starterEnabled());

    controller.update(800.0, 0.01);
    EXPECT_EQ(controller.state(), RevController::State::Idle);
    EXPECT_FALSE(controller.starterEnabled());
}

TEST(RevControllerTests, DefaultConfigStillStartsOff) {
    // The CLI relies on cranking being triggered by the first note.
    RevController controller = makeController();
    EXPECT_EQ(controller.state(), RevController::State::Off);
}

TEST(RevControllerTests, GlideZeroSnapsImmediately) {
    RevController controller = makeRunningController(4, 7000.0, 0.0);
    controller.noteOn(45);                     // 3300 rpm on an inline-4
    controller.update(1000.0, 0.01);

    EXPECT_NEAR(controller.targetRpm(), 3300.0, 1E-3);
    EXPECT_NEAR(controller.glidedRpm(), 3300.0, 1E-3);
}

TEST(RevControllerTests, GlideRampsAtFullSpanPerGlideTime) {
    // glide = 1 s means the full idle..revLimit span (1000..7000 = 6000 rpm)
    // takes one second, i.e. 6000 rpm/s.
    RevController controller = makeRunningController(4, 7000.0, 1.0);
    controller.noteOn(45);                     // target 3300 rpm

    // Starting at idle (1000), reaching 3300 needs 2300 rpm => ~0.3833 s.
    EXPECT_NEAR(controller.glidedRpm(), 1000.0, 1E-3);

    controller.update(1000.0, 0.1);            // +600 rpm
    EXPECT_NEAR(controller.glidedRpm(), 1600.0, 1.0);

    controller.update(1600.0, 0.1);            // +600 rpm
    EXPECT_NEAR(controller.glidedRpm(), 2200.0, 1.0);

    // Long enough to arrive, and it must not overshoot.
    controller.update(2200.0, 5.0);
    EXPECT_NEAR(controller.glidedRpm(), 3300.0, 1E-3);
    EXPECT_NEAR(controller.targetRpm(), 3300.0, 1E-3);
}

TEST(RevControllerTests, GlideRampsDownwardToo) {
    RevController controller = makeRunningController(4, 7000.0, 1.0);
    controller.noteOn(57);                     // 6600 rpm
    controller.update(1000.0, 10.0);           // settle at the top
    ASSERT_NEAR(controller.glidedRpm(), 6600.0, 1E-3);

    controller.noteOff(57);
    controller.noteOn(45);                     // 3300 rpm
    controller.update(6600.0, 0.1);            // -600 rpm
    EXPECT_NEAR(controller.glidedRpm(), 6000.0, 1.0);

    controller.update(6000.0, 10.0);
    EXPECT_NEAR(controller.glidedRpm(), 3300.0, 1E-3);
}

TEST(RevControllerTests, VelocityScalesThrottle) {
    RevController controller = makeRunningController();
    controller.setVelocityToThrottleDepth(1.0);

    controller.noteOn(45, 1.0f);
    controller.update(1000.0, 0.01);
    EXPECT_NEAR(controller.throttle(), 1.0, 1E-6);

    controller.noteOff(45);
    controller.noteOn(45, 0.5f);
    controller.update(1000.0, 0.01);
    EXPECT_NEAR(controller.throttle(), 0.5, 1E-6);
}

TEST(RevControllerTests, VelocityDepthZeroIgnoresVelocity) {
    RevController controller = makeRunningController();
    controller.setVelocityToThrottleDepth(0.0);

    controller.noteOn(45, 0.1f);
    controller.update(1000.0, 0.01);
    EXPECT_NEAR(controller.throttle(), 1.0, 1E-6)
        << "with depth 0 the throttle must ignore velocity entirely";
}

TEST(RevControllerTests, ThrottleIsClosedWhenIdle) {
    RevController controller = makeRunningController();
    EXPECT_NEAR(controller.throttle(), 0.0, 1E-6);
}

TEST(RevControllerTests, PitchBendOffsetsTargetRpm) {
    RevController controller = makeRunningController(4, 12000.0, 0.0);
    controller.setPitchBendSemitones(0.0);
    controller.noteOn(45);
    controller.update(1000.0, 0.01);
    const double base = controller.targetRpm();
    EXPECT_NEAR(base, 3300.0, 1E-3);

    // +12 semitones doubles the firing frequency, hence the RPM.
    controller.setPitchBendSemitones(12.0);
    controller.update(base, 0.01);
    EXPECT_NEAR(controller.targetRpm(), 6600.0, 1E-1);

    // -12 semitones halves it.
    controller.setPitchBendSemitones(-12.0);
    controller.update(base, 0.01);
    EXPECT_NEAR(controller.targetRpm(), 1650.0, 1E-1);
}

TEST(RevControllerTests, PitchBendStillRespectsRevLimit) {
    RevController controller = makeRunningController(4, 7000.0, 0.0);
    controller.noteOn(57);                     // 6600 rpm, just under the limit
    controller.setPitchBendSemitones(12.0);    // would ask for 13200
    controller.update(1000.0, 0.01);

    EXPECT_NEAR(controller.targetRpm(), 7000.0, 1E-3)
        << "bend must not push past the rev limiter";
}

TEST(RevControllerTests, ReservesCapacityForATenFingerChord) {
    RevController controller = makeController();

    // This checks the reserve() call directly (via heldNoteCapacity(), before
    // any noteOn()), not just that ten notes happen to fit -- a
    // std::vector's growth strategy could otherwise land on >=10 by
    // coincidence after a reallocation, which would defeat the point of
    // reserving upfront. If initialize()'s reserve(32) were dropped (or
    // shrunk below 32), capacity here would be 0 (or too small) and this
    // fails.
    EXPECT_GE(controller.heldNoteCapacity(), 32u);

    // A ten-finger chord must not trigger a reallocation on top of that.
    const size_t before = controller.heldNoteCapacity();
    for (int note = 60; note < 70; ++note) controller.noteOn(note);
    EXPECT_EQ(controller.heldNoteCapacity(), before)
        << "a 10-note chord reallocated, which is exactly the audio-thread "
           "allocation this reserve() exists to prevent";
}

TEST(RevControllerTests, RevLimitIsSettableAtRuntime) {
    RevController controller = makeRunningController(4, 7000.0, 0.0);
    controller.noteOn(57);                     // 6600 rpm
    controller.update(1000.0, 0.01);
    EXPECT_NEAR(controller.targetRpm(), 6600.0, 1E-3);

    controller.setRevLimitRpm(5000.0);
    controller.update(1000.0, 0.01);
    EXPECT_NEAR(controller.targetRpm(), 5000.0, 1E-3);

    // The playable range tracks the new limit too.
    EXPECT_LT(controller.highestPlayableNote(), 57);
}
