#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <mutex>

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_utils/juce_audio_utils.h>

#include "engine.h"
#include "preset_library.h"

// The plugin: the emulated instrument (sv::Engine) as a synth. Host MIDI goes to the instrument's external MIDI input, its
// 48 kHz stereo output is resampled to the host rate, and its touchscreen is the editor. The engine renders a little ahead
// of the host (the plugin's latency, chosen in the editor, reported to the host).
// The instrument's knobs that answer to MIDI controllers on its external input, found by probing (the project notes).
// The value is the raw controller value (0 to 127); the instrument shows about value x 100 / 127.
struct CcControl { int cc; const char* name; int initial; };
inline constexpr std::array<CcControl, 10> kCcControls = {{
    {13, "Attack", 2}, {14, "Decay", 32}, {15, "Sustain", 96}, {50, "Release", 2}, {2, "Suborbit Size", 0},
    {47, "Suborbit Speed", 16}, {10, "Reverb", 0}, {11, "Chorus", 0}, {12, "Delay", 0}, {49, "Volume", 64}}};

class ScProcessor : public juce::AudioProcessor, private juce::AudioProcessorParameter::Listener {
public:
    ScProcessor();
    ~ScProcessor() override;

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override { return layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo(); }
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    // The preset library (factory presets from the instrument's own folder, the library folder, added sources) as the host's programs.
    // Every preset, the factory ones too, is loaded through one scratch slot (Engine::storePreset), so the plugin always knows which one is
    // loaded; the instrument's own preset page is blocked for that reason. See the project notes.
    int getNumPrograms() override;
    int getCurrentProgram() override { return juce::jmax(0, selected_.load()); }
    void setCurrentProgram(int index) override;
    const juce::String getProgramName(int index) override;
    void changeProgramName(int, const juce::String&) override {}

    // For the editor (message thread).
    sv::PresetLibrary& library() { return library_; }
    void refreshLibrary();                                       // rescans the sources and tells the host the program list changed
    juce::String loadLibraryPreset(const sv::PresetLibrary::Entry& entry);  // returns an error message, or an empty string
    int selectedEntry() const { return selected_.load(); }       // index into library().entries(), -1 if none chosen
    juce::String selectedName() const;
    bool browserVisible() const;
    void setBrowserVisible(bool visible);
    bool keyboardVisible() const;
    void setKeyboardVisible(bool visible);
    void getStateInformation(juce::MemoryBlock&) override;
    void setStateInformation(const void*, int) override;

    // For the editor.
    sv::Engine& engine() { return engine_; }
    juce::MidiKeyboardState& keyboardState() { return keyboardState_; }
    juce::File rootfs() const;                       // the unpacked instrument filesystem (a global setting)
    void setRootfs(const juce::File& folder);
    juce::String statusText() const;
    // Frames rendered ahead of the host, at 48 kHz; the first is direct mode (see Engine::setTargetFill): no latency, and the render
    // time is spent inside the host's audio callback, so the host's CPU meter shows it.
    static constexpr std::array<int, 5> kLatencyFrames = {0, 1024, 2048, 4096, 8192};
    int latencyChoice() const;
    void setLatencyChoice(int choice);
    void applyLatency();
    static constexpr int kOfflineWaitMs = 10000;     // the longest an offline render waits for one block

private:
    void parameterValueChanged(int index, float) override;
    void parameterGestureChanged(int, bool) override {}
    void startEngine();                              // (re)starts the instrument; not for the audio thread
    void packUserData(juce::ValueTree& into);        // files the instrument wrote under its /tmp, for the project state
    void unpackUserData(const juce::ValueTree& from);

    juce::ApplicationProperties settings_;
    juce::MidiKeyboardState keyboardState_;
    juce::AudioParameterFloat* outputGain_ = nullptr;
    std::array<juce::AudioParameterInt*, kCcControls.size()> ccParameters_{};
    std::array<std::atomic<bool>, kCcControls.size()> ccDirty_{};
    std::atomic<bool> resendAll_{true};              // after the instrument (re)starts, send the controls that are not at their initial value
    std::atomic<bool> restoringState_{false};
    sv::PresetLibrary library_;
    mutable std::mutex presetMutex_;                 // guards the host's view of the library and the loaded preset's text
    std::vector<sv::PresetLibrary::Entry> programs_; // a copy of library_.entries() for the host's threads
    std::atomic<int> selected_{-1};
    juce::String selectedName_;
    std::string selectedText_;                       // the loaded preset's text, saved with the project
    std::atomic<bool> presetPending_{false};         // selectStoredPreset is due on the audio thread
    double holdFrames_ = 0;                          // host frames to wait after a preset is sent before the knob values are re-sent
    juce::File runroot_;                             // this instance's writable /tmp for the instrument

    juce::SpinLock engineLock_;                      // the audio thread only try-locks it; held while the engine is (re)started
    mutable std::recursive_mutex lifeMutex_;
    sv::Engine engine_;
    bool started_ = false;
    std::atomic<bool> offline_{false};
    // A host that bounces or freezes without saying it is offline still calls processBlock much faster than real time; that is
    // noticed from the time between calls, and treated as an offline render (audio is waited for instead of taken as it is).
    std::chrono::steady_clock::time_point lastCall_{};
    double gapAverage_ = 1e9;
    int calls_ = 0;
    bool looksOffline_ = false;
    mutable std::chrono::steady_clock::time_point loadAt_{};
    mutable sv::Engine::Load load_;
    double skipped_ = 0;                             // frames the host went through as silence while the instrument was starting
    std::vector<float> discardLeft_, discardRight_;

    double ratio_ = 1.0;                             // engine frames per host frame
    std::array<juce::LagrangeInterpolator, 2> resamplers_;
    std::array<std::vector<float>, 2> fifo_;
    int fifoCount_ = 0;
    double nextTick_ = 0;                            // host frames until the next MIDI clock tick
    void setTempoFollowsMidiClock();
    std::vector<float> scratchRight_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ScProcessor)
};
