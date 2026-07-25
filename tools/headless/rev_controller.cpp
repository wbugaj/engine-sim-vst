#include "rev_controller.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace headless {

bool parseNoteSequence(const std::string &text, std::vector<NoteEvent> *out) {
    out->clear();
    if (text.empty()) return false;

    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find(',', start);
        if (end == std::string::npos) end = text.size();

        const std::string entry = text.substr(start, end - start);
        const size_t colon = entry.find(':');
        if (colon == std::string::npos || colon == 0 || colon + 1 >= entry.size()) {
            return false;
        }

        const std::string notePart = entry.substr(0, colon);
        const std::string durationPart = entry.substr(colon + 1);

        NoteEvent event;
        if (notePart == "-") {
            event.note = -1;
        }
        else {
            char *noteEnd = nullptr;
            event.note = (int)std::strtol(notePart.c_str(), &noteEnd, 10);
            if (noteEnd == nullptr || *noteEnd != '\0') return false;
            if (event.note < 0 || event.note > 127) return false;
        }

        char *durationEnd = nullptr;
        event.duration = std::strtod(durationPart.c_str(), &durationEnd);
        if (durationEnd == nullptr || *durationEnd != '\0') return false;
        if (event.duration <= 0) return false;

        out->push_back(event);

        if (end == text.size()) break;
        start = end + 1;
    }

    return !out->empty();
}

void RevController::initialize(const Config &config) {
    m_config = config;
    m_heldNotes.clear();

    // Reserve headroom so the first noteOn() after a (re)load doesn't
    // heap-allocate. clear() alone leaves capacity at 0. The plugin calls
    // noteOn() directly from processBlock on the audio thread, so this
    // matters there even though the offline CLI (the original caller) never
    // cared. 8 was the original figure but a ten-finger chord (a real MIDI
    // controller input, not a hypothetical) exceeds it and reallocates on the
    // audio thread -- reinstating exactly the bug this reserve() exists to
    // prevent. 32 covers a ten-finger chord plus sustain/legato overlap with
    // margin to spare; it is cheap insurance, not a hard limit -- the vector
    // still grows past 32 if it somehow has to, just not silently for
    // granted.
    m_heldNotes.reserve(32);

    m_crankTimer = 0.0;
    m_glidedRpm = config.idleRpm;
    m_pitchBendSemitones = 0.0;
    m_velocityDepth = 1.0;

    // Always-running mode cranks straight away so the first note is not stuck
    // behind a 1-2 second start-up.
    m_state = config.alwaysRunning ? State::Cranking : State::Off;
}

void RevController::noteOn(int midiNote, float velocity) {
    HeldNote held;
    held.note = midiNote;
    held.velocity = velocity;
    m_heldNotes.push_back(held);

    if (m_state == State::Off) {
        m_state = State::Cranking;
        m_crankTimer = 0.0;
    }
}

void RevController::noteOff(int midiNote) {
    for (auto it = m_heldNotes.rbegin(); it != m_heldNotes.rend(); ++it) {
        if (it->note == midiNote) {
            m_heldNotes.erase(std::next(it).base());
            break;
        }
    }

    if (m_heldNotes.empty() && m_state == State::Playing) {
        m_state = State::Idle;
    }
}

void RevController::update(double measuredRpm, double dt) {
    switch (m_state) {
    case State::Cranking:
        m_crankTimer += dt;
        if (measuredRpm >= m_config.crankingExitRpm
            || m_crankTimer >= m_config.maxCrankTime)
        {
            m_state = m_heldNotes.empty() ? State::Idle : State::Playing;
        }
        break;
    case State::Idle:
        if (!m_heldNotes.empty()) m_state = State::Playing;
        break;
    case State::Playing:
        if (m_heldNotes.empty()) m_state = State::Idle;
        break;
    case State::Off:
        break;
    }

    // Advance the glide slew toward the commanded target.
    const double target = targetRpm();
    if (m_config.glideSeconds <= 0.0 || dt <= 0.0) {
        m_glidedRpm = target;
        return;
    }

    const double span =
        std::max(1.0, m_config.revLimitRpm - m_config.idleRpm);
    const double maxDelta = (span / m_config.glideSeconds) * dt;
    const double delta = target - m_glidedRpm;

    if (std::abs(delta) <= maxDelta) m_glidedRpm = target;
    else m_glidedRpm += (delta > 0 ? maxDelta : -maxDelta);
}

double RevController::targetRpm() const {
    if (m_state == State::Playing && !m_heldNotes.empty()) {
        const double bent =
            noteFrequency(m_heldNotes.back().note)
            * std::pow(2.0, m_pitchBendSemitones / 12.0)
            * 120.0 / m_config.cylinderCount;
        return std::clamp(
            bent,
            m_config.idleRpm,
            std::max(m_config.revLimitRpm, m_config.idleRpm));
    }

    return m_config.idleRpm;
}

double RevController::throttle() const {
    if (m_state != State::Playing || m_heldNotes.empty()) return 0.0;

    // depth 0 ignores velocity entirely; depth 1 maps velocity straight to
    // throttle. In between, velocity lifts the throttle off a floor.
    const double velocity = (double)m_heldNotes.back().velocity;
    return 1.0 - m_velocityDepth * (1.0 - velocity);
}

int RevController::highestPlayableNote() const {
    const double maxFrequency =
        m_config.revLimitRpm * m_config.cylinderCount / 120.0;
    return (int)std::floor(69.0 + 12.0 * std::log2(maxFrequency / 440.0));
}

double RevController::noteFrequency(int midiNote) {
    return 440.0 * std::pow(2.0, (midiNote - 69) / 12.0);
}

double RevController::noteToRpm(int midiNote, int cylinderCount) {
    // 4-stroke firing frequency: f = rpm / 60 * cylinderCount / 2
    return noteFrequency(midiNote) * 120.0 / cylinderCount;
}

} /* namespace headless */
