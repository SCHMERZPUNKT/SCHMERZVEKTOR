// svtrace <rootfs-dir> <guest-program> [args...]: runs a guest program from an unpacked root filesystem and logs its syscalls.
#include <cstdio>
#include <algorithm>
#include <cstdint>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <atomic>
#include <algorithm>
#include <chrono>
#include <map>
#include <string>
#include <thread>
#include <vector>
#include <sys/stat.h>

#include "userland.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

int main(int argc, char** argv) {
    if (argc < 3) { std::fprintf(stderr, "svtrace %s\nusage: svtrace <rootfs-dir> <guest-program> [args...]\n", SV_VERSION); return 2; }
    sv::Options o;
    o.rootfs = argv[1];
    while (o.rootfs.size() > 1 && o.rootfs.back() == '/') o.rootfs.pop_back();
    const char* home = std::getenv("HOME");
    o.runroot = std::string(home ? home : ".") + "/.local/share/SCHMERZVECTOR/run";
    ::mkdir((std::string(home ? home : ".") + "/.local/share/SCHMERZVECTOR").c_str(), 0755);
    ::mkdir(o.runroot.c_str(), 0755);
    for (int i = 2; i < argc; ++i) o.argv.push_back(argv[i]);
    o.cwd = o.argv[0].substr(0, std::max<size_t>(o.argv[0].rfind('/'), 1));  // the guest starts in its own directory
    o.envp = {"PATH=/usr/bin:/bin:/usr/sbin:/sbin", "HOME=/root", "SDL_VIDEODRIVER=dummy", "SDL_RENDER_DRIVER=software"};  // headless: no GPU, no screen
    if (std::getenv("SV_IEEE")) o.fpscr = 0;  // for comparing against the faster default
    if (std::getenv("SV_GUEST_SDL")) o.sdlStub = false;  // the guest's own graphics libraries on SDL's dummy video driver, for comparison
    if (const char* fps = std::getenv("SV_FPS")) o.presentHz = std::atoi(fps);
    if (std::getenv("SV_DUMP_FRAMES")) o.envp.push_back("SDL_VIDEO_DUMMY_SAVE_FRAMES=1");  // with the guest's own SDL: frames land in <run>/frames
    o.trace = !std::getenv("SV_QUIET");
    sv::Process p(std::move(o));

    // SV_JACK_SECONDS=N: once the guest has started its audio client, pull N seconds of audio (128-frame blocks) from it,
    // report timing, and write the first two output ports to SV_WAV as 32-bit float. SV_JACK_FREE=1 runs as fast as
    // possible instead of in real time, which measures how much faster than real time the emulation is.
    const char* secs = std::getenv("SV_JACK_SECONDS");
    std::thread driver;
    if (secs) driver = std::thread([&p, n = std::atof(secs)] {
        using clk = std::chrono::steady_clock;
        while (!p.jackActive() && !p.dead) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        std::this_thread::sleep_for(std::chrono::milliseconds(500));  // let the guest finish its own start-up
        std::vector<size_t> outs;
        for (size_t i = 0; i < p.jackPorts().size(); ++i) if (!p.jackPorts()[i].midi && p.jackPorts()[i].out) outs.push_back(i);
        const unsigned N = 128, blocks = static_cast<unsigned>(n * 48000 / N);
        const bool free = std::getenv("SV_JACK_FREE") != nullptr;
        // SV_NOTE=n: note-on n at the start, note-off at 70% of the run, into the first MIDI input port
        const char* note = std::getenv("SV_NOTE");
        size_t midiIn = SIZE_MAX;
        for (size_t i = 0; i < p.jackPorts().size(); ++i) if (p.jackPorts()[i].name.find(std::getenv("SV_EXT") ? "external_midi_in" : ":midi_in") != std::string::npos) midiIn = i;
        std::vector<float> wav;
        double worst = 0, total = 0, peak = 0; unsigned late = 0, done = 0;
        const auto t0 = clk::now();
        const auto i0 = p.guestInstructions();
        for (unsigned b = 0; b < blocks && !p.dead; ++b) {
            if (note && midiIn != SIZE_MAX && (b == 0 || b == blocks * 7 / 10)) {
                // SV_NOTE is a comma list of notes; SV_ALLCH repeats them on all 16 channels
                for (const char* c = note; *c;) {
                    const int n = std::atoi(c);
                    for (int ch = 0; ch < (std::getenv("SV_ALLCH") ? 16 : 1); ++ch) {
                        const uint8_t m[3] = {static_cast<uint8_t>((b == 0 ? 0x90 : 0x80) | ch), static_cast<uint8_t>(n), static_cast<uint8_t>(b == 0 ? 100 : 0)};
                        p.jackMidiIn(midiIn, 0, m, 3);
                    }
                    while (*c && *c != ',') ++c;
                    if (*c == ',') ++c;
                }
            }
            const auto s = clk::now();
            if (!p.jackProcess(N)) { std::fprintf(stderr, "[svtrace] process cycle %u failed\n", b); break; }
            const double ms = std::chrono::duration<double, std::milli>(clk::now() - s).count();
            worst = std::max(worst, ms); total += ms; ++done; if (ms > 1000.0 * N / 48000) ++late;
            for (unsigned i = 0; i < N; ++i) for (int c = 0; c < 2; ++c) {
                const float v = outs.size() > static_cast<size_t>(c) ? p.jackAudio(outs[c])[i] : 0.f;
                wav.push_back(v); peak = std::max(peak, static_cast<double>(std::abs(v)));
            }
            if (!free) std::this_thread::sleep_until(t0 + std::chrono::microseconds(static_cast<long long>((b + 1) * N * 1e6 / 48000)));
        }
        const double wall = std::chrono::duration<double>(clk::now() - t0).count();
        std::fprintf(stderr, "[svtrace] audio: %u blocks, %zu output ports, avg %.2f ms, worst %.2f ms, %u over the %.2f ms budget, peak %.4f, wall %.1f s for %.1f s of audio\n",
                     done, outs.size(), done ? total / done : 0.0, worst, late, 1000.0 * N / 48000, peak, wall, done * N / 48000.0);
        { double st, run; p.jackStats(st, run); std::fprintf(stderr, "[svtrace] per block: %.3f ms from request to guest start, %.3f ms inside the guest callback\n", st, run); }
        { const auto i1 = p.guestInstructions();
          std::fprintf(stderr, "[svtrace] guest instructions per block, by guest thread:");
          for (size_t k = 0; k < i0.size() && k < i1.size(); ++k) std::fprintf(stderr, " [%d] %.0fk", i1[k].first, done ? double(i1[k].second - i0[k].second) / done / 1000 : 0.0);
          std::fprintf(stderr, "\n"); }
        if (const char* path = std::getenv("SV_WAV")) {
            if (FILE* f = std::fopen(path, "wb")) {
                auto w32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
                auto w16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
                const uint32_t bytes = static_cast<uint32_t>(wav.size() * 4);
                std::fwrite("RIFF", 1, 4, f); w32(36 + bytes); std::fwrite("WAVEfmt ", 1, 8, f); w32(16); w16(3); w16(2); w32(48000); w32(48000 * 8); w16(8); w16(32);
                std::fwrite("data", 1, 4, f); w32(bytes); std::fwrite(wav.data(), 4, wav.size(), f); std::fclose(f);
            }
        }
        p.die(0);
    });
    // SV_SHOT="1.5,4": save the screen as PNG at those seconds after start (to ~/.local/share/SCHMERZVECTOR/shots).
    // SV_TOUCH="2:400,240:0.2;5:100,50:1": at 2 s press at (400,240) for 0.2 s; then at 5 s press (100,50) for 1 s.
    std::thread script;
    std::atomic<bool> scriptStop{false};
    if (std::getenv("SV_SHOT") || std::getenv("SV_TOUCH") || std::getenv("SV_DRAG") || std::getenv("SV_CC") || std::getenv("SV_TOUCH2") || std::getenv("SV_ENC") || std::getenv("SV_BTN") || std::getenv("SV_PC")) script = std::thread([&] {
        using clk = std::chrono::steady_clock;
        struct Ev { double at; int kind; int x, y; };  // kind 0 shot, 1 down, 2 up, 3 move, 4 controller (x = number, y = value)
        std::vector<Ev> evs;
        if (const char* sh = std::getenv("SV_SHOT")) for (const char* c = sh; *c;) { evs.push_back({std::atof(c), 0, 0, 0}); while (*c && *c != ',') ++c; if (*c) ++c; }
        if (const char* tc = std::getenv("SV_TOUCH")) for (const char* c = tc; *c;) {
            double at = 0, hold = 0; int x = 0, y = 0;
            if (std::sscanf(c, "%lf:%d,%d:%lf", &at, &x, &y, &hold) == 4) { evs.push_back({at, 1, x, y}); evs.push_back({at + hold, 2, x, y}); }
            while (*c && *c != ';') ++c; if (*c) ++c;
        }
        if (const char* tc = std::getenv("SV_TOUCH2")) for (const char* c = tc; *c;) {  // a second finger (slot 1), same format as SV_TOUCH
            double at = 0, hold = 0; int x = 0, y = 0;
            if (std::sscanf(c, "%lf:%d,%d:%lf", &at, &x, &y, &hold) == 4) { evs.push_back({at, 5, x, y}); evs.push_back({at + hold, 6, x, y}); }
            while (*c && *c != ';') ++c; if (*c) ++c;
        }
        // SV_ENC="3:1:+200;4:21:-50": at 3 s move panel encoder 1 by +200 (14-bit relative); SV_BTN="5:64:1;5.3:64:0": panel controller 64 = 1 then 0
        if (const char* ec = std::getenv("SV_ENC")) for (const char* c = ec; *c;) {
            double at = 0; int n = 0, d = 0;
            if (std::sscanf(c, "%lf:%d:%d", &at, &n, &d) == 3) evs.push_back({at, 7, n, d});
            while (*c && *c != ';') ++c; if (*c) ++c;
        }
        if (const char* bc = std::getenv("SV_BTN")) for (const char* c = bc; *c;) {
            double at = 0; int n = 0, v = 0;
            if (std::sscanf(c, "%lf:%d:%d", &at, &n, &v) == 3) evs.push_back({at, 8, n, v});
            while (*c && *c != ';') ++c; if (*c) ++c;
        }
        if (const char* pc = std::getenv("SV_PC")) for (const char* c = pc; *c;) {  // SV_PC="4:5": at 4 s program change 5 on the external MIDI input
            double at = 0; int n = 0;
            if (std::sscanf(c, "%lf:%d", &at, &n) == 2) evs.push_back({at, 9, n, 0});
            while (*c && *c != ';') ++c; if (*c) ++c;
        }
        if (const char* cc = std::getenv("SV_CC")) for (const char* c = cc; *c;) {  // SV_CC="4:49:127;5:13:64": at 4 s controller 49 = 127 on the external MIDI input
            double at = 0; int n = 0, v = 0;
            if (std::sscanf(c, "%lf:%d:%d", &at, &n, &v) == 3) evs.push_back({at, 4, n, v});
            while (*c && *c != ';') ++c; if (*c) ++c;
        }
        if (const char* dc = std::getenv("SV_DRAG")) for (const char* c = dc; *c;) {
            double at = 0, dur = 0; int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            if (std::sscanf(c, "%lf:%d,%d>%d,%d:%lf", &at, &x0, &y0, &x1, &y1, &dur) == 6) {
                const int steps = std::max(2, static_cast<int>(dur * 30));
                evs.push_back({at, 1, x0, y0});
                for (int i = 1; i <= steps; ++i) evs.push_back({at + dur * i / steps, 3, x0 + (x1 - x0) * i / steps, y0 + (y1 - y0) * i / steps});
                evs.push_back({at + dur + 0.05, 2, x1, y1});
            }
            while (*c && *c != ';') ++c; if (*c) ++c;
        }
        std::sort(evs.begin(), evs.end(), [](const Ev& a, const Ev& b) { return a.at < b.at; });
        const auto t0 = clk::now();
        const std::string dir = std::string(std::getenv("HOME")) + "/.local/share/SCHMERZVECTOR/shots";
        ::mkdir(dir.c_str(), 0755);
        int tid = 1; sv::u64 seen = 0;
        for (auto& e : evs) {
            while (!scriptStop && clk::now() < t0 + std::chrono::microseconds(static_cast<long long>(e.at * 1e6))) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            if (scriptStop) return;
            if (e.kind == 1) p.touchDown(0, tid++, e.x, e.y);
            else if (e.kind == 2) p.touchUp(0);
            else if (e.kind == 3) p.touchMove(0, e.x, e.y);
            else if (e.kind == 5) p.touchDown(1, 100 + tid++, e.x, e.y);
            else if (e.kind == 6) p.touchUp(1);
            else if (e.kind == 7 || e.kind == 8) {
                size_t pan = SIZE_MAX;
                for (size_t i = 0; i < p.jackPorts().size(); ++i) { const auto& nm = p.jackPorts()[i].name; if (!p.jackPorts()[i].out && nm.size() > 8 && nm.compare(nm.size() - 8, 8, ":midi_in") == 0) pan = i; }
                if (pan != SIZE_MAX && e.kind == 7) {
                    const int v = e.y & 0x3fff;  // two's complement in 14 bits
                    const uint8_t lsb[3] = {0xB0, static_cast<uint8_t>(e.x + 32), static_cast<uint8_t>(v & 127)}, msb[3] = {0xB0, static_cast<uint8_t>(e.x), static_cast<uint8_t>(v >> 7)};
                    p.jackMidiIn(pan, 0, lsb, 3); p.jackMidiIn(pan, 1, msb, 3);
                } else if (pan != SIZE_MAX) { const uint8_t m[3] = {0xB0, static_cast<uint8_t>(e.x), static_cast<uint8_t>(e.y)}; p.jackMidiIn(pan, 0, m, 3); }
            }
            else if (e.kind == 9) {
                size_t ext = SIZE_MAX;
                for (size_t i = 0; i < p.jackPorts().size(); ++i) if (p.jackPorts()[i].name.find("external_midi_in") != std::string::npos) ext = i;
                const uint8_t m[2] = {0xC0, static_cast<uint8_t>(e.x)};
                if (ext != SIZE_MAX) p.jackMidiIn(ext, 0, m, 2);
            }
            else if (e.kind == 4) {
                size_t ext = SIZE_MAX;
                for (size_t i = 0; i < p.jackPorts().size(); ++i) if (p.jackPorts()[i].name.find("external_midi_in") != std::string::npos) ext = i;
                const uint8_t m[3] = {0xB0, static_cast<uint8_t>(e.x), static_cast<uint8_t>(e.y)};
                if (ext != SIZE_MAX) p.jackMidiIn(ext, 0, m, 3);
            }
            else {
                std::vector<sv::u32> px; int w, h; sv::u64 s2 = 0;
                if (!p.frame(px, w, h, s2)) { std::fprintf(stderr, "[svtrace] no frame to save at %.1f s\n", e.at); continue; }
                std::vector<uint8_t> rgba(px.size() * 4);
                for (size_t i = 0; i < px.size(); ++i) { rgba[4 * i] = px[i] >> 16; rgba[4 * i + 1] = px[i] >> 8; rgba[4 * i + 2] = px[i]; rgba[4 * i + 3] = 255; }
                char name[256]; std::snprintf(name, sizeof name, "%s/shot_%05.1f.png", dir.c_str(), e.at);
                stbi_write_png(name, w, h, 4, rgba.data(), w * 4);
                if (std::getenv("SV_SHOT_RAW")) { std::string rp = std::string(name) + ".rgba"; if (FILE* f = std::fopen(rp.c_str(), "wb")) { std::fwrite(rgba.data(), 1, rgba.size(), f); std::fclose(f); } }
                std::fprintf(stderr, "[svtrace] saved %s (frame %llu)\n", name, static_cast<unsigned long long>(s2));
                (void)seen;
            }
        }
    });
    // SV_PROBE=midi_in|external_midi_in: from 3 s on, send controller n (0..127, value 100, channel 1) to that port every 0.4 s and
    // report which part of the screen changed (outside the animated centre pad). Needs SV_JACK_SECONDS.
    std::thread probe;
    if (const char* port = std::getenv("SV_PROBE")) probe = std::thread([&p, name = std::string(port)] {
        using namespace std::chrono_literals;
        while (!p.jackActive() && !p.dead) std::this_thread::sleep_for(20ms);
        size_t idx = SIZE_MAX;
        for (size_t i = 0; i < p.jackPorts().size(); ++i) { const auto& n = p.jackPorts()[i].name; if (!p.jackPorts()[i].out && n.size() > name.size() && n.compare(n.size() - name.size(), name.size(), name) == 0 && n[n.size() - name.size() - 1] == ':') idx = i; }
        if (idx == SIZE_MAX) { std::fprintf(stderr, "[probe] no such port\n"); return; }
        std::this_thread::sleep_for(4s);
        std::vector<sv::u32> prev, cur; int w = 0, h = 0; sv::u64 seen = 0;
        auto grab = [&](std::vector<sv::u32>& out) { for (int tries = 0; tries < 50 && !p.dead; ++tries) { sv::u64 s = 0; if (p.frame(out, w, h, s)) return true; std::this_thread::sleep_for(10ms); } return false; };
        (void)seen;
        grab(prev);
        auto changed = [&](const std::vector<sv::u32>& A, const std::vector<sv::u32>& B, int& x0, int& y0, int& x1, int& y1) {
            int n = 0; x0 = w; y0 = h; x1 = y1 = -1;
            for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
                if (x >= 190 && x < 610 && y < 420) continue;     // the animated pad
                if (y >= 434 && y < 452) continue;                // animated strip above the bar graphs
                if (((A[y * w + x] ^ B[y * w + x]) & 0xffffff) == 0) continue;
                ++n; x0 = std::min(x0, x); y0 = std::min(y0, y); x1 = std::max(x1, x); y1 = std::max(y1, y);
            }
            return n;
        };
        if (std::getenv("SV_PROBE_BTN")) {  // controllers 64..74: press (1), release (0), again, then 2 and 0; the screen change of each step
            const bool taps = std::strlen(std::getenv("SV_PROBE_BTN")) > 1;  // SV_PROBE_BTN=71,72: those only, four quick presses each
            for (int cc = 64; cc <= 74 && !p.dead; ++cc) {
                if (taps && !std::strstr(std::getenv("SV_PROBE_BTN"), std::to_string(cc).c_str())) continue;
                std::string line;
                std::vector<int> pattern = taps ? std::vector<int>{1, 0, 1, 0, 1, 0, 1, 0} : std::vector<int>{1, 0, 1, 0, 2, 0};
                for (int v : pattern) {
                    const uint8_t m[3] = {0xB0, static_cast<uint8_t>(cc), static_cast<uint8_t>(v)};
                    p.jackMidiIn(idx, 0, m, 3); std::this_thread::sleep_for(taps ? 250ms : 400ms);
                    if (!grab(cur)) break;
                    int a0, b0, a1, b1; const int n = changed(prev, cur, a0, b0, a1, b1); prev = cur;
                    char b[96]; std::snprintf(b, sizeof b, " v%d:%d", v, n); line += b;
                    if (n > 60) { std::snprintf(b, sizeof b, "(%d,%d-%d,%d)", a0, b0, a1, b1); line += b; }
                }
                std::fprintf(stderr, "[probe] button %d:%s\n", cc, line.c_str());
            }
            return;
        }
        for (int cc = 0; cc < 128 && !p.dead; ++cc) {
            // two different values: a real control shows a change both times
            if (std::getenv("SV_PROBE_ENC") && (cc < 1 || cc > 31)) continue;
            // SV_PROBE_ENC: a panel encoder is a 14-bit signed move, low 7 bits on cc+32 first, then the high 7 bits on cc
            const bool enc = std::getenv("SV_PROBE_ENC") != nullptr;
            const uint8_t lsbUp[3] = {0xB0, static_cast<uint8_t>(cc + 32), 60}, msbUp[3] = {0xB0, static_cast<uint8_t>(cc), 0};
            const uint8_t lsbDn[3] = {0xB0, static_cast<uint8_t>(cc + 32), 60}, msbDn[3] = {0xB0, static_cast<uint8_t>(cc), 127};
            const uint8_t hi[3] = {0xB0, static_cast<uint8_t>(cc), 120}, lo[3] = {0xB0, static_cast<uint8_t>(cc), 8};
            if (enc) { p.jackMidiIn(idx, 0, lsbUp, 3); p.jackMidiIn(idx, 1, msbUp, 3); } else p.jackMidiIn(idx, 0, hi, 3);
            std::this_thread::sleep_for(350ms);
            if (!grab(cur)) break;
            int a0, b0, a1, b1; const int n1 = changed(prev, cur, a0, b0, a1, b1);
            prev = cur;
            if (enc) { p.jackMidiIn(idx, 0, lsbDn, 3); p.jackMidiIn(idx, 1, msbDn, 3); } else p.jackMidiIn(idx, 0, lo, 3);
            std::this_thread::sleep_for(350ms);
            if (!grab(cur)) break;
            int c0, d0, c1, d1; const int n2 = changed(prev, cur, c0, d0, c1, d1);
            prev = cur;
            if (n1 > 60 && n2 > 60) std::fprintf(stderr, "[probe] controller %3d: %4d / %4d pixels, box (%d,%d)-(%d,%d)\n", cc, n1, n2, std::min(a0, c0), std::min(b0, d0), std::max(a1, c1), std::max(b1, d1));
        }
        std::fprintf(stderr, "[probe] done\n");
    });
    // SV_PROBE_PARAM=<delta>: for panel encoders 1..31, move by +delta then -delta, and list which of the instrument's 53
    // externally controllable parameters (read from its memory) changed. Needs SV_JACK_SECONDS; SV_TOUCH can pick a page first.
    std::thread pprobe;
    if (const char* dl = std::getenv("SV_PROBE_PARAM")) pprobe = std::thread([&p, delta = std::atoi(dl)] {
        using namespace std::chrono_literals;
        while (!p.jackActive() && !p.dead) std::this_thread::sleep_for(20ms);
        size_t pan = SIZE_MAX;
        for (size_t i = 0; i < p.jackPorts().size(); ++i) { const auto& nm = p.jackPorts()[i].name; if (!p.jackPorts()[i].out && nm.size() > 8 && nm.compare(nm.size() - 8, 8, ":midi_in") == 0) pan = i; }
        std::this_thread::sleep_for(5s);
        auto rd32 = [&](sv::u32 a) { sv::u32 v = 0; if (p.mem.ok(a, 4, sv::kRead)) std::memcpy(&v, p.mem.host(a), 4); return v; };
        auto snapshot = [&] { std::vector<float> v(53, NAN); for (int cc = 0; cc < 53; ++cc) { const sv::u32 ptr = rd32(0x182008 + (cc + 0x132) * 4); if (ptr) { sv::u32 b = rd32(ptr); std::memcpy(&v[cc], &b, 4); } } return v; };
        auto move = [&](int enc, int d) {
            const int v = d & 0x3fff;
            const uint8_t lsb[3] = {0xB0, static_cast<uint8_t>(enc + 32), static_cast<uint8_t>(v & 127)}, msb[3] = {0xB0, static_cast<uint8_t>(enc), static_cast<uint8_t>(v >> 7)};
            p.jackMidiIn(pan, 0, lsb, 3); p.jackMidiIn(pan, 1, msb, 3);
        };
        const auto base = snapshot();
        std::fprintf(stderr, "[param] parameters present at external controller:");
        for (int cc = 0; cc < 53; ++cc) if (!std::isnan(base[cc])) std::fprintf(stderr, " %d", cc);
        std::fprintf(stderr, "\n");
        for (int enc = 1; enc <= 31 && !p.dead; ++enc) {
            const auto before = snapshot();
            move(enc, delta); std::this_thread::sleep_for(300ms);
            const auto after = snapshot();
            move(enc, -delta); std::this_thread::sleep_for(300ms);
            std::string line;
            for (int cc = 0; cc < 53; ++cc) if (!std::isnan(before[cc]) && before[cc] != after[cc]) { char b[64]; std::snprintf(b, sizeof b, " [cc%d %.4g->%.4g]", cc, before[cc], after[cc]); line += b; }
            std::fprintf(stderr, "[param] encoder %2d:%s\n", enc, line.empty() ? " (no change)" : line.c_str());
        }
    });
    // (SV_DRAG="2:755,80>755,200:1.5": at 2 s press at (755,80), move to (755,200) over 1.5 s, release. Several, separated by ';'.)
    // SV_PROF=1: sample where the guest threads are every 200 us and print the busiest places at the end.
    std::map<std::string, unsigned> hist;
    std::thread prof;
    std::atomic<bool> profStop{false};
    if (std::getenv("SV_PROF")) prof = std::thread([&] {
        while (!profStop) {
            for (auto& [tid, w] : p.guestWhere()) {
                std::string key = w;
                if (w.rfind("exe/ld", 0) == 0) { unsigned a = std::strtoul(w.c_str() + 7, nullptr, 16) & ~0x3fu; char b[32]; std::snprintf(b, sizeof b, "exe/ld 0x%x", a); key = b; }
                else { const size_t k = w.rfind("+0x"); unsigned long o = std::strtoul(w.c_str() + k + 3, nullptr, 16) & ~0x3ful; char b[32]; std::snprintf(b, sizeof b, "+0x%lx", o); key = w.substr(0, k) + b; }
                if (tid != 106) ++hist[key];  // thread 106 is the screen renderer, not audio
            }
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    });
    // SV_MIDIOUT=1: print what the instrument sends on its MIDI output ports (with the time since start)
    std::thread outlog;
    if (std::getenv("SV_MIDIOUT")) outlog = std::thread([&p] {
        using namespace std::chrono_literals;
        const auto t0 = std::chrono::steady_clock::now();
        while (!p.dead) {
            for (auto& [port, bytes] : p.jackMidiOut()) {
                char b[256]; int n = std::snprintf(b, sizeof b, "[midiout %6.2f s] %s:", std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), p.jackPorts()[port].name.c_str());
                for (auto x : bytes) n += std::snprintf(b + n, sizeof b - n, " %02x", x);
                std::fprintf(stderr, "%s\n", b);
            }
            std::this_thread::sleep_for(20ms);
        }
    });
    const int rc = p.run();
    if (outlog.joinable()) outlog.join();
    scriptStop = true;
    if (script.joinable()) script.join();
    if (probe.joinable()) probe.join();
    if (pprobe.joinable()) pprobe.join();
    profStop = true;
    if (prof.joinable()) {
        prof.join();
        std::vector<std::pair<unsigned, std::string>> top;
        unsigned total = 0;
        std::map<std::string, unsigned> mod;
        for (auto& [k, n] : hist) { top.push_back({n, k}); total += n; mod[k.substr(0, k.rfind('+') == std::string::npos ? k.rfind(' ') : k.rfind('+'))] += n; }
        std::sort(top.rbegin(), top.rend());
        if (std::getenv("SV_PROF_MAPS")) std::fprintf(stderr, "%s", p.regionsDump().c_str());
        std::fprintf(stderr, "[svtrace] profile: %u samples (all threads but the screen renderer)\n", total);
        for (auto& [m, n] : mod) if (n * 100 / std::max(1u, total) >= 1) std::fprintf(stderr, "  %5.1f%% %s\n", 100.0 * n / total, m.c_str());
        for (size_t i = 0; i < top.size() && i < 25; ++i) std::fprintf(stderr, "    %5.1f%% %s\n", 100.0 * top[i].first / total, top[i].second.c_str());
    }
    if (driver.joinable()) driver.join();
    std::fprintf(stderr, "[svtrace] guest exited with status %d%s%s\n", rc, p.failure.empty() ? "" : "; ", p.failure.c_str());
    return rc == 0 ? 0 : 1;
}
