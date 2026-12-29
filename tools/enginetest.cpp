// enginetest <rootfs-dir>: drives sv::Engine like a plugin host would, headless. Environment:
//   ET_SECONDS=10   length of the run          ET_BLOCK=512     host block size in frames (48 kHz)
//   ET_FILL=1024    frames rendered ahead      ET_NOTE=60,64    notes: on at 1 s, off at 70% of the run
//   ET_WAV=file     write the output           ET_OFFLINE=1     read as fast as the engine can render
//   ET_RESTARTS=3   start and stop that many times first (lifecycle test; each waits for the instrument to run)
//   ET_SHOT=2       save the screen as PNG at that second       ET_TOUCH="3:680,337:0.4"  as in svtrace
#include <mach/mach.h>
#include <sys/resource.h>
#include <sys/stat.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <thread>

#include "engine.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

using clk = std::chrono::steady_clock;
static double since(clk::time_point t) { return std::chrono::duration<double>(clk::now() - t).count(); }
static long nowMb() { task_vm_info_data_t i{}; mach_msg_type_number_t n = TASK_VM_INFO_COUNT; task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&i), &n); return static_cast<long>(i.phys_footprint / (1024 * 1024)); }  // includes compressed pages
static long rssMb() { rusage u{}; getrusage(RUSAGE_SELF, &u); return u.ru_maxrss / (1024 * 1024); }  // macOS: bytes

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: enginetest <rootfs-dir>\n"); return 2; }
    const char* home = std::getenv("HOME");
    sv::Engine::Config cfg;
    cfg.rootfs = argv[1];
    cfg.runroot = std::string(home) + "/.local/share/SCHMERZVECTOR/run-engine";
    ::mkdir((std::string(home) + "/.local/share/SCHMERZVECTOR").c_str(), 0755);
    auto env = [](const char* k, double d) { const char* v = std::getenv(k); return v ? std::atof(v) : d; };
    const double seconds = env("ET_SECONDS", 10);
    const int block = static_cast<int>(env("ET_BLOCK", 512));
    cfg.targetFill = static_cast<std::size_t>(env("ET_FILL", 1024));
    const bool offline = std::getenv("ET_OFFLINE") != nullptr;

    sv::Engine engine;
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
    std::this_thread::sleep_for(std::chrono::milliseconds(300));  // let the ring fill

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
    std::vector<int> notes;
    if (const char* n = std::getenv("ET_NOTE")) for (const char* c = n; *c;) { notes.push_back(std::atoi(c)); while (*c && *c != ',') ++c; if (*c) ++c; }
    std::vector<float> wav;
    std::vector<float> l(block), r(block);
    const long total = static_cast<long>(seconds * sv::Engine::kSampleRate) / block * block;
    double peak = 0;
    sv::u64 seen = 0;
    int shot = 0, touched = 0;
    const auto run0 = clk::now();
    for (long pos = 0; pos < total; pos += block) {
        const double tsec = static_cast<double>(pos) / sv::Engine::kSampleRate;
        if (!notes.empty() && tsec >= 1.0 && pos - block < static_cast<long>(sv::Engine::kSampleRate)) for (int n : notes) { const std::uint8_t m[3] = {0x90, static_cast<std::uint8_t>(n), 100}; engine.sendMidi(m, 3, 0); }
        if (!notes.empty() && tsec >= seconds * 0.7 && tsec - block / 48000.0 < seconds * 0.7) for (int n : notes) { const std::uint8_t m[3] = {0x80, static_cast<std::uint8_t>(n), 0}; engine.sendMidi(m, 3, 0); }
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
                const std::string path = std::string(home) + "/.local/share/SCHMERZVECTOR/shots/engine.png";
                ::mkdir((std::string(home) + "/.local/share/SCHMERZVECTOR/shots").c_str(), 0755);
                stbi_write_png(path.c_str(), w, h, 4, rgba.data(), w * 4);
                std::printf("saved %s\n", path.c_str());
            }
            shot = 1;
        }
        if (offline) engine.readAudioWaiting(l.data(), r.data(), block, 10000); else engine.readAudio(l.data(), r.data(), block);
        for (int i = 0; i < block; ++i) { wav.push_back(l[i]); wav.push_back(r[i]); peak = std::max<double>(peak, std::fabs(l[i])); }
        if (!offline) std::this_thread::sleep_until(run0 + std::chrono::microseconds(static_cast<long long>((pos + block) * 1e6 / sv::Engine::kSampleRate)));
    }
    std::printf("%s: %.1f s of audio in %.1f s, block %d, ahead %zu frames: underruns %llu, slow blocks %llu, slowest %.1f ms, peak %.4f, footprint %ld MB (peak resident %ld)\n",
                offline ? "offline" : "real time", seconds, since(run0), block, cfg.targetFill, (unsigned long long)engine.underruns(),
                (unsigned long long)engine.slowBlocks(), engine.slowestBlockMs(), peak, nowMb(), rssMb());
    if (const char* path = std::getenv("ET_WAV")) if (FILE* f = std::fopen(path, "wb")) {
        auto w32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); }; auto w16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
        const uint32_t bytes = static_cast<uint32_t>(wav.size() * 4);
        std::fwrite("RIFF", 1, 4, f); w32(36 + bytes); std::fwrite("WAVEfmt ", 1, 8, f); w32(16); w16(3); w16(2); w32(48000); w32(48000 * 8); w16(8); w16(32);
        std::fwrite("data", 1, 4, f); w32(bytes); std::fwrite(wav.data(), 4, wav.size(), f); std::fclose(f);
    }
    for (auto& [at, ms] : engine.stallLog()) std::printf("  stall at %.0f ms after start: block took %.0f ms\n", at, ms);
    { auto u = engine.underrunLog(); if (!u.empty()) { std::printf("  underruns (ms after start, frames missing):"); for (auto& [at, n] : u) std::printf(" %.0f/%.0f", at, n); std::printf("\n"); } }
    const auto ts = clk::now();
    engine.stop();
    std::printf("stopped in %.2f s\n", since(ts));
    return 0;
}
