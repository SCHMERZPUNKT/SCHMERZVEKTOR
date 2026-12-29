#include "engine.h"

#include <mach/mach.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <sys/stat.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace sv {
std::string Engine::findProgram(const std::string& rootfs) {
    namespace fs = std::filesystem;
    std::error_code ec;
    std::string best;
    std::uintmax_t bestSize = 0;
    for (const auto& app : fs::directory_iterator(fs::path(rootfs) / "root", ec)) {
        const fs::path bin = app.path() / "bin";
        for (const auto& f : fs::directory_iterator(bin, ec)) {
            if (!f.is_regular_file(ec)) continue;
            unsigned char h[20] = {};
            std::ifstream(f.path(), std::ios::binary).read(reinterpret_cast<char*>(h), sizeof h);
            const bool elf = h[0] == 0x7f && h[1] == 'E' && h[2] == 'L' && h[3] == 'F' && h[4] == 1 /* 32-bit */ && h[18] == 40 /* ARM */;
            if (elf && f.file_size(ec) > bestSize) { bestSize = f.file_size(ec); best = "/root/" + app.path().filename().string() + "/bin/" + f.path().filename().string(); }
        }
    }
    return best;
}

std::string Engine::findPresetFolder(const std::string& rootfs) {
    namespace fs = std::filesystem;
    const std::string program = findProgram(rootfs);
    if (program.empty()) return {};
    const fs::path dir = (fs::path(rootfs) / program.substr(1)).parent_path() / "presets";
    std::error_code ec;
    return fs::is_directory(dir, ec) ? dir.string() : std::string();
}

bool Engine::storePreset(const std::string& text) {
    const std::string path = cfg_.runroot + "/scratch.preset";
    {
        std::ofstream f(path + ".new", std::ios::binary | std::ios::trunc);
        f << text;
        if (!f) return false;
    }
    std::error_code ec;
    std::filesystem::rename(path + ".new", path, ec);  // the instrument sees the old file or the new one, never half of one
    return !ec;
}

void Engine::selectStoredPreset(double framesAhead) {
    const std::uint8_t bank[3] = {0xB0, 0, 2}, change[2] = {0xC0, 49};
    sendMidi(bank, 3, framesAhead);
    sendMidi(change, 2, framesAhead);
}

std::vector<std::string> Engine::findPresetNames(const std::string& rootfs) {
    namespace fs = std::filesystem;
    std::vector<std::string> names;
    const std::string program = findProgram(rootfs);
    if (program.empty()) return names;
    const fs::path dir = fs::path(rootfs) / program.substr(1);  // <rootfs>/root/<app>/bin/<program>
    for (int n = 1; n <= 512; ++n) {
        std::ifstream f(dir.parent_path() / "presets" / std::to_string(n));
        if (!f) break;
        std::string line, name = "Preset " + std::to_string(n);
        while (std::getline(f, line)) if (line.rfind("name=", 0) == 0) { name = line.substr(5); break; }
        while (!name.empty() && (name.front() == ' ' || name.front() == '\t')) name.erase(name.begin());
        while (!name.empty() && (name.back() == ' ' || name.back() == '\r' || name.back() == '\t')) name.pop_back();
        names.push_back(name);
    }
    return names;
}

void Engine::start(Config c) {
    stop();
    cfg_ = std::move(c);
    stopping_ = false;
    target_ = cfg_.targetFill;
    for (auto& r : ring_) r.assign(kRing, 0.f);
    written_ = read_ = produced_ = 0;
    underruns_ = slow_ = slowestUs_ = totalUs_ = blocks_ = 0;
    midi_.clear();
    for (auto& x : led_) x = -1;
    { std::lock_guard lk(statusMu_); failure_.clear(); }
    state_ = State::Starting;
    startedAt_ = std::chrono::steady_clock::now();
    stalls_.clear();
    underrunLog_.clear();

    Options o;
    o.rootfs = cfg_.rootfs;
    while (o.rootfs.size() > 1 && o.rootfs.back() == '/') o.rootfs.pop_back();
    o.runroot = cfg_.runroot;
    ::mkdir(o.runroot.c_str(), 0755);
    const std::string program = cfg_.program.empty() ? findProgram(o.rootfs) : cfg_.program;
    if (program.empty()) {
        std::lock_guard lk(statusMu_);
        failure_ = "no instrument program found under " + o.rootfs + "/root";
        state_ = State::Failed;
        return;
    }
    o.argv = {program};
    o.cwd = program.substr(0, std::max<std::size_t>(program.rfind('/'), 1));
    o.envp = {"PATH=/usr/bin:/bin:/usr/sbin:/sbin", "HOME=/root"};
    o.trace = cfg_.trace;
    o.highPriority = cfg_.highPriority;
    Process* p;
    {
        std::lock_guard lk(procMu_);
        proc_ = std::make_unique<Process>(std::move(o));
        p = proc_.get();
        p->setScreenVisible(screenVisible_);
        p->setScratchPreset(cfg_.runroot + "/scratch.preset");  // used only once a preset has been stored there
    }
    guestThread_ = std::thread([this, p] {
        const int rc = p->run();
        if (!stopping_) {  // the guest ended by itself
            std::lock_guard lk(statusMu_);
            failure_ = p->failure.empty() ? "the instrument program exited (status " + std::to_string(rc) + ")" : p->failure;
            state_ = State::Failed;
        }
    });
    producer_ = std::thread([this] { produce(); });
}

void Engine::stop() {  // start and stop must not run at the same time; the caller serialises them
    stopping_ = true;
    if (proc_) proc_->stop();
    waitCv_.notify_all();
    if (guestThread_.joinable()) guestThread_.join();
    if (producer_.joinable()) producer_.join();
    std::unique_ptr<Process> proc;
    { std::lock_guard lk(procMu_); proc = std::move(proc_); }  // from here the screen and touch calls see no process
    if (proc && !proc->joinAll(3000)) {
        // Some guest thread is stuck in a host call we cannot interrupt. Destroying the process under it would crash the
        // host, so it is abandoned (its memory stays allocated).
        std::fprintf(stderr, "[engine] guest threads did not stop; leaving the process allocated\n");
        (void)proc.release();
    }
    state_ = State::Stopped;
}

std::string Engine::status() const {
    switch (state_.load()) {
    case State::Stopped: return "stopped";
    case State::Starting: return "starting the instrument";
    case State::Running: return "running";
    case State::Failed: { std::lock_guard lk(statusMu_); return failure_; }
    }
    return {};
}

void Engine::produce() {
    producerThread_ = mach_thread_self();
    if (cfg_.highPriority) pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    using clk = std::chrono::steady_clock;
    while (!stopping_ && !(proc_ && proc_->jackActive())) {
        if (state_ == State::Failed) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (stopping_) return;
    // The ports are registered before activation, so they are known now.
    std::size_t out[2] = {SIZE_MAX, SIZE_MAX}, midiIn = SIZE_MAX, panelIn = SIZE_MAX, panelOut = SIZE_MAX, k = 0;
    const auto& ports = proc_->jackPorts();
    for (std::size_t i = 0; i < ports.size(); ++i) {
        if (!ports[i].midi && ports[i].out && k < 2) out[k++] = i;
        if (ports[i].midi && !ports[i].out && ports[i].name.find("external_midi_in") != std::string::npos) midiIn = i;
        const auto& nm = ports[i].name;
        if (ports[i].midi && !ports[i].out && nm.size() > 8 && nm.compare(nm.size() - 8, 8, ":midi_in") == 0) panelIn = i;
        if (ports[i].midi && ports[i].out && nm.size() > 9 && nm.compare(nm.size() - 9, 9, ":midi_out") == 0) panelOut = i;
    }
    if (out[1] == SIZE_MAX || midiIn == SIZE_MAX || panelIn == SIZE_MAX) {
        std::lock_guard lk(statusMu_);
        failure_ = "the instrument did not register the expected audio and MIDI ports";
        state_ = State::Failed;
        return;
    }
    // Warm-up: the guest's code is translated the first time it runs, which stalls a block for 10 to 200 ms. Play a chord
    // through the engine, audio discarded, so that this happens before the host hears anything.
    for (u32 b = 0; b < kWarmupBlocks && !stopping_; ++b) {
        const std::uint8_t on[3] = {0x90, 0, 100}, off[3] = {0x80, 0, 0};
        const std::uint8_t notes[3] = {48, 60, 67};
        if (b == 20 || b == 300) for (auto n : notes) { std::uint8_t m[3]; std::memcpy(m, b == 20 ? on : off, 3); m[1] = n; proc_->jackMidiIn(midiIn, 0, m, 3); }
        if (!proc_->jackProcess(kBlock)) { std::lock_guard lk(statusMu_); failure_ = "the instrument stopped answering"; state_ = State::Failed; return; }
    }
    state_ = State::Running;
    std::vector<Pending> due;
    while (!stopping_) {
        // keep `target_` frames rendered ahead of the reader (none in direct mode), and whatever a waiting read is after
        const std::size_t ahead = target_.load();
        const bool wanted = (ahead > 0 && available() + kBlock <= std::max<std::size_t>(ahead, kBlock)) || available() < demand_.load();
        if (!wanted || available() + kBlock > kRing) {
            std::unique_lock lk(waitMu_);
            waitCv_.wait_for(lk, std::chrono::microseconds(300));
            continue;
        }
        const std::uint64_t start = produced_.load(), end = start + kBlock;
        {
            std::lock_guard lk(midiMu_);
            for (std::size_t i = 0; i < midi_.size();) {
                if (midi_[i].at < end) { due.push_back(std::move(midi_[i])); midi_.erase(midi_.begin() + i); } else ++i;
            }
        }
        for (auto& m : due) proc_->jackMidiIn(m.panel ? panelIn : midiIn, static_cast<u32>(m.at > start ? m.at - start : 0), m.data.data(), static_cast<u32>(m.data.size()));
        due.clear();
        const auto t0 = clk::now();
        if (!proc_->jackProcess(kBlock)) {
            if (stopping_) return;
            std::lock_guard lk(statusMu_);
            failure_ = "the instrument stopped answering";
            state_ = State::Failed;
            return;
        }
        const auto us = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(clk::now() - t0).count());
        totalUs_ += us; ++blocks_;
        if (us > 1000000ull * kBlock / kSampleRate) ++slow_;
        if (us > 10000) { std::lock_guard lk(statusMu_); if (stalls_.size() < 200) stalls_.push_back({std::chrono::duration<double, std::milli>(t0 - startedAt_).count(), us / 1000.0}); }
        for (auto prev = slowestUs_.load(); us > prev && !slowestUs_.compare_exchange_weak(prev, us);) {}
        for (auto& [port, bytes] : proc_->jackMidiOut())  // LED states and the like, from the instrument to its panel
            if (port == panelOut && bytes.size() == 3 && bytes[0] == 0xB0 && bytes[1] < 128) { led_[bytes[1]] = bytes[2]; ++ledCount_[bytes[1]]; }
        const float* l = proc_->jackAudio(out[0]);
        const float* r = proc_->jackAudio(out[1]);
        const std::uint64_t w = written_.load();
        for (u32 i = 0; i < kBlock; ++i) { ring_[0][(w + i) % kRing] = l[i]; ring_[1][(w + i) % kRing] = r[i]; }
        produced_ = end;
        written_.store(w + kBlock, std::memory_order_release);
        waitCv_.notify_all();
    }
}

std::size_t Engine::readAudio(float* left, float* right, std::size_t frames) {
    const std::size_t have = std::min(frames, available());
    const std::uint64_t r = read_.load();
    for (std::size_t i = 0; i < have; ++i) { left[i] = ring_[0][(r + i) % kRing]; right[i] = ring_[1][(r + i) % kRing]; }
    if (have < frames) {
        std::memset(left + have, 0, (frames - have) * sizeof(float));
        std::memset(right + have, 0, (frames - have) * sizeof(float));
        if (state_ == State::Running) {
            ++underruns_;
            std::lock_guard lk(statusMu_);  // (takes a lock on the audio thread: diagnostics only, and only when audio already failed)
            if (underrunLog_.size() < 300) underrunLog_.push_back({std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - startedAt_).count(), static_cast<double>(frames - have)});
        }
    }
    read_.store(r + have, std::memory_order_release);
    waitCv_.notify_all();
    return have;
}

std::size_t Engine::readAudioWaiting(float* left, float* right, std::size_t frames, int timeoutMs) {
    struct Demand { std::atomic<std::size_t>& d; ~Demand() { d = 0; } } demand{demand_};
    demand_ = frames;
    waitCv_.notify_all();
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    std::size_t done = 0;
    while (done < frames) {
        const std::size_t have = std::min(frames - done, available());
        if (have) {
            const std::uint64_t r = read_.load();
            for (std::size_t i = 0; i < have; ++i) { left[done + i] = ring_[0][(r + i) % kRing]; right[done + i] = ring_[1][(r + i) % kRing]; }
            read_.store(r + have, std::memory_order_release);
            waitCv_.notify_all();
            done += have;
            continue;
        }
        if (stopping_ || state_ == State::Failed || std::chrono::steady_clock::now() > until) break;
        std::unique_lock lk(waitMu_);
        waitCv_.wait_for(lk, std::chrono::milliseconds(2));
    }
    if (done < frames) {
        std::memset(left + done, 0, (frames - done) * sizeof(float));
        std::memset(right + done, 0, (frames - done) * sizeof(float));
    }
    return done;
}

std::uint64_t Engine::eventFrame(double framesAhead) const {
    const double f = static_cast<double>(read_.load()) + static_cast<double>(target_.load()) + framesAhead;
    return f <= 0 ? 0 : static_cast<std::uint64_t>(f);
}

void Engine::sendMidi(const std::uint8_t* data, std::size_t size, double framesAhead) {
    std::lock_guard lk(midiMu_);
    midi_.push_back({eventFrame(framesAhead), std::vector<std::uint8_t>(data, data + size)});
}

void Engine::panelEncoder(int encoder, int delta) {
    if (encoder < 1 || encoder > 31) return;
    // A real encoder sends small steps; one big move (about 85 units) behaved erratically on a volume knob, so it is split.
    const std::uint64_t now = eventFrame(0);
    std::lock_guard lk(midiMu_);
    for (std::uint64_t i = 0; delta != 0; i += 2) {
        const int step = std::clamp(delta, -16, 16);
        delta -= step;
        const int v = step < 0 ? 16383 + step : step;  // 14 bits; the instrument reads v >= 8192 as v - 16383 (not 16384); low 7 bits go first
        midi_.push_back({now + i, {0xB0, static_cast<std::uint8_t>(encoder + 32), static_cast<std::uint8_t>(v & 127)}, true});
        midi_.push_back({now + i + 1, {0xB0, static_cast<std::uint8_t>(encoder), static_cast<std::uint8_t>(v >> 7)}, true});
    }
}

void Engine::panelSwitch(int controller, int value) {
    if (controller < 64 || controller > 74) return;
    std::lock_guard lk(midiMu_);
    midi_.push_back({eventFrame(0), {0xB0, static_cast<std::uint8_t>(controller), static_cast<std::uint8_t>(value & 127)}, true});
}

bool Engine::readParam(int cc, float& value) {
    std::lock_guard lk(procMu_);
    if (!proc_ || cc < 0 || cc > 52) return false;
    auto rd = [&](u32 a, u32& out) { if (!proc_->mem.ok(a, 4, kRead)) return false; std::memcpy(&out, proc_->mem.host(a), 4); return true; };
    u32 ptr = 0, bits = 0;
    if (!rd(0x182008 + (static_cast<u32>(cc) + 0x132) * 4, ptr) || !ptr || !rd(ptr, bits)) return false;  // table of parameter pointers, firmware 2.9.1
    std::memcpy(&value, &bits, 4);
    return value >= 0.f && value <= 1.0001f;
}

bool Engine::frame(std::vector<std::uint32_t>& argb, int& w, int& h, std::uint64_t& seen) { std::lock_guard lk(procMu_); return proc_ && proc_->frame(argb, w, h, seen); }
// The instrument's own preset page is reached from an icon at the bottom right of one of its screens. Presets are loaded through the library
// instead (the instrument would not tell the plugin what it loaded there), so touches on that corner are dropped. The strip along the bottom
// of the main screen that reaches under it is display only (checked: dragging on it changed nothing).
static bool inPresetCorner(int x, int y) { return x >= 700 && y >= 425; }

void Engine::touchDown(int slot, int id, int x, int y) {
    std::lock_guard lk(procMu_);
    touchBlocked_ = inPresetCorner(x, y);
    if (proc_ && !touchBlocked_) proc_->touchDown(slot, id, x, y);
}
void Engine::touchMove(int slot, int x, int y) {
    std::lock_guard lk(procMu_);
    if (!proc_ || touchBlocked_) return;
    if (inPresetCorner(x, y)) { proc_->touchUp(slot); touchBlocked_ = true; return; }  // a drag that runs into the corner ends there
    proc_->touchMove(slot, x, y);
}
void Engine::touchUp(int slot) {
    std::lock_guard lk(procMu_);
    if (proc_ && !touchBlocked_) proc_->touchUp(slot);
    touchBlocked_ = false;
}

double Engine::cpuSeconds() {
    double total = 0;
    auto add = [&](unsigned port) {
        thread_basic_info_data_t i{};
        mach_msg_type_number_t n = THREAD_BASIC_INFO_COUNT;
        if (port && thread_info(port, THREAD_BASIC_INFO, reinterpret_cast<thread_info_t>(&i), &n) == KERN_SUCCESS)
            total += i.user_time.seconds + i.user_time.microseconds / 1e6 + i.system_time.seconds + i.system_time.microseconds / 1e6;
    };
    add(producerThread_);
    for (auto& [tid, c] : guestCpuSeconds()) total += c;
    return total;
}

Engine::Load Engine::takeLoad() {
    const auto now = std::chrono::steady_clock::now();
    const std::uint64_t blocks = blocks_.load(), us = totalUs_.load();
    const double cpu = cpuSeconds();
    Load l;
    if (loadAt_.time_since_epoch().count() != 0 && blocks >= loadBlocks_) {
        const double wall = std::chrono::duration<double>(now - loadAt_).count();
        const double audio = double(blocks - loadBlocks_) * kBlock / kSampleRate;
        if (wall > 0) l.cores = std::max(0.0, cpu - loadCpu_) / wall;
        if (audio > 0) l.render = double(us - loadUs_) / 1e6 / audio;
    }
    loadAt_ = now; loadBlocks_ = blocks; loadUs_ = us; loadCpu_ = cpu;
    return l;
}
}  // namespace sv
