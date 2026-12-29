// Replacement for the guest's audio-server client library: a generated ELF shared object (stubs/guestlibs.s) whose functions
// trap into Process::hle(), plus the host side of those traps. Written from the public JACK API (function names and
// signatures), not from the vendor's code.
#include <cstdio>
#include <cstring>
#include <fstream>

#include "userland.h"

namespace sv {
namespace {
constexpr u32 kPortBase = 0x2000;       // port handles: kPortBase + index (opaque to the guest)
constexpr u32 kAudioBuf = 4096 * 4;     // bytes per port buffer; also the limit on frames per block
constexpr u32 kMidiBuf = 16 * 1024;
constexpr long kENODATA = 61;

}  // namespace

const float* Process::jackAudio(size_t port) const {
    return port < jack_.ports.size() && !jack_.ports[port].midi ? reinterpret_cast<const float*>(const_cast<GuestMem&>(mem).host(jack_.ports[port].buf)) : nullptr;
}
void Process::jackMidiIn(size_t port, u32 frame, const u8* data, u32 n) {
    std::lock_guard lk(jack_.mu);
    jack_.midiIn.push_back({port, frame, std::vector<u8>(data, data + n)});
}

// MIDI port buffer layout (ours; the guest only touches it through the jack_midi_* functions): u32 count, u32 used, then
// events of { u32 frame, u32 size, bytes padded to 4 }.
static u8* midiAppend(GuestMem& m, u32 buf, u32 cap, u32 frame, u32 size) {
    u32* hdr = reinterpret_cast<u32*>(m.host(buf));
    const u32 need = 8 + ((size + 3) & ~3u);
    if (hdr[1] + need > cap - 8) return nullptr;
    u32* ev = reinterpret_cast<u32*>(m.host(buf + 8 + hdr[1]));
    ev[0] = frame; ev[1] = size;
    hdr[0]++; hdr[1] += need;
    return reinterpret_cast<u8*>(ev + 2);
}

bool Process::jackProcess(u32 nframes) {
    if (nframes == 0 || nframes * 4 > kAudioBuf) return false;
    std::unique_lock lk(jack_.mu);
    if (!jack_.cv.wait_for(lk, std::chrono::seconds(2), [&] { return jack_.phase == 1 || dead; }) || dead) return false;
    for (auto& p : jack_.ports) if (p.midi && !p.out) std::memset(mem.host(p.buf), 0, 8);
    for (auto& e : jack_.midiIn) if (u8* d = midiAppend(mem, jack_.ports[e.port].buf, kMidiBuf, e.frame, e.data.size())) std::memcpy(d, e.data.data(), e.data.size());
    jack_.midiIn.clear();
    jack_.frames = nframes;
    jack_.posted = std::chrono::steady_clock::now();
    jack_.phase = 2;
    jack_.cv.notify_all();
    const bool ok = jack_.cv.wait_for(lk, std::chrono::seconds(5), [&] { return jack_.phase == 1 || dead; }) && !dead;
    if (ok)  // keep what the instrument wrote to its MIDI outputs (bounded)
        for (size_t i = 0; i < jack_.ports.size(); ++i) {
            const auto& p = jack_.ports[i];
            if (!p.midi || !p.out || jack_.midiOut.size() > 20000) continue;
            const u32* hdr = reinterpret_cast<const u32*>(mem.host(p.buf));
            u32 off = 8;
            for (u32 e = 0; e < hdr[0] && off + 8 <= kMidiBuf; ++e) {
                const u32* ev = reinterpret_cast<const u32*>(mem.host(p.buf + off));
                if (ev[1] > 64 || off + 8 + ev[1] > kMidiBuf) break;
                jack_.midiOut.push_back({i, std::vector<u8>(mem.host(p.buf + off + 8), mem.host(p.buf + off + 8) + ev[1])});
                off += 8 + ((ev[1] + 3) & ~3u);
            }
        }
    return ok;
}

std::vector<std::pair<size_t, std::vector<u8>>> Process::jackMidiOut() {
    std::lock_guard lk(jack_.mu);
    return std::exchange(jack_.midiOut, {});
}

long Process::hle(GuestThread& t, u32 n) {
    auto& r = t.jit->Regs();
    const u32 a0 = r[0], a1 = r[1], a2 = r[2], a3 = r[3];
    auto port = [&](u32 h) -> JackPort* { return h >= kPortBase && h - kPortBase < jack_.ports.size() ? &jack_.ports[h - kPortBase] : nullptr; };
    auto log = [&](const std::string& s) { if (opt.trace) traceLine(t.tid, "[jack] " + s); };
    switch (n) {
    case 0: {  // jack_client_open(name, options, status*)
        std::lock_guard lk(jack_.mu);
        jack_.clientName = cstr(a0);
        jack_.client = gStr(jack_.clientName);
        if (a2 && mem.ok(a2, 4, kWrite)) std::memset(mem.host(a2), 0, 4);
        log("client_open \"" + jack_.clientName + "\"");
        return jack_.client;
    }
    case 1: log("connect " + cstr(a1) + " -> " + cstr(a2)); return 0;
    case 2: log("deactivate"); return 0;
    case 3: return 0;
    case 4: return jack_.client;
    case 5: log("get_ports pattern=\"" + (a1 ? cstr(a1) : "") + "\" type=\"" + (a2 ? cstr(a2) : "") + "\" flags=" + std::to_string(a3) + " -> none"); return 0;
    case 6: return 48000;
    case 7: if (a0 && mem.ok(a0, 8, kWrite)) std::memset(mem.host(a0), 0, 8); return 0;
    case 8: {  // jack_midi_event_get(event*, buf, index)
        if (!a0 || !a1 || !mem.ok(a0, 12, kWrite) || !mem.ok(a1, 8, kRead)) return -kENODATA;
        const u32* hdr = reinterpret_cast<u32*>(mem.host(a1));
        if (a2 >= hdr[0]) return -kENODATA;
        u32 off = 8;
        for (u32 i = 0; i < a2; ++i) off += 8 + ((reinterpret_cast<u32*>(mem.host(a1 + off))[1] + 3) & ~3u);
        const u32* ev = reinterpret_cast<u32*>(mem.host(a1 + off));
        const u32 out[3] = {ev[0], ev[1], a1 + off + 8};
        std::memcpy(mem.host(a0), out, 12);
        if (opt.trace) { const u8* d = mem.host(out[2]); char b[64]; std::snprintf(b, sizeof b, "midi event %02x %02x %02x (%u bytes)", d[0], out[1] > 1 ? d[1] : 0, out[1] > 2 ? d[2] : 0, out[1]); log(b); }
        return 0;
    }
    case 9: {  // jack_midi_event_reserve(buf, frame, size)
        if (!a0 || !mem.ok(a0, kMidiBuf, kRead | kWrite)) return 0;
        u8* d = midiAppend(mem, a0, kMidiBuf, a1, a2);
        return d ? static_cast<long>(d - mem.host(0)) : 0;
    }
    case 10: return a0 && mem.ok(a0, 8, kRead) ? *reinterpret_cast<u32*>(mem.host(a0)) : 0;
    case 11: log("on_shutdown registered"); return 0;
    case 12: { JackPort* p = port(a0); return p ? p->buf : 0; }
    case 13: { JackPort* p = port(a0); return p ? p->nameG : 0; }
    case 14: return 256;
    case 15: {  // jack_port_register(client, name, type, flags, buffer_size)
        std::lock_guard lk(jack_.mu);
        JackPort p;
        p.name = jack_.clientName + ":" + cstr(a1);
        p.midi = cstr(a2).find("midi") != std::string::npos;
        p.out = a3 & 2;
        p.nameG = gStr(p.name);
        p.buf = gAlloc(p.midi ? kMidiBuf : kAudioBuf);
        if (!p.buf || !p.nameG) return 0;
        jack_.ports.push_back(p);
        log("port_register " + p.name + (p.midi ? " midi " : " audio ") + (p.out ? "out" : "in"));
        return kPortBase + jack_.ports.size() - 1;
    }
    case 16: { std::lock_guard lk(jack_.mu); jack_.processCb = a1; jack_.processArg = a2; log("process callback registered"); return 0; }
    case 17: return 0;
    case 18: {  // jack_activate: 1 on the first call (the stub then starts the driver thread)
        std::lock_guard lk(jack_.mu);
        if (jack_.phase != 0) return 0;
        jack_.phase = 1;  // "active"; the thread starting it is created by the stub's own pthread_create
        log("activate");
        return 1;
    }
    case 19: {  // driver thread: wait for the next block; returns callback, argument, frames in r0..r2 (r0 = 0 ends the thread)
        std::unique_lock lk(jack_.mu);
        if (jack_.phase == 3) {
            jack_.runNs += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - jack_.started).count();
            ++jack_.cycles;
            jack_.phase = 1; jack_.cv.notify_all();
        }
        jack_.cv.wait(lk, [&] { return jack_.phase == 2 || jack_.stop || dead; });
        if (jack_.phase != 2) return 0;
        jack_.phase = 3;
        jack_.started = std::chrono::steady_clock::now();
        jack_.startNs += std::chrono::duration_cast<std::chrono::nanoseconds>(jack_.started - jack_.posted).count();
        r[1] = jack_.processArg; r[2] = jack_.frames;
        return jack_.processCb;
    }
    }
    if (n >= 100) return sdlCall(t, n);
    char b[64]; std::snprintf(b, sizeof b, "unknown hle call %u", n);
    fault(t, b, r[15]);
    return 0;
}
}  // namespace sv
