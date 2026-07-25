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
    };

    void initialize(const Config &config);

    void noteOn(int midiNote);
    void noteOff(int midiNote);
    void update(double measuredRpm, double dt);

    State state() const { return m_state; }
    double targetRpm() const;
    bool starterEnabled() const { return m_state == State::Cranking; }
    bool ignitionEnabled() const { return m_state != State::Off; }
    double throttle() const { return m_state == State::Playing ? 1.0 : 0.0; }
    int highestPlayableNote() const;

    static double noteFrequency(int midiNote);
    static double noteToRpm(int midiNote, int cylinderCount);

private:
    Config m_config;
    State m_state = State::Off;
    std::vector<int> m_heldNotes; // ordered; back() has priority
    double m_crankTimer = 0.0;
};

} /* namespace headless */

#endif /* ENGINE_SIM_HEADLESS_REV_CONTROLLER_H */
