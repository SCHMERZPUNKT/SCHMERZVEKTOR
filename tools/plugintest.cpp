// Headless test of the built plugin, hosted the way a DAW would: loads the VST3, runs it in real time, plays middle C, saves the
// state, loads it into a fresh instance and plays again, then renders a few seconds offline (non-real-time). Prints level and
// pitch of each take and writes them as WAV files.
//   plugintest <plugin.vst3> <out-prefix>        PT_RATE=48000 (host sample rate), PT_BLOCK=512
#include <chrono>
#include <functional>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_processors/juce_audio_processors.h>

namespace {
const double kRate = std::getenv("PT_RATE") ? std::atof(std::getenv("PT_RATE")) : 48000.0;
const int kBlock = std::getenv("PT_BLOCK") ? std::atoi(std::getenv("PT_BLOCK")) : 512;
using Clock = std::chrono::steady_clock;

class Host {
public:
    explicit Host(juce::AudioPluginInstance& plugin) : plugin_(plugin) {
        plugin_.setPlayConfigDetails(0, 2, kRate, kBlock);
        plugin_.prepareToPlay(kRate, kBlock);
        next_ = Clock::now();
    }
    ~Host() { plugin_.releaseResources(); }

    // `seconds` of audio; in real time unless `offline`.
    void run(double seconds, juce::AudioBuffer<float>* record = nullptr, bool offline = false) {
        plugin_.setNonRealtime(offline);
        const int blocks = static_cast<int>(seconds * kRate / kBlock);
        juce::AudioBuffer<float> buffer(2, kBlock);
        for (int b = 0; b < blocks; ++b) {
            if (!offline) {
                next_ += std::chrono::microseconds(static_cast<long>(1e6 * kBlock / kRate));
                std::this_thread::sleep_until(next_);
            }
            buffer.clear();
            plugin_.processBlock(buffer, midi_);
            midi_.clear();
            if (record) {
                const int at = record->getNumSamples();
                record->setSize(2, at + kBlock, true);
                for (int ch = 0; ch < 2; ++ch) record->copyFrom(ch, at, buffer, ch, 0, kBlock);
            }
        }
        next_ = Clock::now();
    }
    void send(const juce::MidiMessage& message) { midi_.addEvent(message, 0); }

private:
    juce::AudioPluginInstance& plugin_;
    juce::MidiBuffer midi_;
    Clock::time_point next_;
};

void report(const char* label, const juce::AudioBuffer<float>& take, const juce::File& file) {
    const float* left = take.getReadPointer(0);
    const int n = take.getNumSamples();
    float peak = 0;
    for (int i = 0; i < n; ++i) peak = std::max(peak, std::abs(left[i]));
    // Fundamental from the autocorrelation over 0.2 s of the note: the shortest lag that correlates nearly as well as the best.
    const int start = static_cast<int>(0.5 * kRate), length = static_cast<int>(0.2 * kRate);
    const int minLag = static_cast<int>(kRate / 1000), maxLag = static_cast<int>(kRate / 60);
    std::vector<double> correlation(static_cast<std::size_t>(maxLag), 0.0);
    double best = 0;
    for (int lag = minLag; lag < maxLag && start + length + lag < n; ++lag) {
        double sum = 0;
        for (int i = 0; i < length; ++i) sum += left[start + i] * left[start + i + lag];
        correlation[static_cast<std::size_t>(lag)] = sum;
        best = std::max(best, sum);
    }
    int bestLag = 0;
    for (int lag = minLag + 1; lag + 1 < maxLag && !bestLag; ++lag) {
        const double c = correlation[static_cast<std::size_t>(lag)];
        if (c >= 0.9 * best && c >= correlation[static_cast<std::size_t>(lag - 1)] && c >= correlation[static_cast<std::size_t>(lag + 1)]) bestLag = lag;
    }
    std::printf("%s: %.1f s, peak %.3f, fundamental %.1f Hz\n", label, n / kRate, peak, bestLag ? kRate / bestLag : 0.0);
    juce::WavAudioFormat wav;
    file.deleteFile();
    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
    const auto options = juce::AudioFormatWriterOptions{}.withSampleRate(kRate).withNumChannels(2).withBitsPerSample(24);
    if (stream) if (auto writer = wav.createWriterFor(stream, options)) writer->writeFromAudioSampleBuffer(take, 0, n);
}

std::unique_ptr<juce::AudioPluginInstance> load(juce::AudioPluginFormatManager& formats, const juce::String& path) {
    juce::OwnedArray<juce::PluginDescription> found;
    for (auto* format : formats.getFormats()) format->findAllTypesForFile(found, path);
    if (found.isEmpty()) return nullptr;
    juce::String error;
    auto instance = formats.createPluginInstance(*found[0], kRate, kBlock, error);
    if (!instance) std::fprintf(stderr, "cannot load: %s\n", error.toRawUTF8());
    return instance;
}

void playNote(Host& host, juce::AudioBuffer<float>& take) {
    host.send(juce::MidiMessage::noteOn(1, 60, static_cast<juce::uint8>(100)));
    host.run(1.5, &take);
    host.send(juce::MidiMessage::noteOff(1, 60));
    host.run(1.0, &take);
}
}  // namespace

// Offline render from a fresh instance, started at once (as a bounce does): a note on at sample `on`, off one second later.
juce::AudioBuffer<float> bounce(juce::AudioPluginFormatManager& formats, const juce::String& path, int block, int on, double seconds, bool declare,
                                const std::function<void(juce::AudioPluginInstance&)>& beforeStart = nullptr) {
    auto plugin = load(formats, path);
    const int total = static_cast<int>(seconds * kRate);
    juce::AudioBuffer<float> out(2, (total + block - 1) / block * block);
    if (!plugin) return out;
    if (beforeStart) beforeStart(*plugin);
    plugin->setPlayConfigDetails(0, 2, kRate, block);
    plugin->prepareToPlay(kRate, block);
    plugin->setNonRealtime(declare);
    juce::AudioBuffer<float> buffer(2, block);
    for (int pos = 0; pos < total; pos += block) {
        juce::MidiBuffer midi;
        const int off = on - pos, offEnd = on + static_cast<int>(kRate) - pos;
        if (off >= 0 && off < block) midi.addEvent(juce::MidiMessage::noteOn(1, 60, static_cast<juce::uint8>(100)), off);
        if (offEnd >= 0 && offEnd < block) midi.addEvent(juce::MidiMessage::noteOff(1, 60), offEnd);
        buffer.clear();
        plugin->processBlock(buffer, midi);
        for (int ch = 0; ch < 2; ++ch) out.copyFrom(ch, pos, buffer, ch, 0, block);
    }
    plugin->releaseResources();
    return out;
}

int main(int argc, char** argv) {
    if (argc >= 3 && std::getenv("PT_PRESET")) {  // presets as host programs: names, selection, saved state
        juce::ScopedJuceInitialiser_GUI juce;
        juce::AudioPluginFormatManager formats;
        juce::addDefaultFormatsToManager(formats);
        {
            auto plugin = load(formats, argv[1]);
            if (!plugin) return 1;
            std::printf("programs: %d; #1 \"%s\", #6 \"%s\", #41 \"%s\", #150 \"%s\", #151 \"%s\"\n", plugin->getNumPrograms(), plugin->getProgramName(0).toRawUTF8(),
                        plugin->getProgramName(5).toRawUTF8(), plugin->getProgramName(40).toRawUTF8(), plugin->getProgramName(149).toRawUTF8(), plugin->getProgramName(150).toRawUTF8());
        }
        juce::MemoryBlock saved;
        const auto a = bounce(formats, argv[1], 512, 48000, 4.0, true);                                                   // the default preset
        const auto b = bounce(formats, argv[1], 512, 48000, 4.0, true, [&](juce::AudioPluginInstance& p) { p.setCurrentProgram(40); });   // preset 41 chosen from the host
        const auto c = bounce(formats, argv[1], 512, 48000, 4.0, true, [&](juce::AudioPluginInstance& p) { p.setCurrentProgram(149); });  // preset 150: the last bank
        {
            auto plugin = load(formats, argv[1]);
            plugin->setCurrentProgram(40);
            plugin->getStateInformation(saved);
        }
        const auto d = bounce(formats, argv[1], 512, 48000, 4.0, true, [&](juce::AudioPluginInstance& p) { p.setStateInformation(saved.getData(), static_cast<int>(saved.getSize())); });
        const auto e = bounce(formats, argv[1], 512, 48000, 4.0, true, [&](juce::AudioPluginInstance& p) { p.setCurrentProgram(150); });  // the first user preset, if there is one
        auto rms = [](const juce::AudioBuffer<float>& x) { double sum = 0; for (int i = 0; i < x.getNumSamples(); ++i) sum += x.getSample(0, i) * x.getSample(0, i); return std::sqrt(sum / x.getNumSamples()); };
        auto same = [](const juce::AudioBuffer<float>& x, const juce::AudioBuffer<float>& y) { for (int i = 0; i < std::min(x.getNumSamples(), y.getNumSamples()); ++i) if (x.getSample(0, i) != y.getSample(0, i)) return false; return true; };
        std::printf("default %.4f rms | program 41 %.4f | program 150 %.4f | state with program 41 restored %.4f | program 151 (a user preset) %.4f\n", rms(a), rms(b), rms(c), rms(d), rms(e));
        std::printf("program 41 differs from default: %s; program 150 differs from 41: %s; restored state is bit-identical to choosing 41: %s\n", same(a, b) ? "NO" : "yes", same(b, c) ? "NO" : "yes", same(b, d) ? "yes" : "NO");
        { const auto b2 = bounce(formats, argv[1], 512, 48000, 4.0, true, [&](juce::AudioPluginInstance& p) { p.setCurrentProgram(40); });
          int first = -1; double worst = 0; for (int i = 0; i < std::min(b.getNumSamples(), b2.getNumSamples()); ++i) { const double e = std::abs(b.getSample(0, i) - b2.getSample(0, i)); if (e > 0 && first < 0) first = i; worst = std::max(worst, e); }
          std::printf("choosing 41 twice in two fresh instances: first differing sample %d, largest difference %.6g\n", first, worst); }
        { int first = -1; double worst = 0; for (int i = 0; i < std::min(b.getNumSamples(), d.getNumSamples()); ++i) { const double e = std::abs(b.getSample(0, i) - d.getSample(0, i)); if (e > 0 && first < 0) first = i; worst = std::max(worst, e); }
          std::printf("choosing 41 vs restored state: first differing sample %d, largest difference %.6g\n", first, worst); }
        return 0;
    }
    if (argc >= 3 && std::getenv("PT_BOUNCE")) {  // bounce test: fresh instance, offline from the first block, several host block sizes
        juce::ScopedJuceInitialiser_GUI juce;
        juce::AudioPluginFormatManager formats;
        juce::addDefaultFormatsToManager(formats);
        const bool declare = std::string(std::getenv("PT_BOUNCE")) != "undeclared";  // "undeclared": the host does not say it is offline
        std::vector<juce::AudioBuffer<float>> runs;
        for (int block : {512, 128, 333, 512}) {
            const auto t0 = Clock::now();
            runs.push_back(bounce(formats, argv[1], block, 5000, 3.0, declare));
            const auto& r = runs.back();
            int first = -1;
            for (int i = 0; i < r.getNumSamples() && first < 0; ++i) if (std::abs(r.getSample(0, i)) > 1e-4f) first = i;
            std::printf("block %4d: %d samples in %.1f s, first sound at sample %d (note on was at 5000, plus the plugin's latency)\n", block, r.getNumSamples(),
                        std::chrono::duration<double>(Clock::now() - t0).count(), first);
        }
        for (std::size_t i = 1; i < runs.size(); ++i) {
            const int n = std::min(runs[0].getNumSamples(), runs[i].getNumSamples());
            int differing = 0;
            for (int ch = 0; ch < 2; ++ch) for (int k = 0; k < n; ++k) if (runs[0].getSample(ch, k) != runs[i].getSample(ch, k)) ++differing;
            std::printf("run %zu against run 0: %s (%d differing samples of %d)\n", i, differing ? "DIFFERENT" : "bit-identical", differing, 2 * n);
        }
        return 0;
    }
    if (argc < 3) { std::fprintf(stderr, "usage: %s <plugin.vst3> <out-prefix>\n", argv[0]); return 2; }
    juce::ScopedJuceInitialiser_GUI juce;
    juce::AudioPluginFormatManager formats;
    juce::addDefaultFormatsToManager(formats);
    const juce::String prefix(argv[2]);

    juce::MemoryBlock state;
    {
        auto plugin = load(formats, argv[1]);
        if (!plugin) return 1;
        Host host(*plugin);
        std::printf("loaded %s, %d parameters, latency %d samples, host %.0f Hz block %d\n", plugin->getName().toRawUTF8(),
                    plugin->getParameters().size(), plugin->getLatencySamples(), kRate, kBlock);
        host.run(5.0);  // the instrument starts and warms up
        juce::AudioBuffer<float> take(2, 0);
        playNote(host, take);
        report("first instance, real time", take, juce::File(prefix + "-first.wav"));
        // host automation: a controller parameter reaches the instrument (Volume to 0 must silence it)
        for (auto* parameter : plugin->getParameters())
            if (parameter->getName(64).startsWith("Volume (CC")) { parameter->setValueNotifyingHost(0.0f); std::printf("set %s to 0\n", parameter->getName(64).toRawUTF8()); }
        host.run(0.5);
        juce::AudioBuffer<float> muted(2, 0);
        playNote(host, muted);
        report("first instance, volume 0", muted, juce::File(prefix + "-muted.wav"));
        plugin->getStateInformation(state);
        std::printf("state: %zu bytes\n", state.getSize());
        juce::AudioBuffer<float> offline(2, 0);
        host.send(juce::MidiMessage::noteOn(1, 60, static_cast<juce::uint8>(100)));
        const auto t0 = Clock::now();
        host.run(4.0, &offline, true);
        std::printf("offline: 4 s rendered in %.1f s\n", std::chrono::duration<double>(Clock::now() - t0).count());
        report("first instance, offline", offline, juce::File(prefix + "-offline.wav"));
    }
    {
        auto plugin = load(formats, argv[1]);
        if (!plugin) return 1;
        plugin->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
        Host host(*plugin);
        host.run(5.0);
        juce::AudioBuffer<float> take(2, 0);
        playNote(host, take);
        report("restored instance (volume was 0 when saved)", take, juce::File(prefix + "-restored.wav"));
    }
    return 0;
}
