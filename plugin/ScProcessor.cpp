#include "ScProcessor.h"

#include <cmath>
#include <cstdlib>

#include "ScEditor.h"

namespace {
constexpr int kStateVersion = 1;
constexpr juce::int64 kMaxUserFile = 4 * 1024 * 1024;

juce::PropertiesFile::Options settingsOptions() {
    juce::PropertiesFile::Options options;
    options.applicationName = "SCHMERZVECTOR";
    options.folderName = ".config/SCHMERZVECTOR";  // on Linux relative to the home directory; on macOS under Application Support
    options.filenameSuffix = "settings";
    options.osxLibrarySubFolder = "Application Support";
    return options;
}

juce::File dataFolder() { return juce::File::getSpecialLocation(juce::File::userHomeDirectory).getChildFile(".local/share/SCHMERZVECTOR"); }
}  // namespace

ScProcessor::ScProcessor() : AudioProcessor(BusesProperties().withOutput("Output", juce::AudioChannelSet::stereo(), true)) {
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
    if (const char* fromEnvironment = std::getenv("SCHMERZVECTOR_ROOTFS")) return juce::File(juce::String(fromEnvironment));
    return dataFolder().getChildFile("rootfs");
}

void ScProcessor::setRootfs(const juce::File& folder) {
    {
        const std::lock_guard life(lifeMutex_);
        settings_.getUserSettings()->setValue("rootfs", folder.getFullPathName());
        settings_.saveIfNeeded();
    }
    startEngine();
}

int ScProcessor::latencyChoice() const {
    if (const char* forced = std::getenv("SCHMERZVECTOR_LATENCY")) return juce::jlimit(0, static_cast<int>(kLatencyFrames.size()) - 1, std::atoi(forced));
    auto& self = const_cast<ScProcessor&>(*this);
    return juce::jlimit(0, static_cast<int>(kLatencyFrames.size()) - 1, self.settings_.getUserSettings()->getIntValue("latency", 1));
}

void ScProcessor::setLatencyChoice(int choice) {
    {
        const std::lock_guard life(lifeMutex_);
        settings_.getUserSettings()->setValue("latency", choice);
        settings_.saveIfNeeded();
        engine_.setTargetFill(static_cast<std::size_t>(kLatencyFrames[static_cast<std::size_t>(choice)]));
    }
    setLatencySamples(static_cast<int>(std::lround(kLatencyFrames[static_cast<std::size_t>(choice)] / ratio_)));
}

void ScProcessor::parameterValueChanged(int index, float) {
    // `index` counts all parameters: the output gain is first, then the controls
    const int i = index - 1;
    if (!restoringState_ && i >= 0 && static_cast<std::size_t>(i) < ccDirty_.size()) ccDirty_[static_cast<std::size_t>(i)] = true;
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
    engine_.start(std::move(config));
}

void ScProcessor::prepareToPlay(double sampleRate, int samplesPerBlock) {
    ratio_ = sv::Engine::kSampleRate / sampleRate;
    for (auto& resampler : resamplers_) resampler.reset();
    const auto capacity = static_cast<std::size_t>(std::ceil(4 * samplesPerBlock * ratio_) + 64);
    for (auto& fifo : fifo_) fifo.assign(capacity, 0.0f);
    scratchRight_.assign(capacity, 0.0f);
    fifoCount_ = 0;
    bool first;
    {
        const std::lock_guard life(lifeMutex_);
        first = !started_;
        started_ = true;
    }
    if (first) startEngine();
    setLatencyChoice(latencyChoice());
}

void ScProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) {
    juce::ScopedNoDenormals noDenormals;
    buffer.clear();
    const juce::SpinLock::ScopedTryLockType lock(engineLock_);
    if (!lock.isLocked() || engine_.state() != sv::Engine::State::Running) return;

    if (resendAll_.exchange(false))  // a fresh instrument is at its own initial values
        for (std::size_t i = 0; i < ccParameters_.size(); ++i)
            if (ccParameters_[i]->get() != kCcControls[i].initial) ccDirty_[i] = true;
    for (std::size_t i = 0; i < ccParameters_.size(); ++i)
        if (ccDirty_[i].exchange(false)) {
            const std::uint8_t cc[3] = {0xB0, static_cast<std::uint8_t>(kCcControls[i].cc), static_cast<std::uint8_t>(ccParameters_[i]->get())};
            engine_.sendMidi(cc, 3, 0);
        }
    keyboardState_.processNextMidiBuffer(midi, 0, buffer.getNumSamples(), true);  // notes played in the editor
    for (const auto metadata : midi) {
        const juce::MidiMessage message = metadata.getMessage();
        const auto size = static_cast<std::size_t>(message.getRawDataSize());
        if (size <= 3) engine_.sendMidi(message.getRawData(), size, metadata.samplePosition * ratio_);
    }

    const int frames = buffer.getNumSamples();
    const bool offline = isNonRealtime();  // a bounce asks for audio faster than it is made: wait for it. Live, a late block is silence.
    offline_.store(offline, std::memory_order_relaxed);
    const auto read = [&](float* l, float* r, std::size_t n) { return offline ? engine_.readAudioWaiting(l, r, n, kOfflineWaitMs) : engine_.readAudio(l, r, n); };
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
    juce::ValueTree state("SchmerzVector");
    state.setProperty("version", kStateVersion, nullptr);
    state.setProperty("outputGainDb", outputGain_->get(), nullptr);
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
    if (!state.hasType("SchmerzVector")) return;
    restoringState_ = true;
    if (const juce::var gain = state.getProperty("outputGainDb"); !gain.isVoid()) *outputGain_ = static_cast<float>(gain);
    for (std::size_t i = 0; i < ccParameters_.size(); ++i)
        if (const juce::var v = state.getProperty("cc" + juce::String(kCcControls[i].cc)); !v.isVoid()) *ccParameters_[i] = static_cast<int>(v);
    restoringState_ = false;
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
        text += juce::String(offline_.load(std::memory_order_relaxed) ? " | offline render" : "") + " | latency " +
                juce::String(1000.0 * static_cast<double>(engine_.targetFill()) / sv::Engine::kSampleRate, 0) + " ms | underruns " +
                juce::String(static_cast<juce::int64>(engine_.underruns()));
    return text;
}

juce::AudioProcessorEditor* ScProcessor::createEditor() { return new ScEditor(*this); }

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new ScProcessor(); }
