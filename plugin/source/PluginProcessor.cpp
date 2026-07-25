#include "PluginProcessor.h"

#include "../../include/units.h"

#include <chrono>

EngineSimAudioProcessor::EngineSimAudioProcessor()
    : AudioProcessor(BusesProperties()
        .withOutput("Output", juce::AudioChannelSet::stereo(), true))
    , apvts(*this, nullptr, "state", params::createLayout())
{
    m_glide         = apvts.getRawParameterValue(params::glide);
    m_revLimit      = apvts.getRawParameterValue(params::revLimit);
    m_velocityDepth = apvts.getRawParameterValue(params::velocityDepth);
    m_bendRange     = apvts.getRawParameterValue(params::bendRange);
    m_outputGain    = apvts.getRawParameterValue(params::outputGain);
}

EngineSimAudioProcessor::~EngineSimAudioProcessor() = default;

void EngineSimAudioProcessor::prepareToPlay(
    double sampleRate, int maximumExpectedSamplesPerBlock)
{
    m_hostSampleRate = sampleRate;
    m_maxBlockSize = maximumExpectedSamplesPerBlock;
    m_monoScratch.assign((size_t)juce::jmax(1, maximumExpectedSamplesPerBlock), 0.0f);

    // The engine was built for a specific sample rate, so a rate change means a
    // reload. Task 14 stores the script path; until then there may be no voice.
    m_voice.reset();
    m_qualityScale.store(1.0);
    m_appliedSimFrequency = 0;
    m_highLoadStreak = 0;
    m_lowLoadStreak = 0;
}

void EngineSimAudioProcessor::releaseResources() {
    m_voice.reset();
}

bool EngineSimAudioProcessor::isBusesLayoutSupported(
    const BusesLayout &layouts) const
{
    // The engine is a single-channel source; mono and stereo outputs are both
    // fine and the same signal is written to every channel.
    const juce::AudioChannelSet &out = layouts.getMainOutputChannelSet();
    return out == juce::AudioChannelSet::mono()
        || out == juce::AudioChannelSet::stereo();
}

void EngineSimAudioProcessor::applyControls() {
    EngineVoice *voice = m_voice.get();
    headless::RevController &controller = voice->controller();
    Simulator *simulator = voice->simulator();
    Engine *engine = voice->engine();

    simulator->m_starterMotor.m_enabled = controller.starterEnabled();
    engine->getIgnitionModule()->m_enabled = controller.ignitionEnabled();
    engine->setSpeedControl(controller.throttle());

    const bool dynoActive =
        controller.state() == headless::RevController::State::Playing
        || controller.state() == headless::RevController::State::Idle;
    simulator->m_dyno.m_enabled = dynoActive;
    simulator->m_dyno.m_hold = dynoActive;

    // glidedRpm(), not targetRpm(): the slew-limited value is what produces
    // portamento while keeping the dyno constraint stiff enough for exact pitch.
    simulator->m_dyno.m_rotationSpeed = units::rpm(controller.glidedRpm());
}

void EngineSimAudioProcessor::renderSubBlock(float *out, int numSamples) {
    if (numSamples <= 0) return;

    EngineVoice *voice = m_voice.get();
    const double dt = numSamples / m_hostSampleRate;

    voice->controller().update(voice->engine()->getRpm(), dt);
    applyControls();

    // dt is the true elapsed time and is never scaled -- see the header note.
    voice->simulator()->startFrame(dt);
    while (voice->simulator()->simulateStep()) { /* run the frame */ }
    voice->simulator()->endFrame();

    voice->tap().render(numSamples);
    voice->tap().drain(out, numSamples);
}

void EngineSimAudioProcessor::updateQualityScale(
    double blockSeconds, double elapsedSeconds)
{
    if (blockSeconds <= 0.0) return;

    const double load = elapsedSeconds / blockSeconds;
    double scale = m_qualityScale.load();

    // The 0.4-0.75 dead zone alone only suppresses a change while load stays
    // *inside* the band -- it does nothing to stop alternating blocks from
    // ping-ponging across a boundary (e.g. a MIDI-dense block pushing load
    // over 0.75 followed by a quiet block dropping it under 0.4). That would
    // flip `target` every other block and churn setSimulationFrequency's
    // underlying mutex (via Synthesizer::setInputSampleRate, which takes it
    // whenever the value actually changes) right when the CPU is already
    // strained -- the worst possible moment. So on top of the dead zone,
    // require QualityScaleDebounceBlocks consecutive blocks on the same side
    // of the threshold before the scale actually moves; a single spike (or
    // even several, if they don't sustain) resets the streak and changes
    // nothing.
    if (load > 0.75) {
        m_highLoadStreak++;
        m_lowLoadStreak = 0;
    }
    else if (load < 0.4) {
        m_lowLoadStreak++;
        m_highLoadStreak = 0;
    }
    else {
        m_highLoadStreak = 0;
        m_lowLoadStreak = 0;
    }

    if (m_highLoadStreak >= QualityScaleDebounceBlocks) {
        scale *= 0.9;
        m_highLoadStreak = 0;
    }
    else if (m_lowLoadStreak >= QualityScaleDebounceBlocks) {
        scale *= 1.05;
        m_lowLoadStreak = 0;
    }

    scale = juce::jlimit(0.5, 1.0, scale);
    m_qualityScale.store(scale);

    const int target =
        juce::jmax(1000, (int)(m_voice->baseSimulationFrequency() * scale));
    if (target != m_appliedSimFrequency) {
        m_voice->simulator()->setSimulationFrequency(target);
        m_appliedSimFrequency = target;
    }
}

void EngineSimAudioProcessor::processBlock(
    juce::AudioBuffer<float> &buffer, juce::MidiBuffer &midi)
{
    juce::ScopedNoDenormals noDenormals;

    const int numSamples = buffer.getNumSamples();
    buffer.clear();

    // Pick up a voice the loader finished. Atomic exchange only -- no allocation
    // and no lock on the audio thread. The outgoing voice (if any) is handed to
    // the loader's retireVoice() rather than destroyed here: ~EngineVoice()
    // takes compileMutex() and frees megabytes, neither of which is safe on
    // the audio thread (see EngineLoader.h / EngineVoice.h).
    if (auto ready = m_loader.takeReadyVoice()) {
        std::unique_ptr<EngineVoice> outgoing = std::move(m_voice);
        m_voice = std::move(ready);
        m_appliedSimFrequency = 0;
        m_qualityScale.store(1.0);
        m_highLoadStreak = 0;
        m_lowLoadStreak = 0;

        if (outgoing != nullptr) {
            m_loader.retireVoice(std::move(outgoing));
        }
    }

    if (m_voice == nullptr || numSamples == 0) return;

    if ((int)m_monoScratch.size() < numSamples) {
        // The host handed us a bigger block than it promised. Grow once and
        // accept the one-off allocation rather than truncating the block.
        m_monoScratch.assign((size_t)numSamples, 0.0f);
    }

    headless::RevController &controller = m_voice->controller();
    controller.setGlideSeconds(m_glide->load() / 1000.0);
    controller.setRevLimitRpm(m_revLimit->load());
    controller.setVelocityToThrottleDepth(m_velocityDepth->load());

    const auto start = std::chrono::steady_clock::now();

    int cursor = 0;
    for (const juce::MidiMessageMetadata metadata : midi) {
        const int offset = juce::jlimit(0, numSamples, metadata.samplePosition);

        // Only split when there is enough room for the physics to advance.
        if (offset - cursor >= MinSubBlock) {
            renderSubBlock(m_monoScratch.data() + cursor, offset - cursor);
            cursor = offset;
        }

        const juce::MidiMessage message = metadata.getMessage();
        if (message.isNoteOn()) {
            controller.noteOn(message.getNoteNumber(), message.getFloatVelocity());
        }
        else if (message.isNoteOff()) {
            controller.noteOff(message.getNoteNumber());
        }
        else if (message.isAllNotesOff() || message.isAllSoundOff()) {
            for (int note = 0; note < 128; ++note) controller.noteOff(note);
        }
        else if (message.isPitchWheel()) {
            const double normalized =
                (message.getPitchWheelValue() - 8192) / 8192.0;
            controller.setPitchBendSemitones(normalized * m_bendRange->load());
        }
    }

    renderSubBlock(m_monoScratch.data() + cursor, numSamples - cursor);

    const double elapsed =
        std::chrono::duration<double>(
            std::chrono::steady_clock::now() - start).count();
    updateQualityScale(numSamples / m_hostSampleRate, elapsed);

    const float gain =
        juce::Decibels::decibelsToGain(m_outputGain->load(), -24.0f);
    for (int channel = 0; channel < buffer.getNumChannels(); ++channel) {
        buffer.copyFrom(channel, 0, m_monoScratch.data(), numSamples, gain);
    }
}

juce::AudioProcessorEditor *EngineSimAudioProcessor::createEditor() {
    // Phase 3 replaces this with the gauge-cluster UI.
    return new juce::GenericAudioProcessorEditor(*this);
}

// Nothing to serialize yet: no parameters, no loaded .mr path. A later task
// implements both together once there is state to save; keep them symmetric.
void EngineSimAudioProcessor::getStateInformation(juce::MemoryBlock &) {
}

void EngineSimAudioProcessor::setStateInformation(const void *, int) {
}

juce::AudioProcessor *JUCE_CALLTYPE createPluginFilter() {
    return new EngineSimAudioProcessor();
}
