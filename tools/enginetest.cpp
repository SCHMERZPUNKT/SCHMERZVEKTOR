// enginetest <rootfs-dir>: drives sv::Engine like a plugin host would, headless. Environment:
//   ET_SECONDS=10   length of the run          ET_BLOCK=512     host block size in frames (48 kHz)
//   ET_FILL=1024    frames rendered ahead      ET_NOTE=60,64    notes: on at 1 s, off at 70% of the run
//   ET_WAV=file     write the output           ET_OFFLINE=1     read as fast as the engine can render
//   ET_RESTARTS=3   start and stop that many times first (lifecycle test; each waits for the instrument to run)
//   ET_CLOCK=140    send MIDI clock at that tempo   ET_SHOT=2       save the screen as PNG at that second       ET_TOUCH="3:680,337:0.4"  as in svtrace
#include <mach/mach.h>
#include <sys/resource.h>
#include <sys/stat.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <thread>

#include "engine.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

using clk = std::chrono::steady_clock;
static double since(clk::time_point t) { return std::chrono::duration<double>(clk::now() - t).count(); }
static long nowMb() { task_vm_info_data_t i{}; mach_msg_type_number_t n = TASK_VM_INFO_COUNT; task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&i), &n); return static_cast<long>(i.phys_footprint / (1024 * 1024)); }  // includes compressed pages
static double cpuSeconds() { rusage u{}; getrusage(RUSAGE_SELF, &u); return u.ru_utime.tv_sec + u.ru_utime.tv_usec / 1e6 + u.ru_stime.tv_sec + u.ru_stime.tv_usec / 1e6; }
static long rssMb() { rusage u{}; getrusage(RUSAGE_SELF, &u); return u.ru_maxrss / (1024 * 1024); }  // macOS: bytes

static bool engine_hidden = false;
int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: enginetest <rootfs-dir>\n"); return 2; }
    const char* home = std::getenv("HOME");
    sv::Engine::Config cfg;
    cfg.rootfs = argv[1];
    cfg.runroot = std::string(home) + "/.local/share/SCHMERZVEKTOR/run-engine";
    ::mkdir((std::string(home) + "/.local/share/SCHMERZVEKTOR").c_str(), 0755);
    auto env = [](const char* k, double d) { const char* v = std::getenv(k); return v ? std::atof(v) : d; };
    const double seconds = env("ET_SECONDS", 10);
    const int block = static_cast<int>(env("ET_BLOCK", 512));
    cfg.targetFill = static_cast<std::size_t>(env("ET_FILL", 1024));
    const bool offline = std::getenv("ET_OFFLINE") != nullptr;
    cfg.highPriority = std::getenv("ET_QOS") != nullptr;
    if (std::getenv("ET_HIDDEN")) engine_hidden = true;

    sv::Engine engine;
    engine.setScreenVisible(!engine_hidden);
    for (int i = 0, n = static_cast<int>(env("ET_RESTARTS", 0)); i < n; ++i) {
        const auto t = clk::now();
        engine.start(cfg);
        while (engine.state() == sv::Engine::State::Starting && since(t) < 60) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        std::printf("restart %d: %s after %.2f s, max RSS %ld MB\n", i + 1, engine.status().c_str(), since(t), rssMb());
        std::this_thread::sleep_for(std::chrono::seconds(1));
        engine.stop();
        std::printf("   after stop: %ld MB footprint now\n", nowMb());
    }

    const auto t0 = clk::now();
    engine.start(cfg);
    while (engine.state() == sv::Engine::State::Starting && since(t0) < 60) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (engine.state() != sv::Engine::State::Running) { std::printf("did not start: %s\n", engine.status().c_str()); return 1; }
    std::printf("running %.2f s after start\n", since(t0));
    std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<int>(env("ET_SETTLE", 300))));  // let the ring fill

    if (const char* pc = std::getenv("ET_PC"); pc || std::getenv("ET_LIB")) {  // program change on the external input, then the values of a few knobs
        std::vector<float> a(512), b(512);
        auto pump = [&](int ms) { for (int t = 0; t < ms; t += 10) { engine.readAudio(a.data(), b.data(), 512); std::this_thread::sleep_for(std::chrono::microseconds(10667)); } };
        auto show = [&](const char* when) { float v[4] = {-1, -1, -1, -1}; const int ccs[4] = {13, 14, 15, 49}; for (int i = 0; i < 4; ++i) engine.readParam(ccs[i], v[i]);
            std::printf("%s: attack %.3f decay %.3f sustain %.3f master %.3f\n", when, v[0], v[1], v[2], v[3]); };
        pump(300); show("before");
        if (const char* taps = std::getenv("ET_TAPS")) {  // "748,410;748,448;560,30": taps on the touchscreen before the program change
            for (const char* c = taps; *c;) {
                int x = 0, y = 0;
                if (std::sscanf(c, "%d,%d", &x, &y) == 2) { engine.touchDown(0, 1, x, y); pump(150); engine.touchUp(0); pump(700); }
                while (*c && *c != ';') ++c; if (*c) ++c;
            }
            show("after the taps");
        }
        if (const char* lsb = std::getenv("ET_BANK_LSB")) { const std::uint8_t m[3] = {0xB0, 32, static_cast<std::uint8_t>(std::atoi(lsb))}; engine.sendMidi(m, 3, 0); pump(300); }
        if (const char* bank = std::getenv("ET_BANK")) { const std::uint8_t m[3] = {0xB0, 0, static_cast<std::uint8_t>(std::atoi(bank))}; engine.sendMidi(m, 3, 0); pump(300); }
        if (std::getenv("ET_PC_TIMING")) {  // how long until the knob values change after a program change (wall clock, audio being read in real time)
            for (int n : {5, 40, 100, 149 % 50}) {
                float before = -1, now = -1; engine.readParam(13, before);
                const std::uint8_t bank[3] = {0xB0, 0, static_cast<std::uint8_t>(n >= 100 ? 2 : n >= 50 ? 1 : 0)}, m[2] = {0xC0, static_cast<std::uint8_t>(n % 50)};
                const auto t0 = clk::now(); engine.sendMidi(bank, 3, 0); engine.sendMidi(m, 2, 0);
                double ms = -1;
                for (int i = 0; i < 400 && ms < 0; ++i) { pump(10); engine.readParam(13, now); engine.readParam(14, now); float a = 0; engine.readParam(13, a); if (a != before) ms = std::chrono::duration<double, std::milli>(clk::now() - t0).count(); }
                std::printf("program %d: knobs changed after %.0f ms\n", n, ms);
                pump(500);
            }
        }
        if (const char* second = std::getenv("ET_SCRATCH2")) {  // library presets: stored, then selected; twice, with another file the second time
            auto text = [](const char* f) { std::ifstream in(f); return std::string(std::istreambuf_iterator<char>(in), {}); };
            const std::uint8_t bank[3] = {0xB0, 0, 2};
            engine.storePreset(text(std::getenv("ET_SCRATCH"))); engine.selectStoredPreset(); pump(1000); show("library preset 1");
            engine.storePreset(text(second)); engine.selectStoredPreset(); pump(1000); show("library preset 2");
            const std::uint8_t other[2] = {0xC0, 48};
            engine.sendMidi(bank, 3, 0); engine.sendMidi(other, 2, 0); pump(1000); show("program 48 (a different number)");
        }
        if (const char* lib = std::getenv("ET_LIB")) {  // load a preset file through the library route (stored, then selected)
            std::ifstream in(lib); const std::string t((std::istreambuf_iterator<char>(in)), {});
            engine.storePreset(t); engine.selectStoredPreset(); pump(1500); show("library route");
        }
        for (const char* c = pc ? pc : ""; *c;) { const std::uint8_t m[2] = {0xC0, static_cast<std::uint8_t>(std::atoi(c))}; engine.sendMidi(m, 2, 0); pump(1500); char b2[32]; std::snprintf(b2, sizeof b2, "program change %d", m[1]); show(b2); while (*c && *c != ',') ++c; if (*c) ++c; }
    }
    if (std::getenv("ET_PANEL")) {  // the front panel: moves, switches, LED echoes, values read back
        auto show = [&](const char* what) {
            float a = -1, d = -1, v = -1;
            engine.readParam(13, a); engine.readParam(26, d); engine.readParam(49, v);
            std::printf("%-34s attack %.4f  delay time %.4f  master %.4f | LEDs 64:%d 67:%d 73:%d 74:%d (74 seen %u times)\n", what, a, d, v,
                        engine.panelLed(64), engine.panelLed(67), engine.panelLed(73), engine.panelLed(74), engine.panelLedCount(74));
        };
        auto wait = [&](int ms) {  // the engine renders only while its audio is being read, as with a host
            std::vector<float> a(512), b(512);
            for (int t = 0; t < ms; t += 10) { engine.readAudio(a.data(), b.data(), 512); std::this_thread::sleep_for(std::chrono::microseconds(10667)); }
        };
        wait(300);
        show("start");
        if (std::getenv("ET_PANEL_MASTER")) {
            for (int step : {20, 20, 20, 20, 20, 20, -20, -20, -20, -20, -20, -20, -20, -20}) {
                engine.panelEncoder(22, step); wait(250);
                float v = -1; engine.readParam(49, v); std::printf("master %+d -> %.4f\n", step, v);
            }
        }
        engine.panelEncoder(1, 40); engine.panelEncoder(16, -20); engine.panelEncoder(22, 85);
        wait(400); show("after +40, -20, +85 (full range)");
        engine.panelEncoder(1, -40); engine.panelEncoder(22, -85);
        wait(400); show("after undoing two of them");
        engine.panelSwitch(64, 2); engine.panelSwitch(67, 1); engine.panelSwitch(73, 1);
        wait(600); show("after switches 64=2, 67=1, 73=1");
        engine.panelSwitch(74, 1); engine.panelSwitch(74, 0);
        wait(1200); show("after a tap and 1.2 s");
    }
    if (const char* enc = std::getenv("ET_ENC")) {  // "7:85;9:85": panel encoder moves before the run, then a pause for the instrument to settle
        std::vector<float> a(512), b(512);
        for (const char* c = enc; *c;) {
            int e = 0, d = 0;
            if (std::sscanf(c, "%d:%d", &e, &d) == 2) engine.panelEncoder(e, d);
            while (*c && *c != ';') ++c; if (*c) ++c;
        }
        for (int t = 0; t < 1500; t += 10) { engine.readAudio(a.data(), b.data(), 512); std::this_thread::sleep_for(std::chrono::microseconds(10667)); }
        engine.resetStats();
    }
    if (const char* sw = std::getenv("ET_SW")) {  // "65:0,72:1": panel switches (controller:value) before the run
        std::vector<float> a(512), b(512);
        for (const char* c = sw; *c;) {
            int k = 0, v = 0;
            if (std::sscanf(c, "%d:%d", &k, &v) == 2) { engine.panelSwitch(k, v); for (int t = 0; t < 400; t += 10) { engine.readAudio(a.data(), b.data(), 512); std::this_thread::sleep_for(std::chrono::microseconds(10667)); } }
            while (*c && *c != ',') ++c; if (*c) ++c;
        }
    }
    const sv::u64 insn0 = engine.guestInstructions();
    const double cpu0 = cpuSeconds();
    const auto threads0 = engine.guestCpuSeconds();
    const std::uint64_t frames0 = engine.screenFrames();
    const sv::u64 blocks0 = 0;
    std::vector<int> notes;
    if (const char* n = std::getenv("ET_NOTE")) for (const char* c = n; *c;) { notes.push_back(std::atoi(c)); while (*c && *c != ',') ++c; if (*c) ++c; }
    std::vector<float> wav;
    std::vector<float> l(block), r(block);
    const long total = static_cast<long>(seconds * sv::Engine::kSampleRate) / block * block;
    double peak = 0, callTotal = 0, callWorst = 0; long calls = 0, callLate = 0;
    sv::u64 seen = 0;
    int shot = 0, touched = 0;
    const double clockBpm = env("ET_CLOCK", 0);  // ET_CLOCK=140: send MIDI clock at that tempo (ET_CLOCK_START=1 also sends Start)
    double nextTick = 0;
    const auto run0 = clk::now();
    for (long pos = 0; pos < total; pos += block) {
        const double tsec = static_cast<double>(pos) / sv::Engine::kSampleRate;
        if (!notes.empty() && tsec >= 1.0 && pos - block < static_cast<long>(sv::Engine::kSampleRate)) for (int n : notes) { const std::uint8_t m[3] = {0x90, static_cast<std::uint8_t>(n), 100}; engine.sendMidi(m, 3, 0); }
        if (!notes.empty() && tsec >= seconds * 0.7 && tsec - block / 48000.0 < seconds * 0.7) for (int n : notes) { const std::uint8_t m[3] = {0x80, static_cast<std::uint8_t>(n), 0}; engine.sendMidi(m, 3, 0); }
        if (clockBpm > 0) {  // MIDI clock, 24 per quarter note, placed at their frame inside the block
            if (std::getenv("ET_CLOCK_START") && pos == 0) { const std::uint8_t st = 0xFA; engine.sendMidi(&st, 1, 0); }
            const double step = sv::Engine::kSampleRate * 60.0 / (clockBpm * 24.0);
            for (; nextTick < pos + block; nextTick += step) { const std::uint8_t t = 0xF8; engine.sendMidi(&t, 1, std::max(0.0, nextTick - pos)); }
        }
        if (const char* tc = std::getenv("ET_TOUCH")) {
            double at, hold; int x, y;
            if (std::sscanf(tc, "%lf:%d,%d:%lf", &at, &x, &y, &hold) == 4) {
                if (touched == 0 && tsec >= at) { engine.touchDown(0, 1, x, y); touched = 1; }
                if (touched == 1 && tsec >= at + hold) { engine.touchUp(0); touched = 2; }
            }
        }
        if (const char* s = std::getenv("ET_SHOT")) if (!shot && tsec >= std::atof(s)) {
            std::vector<sv::u32> px; int w, h;
            if (engine.frame(px, w, h, seen)) {
                std::vector<unsigned char> rgba(px.size() * 4);
                for (size_t i = 0; i < px.size(); ++i) { rgba[4 * i] = px[i] >> 16; rgba[4 * i + 1] = px[i] >> 8; rgba[4 * i + 2] = px[i]; rgba[4 * i + 3] = 255; }
                const std::string path = std::string(home) + "/.local/share/SCHMERZVEKTOR/shots/engine.png";
                ::mkdir((std::string(home) + "/.local/share/SCHMERZVEKTOR/shots").c_str(), 0755);
                stbi_write_png(path.c_str(), w, h, 4, rgba.data(), w * 4);
                std::printf("saved %s\n", path.c_str());
            }
            shot = 1;
        }
        const auto r0 = clk::now();
        if (offline || cfg.targetFill == 0) engine.readAudioWaiting(l.data(), r.data(), block, offline ? 10000 : 200); else engine.readAudio(l.data(), r.data(), block);
        const double callMs = std::chrono::duration<double, std::milli>(clk::now() - r0).count();
        callTotal += callMs; callWorst = std::max(callWorst, callMs); ++calls; if (callMs > 1000.0 * block / sv::Engine::kSampleRate) ++callLate;
        for (int i = 0; i < block; ++i) { wav.push_back(l[i]); wav.push_back(r[i]); peak = std::max<double>(peak, std::fabs(l[i])); }
        if (!offline) std::this_thread::sleep_until(run0 + std::chrono::microseconds(static_cast<long long>((pos + block) * 1e6 / sv::Engine::kSampleRate)));
    }
    if (clockBpm > 0) std::printf("tap LED (74) messages: %u in %.1f s\n", engine.panelLedCount(74), seconds);
    std::printf("time inside the read call (what a host meter would see): average %.2f ms of %.2f ms (%.0f%%), worst %.2f ms, %ld calls longer than the block\n", callTotal / std::max(1L, calls), 1000.0 * block / sv::Engine::kSampleRate, 100.0 * callTotal / std::max(1L, calls) / (1000.0 * block / sv::Engine::kSampleRate), callWorst, callLate);
    std::printf("%s: %.1f s of audio in %.1f s, block %d, ahead %zu frames: underruns %llu, slow blocks %llu, average %.2f ms, slowest %.1f ms, peak %.4f, footprint %ld MB (peak resident %ld)\n",
                offline ? "offline" : "real time", seconds, since(run0), block, cfg.targetFill, (unsigned long long)engine.underruns(),
                (unsigned long long)engine.slowBlocks(), engine.averageBlockMs(), engine.slowestBlockMs(), peak, nowMb(), rssMb());
    if (const char* path = std::getenv("ET_WAV")) if (FILE* f = std::fopen(path, "wb")) {
        auto w32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); }; auto w16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
        const uint32_t bytes = static_cast<uint32_t>(wav.size() * 4);
        std::fwrite("RIFF", 1, 4, f); w32(36 + bytes); std::fwrite("WAVEfmt ", 1, 8, f); w32(16); w16(3); w16(2); w32(48000); w32(48000 * 8); w16(8); w16(32);
        std::fwrite("data", 1, 4, f); w32(bytes); std::fwrite(wav.data(), 4, wav.size(), f); std::fclose(f);
    }
    { const auto t1 = engine.guestCpuSeconds(); const double wall = std::max(0.1, since(run0)); std::printf("CPU by guest thread (cores):");
      for (auto& [tid, c1] : t1) { double c0 = 0; for (auto& [t0id, v] : threads0) if (t0id == tid) c0 = v; std::printf(" [%d] %.2f", tid, (c1 - c0) / wall); } std::printf("\n"); }
    std::printf("screen frames presented: %.1f per second\n", (engine.screenFrames() - frames0) / std::max(0.1, since(run0)));
    if (std::getenv("ET_GFX")) { const auto t = engine.gfxTimes(); const auto c = engine.gfxCalls(); std::vector<std::pair<std::uint64_t, std::string>> v;
      for (auto& [k, ns] : t) v.push_back({ns, k}); std::sort(v.rbegin(), v.rend());
      std::printf("drawing time since start, by call (total, calls, per call):\n");
      for (size_t i = 0; i < v.size() && i < 8; ++i) std::printf("  %-26s %7.0f ms %8llu calls %8.1f us each\n", v[i].second.c_str(), v[i].first / 1e6, (unsigned long long)c.at(v[i].second), v[i].first / 1e3 / std::max<std::uint64_t>(1, c.at(v[i].second))); }
    std::printf("CPU used by the process: %.2f cores (user+system over the run)\n", (cpuSeconds() - cpu0) / std::max(0.1, since(run0)));
    std::printf("guest instructions per rendered block: %.0f\n", engine.slowBlocks() >= 0 && engine.guestInstructions() > insn0 ? double(engine.guestInstructions() - insn0) / std::max<double>(1, (seconds * sv::Engine::kSampleRate) / sv::Engine::kBlock) : 0.0);
    (void)blocks0;
    for (auto& [at, ms] : engine.stallLog()) std::printf("  stall at %.0f ms after start: block took %.0f ms\n", at, ms);
    { auto u = engine.underrunLog(); if (!u.empty()) { std::printf("  underruns (ms after start, frames missing):"); for (auto& [at, n] : u) std::printf(" %.0f/%.0f", at, n); std::printf("\n"); } }
    const auto ts = clk::now();
    engine.stop();
    std::printf("stopped in %.2f s\n", since(ts));
    return 0;
}
