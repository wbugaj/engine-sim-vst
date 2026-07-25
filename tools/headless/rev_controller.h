#ifndef ENGINE_SIM_HEADLESS_REV_CONTROLLER_H
#define ENGINE_SIM_HEADLESS_REV_CONTROLLER_H

#include <string>
#include <vector>

namespace headless {

struct NoteEvent {
    int note = -1;       // MIDI note number; -1 is a rest
    double duration = 0; // seconds
};

// Parses "60:0.5,64:0.25,-:1.0". Returns false on any malformed entry.
bool parseNoteSequence(const std::string &text, std::vector<NoteEvent> *out);

class RevController {
public:
    enum class State { Off, Cranking, Idle, Playing };

    struct Config {
        int cylinderCount = 4;
        double revLimitRpm = 7000.0;
        double idleRpm = 1000.0;
        double crankingExitRpm = 400.0;
        double maxCrankTime = 3.0; // seconds before giving up on the starter

        // When true, initialize() starts the starter immediately instead of
        // waiting for the first note, so the engine is already idling when MIDI
        // arrives. The plugin sets this; the CLI does not.
        bool alwaysRunning = false;

        // Seconds to sweep the whole idleRpm..revLimitRpm span. 0 snaps
        // instantly (Phase 1 behaviour). Expressing glide over the full span
        // rather than per-interval keeps portamento speed independent of which
        // two notes are involved.
        double glideSeconds = 0.0;
    };

    void initialize(const Config &config);

    void noteOn(int midiNote, float velocity = 1.0f);
    void noteOff(int midiNote);
    void update(double measuredRpm, double dt);

    void setGlideSeconds(double seconds) { m_config.glideSeconds = seconds; }
    void setRevLimitRpm(double rpm) { m_config.revLimitRpm = rpm; }
    void setPitchBendSemitones(double semitones) { m_pitchBendSemitones = semitones; }
    void setVelocityToThrottleDepth(double depth) { m_velocityDepth = depth; }

    State state() const { return m_state; }

    // Capacity currently reserved for held notes. Exposed only so a test can
    // pin initialize()'s upfront reserve() without depending on
    // implementation-specific reallocation behavior.
    size_t heldNoteCapacity() const { return m_heldNotes.capacity(); }

    // Commanded RPM for the held note, including pitch bend and the rev-limit
    // clamp. Not slew-limited -- see glidedRpm().
    double targetRpm() const;

    // The slew-limited RPM the dyno-hold constraint should be set to. Equals
    // targetRpm() once glide has caught up, and always when glideSeconds is 0.
    double glidedRpm() const { return m_glidedRpm; }

    bool starterEnabled() const { return m_state == State::Cranking; }
    bool ignitionEnabled() const { return m_state != State::Off; }
    double throttle() const;
    int highestPlayableNote() const;

    static double noteFrequency(int midiNote);
    static double noteToRpm(int midiNote, int cylinderCount);

private:
    struct HeldNote {
        int note = -1;
        float velocity = 1.0f;
    };

    Config m_config;
    State m_state = State::Off;
    std::vector<HeldNote> m_heldNotes; // ordered; back() has priority
    double m_crankTimer = 0.0;
    double m_glidedRpm = 0.0;
    double m_pitchBendSemitones = 0.0;
    double m_velocityDepth = 1.0;
};

} /* namespace headless */

#endif /* ENGINE_SIM_HEADLESS_REV_CONTROLLER_H */
