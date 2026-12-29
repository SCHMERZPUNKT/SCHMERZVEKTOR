#include "ScProcessor.h"

#include <cmath>
#include <cstdlib>

#include "ScEditor.h"

namespace {
constexpr int kStateVersion = 1;
constexpr juce::int64 kMaxUserFile = 4 * 1024 * 1024;

juce::PropertiesFile::Options settingsOptions() {
    juce::PropertiesFile::Options options;
    options.applicationName = "SCHMERZVEKTOR";
    options.folderName = ".config/SCHMERZVEKTOR";  // on Linux relative to the home directory; on macOS under Application Support
    options.filenameSuffix = "settings";
    options.osxLibrarySubFolder = "Application Support";
    return options;
}

juce::File dataFolder() { return juce::File::getSpecialLocation(juce::File::userHomeDirectory).getChildFile(".local/share/SCHMERZVEKTOR"); }
}  // namespace

ScProcessor::ScProcessor()
    : AudioProcessor(BusesProperties().withOutput("Output", juce::AudioChannelSet::stereo(), true)), library_(sv::PresetLibrary::defaultRoot()) {
    settings_.setStorageParameters(settingsOptions());
    outputGain_ = new juce::AudioParameterFloat(juce::ParameterID{"outputGainDb", 1}, "Output Gain",
                                                juce::NormalisableRange<float>(-24.0f, 24.0f, 0.1f), 0.0f,
                                                juce::AudioParameterFloatAttributes().withLabel("dB"));
    addParameter(outputGain_);
    for (std::size_t i = 0; i < kCcControls.size(); ++i) {
        const auto& c = kCcControls[i];
        ccParameters_[i] = new juce::AudioParameterInt(juce::ParameterID{"cc" + juce::String(c.cc), 1}, juce::String(c.name) + " (CC " + juce::String(c.cc) + ")", 0, 127, c.initial);
        addParameter(ccParameters_[i]);
        ccParameters_[i]->addListener(this);
    }
    refreshLibrary();
    runroot_ = dataFolder().getChildFile("run").getChildFile(juce::Uuid().toDashedString());
    runroot_.createDirectory();
}

ScProcessor::~ScProcessor() {
    for (auto* parameter : ccParameters_) parameter->removeListener(this);
    {
        const std::lock_guard life(lifeMutex_);
        const juce::SpinLock::ScopedLockType lock(engineLock_);
        engine_.stop();
    }
    runroot_.deleteRecursively();
}

juce::File ScProcessor::rootfs() const {
    auto& self = const_cast<ScProcessor&>(*this);
    const juce::String stored = self.settings_.getUserSettings()->getValue("rootfs");
    if (stored.isNotEmpty()) return juce::File(stored);
    if (const char* fromEnvironment = std::getenv("SCHMERZVEKTOR_ROOTFS")) return juce::File(juce::String(fromEnvironment));
    return dataFolder().getChildFile("rootfs");
}

void ScProcessor::setRootfs(const juce::File& folder) {
    {
        const std::lock_guard life(lifeMutex_);
        settings_.getUserSettings()->setValue("rootfs", folder.getFullPathName());
        settings_.saveIfNeeded();
    }
    refreshLibrary();
    startEngine();
}

int ScProcessor::latencyChoice() const {
    if (const char* forced = std::getenv("SCHMERZVEKTOR_LATENCY")) return juce::jlimit(0, static_cast<int>(kLatencyFrames.size()) - 1, std::atoi(forced));
    auto& self = const_cast<ScProcessor&>(*this);
    return juce::jlimit(0, static_cast<int>(kLatencyFrames.size()) - 1, self.settings_.getUserSettings()->getIntValue("latencyMode", 2));
}

void ScProcessor::setLatencyChoice(int choice) {  // the user's choice in the editor: saved
    {
        const std::lock_guard life(lifeMutex_);
        settings_.getUserSettings()->setValue("latencyMode", choice);
        settings_.saveIfNeeded();
    }
    applyLatency();
}

void ScProcessor::applyLatency() {  // makes the current choice (saved, or forced by SCHMERZVEKTOR_LATENCY for tests) take effect; saves nothing
    const int frames = kLatencyFrames[static_cast<std::size_t>(latencyChoice())];
    {
        const std::lock_guard life(lifeMutex_);
        engine_.setTargetFill(static_cast<std::size_t>(frames));
    }
    setLatencySamples(static_cast<int>(std::lround(frames / ratio_)));
}

void ScProcessor::refreshLibrary() {
    const std::string folder = sv::Engine::findPresetFolder(rootfs().getFullPathName().toStdString());
    library_.setFactoryFolder(folder);
    library_.rescan();
    {
        const std::lock_guard lk(presetMutex_);
        programs_ = library_.entries();
    }
    updateHostDisplay(juce::AudioProcessor::ChangeDetails().withProgramChanged(true));
}

int ScProcessor::getNumPrograms() { const std::lock_guard lk(presetMutex_); return std::max<int>(1, static_cast<int>(programs_.size())); }

const juce::String ScProcessor::getProgramName(int index) {
    const std::lock_guard lk(presetMutex_);
    return index >= 0 && index < static_cast<int>(programs_.size()) ? juce::String::fromUTF8(programs_[static_cast<std::size_t>(index)].name.c_str()) : juce::String();
}

juce::String ScProcessor::selectedName() const { const std::lock_guard lk(presetMutex_); return selectedName_; }

void ScProcessor::setCurrentProgram(int index) {  // from the host: the same as choosing it in the browser
    sv::PresetLibrary::Entry entry;
    {
        const std::lock_guard lk(presetMutex_);
        if (index < 0 || index >= static_cast<int>(programs_.size())) return;
        entry = programs_[static_cast<std::size_t>(index)];
    }
    loadLibraryPreset(entry);
}

// Reads the preset, stores it as the file the instrument is served as its preset 150, and has the audio thread select it. The instrument
// loads it in 10 to 50 ms, replacing its knob values. (The plugin's ten knob parameters do not follow that; a value the host changes later is sent, after a short pause so it is not overwritten.)
juce::String ScProcessor::loadLibraryPreset(const sv::PresetLibrary::Entry& entry) {
    std::string text;
    try {
        text = library_.load(entry);
    } catch (const std::exception& e) {
        return juce::String("Cannot load ") + juce::String::fromUTF8(entry.name.c_str()) + ": " + e.what();
    }
    int index = -1;
    for (std::size_t i = 0; i < library_.entries().size(); ++i)
        if (library_.entries()[i].file == entry.file) { index = static_cast<int>(i); break; }
    {
        const std::lock_guard lk(presetMutex_);
        selectedText_ = text;
        selectedName_ = juce::String::fromUTF8(entry.name.c_str());
    }
    selected_ = index;
    if (started_ && !engine_.storePreset(text)) return "Cannot store the preset for the instrument";
    presetPending_ = true;
    return {};
}

bool ScProcessor::browserVisible() const {
    if (const char* forced = std::getenv("SCHMERZVEKTOR_BROWSER")) return std::atoi(forced) != 0;  // for tests: not saved
    auto& self = const_cast<ScProcessor&>(*this);
    return self.settings_.getUserSettings()->getBoolValue("browserVisible", true);
}
bool ScProcessor::keyboardVisible() const {
    if (const char* forced = std::getenv("SCHMERZVEKTOR_KEYBOARD")) return std::atoi(forced) != 0;  // for tests: not saved
    auto& self = const_cast<ScProcessor&>(*this);
    return self.settings_.getUserSettings()->getBoolValue("keyboardVisible", true);
}
void ScProcessor::setKeyboardVisible(bool visible) {
    settings_.getUserSettings()->setValue("keyboardVisible", visible);
    settings_.saveIfNeeded();
}
void ScProcessor::setBrowserVisible(bool visible) {
    settings_.getUserSettings()->setValue("browserVisible", visible);
    settings_.saveIfNeeded();
}

void ScProcessor::parameterValueChanged(int index, float) {
    // `index` counts all parameters: the output gain is first, then the controls
    const int i = index - 1;
    if (!restoringState_ && i >= 0 && static_cast<std::size_t>(i) < ccDirty_.size()) ccDirty_[static_cast<std::size_t>(i)] = true;
}

// The instrument keeps its tempo mode (standalone, send, receive = 0, 1, 2) in its settings file and reads it at start-up. A
// partial file makes it misbehave, so a missing one is written whole, with the instrument's own default values.
void ScProcessor::setTempoFollowsMidiClock() {
    const juce::File file = runroot_.getChildFile("tmp/vector/presets/settings");
    juce::String text = file.existsAsFile() ? file.loadFileAsString() : juce::String(
        "arpInputMidiChannel=0.000000\narpOutputMidiChannel=1.000000\ncornerSelectHold=0.000000\ndefaultBPM=120.000000\n"
        "defaultPresetCategory=0.000000\ndefaultPresetIndex=1.000000\nenableMPE=0.000000\nencoderSpeed=1.000000\nfixedVelocity=0.000000\n"
        "forwardMidiNotes=0.000000\nhideMidiPopup=0.000000\ninputMidiChannel=0.000000\nmidiThroughActive=0.000000\nmodulatorsDivision=1.000000\n"
        "outputArpNotes=1.000000\noutputMidiChannel=1.000000\npitchBendSemitones=2.000000\nscreenBrightness=10.000000\ntempoSync=0.000000\ntuning=0.000000\n");
    juce::StringArray lines = juce::StringArray::fromLines(text);
    lines.removeEmptyStrings();  // a blank line at the end stops the instrument reading its settings
    bool found = false;
    for (auto& line : lines) if (line.startsWith("tempoSync=")) { line = "tempoSync=2.000000"; found = true; }
    if (!found) lines.add("tempoSync=2.000000");
    file.getParentDirectory().createDirectory();
    file.replaceWithText(lines.joinIntoString("\n") + "\n", false, false, "\n");  // the instrument reads LF only
}

void ScProcessor::startEngine() {
    const std::lock_guard life(lifeMutex_);
    sv::Engine::Config config;
    config.rootfs = rootfs().getFullPathName().toStdString();
    config.runroot = runroot_.getFullPathName().toStdString();
    config.targetFill = static_cast<std::size_t>(kLatencyFrames[static_cast<std::size_t>(latencyChoice())]);
    const juce::SpinLock::ScopedLockType lock(engineLock_);  // the audio thread skips blocks while the engine is replaced
    engine_.stop();
    if (!rootfs().getChildFile("root").isDirectory()) return;  // nothing to run yet: the status line says so
    resendAll_ = true;
    setTempoFollowsMidiClock();
    engine_.start(std::move(config));
    std::string text;
    { const std::lock_guard lk(presetMutex_); text = selectedText_; }
    if (!text.empty()) engine_.storePreset(text);  // chosen before the instrument started, or saved with the project
}

void ScProcessor::prepareToPlay(double sampleRate, int samplesPerBlock) {
    ratio_ = sv::Engine::kSampleRate / sampleRate;
    for (auto& resampler : resamplers_) resampler.reset();
    const auto capacity = static_cast<std::size_t>(std::ceil(4 * samplesPerBlock * ratio_) + 64);
    for (auto& fifo : fifo_) fifo.assign(capacity, 0.0f);
    scratchRight_.assign(capacity, 0.0f);
    fifoCount_ = 0; nextTick_ = 0;
    gapAverage_ = 1e9; calls_ = 0; lastCall_ = {}; looksOffline_ = false; skipped_ = 0; holdFrames_ = 0;
    discardLeft_.assign(4096, 0.0f); discardRight_.assign(4096, 0.0f);
    bool first;
    {
        const std::lock_guard life(lifeMutex_);
        first = !started_;
        started_ = true;
    }
    if (first) startEngine();
    applyLatency();
}

void ScProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) {
    juce::ScopedNoDenormals noDenormals;
    buffer.clear();
    const int frames = buffer.getNumSamples();

    // Offline rendering (bounce, export, freeze): the host says so, or it calls much faster than real time.
    // (the time between the end of the last call and the start of this one: the host's own pace, not our waiting)
    struct EndStamp { std::chrono::steady_clock::time_point& t; ~EndStamp() { t = std::chrono::steady_clock::now(); } } endStamp{lastCall_};
    if (calls_ > 0) {
        const double gap = std::chrono::duration<double>(std::chrono::steady_clock::now() - lastCall_).count();
        gapAverage_ = calls_ == 1 ? gap : 0.9 * gapAverage_ + 0.1 * gap;
    }
    ++calls_;
    const bool declared = isNonRealtime();
    const double blockSeconds = frames / getSampleRate();
    // Calls much faster than the audio plays: an offline render. Once seen it stays (until the host prepares the plugin again): a
    // heavy bounce can run at nearly real-time pace, and then must still be treated as offline. The price, for a live host that
    // happened to burst at the start, is that a late block is waited for (at most 200 ms) instead of being silence.
    if (calls_ >= 3 && gapAverage_ < 0.4 * blockSeconds) looksOffline_ = true;
    const bool offline = declared || looksOffline_;
    offline_.store(offline, std::memory_order_relaxed);

    const juce::SpinLock::ScopedTryLockType lock(engineLock_);
    if (!lock.isLocked()) return;
    if (engine_.state() != sv::Engine::State::Running) {
        // Live, the first blocks are silence while the instrument starts. An offline render starts at once and must not lose
        // its beginning: it waits for the instrument.
        for (int waited = 0; offline && engine_.state() == sv::Engine::State::Starting && waited < (declared ? 60000 : 10000); waited += 5) juce::Thread::sleep(5);
        if (engine_.state() != sv::Engine::State::Running) { skipped_ += frames * ratio_; return; }
    }
    if (skipped_ > 0) {
        // A few blocks went by as silence before the instrument was ready (a host that renders offline without saying so, in its
        // first calls). The instrument's audio starts at its frame 0, so drop as much of it, to keep the host's timeline and the
        // instrument's the same. A live host that waited seconds is not re-aligned: that would stall.
        if (skipped_ <= 4096) {
            for (double left = skipped_; left >= 1.0;) {
                const auto n = static_cast<std::size_t>(std::min(left, 4096.0));
                engine_.readAudioWaiting(discardLeft_.data(), discardRight_.data(), n, 10000);
                left -= static_cast<double>(n);
            }
        }
        skipped_ = 0;
    }

    keyboardState_.processNextMidiBuffer(midi, 0, frames, true);  // notes played in the editor
    if (resendAll_.exchange(false)) {  // a fresh instrument is at its own initial values and preset
        for (std::size_t i = 0; i < ccParameters_.size(); ++i)
            if (ccParameters_[i]->get() != kCcControls[i].initial) ccDirty_[i] = true;
        { const std::lock_guard lk(presetMutex_); if (!selectedText_.empty()) presetPending_ = true; }
    }
    if (presetPending_.exchange(false)) {
        engine_.selectStoredPreset(-fifoCount_);
        holdFrames_ = 0.3 * getSampleRate();  // the preset replaces the knob values: re-send ours after it has loaded
    }
    if (holdFrames_ > 0) holdFrames_ -= frames;
    for (std::size_t i = 0; i < ccParameters_.size() && holdFrames_ <= 0; ++i)
        if (ccDirty_[i].exchange(false)) {
            const std::uint8_t cc[3] = {0xB0, static_cast<std::uint8_t>(kCcControls[i].cc), static_cast<std::uint8_t>(ccParameters_[i]->get())};
            engine_.sendMidi(cc, 3, -fifoCount_);
        }
    // Event positions are on the host's timeline: the offset in the block, less the frames already taken from the engine for resampling.
    for (const auto metadata : midi) {
        const juce::MidiMessage message = metadata.getMessage();
        const auto size = static_cast<std::size_t>(message.getRawDataSize());
        if (message.isMidiClock()) continue;  // the host's tempo is sent below; a second clock would double it
        if (size <= 3) engine_.sendMidi(message.getRawData(), size, metadata.samplePosition * ratio_ - fifoCount_);
    }
    {  // MIDI clock (24 per quarter note) from the host's tempo; the instrument is set to follow it (see startEngine)
        double bpm = 120;  // shortcut: no host tempo (standalone, some hosts) means 120, the instrument's own default; no Start/Stop sent
        if (auto* head = getPlayHead()) if (const auto position = head->getPosition()) if (const auto host = position->getBpm(); host && *host > 0) bpm = *host;
        const double perTick = getSampleRate() * 60.0 / (bpm * 24.0);
        const bool running = engine_.state() == sv::Engine::State::Running;  // ticks queued while it boots would arrive as one burst
        double at = nextTick_;
        for (; at < frames; at += perTick) {
            const std::uint8_t tick = 0xF8;
            if (running) engine_.sendMidi(&tick, 1, at * ratio_ - fifoCount_);
        }
        nextTick_ = at - frames;
    }

    const auto read = [&](float* l, float* r, std::size_t n) {
        const bool direct = engine_.targetFill() == 0;  // nothing is rendered ahead: wait for what this block needs
        return offline || direct ? engine_.readAudioWaiting(l, r, n, declared ? kOfflineWaitMs : 200) : engine_.readAudio(l, r, n);
    };
    float* left = buffer.getWritePointer(0);
    float* right = buffer.getNumChannels() > 1 ? buffer.getWritePointer(1) : scratchRight_.data();
    if (std::abs(ratio_ - 1.0) < 1e-9) {
        read(left, right, static_cast<std::size_t>(frames));
    } else {
        const int needed = static_cast<int>(std::ceil(frames * ratio_)) + 2;
        if (needed > static_cast<int>(fifo_[0].size())) return;  // a block far larger than announced: skip rather than allocate here
        if (fifoCount_ < needed) {
            read(fifo_[0].data() + fifoCount_, fifo_[1].data() + fifoCount_, static_cast<std::size_t>(needed - fifoCount_));
            fifoCount_ = needed;
        }
        const int used = resamplers_[0].process(ratio_, fifo_[0].data(), left, frames);
        resamplers_[1].process(ratio_, fifo_[1].data(), right, frames);
        const int remaining = std::max(0, fifoCount_ - used);
        for (auto& fifo : fifo_) std::memmove(fifo.data(), fifo.data() + used, static_cast<std::size_t>(remaining) * sizeof(float));
        fifoCount_ = remaining;
    }
    buffer.applyGain(juce::Decibels::decibelsToGain(outputGain_->get()));
}

// The files the instrument writes under its /tmp (its settings and the presets saved in it) travel with the project. What
// is only in its memory, such as unsaved edits to the current sound, does not.
void ScProcessor::packUserData(juce::ValueTree& into) {
    const juce::File base = runroot_.getChildFile("tmp/vector");
    for (const auto& file : base.findChildFiles(juce::File::findFiles, true)) {
        if (file.getSize() > kMaxUserFile) continue;
        juce::MemoryBlock content;
        if (!file.loadFileAsData(content)) continue;
        juce::MemoryOutputStream compressed;
        {
            juce::GZIPCompressorOutputStream gzip(compressed, 9);
            gzip.write(content.getData(), content.getSize());
        }
        juce::ValueTree child("file");
        child.setProperty("path", file.getRelativePathFrom(base), nullptr);
        child.setProperty("size", static_cast<juce::int64>(content.getSize()), nullptr);
        child.setProperty("data", compressed.getMemoryBlock().toBase64Encoding(), nullptr);
        into.appendChild(child, nullptr);
    }
}

void ScProcessor::unpackUserData(const juce::ValueTree& from) {
    const juce::File base = runroot_.getChildFile("tmp/vector");
    base.deleteRecursively();
    for (const auto& child : from) {
        if (!child.hasType("file")) continue;
        const juce::String relative = child.getProperty("path").toString();
        if (relative.isEmpty() || juce::File::isAbsolutePath(relative) || relative.contains("..")) continue;  // stays inside the folder
        juce::MemoryBlock compressed;
        if (!compressed.fromBase64Encoding(child.getProperty("data").toString())) continue;
        juce::MemoryInputStream input(compressed, false);
        juce::GZIPDecompressorInputStream gzip(input);
        const auto size = static_cast<juce::int64>(child.getProperty("size"));
        if (size < 0 || size > kMaxUserFile) continue;
        juce::MemoryBlock content;
        content.setSize(static_cast<size_t>(size));
        if (gzip.read(content.getData(), static_cast<int>(size)) != static_cast<int>(size)) continue;
        const juce::File target = base.getChildFile(relative);
        target.getParentDirectory().createDirectory();
        target.replaceWithData(content.getData(), content.getSize());
    }
}

void ScProcessor::getStateInformation(juce::MemoryBlock& destData) {
    juce::ValueTree state("SchmerzVektor");
    state.setProperty("version", kStateVersion, nullptr);
    state.setProperty("outputGainDb", outputGain_->get(), nullptr);
    {
        const std::lock_guard lk(presetMutex_);
        if (!selectedText_.empty()) {  // the loaded preset itself, so the project does not depend on the library staying as it is
            juce::ValueTree child("preset");
            child.setProperty("name", selectedName_, nullptr);
            child.setProperty("text", juce::String::fromUTF8(selectedText_.c_str()), nullptr);
            state.appendChild(child, nullptr);
        }
    }
    for (std::size_t i = 0; i < ccParameters_.size(); ++i) state.setProperty("cc" + juce::String(kCcControls[i].cc), ccParameters_[i]->get(), nullptr);
    {
        const std::lock_guard life(lifeMutex_);
        packUserData(state);
    }
    if (const auto xml = state.createXml()) copyXmlToBinary(*xml, destData);
}

void ScProcessor::setStateInformation(const void* data, int sizeInBytes) {
    const auto xml = getXmlFromBinary(data, sizeInBytes);
    if (!xml) return;
    const juce::ValueTree state = juce::ValueTree::fromXml(*xml);
    if (!state.hasType("SchmerzVektor")) return;
    restoringState_ = true;
    if (const juce::var gain = state.getProperty("outputGainDb"); !gain.isVoid()) *outputGain_ = static_cast<float>(gain);
    for (std::size_t i = 0; i < ccParameters_.size(); ++i)
        if (const juce::var v = state.getProperty("cc" + juce::String(kCcControls[i].cc)); !v.isVoid()) *ccParameters_[i] = static_cast<int>(v);
    restoringState_ = false;
    for (const auto& child : state)
        if (child.hasType("preset")) {
            const std::lock_guard lk(presetMutex_);
            selectedName_ = child.getProperty("name").toString();
            selectedText_ = child.getProperty("text").toString().toStdString();
            selected_ = -1;
            for (std::size_t i = 0; i < programs_.size(); ++i) if (programs_[i].name == selectedName_.toStdString()) { selected_ = static_cast<int>(i); break; }
        }
    resendAll_ = true;  // the restored values go to the instrument once it runs
    bool running;
    {
        const std::lock_guard life(lifeMutex_);
        running = started_;
        if (running) {
            const juce::SpinLock::ScopedLockType lock(engineLock_);
            engine_.stop();  // the instrument reads its files at start
        }
        unpackUserData(state);
    }
    if (running) startEngine();
}

juce::String ScProcessor::statusText() const {
    if (!rootfs().getChildFile("root").isDirectory()) return "no instrument filesystem at " + rootfs().getFullPathName();
    const std::lock_guard life(lifeMutex_);
    juce::String text = juce::String(engine_.status());
    if (engine_.state() == sv::Engine::State::Running)
    {
        const auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration<double>(now - loadAt_).count() >= 1.0) { load_ = const_cast<sv::Engine&>(engine_).takeLoad(); loadAt_ = now; }
        text += juce::String(offline_.load(std::memory_order_relaxed) ? " | offline render" : "") +
                (engine_.targetFill() == 0 ? juce::String(" | direct") : " | latency " + juce::String(1000.0 * static_cast<double>(engine_.targetFill()) / sv::Engine::kSampleRate, 0) + " ms") +
                " | render " + juce::String(juce::roundToInt(load_.render * 100.0)) + "% of real time, " + juce::String(load_.cores, 1) + " cores | underruns " +
                juce::String(static_cast<juce::int64>(engine_.underruns()));
    }
    return text;
}

juce::AudioProcessorEditor* ScProcessor::createEditor() { return new ScEditor(*this); }

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new ScProcessor(); }
