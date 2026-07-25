#include "PluginProcessor.h"

#include "../../include/units.h"

#include <chrono>
#include <cmath>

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
    // Only a genuine change requires tearing down the current voice.
    // EngineVoice::load() builds the Synthesizer for one specific
    // sampleRate (Engine::createSimulator()'s audio-rate argument), so any
    // rate change always needs a rebuild. Block size is different: SynthTap's
    // FIFO and scratch buffer are sized once, from maxBlockSize, at load time
    // (capacity = max(1024, maxBlockSize * 4)) and are never resized in
    // place. A block-size *decrease* leaves that capacity untouched and still
    // more than sufficient, so it is harmless; but an *increase* past what
    // the FIFO was sized for means a full host block can no longer fit,
    // render()/drain() will silently start padding with silence once the
    // buffer runs dry faster than the synthesizer refills it -- an audible
    // dropout, not just a missed optimization.
    //
    // The guard below is deliberately more conservative than that worst case
    // strictly requires: it rebuilds as soon as the new block size exceeds
    // m_loadedBlockSize (the raw block size the live voice was actually built
    // for), not the FIFO's true capacity headroom (max(1024, m_loadedBlockSize
    // * 4)). E.g. a voice built at 512 has capacity 2048, so a bump to 1024
    // would still fit with no dropout risk -- yet this still forces a
    // reload. That means the check only ever over-triggers (an occasional
    // avoidable reload, and the click that comes with it -- see
    // docs/building-macos.md's "Known limitations"), never under-triggers (an
    // actual dropout), which is the side to err on: comparing against the
    // real capacity instead would be a possible future optimization to avoid
    // some of those reloads, not a correctness fix. So: rebuild on any
    // sample-rate change, or whenever the new block size exceeds the block
    // size the current voice was actually built for; nothing looser than
    // that is correct, and anything stricter (e.g. rebuilding on every call,
    // which is what this used to do) forces a redundant multi-second audible
    // reload on ordinary session-restore and on a buffer-size *decrease*,
    // neither of which needs one. A redundant reload is worse than a missed
    // optimization here: EngineLoader::start() calls stopThread() when a load
    // is already in flight, which blocks whichever thread called
    // prepareToPlay() for as long as the in-flight compile takes to finish.
    const bool needsRebuild =
        sampleRate != m_loadedSampleRate
        || maximumExpectedSamplesPerBlock > m_loadedBlockSize;

    m_hostSampleRate = sampleRate;
    m_maxBlockSize = maximumExpectedSamplesPerBlock;
    m_monoScratch.assign((size_t)juce::jmax(1, maximumExpectedSamplesPerBlock), 0.0f);

    // Recomputed on every call (cheap, sample-rate-only) so the fade always
    // takes NoteGateFadeSeconds of wall-clock time regardless of block size.
    m_noteGateStep =
        (float)(1.0 / juce::jmax(1.0, NoteGateFadeSeconds * sampleRate));

    if (!needsRebuild) return;

    m_voice.reset();
    m_qualityScale.store(1.0);
    m_appliedSimFrequency = 0;
    m_highLoadStreak = 0;
    m_lowLoadStreak = 0;
    m_noteGate = 0.0f;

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

    // Gate on note-held state: the design calls for silence whenever no note
    // is held, but the engine (and its AGC leveler) keeps running regardless
    // -- alwaysRunning is what makes the first note instant, so it stays on.
    // A hard mute against that leveled idle signal would click, hence the
    // linear ramp instead of an instantaneous cut.
    const float target =
        voice->controller().state() == headless::RevController::State::Playing
        ? 1.0f : 0.0f;
    for (int i = 0; i < numSamples; ++i) {
        if (m_noteGate < target) {
            m_noteGate = juce::jmin(target, m_noteGate + m_noteGateStep);
        }
        else if (m_noteGate > target) {
            m_noteGate = juce::jmax(target, m_noteGate - m_noteGateStep);
        }
        out[i] *= m_noteGate;
    }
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
        // the engine's real value rather than the generic default -- but
        // only when the user has not expressed a preference. Without this
        // guard, restoring a session that saved a deliberately-lowered rev
        // limit would restore that value via apvts.replaceState() and then
        // have this same swap-adoption immediately overwrite it once the
        // restored script finishes loading. Comparing against the default is
        // an existing cached atomic read (m_revLimit->load(), already done
        // every block below) plus one float comparison -- no new lock or
        // allocation, so this adds no real audio-thread work.
        // setValueNotifyingHost() is NOT called here -- it takes a
        // CriticalSection and synchronously calls every parameter listener,
        // including the plugin wrapper's host-forwarding, so it is not
        // real-time-safe. This only does a lock-free atomic store; the
        // message-thread timerCallback() does the actual notification.
        if (std::fabs(m_revLimit->load() - params::revLimitDefaultRpm) < 1.0f) {
            m_pendingRevLimitAdoption.store(
                (float)m_voice->revLimitRpm(), std::memory_order_release);
        }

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
    if (!script.existsAsFile()) {
        // Do NOT assign m_scriptFile here: a path that never reaches the
        // loader must not become "the current script" for either
        // prepareToPlay()'s reload check or getStateInformation()'s
        // persistence -- otherwise a single bad path silently survives into
        // saved state and comes back as total silence with no diagnostic on
        // restore. Surface the failure through m_pathError instead, which
        // loadError() folds in below.
        const juce::ScopedLock lock(m_pathLock);
        m_pathError = "Script file does not exist: " + script.getFullPathName();
        return;
    }

    juce::File root;
    {
        const juce::ScopedLock lock(m_pathLock);
        m_scriptFile = script;
        m_pathError.clear();
        root = m_assetRoot;
    }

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

    // Snapshot what this load actually targets so prepareToPlay() can tell a
    // genuine rate/block-size change from a redundant repeat later -- see the
    // member comment in the header.
    m_loadedSampleRate = m_hostSampleRate;
    m_loadedBlockSize = m_maxBlockSize;

    m_loader.start(script, root, m_hostSampleRate, m_maxBlockSize);
}

juce::String EngineSimAudioProcessor::loadError() const {
    {
        const juce::ScopedLock lock(m_pathLock);
        if (m_pathError.isNotEmpty()) return m_pathError;
    }
    return m_loader.lastError();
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
