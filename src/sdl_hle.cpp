// Host-side replacement for the guest's 2D graphics, image and font libraries: the 38 functions the guest imports, written
// from the public SDL2 / SDL_image / SDL_ttf API descriptions. A small software rasteriser draws into a window-sized
// buffer; presented frames are handed to whoever shows them. Touch events go back in through the guest's input device.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <thread>

#include <unistd.h>

#include "userland.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include "stb_image.h"
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

namespace sv {
using u16 = std::uint16_t;
namespace {
constexpr u32 kFormatARGB8888 = 0x16362004;
constexpr u32 kBlendNone = 0, kBlendBlend = 1, kBlendAdd = 2, kBlendMod = 4, kBlendMul = 8;

inline u32 pack(u32 a, u32 r, u32 g, u32 b) { return a << 24 | r << 16 | g << 8 | b; }
inline u32 div255(u32 v) { return (v + 127) / 255; }  // constant divisor: a multiply once compiled

// One source pixel (non-premultiplied) onto one destination pixel.
u32 blendPixel(u32 d, u32 sr, u32 sg, u32 sb, u32 sa, u32 mode) {
    const u32 da = d >> 24, dr = (d >> 16) & 255, dg = (d >> 8) & 255, db = d & 255;
    switch (mode) {
    case kBlendBlend: {
        const u32 ia = 255 - sa;
        return pack(sa + div255(da * ia), div255(sr * sa + dr * ia), div255(sg * sa + dg * ia), div255(sb * sa + db * ia));
    }
    case kBlendAdd: return pack(da, std::min(255u, dr + div255(sr * sa)), std::min(255u, dg + div255(sg * sa)), std::min(255u, db + div255(sb * sa)));
    case kBlendMod: return pack(da, div255(sr * dr), div255(sg * dg), div255(sb * db));
    case kBlendMul: { const u32 ia = 255 - sa; return pack(da, div255(sr * dr + dr * ia), div255(sg * dg + dg * ia), div255(sb * db + db * ia)); }
    default: return pack(sa, sr, sg, sb);
    }
}

struct Target { std::vector<u32>* px; int w, h; };

void plot(Target& t, int x, int y, u32 r, u32 g, u32 b, u32 a, u32 mode) {
    if (x < 0 || y < 0 || x >= t.w || y >= t.h) return;
    u32& d = (*t.px)[static_cast<size_t>(y) * t.w + x];
    d = blendPixel(d, r, g, b, a, mode);
}

void fillRect(Target& t, int x, int y, int w, int h, u32 r, u32 g, u32 b, u32 a, u32 mode) {
    const int x0 = std::max(0, x), y0 = std::max(0, y), x1 = std::min(t.w, x + w), y1 = std::min(t.h, y + h);
    for (int j = y0; j < y1; ++j) for (int i = x0; i < x1; ++i) { u32& d = (*t.px)[static_cast<size_t>(j) * t.w + i]; d = blendPixel(d, r, g, b, a, mode); }
}

void line(Target& t, int x0, int y0, int x1, int y1, u32 r, u32 g, u32 b, u32 a, u32 mode) {
    const int dx = std::abs(x1 - x0), dy = -std::abs(y1 - y0), sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        plot(t, x0, y0, r, g, b, a, mode);
        if (x0 == x1 && y0 == y1) break;
        const int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

// Nearest-neighbour (or 1:1) copy of a texture rectangle with the blend mode fixed at compile time, so the per-pixel loop has no
// branches on it; the common cases (no colour modulation, fully transparent or opaque source pixels) are cheap.
template <u32 Mode>
void copyNearest(Target& t, const GfxTexture& s, int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh, int x0, int y0, int x1, int y1) {
    const bool plain = s.cr == 255 && s.cg == 255 && s.cb == 255 && s.ca == 255;
    const bool unit = sw == dw;
    std::vector<int> xs;
    if (!unit) { xs.resize(static_cast<size_t>(x1 - x0)); for (int i = x0; i < x1; ++i) xs[static_cast<size_t>(i - x0)] = std::min(sx + static_cast<int>((static_cast<long long>(i - dx) * sw) / dw), sx + sw - 1); }
    for (int j = y0; j < y1; ++j) {
        const int sj = sh == dh ? sy + (j - dy) : std::min(sy + static_cast<int>((static_cast<long long>(j - dy) * sh) / dh), sy + sh - 1);
        const u32* src = s.px.data() + static_cast<size_t>(sj) * s.w;
        u32* dst = t.px->data() + static_cast<size_t>(j) * t.w;
        if (Mode == kBlendNone && plain && unit) { std::memcpy(dst + x0, src + sx + (x0 - dx), static_cast<size_t>(x1 - x0) * 4); continue; }
        for (int i = x0; i < x1; ++i) {
            u32 c = src[unit ? sx + (i - dx) : xs[static_cast<size_t>(i - x0)]];
            if (Mode == kBlendBlend && plain) {
                const u32 a = c >> 24;
                if (a == 0) continue;
                if (a == 255) { dst[i] = c; continue; }
            }
            u32 r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255, a = c >> 24;
            if (!plain) { r = div255(r * s.cr); g = div255(g * s.cg); b = div255(b * s.cb); a = div255(a * s.ca); }
            dst[i] = blendPixel(dst[i], r, g, b, a, Mode);
        }
    }
}

void copyTexture(Target& t, const GfxTexture& s, int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh) {
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    const int x0 = std::max(0, dx), y0 = std::max(0, dy), x1 = std::min(t.w, dx + dw), y1 = std::min(t.h, dy + dh);
    if (x0 >= x1 || y0 >= y1) return;
    if (s.linear && (sw != dw || sh != dh)) {  // smooth scaling: rare, kept simple
        for (int j = y0; j < y1; ++j) for (int i = x0; i < x1; ++i) {
            const float fx = (i - dx + 0.5f) * sw / dw - 0.5f, fy = (j - dy + 0.5f) * sh / dh - 0.5f;
            const int px0 = static_cast<int>(std::floor(fx)), py0 = static_cast<int>(std::floor(fy));
            const float ax = fx - px0, ay = fy - py0;
            auto at = [&](int x, int y) { x = std::clamp(x, sx, sx + sw - 1); y = std::clamp(y, sy, sy + sh - 1); return s.px[static_cast<size_t>(y) * s.w + x]; };
            const u32 p[4] = {at(px0, py0), at(px0 + 1, py0), at(px0, py0 + 1), at(px0 + 1, py0 + 1)};
            const float w4[4] = {(1 - ax) * (1 - ay), ax * (1 - ay), (1 - ax) * ay, ax * ay};
            float ch[4] = {0, 0, 0, 0};
            for (int k = 0; k < 4; ++k) for (int q = 0; q < 4; ++q) ch[q] += w4[k] * ((p[k] >> (24 - 8 * q)) & 255);
            const u32 c = pack(static_cast<u32>(ch[0] + .5f), static_cast<u32>(ch[1] + .5f), static_cast<u32>(ch[2] + .5f), static_cast<u32>(ch[3] + .5f));
            u32& d = (*t.px)[static_cast<size_t>(j) * t.w + i];
            d = blendPixel(d, div255(((c >> 16) & 255) * s.cr), div255(((c >> 8) & 255) * s.cg), div255((c & 255) * s.cb), div255((c >> 24) * s.ca), s.blend);
        }
        return;
    }
    switch (s.blend) {
    case kBlendBlend: copyNearest<kBlendBlend>(t, s, sx, sy, sw, sh, dx, dy, dw, dh, x0, y0, x1, y1); break;
    case kBlendAdd: copyNearest<kBlendAdd>(t, s, sx, sy, sw, sh, dx, dy, dw, dh, x0, y0, x1, y1); break;
    case kBlendMod: copyNearest<kBlendMod>(t, s, sx, sy, sw, sh, dx, dy, dw, dh, x0, y0, x1, y1); break;
    case kBlendMul: copyNearest<kBlendMul>(t, s, sx, sy, sw, sh, dx, dy, dw, dh, x0, y0, x1, y1); break;
    default: copyNearest<kBlendNone>(t, s, sx, sy, sw, sh, dx, dy, dw, dh, x0, y0, x1, y1); break;
    }
}

bool readFile(const std::string& path, std::vector<u8>& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}
}  // namespace

long Process::sdlCall(GuestThread& t, u32 n) {
    auto& r = t.jit->Regs();
    const u32 a0 = r[0], a1 = r[1], a2 = r[2], a3 = r[3];
    auto stack = [&](int i) { const u32 sp = r[13] + 4 * i; return mem.ok(sp, 4, kRead) ? *reinterpret_cast<u32*>(mem.host(sp)) : 0u; };
    auto flt = [&](int i) { float f; const u32 b = t.jit->ExtRegs()[i]; std::memcpy(&f, &b, 4); return f; };
    auto rd32 = [&](u32 a, int i) { return mem.ok(a + 4 * i, 4, kRead) ? *reinterpret_cast<u32*>(mem.host(a + 4 * i)) : 0u; };
    auto log = [&](const std::string& s) { if (opt.trace) traceLine(t.tid, "[sdl] " + s); };
    Gfx& g = gfx_;
    auto target = [&]() -> Target {
        if (g.target) { auto it = g.tex.find(g.target); if (it != g.tex.end()) return {&it->second.px, it->second.w, it->second.h}; }
        return {&g.back, g.winW, g.winH};
    };
    static const char* names[] = {"SDL_ClearError", "SDL_CreateRenderer", "SDL_CreateTexture", "SDL_CreateTextureFromSurface", "SDL_CreateWindow",
        "SDL_DestroyRenderer", "SDL_DestroyTexture", "SDL_DestroyWindow", "SDL_FreeSurface", "SDL_GetError", "SDL_GetRendererInfo", "SDL_GetRenderTarget",
        "SDL_GetTicks", "SDL_Init", "SDL_Quit", "SDL_RenderClear", "SDL_RenderCopy", "SDL_RenderDrawLine", "SDL_RenderDrawLinesF", "SDL_RenderDrawPoint",
        "SDL_RenderDrawPointF", "SDL_RenderDrawRect", "SDL_RenderFillRect", "SDL_RenderPresent", "SDL_SetHint", "SDL_SetRenderDrawBlendMode",
        "SDL_SetRenderDrawColor", "SDL_SetRenderTarget", "SDL_SetTextureAlphaMod", "SDL_SetTextureBlendMode", "SDL_SetTextureColorMod", "SDL_ShowCursor",
        "SDL_WarpMouseGlobal", "IMG_LoadTexture", "IMG_Quit", "TTF_Init", "TTF_OpenFont", "TTF_RenderText_Blended"};
    struct Timer {
        std::uint64_t& slot; std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
        ~Timer() { slot += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()); }
    };
    static std::uint64_t unnamed = 0;
    if (n - 100 < sizeof names / sizeof *names) ++g.calls[names[n - 100]];
    Timer timer{n - 100 < sizeof names / sizeof *names ? g.ns[names[n - 100]] : unnamed};

    auto newSurface = [&](int w, int h, const std::vector<u32>& px) -> u32 {  // an SDL_Surface in guest memory, ARGB8888
        const u32 s = gAlloc(64), bytes = std::max(16, w * h * 4), pixG = gAlloc(bytes);
        if (!s || !pixG) return 0;
        u32* f = reinterpret_cast<u32*>(mem.host(s));
        f[1] = g.fmtG; f[2] = w; f[3] = h; f[4] = w * 4; f[5] = pixG; f[9] = 0; f[10] = 0; f[11] = w; f[12] = h; f[14] = 1;
        std::memcpy(mem.host(pixG), px.data(), static_cast<size_t>(w) * h * 4);
        g.surfaces[s] = {w, h, pixG, bytes};
        return s;
    };
    auto newTexture = [&](GfxTexture&& tx) { const u32 h = g.nextHandle; g.nextHandle += 16; tx.linear = g.hintScale == "1" || g.hintScale == "linear" || g.hintScale == "best"; g.tex[h] = std::move(tx); return h; };

    const bool skip = g.target == 0 && !g.visible && (n == 115 || n == 116 || (n >= 117 && n <= 122));  // nobody is looking at the window
    if (skip) return 0;
    switch (n) {
    case 100: return 0;                                                   // SDL_ClearError
    case 101: return 0x2000;                                              // SDL_CreateRenderer
    case 102: {                                                           // SDL_CreateTexture(renderer, format, access, w, h)
        GfxTexture tx; tx.w = static_cast<int>(a3); tx.h = static_cast<int>(stack(0));
        if (tx.w <= 0 || tx.h <= 0 || tx.w > 8192 || tx.h > 8192) return 0;
        tx.px.assign(static_cast<size_t>(tx.w) * tx.h, 0);
        log("create texture " + std::to_string(tx.w) + "x" + std::to_string(tx.h) + " format " + std::to_string(a1) + " access " + std::to_string(a2));
        return newTexture(std::move(tx));
    }
    case 103: {                                                           // SDL_CreateTextureFromSurface
        auto it = g.surfaces.find(a1);
        if (it == g.surfaces.end()) return 0;
        GfxTexture tx; tx.w = it->second.w; tx.h = it->second.h; tx.blend = kBlendBlend;
        tx.px.resize(static_cast<size_t>(tx.w) * tx.h);
        std::memcpy(tx.px.data(), mem.host(it->second.pixelsG), tx.px.size() * 4);
        return newTexture(std::move(tx));
    }
    case 104: g.winW = static_cast<int>(a3); g.winH = static_cast<int>(stack(0)); g.back.assign(static_cast<size_t>(g.winW) * g.winH, 0xff000000);
              log("create window " + std::to_string(g.winW) + "x" + std::to_string(g.winH)); return 0x1000;
    case 105: return 0;                                                   // SDL_DestroyRenderer
    case 106: g.tex.erase(a0); return 0;                                  // SDL_DestroyTexture
    case 107: return 0;                                                   // SDL_DestroyWindow
    case 108: {                                                           // SDL_FreeSurface
        auto it = g.surfaces.find(a0);
        if (it != g.surfaces.end()) { gFree(it->second.pixelsG, it->second.bytes); gFree(a0, 64); g.surfaces.erase(it); }
        return 0;
    }
    case 109: return g.errG;                                              // SDL_GetError
    case 110: {                                                           // SDL_GetRendererInfo(renderer, info)
        if (!a1 || !mem.ok(a1, 84, kWrite)) return -1;
        u32 info[21] = {};
        info[0] = g.nameG; info[1] = 1 | 8; info[2] = 1; info[3] = kFormatARGB8888; info[19] = 4096; info[20] = 4096;
        std::memcpy(mem.host(a1), info, sizeof info);
        return 0;
    }
    case 111: return g.target;                                            // SDL_GetRenderTarget
    case 112: return static_cast<u32>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - g.t0).count());
    case 113: {                                                           // SDL_Init
        g.errG = gStr(""); g.nameG = gStr("host software"); g.fmtG = gAlloc(64);
        u32* f = reinterpret_cast<u32*>(mem.host(g.fmtG));
        f[0] = kFormatARGB8888; mem.host(g.fmtG)[8] = 32; mem.host(g.fmtG)[9] = 4; f[3] = 0x00ff0000; f[4] = 0x0000ff00; f[5] = 0x000000ff; f[6] = 0xff000000; f[14] = 1;
        return 0;
    }
    case 114: return 0;                                                   // SDL_Quit
    case 115: { Target tg = target(); std::fill(tg.px->begin(), tg.px->end(), pack(g.da, g.dr, g.dg, g.db)); return 0; }  // SDL_RenderClear
    case 116: {                                                           // SDL_RenderCopy(renderer, texture, srcrect, dstrect)
        auto it = g.tex.find(a1);
        if (it == g.tex.end()) return -1;
        const GfxTexture& s = it->second;
        Target tg = target();
        int sx = 0, sy = 0, sw = s.w, sh = s.h, dx = 0, dy = 0, dw = tg.w, dh = tg.h;
        if (a2 && mem.ok(a2, 16, kRead)) { sx = rd32(a2, 0); sy = rd32(a2, 1); sw = rd32(a2, 2); sh = rd32(a2, 3); }
        if (a3 && mem.ok(a3, 16, kRead)) { dx = rd32(a3, 0); dy = rd32(a3, 1); dw = rd32(a3, 2); dh = rd32(a3, 3); }
        if (sx < 0 || sy < 0 || sx + sw > s.w || sy + sh > s.h) { sx = std::max(0, sx); sy = std::max(0, sy); sw = std::min(sw, s.w - sx); sh = std::min(sh, s.h - sy); }
        copyTexture(tg, s, sx, sy, sw, sh, dx, dy, dw, dh);
        return 0;
    }
    case 117: { Target tg = target(); line(tg, a1, a2, a3, stack(0), g.dr, g.dg, g.db, g.da, g.dblend); return 0; }  // SDL_RenderDrawLine
    case 118: {                                                           // SDL_RenderDrawLinesF(renderer, points, count)
        Target tg = target();
        const u32 cnt = std::min<u32>(a2, 100000);
        if (!a1 || !mem.ok(a1, cnt * 8, kRead)) return -1;
        auto pt = [&](u32 i, float& x, float& y) { std::memcpy(&x, mem.host(a1 + 8 * i), 4); std::memcpy(&y, mem.host(a1 + 8 * i + 4), 4); };
        for (u32 i = 0; i + 1 < cnt; ++i) { float x0, y0, x1, y1; pt(i, x0, y0); pt(i + 1, x1, y1);
            line(tg, static_cast<int>(x0), static_cast<int>(y0), static_cast<int>(x1), static_cast<int>(y1), g.dr, g.dg, g.db, g.da, g.dblend); }
        return 0;
    }
    case 119: { Target tg = target(); plot(tg, a1, a2, g.dr, g.dg, g.db, g.da, g.dblend); return 0; }  // SDL_RenderDrawPoint
    case 120: { Target tg = target(); plot(tg, static_cast<int>(flt(0)), static_cast<int>(flt(1)), g.dr, g.dg, g.db, g.da, g.dblend); return 0; }  // SDL_RenderDrawPointF
    case 121: {                                                           // SDL_RenderDrawRect(renderer, rect or NULL = whole target)
        Target tg = target();
        int x = 0, y = 0, w = tg.w, h = tg.h;
        if (a1 && mem.ok(a1, 16, kRead)) { x = rd32(a1, 0); y = rd32(a1, 1); w = rd32(a1, 2); h = rd32(a1, 3); }
        if (w <= 0 || h <= 0) return 0;
        line(tg, x, y, x + w - 1, y, g.dr, g.dg, g.db, g.da, g.dblend); line(tg, x + w - 1, y, x + w - 1, y + h - 1, g.dr, g.dg, g.db, g.da, g.dblend);
        line(tg, x + w - 1, y + h - 1, x, y + h - 1, g.dr, g.dg, g.db, g.da, g.dblend); line(tg, x, y + h - 1, x, y, g.dr, g.dg, g.db, g.da, g.dblend);
        return 0;
    }
    case 122: {                                                           // SDL_RenderFillRect
        Target tg = target();
        int x = 0, y = 0, w = tg.w, h = tg.h;
        if (a1 && mem.ok(a1, 16, kRead)) { x = rd32(a1, 0); y = rd32(a1, 1); w = rd32(a1, 2); h = rd32(a1, 3); }
        fillRect(tg, x, y, w, h, g.dr, g.dg, g.db, g.da, g.dblend);
        return 0;
    }
    case 123: {                                                           // SDL_RenderPresent
        if (g.target == 0) {
            { std::lock_guard lk(g.mu); g.front = g.back; ++g.frameNo; }
            const int hz = g.visible ? g.presentHz : g.hiddenHz;
            if (hz > 0) {
                const auto period = std::chrono::microseconds(1000000 / hz);
                const auto now = std::chrono::steady_clock::now();
                if (g.lastPresent + period > now) std::this_thread::sleep_for(g.lastPresent + period - now);
                g.lastPresent = std::chrono::steady_clock::now();
            }
        }
        return 0;
    }
    case 124: if (a0 && a1) { const std::string k = cstr(a0), v = cstr(a1); if (k == "SDL_RENDER_SCALE_QUALITY") g.hintScale = v; log("hint " + k + "=" + v); } return 1;  // SDL_SetHint
    case 125: g.dblend = a1; return 0;                                    // SDL_SetRenderDrawBlendMode
    case 126: g.dr = a1; g.dg = a2; g.db = a3; g.da = stack(0); return 0; // SDL_SetRenderDrawColor
    case 127: g.target = a1; return 0;                                    // SDL_SetRenderTarget
    case 128: { auto it = g.tex.find(a0); if (it != g.tex.end()) it->second.ca = a1; return 0; }                       // SDL_SetTextureAlphaMod
    case 129: { auto it = g.tex.find(a0); if (it != g.tex.end()) it->second.blend = a1; return 0; }                    // SDL_SetTextureBlendMode
    case 130: { auto it = g.tex.find(a0); if (it != g.tex.end()) { it->second.cr = a1; it->second.cg = a2; it->second.cb = a3; } return 0; }  // SDL_SetTextureColorMod
    case 131: return 0;                                                   // SDL_ShowCursor
    case 132: return 0;                                                   // SDL_WarpMouseGlobal
    case 133: {                                                           // IMG_LoadTexture(renderer, file)
        int err = 0;
        const std::string gp = absPath(-100, cstr(a1)), hp = resolve(gp, err, false);
        std::vector<u8> bytes;
        if (err || !readFile(hp, bytes)) { log("IMG_LoadTexture failed: " + gp); return 0; }
        int w, h, comp;
        u8* rgba = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &comp, 4);
        if (!rgba) { log("IMG_LoadTexture cannot decode " + gp); return 0; }
        GfxTexture tx; tx.w = w; tx.h = h; tx.blend = (comp == 4 || comp == 2) ? kBlendBlend : kBlendNone;
        tx.px.resize(static_cast<size_t>(w) * h);
        for (size_t i = 0; i < tx.px.size(); ++i) tx.px[i] = pack(rgba[4 * i + 3], rgba[4 * i], rgba[4 * i + 1], rgba[4 * i + 2]);
        stbi_image_free(rgba);
        ++g.calls["  (png bytes decoded)"];
        return newTexture(std::move(tx));
    }
    case 134: return 0;                                                   // IMG_Quit
    case 135: return 0;                                                   // TTF_Init
    case 136: {                                                           // TTF_OpenFont(file, ptsize)
        int err = 0;
        const std::string gp = absPath(-100, cstr(a0)), hp = resolve(gp, err, false);
        GfxFont f;
        if (err || !readFile(hp, f.data)) { log("TTF_OpenFont failed: " + gp); return 0; }
        auto info = std::make_shared<stbtt_fontinfo>();
        if (!stbtt_InitFont(info.get(), f.data.data(), stbtt_GetFontOffsetForIndex(f.data.data(), 0))) return 0;
        f.scale = stbtt_ScaleForMappingEmToPixels(info.get(), static_cast<float>(a1));
        int asc, desc, gap; stbtt_GetFontVMetrics(info.get(), &asc, &desc, &gap);
        f.ascent = static_cast<int>(std::ceil(asc * f.scale)); f.descent = static_cast<int>(std::floor(desc * f.scale));
        f.info = info;
        const u32 h = g.nextHandle; g.nextHandle += 16; g.fonts[h] = std::move(f);
        log("font " + gp + " size " + std::to_string(a1));
        return h;
    }
    case 137: {                                                           // TTF_RenderText_Blended(font, text, color)
        auto it = g.fonts.find(a0);
        if (it == g.fonts.end() || !a1) return 0;
        const GfxFont& f = it->second;
        auto* info = static_cast<stbtt_fontinfo*>(f.info.get());
        const std::string text = cstr(a1);
        const u32 cr = a2 & 255, cg = (a2 >> 8) & 255, cb = (a2 >> 16) & 255, ca = a2 >> 24;
        std::vector<int> cps;
        for (size_t i = 0; i < text.size();) {  // UTF-8
            const u8 c = text[i]; int cp = c, len = 1;
            if (c >= 0xf0) { cp = c & 7; len = 4; } else if (c >= 0xe0) { cp = c & 15; len = 3; } else if (c >= 0xc0) { cp = c & 31; len = 2; }
            for (int k = 1; k < len && i + k < text.size(); ++k) cp = cp << 6 | (text[i + k] & 63);
            cps.push_back(cp); i += len;
        }
        const int h = std::max(1, f.ascent - f.descent);
        int w = 0;
        std::vector<int> pen;
        for (size_t i = 0; i < cps.size(); ++i) {
            pen.push_back(w);
            int adv, lsb; stbtt_GetCodepointHMetrics(info, cps[i], &adv, &lsb);
            w += static_cast<int>(std::lround(adv * f.scale));
        }
        w = std::max(1, w);
        std::vector<u32> px(static_cast<size_t>(w) * h, pack(0, cr, cg, cb));
        for (size_t i = 0; i < cps.size(); ++i) {
            int x0, y0, x1, y1;
            stbtt_GetCodepointBitmapBox(info, cps[i], f.scale, f.scale, &x0, &y0, &x1, &y1);
            const int gw = x1 - x0, gh = y1 - y0;
            if (gw <= 0 || gh <= 0) continue;
            std::vector<u8> bm(static_cast<size_t>(gw) * gh);
            stbtt_MakeCodepointBitmap(info, bm.data(), gw, gh, gw, f.scale, f.scale, cps[i]);
            for (int y = 0; y < gh; ++y) for (int x = 0; x < gw; ++x) {
                const int px_ = pen[i] + x0 + x, py_ = f.ascent + y0 + y;
                if (px_ < 0 || py_ < 0 || px_ >= w || py_ >= h) continue;
                const u32 cov = bm[static_cast<size_t>(y) * gw + x];
                u32& d = px[static_cast<size_t>(py_) * w + px_];
                d = std::max<u32>(d >> 24, div255(cov * ca)) << 24 | (d & 0x00ffffff);
            }
        }
        return newSurface(w, h, px);
    }
    }
    char b[64]; std::snprintf(b, sizeof b, "unknown hle call %u", n);
    fault(t, b, r[15]);
    return 0;
}

bool Process::frame(std::vector<u32>& argb, int& w, int& h, u64& seen) {
    std::lock_guard lk(gfx_.mu);
    if (gfx_.frameNo == 0 || gfx_.frameNo == seen) return false;
    argb = gfx_.front; w = gfx_.winW; h = gfx_.winH; seen = gfx_.frameNo;
    return true;
}

// The guest reads 16-byte Linux input events (32-bit time stamp, type, code, value) from its touch device: multi-touch
// protocol B, 800x480 coordinates.
void Process::touchEvent(int type, int code, int value) {
    std::lock_guard lk(touchMu_);
    if (touchWrite_ < 0) return;
    u8 ev[16] = {};
    const u16 ty = static_cast<u16>(type), co = static_cast<u16>(code);
    std::memcpy(ev + 8, &ty, 2); std::memcpy(ev + 10, &co, 2); std::memcpy(ev + 12, &value, 4);
    (void)!::write(touchWrite_, ev, sizeof ev);
}
void Process::touchDown(int slot, int id, int x, int y) {
    touchEvent(3, 0x2f, slot); touchEvent(3, 0x39, id); touchEvent(3, 0x35, x); touchEvent(3, 0x36, y); touchEvent(0, 0, 0);
}
void Process::touchMove(int slot, int x, int y) { touchEvent(3, 0x2f, slot); touchEvent(3, 0x35, x); touchEvent(3, 0x36, y); touchEvent(0, 0, 0); }
void Process::touchUp(int slot) { touchEvent(3, 0x2f, slot); touchEvent(3, 0x39, -1); touchEvent(0, 0, 0); }
}  // namespace sv
