// The emulated instrument as a unit a plugin (or a test tool) can start, feed MIDI and touch, and read audio and the screen
// from. Runs the guest on its own threads; a producer thread renders 128-frame blocks ahead of the reader into a ring buffer,
// so the reader (a host's audio callback) never waits on the emulation unless it asks to (offline rendering).
#pragma once
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "userland.h"

namespace sv {
class Engine {
public:
    static constexpr int kSampleRate = 48000;   // the guest's rate
    static constexpr u32 kBlock = 128;          // frames per process cycle, as on the device
    static constexpr u32 kWarmupBlocks = 700;   // about 2 s of audio rendered and thrown away at start

    struct Config {
        std::string rootfs;                      // unpacked root filesystem of the guest
        std::string runroot;                     // writable directory behind the guest's /tmp and /run (created)
        std::string program;                     // guest path of the instrument program; empty: found in the filesystem (findProgram)
        std::size_t targetFill = 1024;           // frames rendered ahead of the reader
        bool trace = false;
        bool highPriority = false;               // QoS class of the guest's threads and the render thread (no measurable benefit found)
    };
    enum class State { Stopped, Starting, Running, Failed };

    // The instrument program is the largest 32-bit ARM executable under <rootfs>/root/*/bin; returns its guest path, or empty.
    static std::string findProgram(const std::string& rootfs);
    // The names of the instrument's factory presets, in order (preset n is program n % 50 of bank n / 50), read from its files; empty if none.
    static std::vector<std::string> findPresetNames(const std::string& rootfs);
    // The instrument's own folder of factory presets (host path), or empty.
    static std::string findPresetFolder(const std::string& rootfs);

    Engine() { for (auto& x : led_) x = -1; }
    ~Engine() { stop(); }
    Engine(const Engine&) = delete;

    void start(Config c);                        // returns at once; see state()
    void stop();
    State state() const { return state_.load(); }
    std::string status() const;                  // one line for a status display

    // Audio. readAudio takes what is ready and fills the rest with silence (counted as an underrun when the engine is running);
    // readAudioWaiting waits up to timeoutMs for the engine instead (for offline rendering).
    std::size_t readAudio(float* left, float* right, std::size_t frames);
    std::size_t readAudioWaiting(float* left, float* right, std::size_t frames, int timeoutMs);
    // Frames rendered ahead of the reader. 0 = direct: nothing is rendered ahead, a read waits for the instrument to render exactly
    // the frames asked for (so the time shows up in whatever called it, for example a host's CPU meter; latency is zero, and a
    // render that is slower than the host's block is a dropout).
    void setTargetFill(std::size_t frames) { target_ = frames; }
    std::size_t targetFill() const { return target_; }

    // MIDI for the instrument's external input. `framesAhead` is the event's position on the reader's timeline: frames after the
    // start of the reader's current block (the position inside the host block, less any frames already taken from the ring for
    // resampling). It is turned into a fixed frame of the instrument's own timeline (reader position + look-ahead + framesAhead),
    // so the result does not depend on how far the render thread happens to be ahead or on the host's block size.
    void sendMidi(const std::uint8_t* data, std::size_t size, double framesAhead = 0);

    // The front panel (encoders, switches, buttons, LEDs) over the instrument's panel input and output, see docs/findings-front-panel.md.
    void panelEncoder(int encoder, int delta);       // encoder 1..31: a relative move in units of 1/85.33 of the knob's range
    void panelSwitch(int controller, int value);     // switches 64..70 (positions 0..2), buttons 71..74 (1 pressed, 0 released)
    int panelLed(int controller) const { return controller >= 0 && controller < 128 ? led_[controller].load() : -1; }  // -1: nothing sent yet
    std::uint32_t panelLedCount(int controller) const { return controller >= 0 && controller < 128 ? ledCount_[controller].load() : 0; }  // messages seen: a blinking LED

    // Current value (0..1) of the parameter behind external controller `cc` (0..52), read from the instrument's memory.
    // Only valid for the firmware this was written against (2.9.1); false if it cannot be read.
    bool readParam(int cc, float& value);

    // Screen and touch (800x480), see Process.
    bool frame(std::vector<std::uint32_t>& argb, int& w, int& h, std::uint64_t& seen);
    void touchDown(int slot, int trackingId, int x, int y);
    void touchMove(int slot, int x, int y);
    void touchUp(int slot);

    std::uint64_t underruns() const { return underruns_.load(); }
    std::uint64_t slowBlocks() const { return slow_.load(); }       // blocks that took longer than their own duration
    double slowestBlockMs() const { return slowestUs_.load() / 1000.0; }
    std::uint64_t guestInstructions() { std::lock_guard lk(procMu_); std::uint64_t n = 0; if (proc_) for (auto& [tid, c] : proc_->guestInstructions()) n += c; return n; }  // all guest threads, so far
    std::vector<std::pair<int, double>> guestCpuSeconds() { std::lock_guard lk(procMu_); return proc_ ? proc_->guestCpuSeconds() : std::vector<std::pair<int, double>>{}; }
    std::uint64_t screenFrames() { std::lock_guard lk(procMu_); return proc_ ? proc_->gfxFrames() : 0; }
    std::map<std::string, std::uint64_t> gfxTimes() { std::lock_guard lk(procMu_); return proc_ ? proc_->gfxNanoseconds() : std::map<std::string, std::uint64_t>{}; }
    std::map<std::string, std::uint64_t> gfxCalls() { std::lock_guard lk(procMu_); return proc_ ? proc_->gfxCalls() : std::map<std::string, std::uint64_t>{}; }
    void setScreenVisible(bool v) { screenVisible_ = v; std::lock_guard lk(procMu_); if (proc_) proc_->setScreenVisible(v); }  // an editor is open (or not)
    // Rendering load over the time since the last call: block render time as a share of the time the audio lasts (100% = just
    // keeping up), and CPU cores used by the instrument's threads (guest threads and the render thread).
    struct Load { double render = 0, cores = 0; };
    Load takeLoad();
    // Loading a preset from the library. The text is stored as a file the instrument is served as its preset 150 (the last factory one: the
    // library has every factory preset, that one included, and loads all of them this way), then selected with bank select 2 and program 49.
    // storePreset writes the file (not for the audio thread); selectStoredPreset sends the MIDI (fine on the audio thread). Until a preset is
    // stored, preset 150 is the instrument's own.
    bool storePreset(const std::string& text);
    void selectStoredPreset(double framesAhead = 0);
    void resetStats() { underruns_ = slow_ = slowestUs_ = totalUs_ = blocks_ = 0; }
    double averageBlockMs() const { const auto n = blocks_.load(); return n ? totalUs_.load() / 1000.0 / n : 0.0; }  // time to render one block of kBlock frames
    // (time since start in ms, block duration in ms) of the blocks that took over 10 ms: JIT compilation and other stalls
    std::vector<std::pair<double, double>> stallLog() { std::lock_guard lk(statusMu_); return stalls_; }
    std::vector<std::pair<double, double>> underrunLog() { std::lock_guard lk(statusMu_); return underrunLog_; }
    const std::string& runroot() const { return cfg_.runroot; }

private:
    void produce();
    std::size_t available() const { return static_cast<std::size_t>(written_.load() - read_.load()); }

    Config cfg_;
    bool touchBlocked_ = false;                      // the finger that is down started in (or ran into) the blocked corner
    std::unique_ptr<Process> proc_;
    std::mutex procMu_;                              // guards proc_ against use (screen, touch) while it is replaced
    std::thread guestThread_, producer_;
    std::atomic<State> state_{State::Stopped};
    mutable std::mutex statusMu_;
    std::string failure_;
    std::vector<std::pair<double, double>> stalls_;
    std::vector<std::pair<double, double>> underrunLog_;  // (time since start in ms, frames missing)
    std::chrono::steady_clock::time_point startedAt_;
    std::atomic<bool> stopping_{false};
    std::atomic<std::size_t> target_{1024};
    std::atomic<std::size_t> demand_{0};             // frames a waiting read is after (direct mode renders on demand)
    std::atomic<unsigned> producerThread_{0};
    std::uint64_t loadBlocks_ = 0, loadUs_ = 0;
    double loadCpu_ = 0;
    std::chrono::steady_clock::time_point loadAt_{};
    double cpuSeconds();
    std::atomic<bool> screenVisible_{true};

    static constexpr std::size_t kRing = 1 << 15;   // frames
    std::vector<float> ring_[2];
    std::atomic<std::uint64_t> written_{0}, read_{0};
    std::mutex waitMu_;
    std::condition_variable waitCv_;
    std::atomic<std::uint64_t> underruns_{0}, slow_{0}, slowestUs_{0}, totalUs_{0}, blocks_{0};

    struct Pending { std::uint64_t at; std::vector<std::uint8_t> data; bool panel = false; };
    std::array<std::atomic<int>, 128> led_;           // set to -1 in the constructor
    std::array<std::atomic<std::uint32_t>, 128> ledCount_{};
    std::mutex midiMu_;
    std::vector<Pending> midi_;
    std::uint64_t eventFrame(double framesAhead) const;
    std::atomic<std::uint64_t> produced_{0};         // frames rendered so far: where the next block starts
};
}  // namespace sv
