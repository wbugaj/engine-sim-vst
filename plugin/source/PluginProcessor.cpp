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

    // Polls m_pendingRevLimitAdoption; see the member comment in the header
    // for why this cannot just be done inline where the audio thread detects
    // the voice swap. 30 ms is fast enough that the host's displayed rev
    // limit updates well within a UI frame or two of a patch load finishing.
    startTimer(30);
}

EngineSimAudioProcessor::~EngineSimAudioProcessor() {
    stopTimer();
}

void EngineSimAudioProcessor::timerCallback() {
    // exchange(), not load(): this must both read and clear atomically so a
    // value stored between the read and the clear is never dropped, and the
    // same adoption is never applied twice.
    const float limit =
        m_pendingRevLimitAdoption.exchange(-1.0f, std::memory_order_acq_rel);
    if (limit < 0.0f) return;

    if (auto *p = apvts.getParameter(params::revLimit)) {
        p->setValueNotifyingHost(p->convertTo0to1(limit));
    }
}

void EngineSimAudioProcessor::prepareToPlay(
    double sampleRate, int maximumExpectedSamplesPerBlock)
{
    m_hostSampleRate = sampleRate;
    m_maxBlockSize = maximumExpectedSamplesPerBlock;
    m_monoScratch.assign((size_t)juce::jmax(1, maximumExpectedSamplesPerBlock), 0.0f);

    // The engine was built for a specific sample rate, so a rate change means
    // a reload rather than a reconfigure; triggered below once the new rate
    // is recorded above.
    m_voice.reset();
    m_qualityScale.store(1.0);
    m_appliedSimFrequency = 0;
    m_highLoadStreak = 0;
    m_lowLoadStreak = 0;

    // The Synthesizer is built for one audio rate, so a rate change needs a
    // rebuild rather than a reconfigure.
    const juce::File script = currentScript();
    if (script.existsAsFile()) loadScript(script);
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

        // Adopt the loaded engine's own rev limit: a note above it destroys
        // pitch via the spark-cut limiter, so the parameter should start at
        // the engine's real value rather than the generic 7000 default.
        // setValueNotifyingHost() is NOT called here -- it takes a
        // CriticalSection and synchronously calls every parameter listener,
        // including the plugin wrapper's host-forwarding, so it is not
        // real-time-safe. This only does a lock-free atomic store; the
        // message-thread timerCallback() does the actual notification.
        m_pendingRevLimitAdoption.store(
            (float)m_voice->revLimitRpm(), std::memory_order_release);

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

void EngineSimAudioProcessor::setAssetRoot(const juce::File &root) {
    const juce::ScopedLock lock(m_pathLock);
    m_assetRoot = root;
}

juce::File EngineSimAudioProcessor::assetRoot() const {
    const juce::ScopedLock lock(m_pathLock);
    return m_assetRoot;
}

juce::File EngineSimAudioProcessor::currentScript() const {
    const juce::ScopedLock lock(m_pathLock);
    return m_scriptFile;
}

void EngineSimAudioProcessor::loadScript(const juce::File &script) {
    juce::File root;
    {
        const juce::ScopedLock lock(m_pathLock);
        m_scriptFile = script;
        root = m_assetRoot;
    }

    if (!script.existsAsFile()) return;

    // Default the asset root to the script's own directory's parent when the
    // host has not told us otherwise. Engine scripts live in assets/ and import
    // from es/, both under the repository root, so the script's grandparent is
    // the usual answer for assets/engines/<set>/<engine>.mr.
    if (root == juce::File()) {
        root = script.getParentDirectory();
        for (int i = 0; i < 3 && root.getChildFile("es").isDirectory() == false; ++i) {
            root = root.getParentDirectory();
        }
        const juce::ScopedLock lock(m_pathLock);
        m_assetRoot = root;
    }

    m_loader.start(script, root, m_hostSampleRate, m_maxBlockSize);
}

void EngineSimAudioProcessor::getStateInformation(juce::MemoryBlock &destData) {
    auto state = apvts.copyState();

    // The script path is state, not an automatable parameter: hosts cannot
    // automate a file and interpolating between two engines is meaningless.
    state.setProperty("scriptPath", currentScript().getFullPathName(), nullptr);
    state.setProperty("assetRoot", assetRoot().getFullPathName(), nullptr);

    if (auto xml = state.createXml()) copyXmlToBinary(*xml, destData);
}

void EngineSimAudioProcessor::setStateInformation(const void *data, int sizeInBytes) {
    auto xml = getXmlFromBinary(data, sizeInBytes);
    if (xml == nullptr) return;

    auto state = juce::ValueTree::fromXml(*xml);
    if (!state.isValid()) return;

    const juce::String scriptPath = state.getProperty("scriptPath", "").toString();
    const juce::String rootPath = state.getProperty("assetRoot", "").toString();

    apvts.replaceState(state);

    if (rootPath.isNotEmpty()) setAssetRoot(juce::File(rootPath));
    if (scriptPath.isNotEmpty()) loadScript(juce::File(scriptPath));
}

juce::AudioProcessor *JUCE_CALLTYPE createPluginFilter() {
    return new EngineSimAudioProcessor();
}
