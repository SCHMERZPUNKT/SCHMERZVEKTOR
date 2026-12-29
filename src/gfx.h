// State of the host-side replacement for the guest's 2D graphics, image and font libraries (see sdl_hle.cpp).
#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace sv {
struct GfxTexture {
    int w = 0, h = 0;
    std::vector<std::uint32_t> px;      // ARGB8888, not premultiplied
    std::uint32_t blend = 0;            // SDL blend mode bits: 0 none, 1 blend, 2 add, 4 mod, 8 mul
    std::uint8_t cr = 255, cg = 255, cb = 255, ca = 255;
    bool linear = false;                // scale quality hint at creation time
};
struct GfxFont {
    std::vector<std::uint8_t> data;
    std::shared_ptr<void> info;         // stbtt_fontinfo
    float scale = 0;
    int ascent = 0, descent = 0;        // pixels
};
struct GfxSurface { int w = 0, h = 0; std::uint32_t pixelsG = 0, bytes = 0; };

struct Gfx {
    int winW = 800, winH = 480;
    std::map<std::uint32_t, GfxTexture> tex;
    std::map<std::uint32_t, GfxFont> fonts;
    std::map<std::uint32_t, GfxSurface> surfaces;   // key: guest address of the SDL_Surface
    std::uint32_t nextHandle = 0x3000;
    // renderer state
    std::uint32_t target = 0;                       // 0 = the window
    std::uint8_t dr = 0, dg = 0, db = 0, da = 255;
    std::uint32_t dblend = 0;
    std::vector<std::uint32_t> back;                // the window's back buffer
    std::string hintScale;
    std::uint32_t errG = 0, fmtG = 0, nameG = 0;
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now(), lastPresent{};
    int presentHz = 30;                             // RenderPresent paces itself to this; 0 = unpaced
    int hiddenHz = 10;                              // ... and to this while nobody is looking (visible == false), when drawing to the window is skipped too
    std::atomic<bool> visible{true};
    std::map<std::string, std::uint64_t> calls;     // per function, for performance and coverage notes
    std::map<std::string, std::uint64_t> ns;        // time spent in each, summed
    // the latest presented frame, for whoever shows it
    std::mutex mu;
    std::vector<std::uint32_t> front;
    std::uint64_t frameNo = 0;
};
}  // namespace sv
