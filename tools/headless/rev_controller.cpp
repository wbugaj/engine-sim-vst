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
    m_state = State::Off;
    m_heldNotes.clear();
    m_crankTimer = 0.0;
}

void RevController::noteOn(int midiNote) {
    m_heldNotes.push_back(midiNote);
    if (m_state == State::Off) {
        m_state = State::Cranking;
        m_crankTimer = 0.0;
    }
}

void RevController::noteOff(int midiNote) {
    auto it = std::find(m_heldNotes.rbegin(), m_heldNotes.rend(), midiNote);
    if (it != m_heldNotes.rend()) {
        m_heldNotes.erase(std::next(it).base());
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
}

double RevController::targetRpm() const {
    if (m_state == State::Playing && !m_heldNotes.empty()) {
        const double rpm = noteToRpm(m_heldNotes.back(), m_config.cylinderCount);
        return std::clamp(rpm, m_config.idleRpm, std::max(m_config.revLimitRpm, m_config.idleRpm));
    }

    return m_config.idleRpm;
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
