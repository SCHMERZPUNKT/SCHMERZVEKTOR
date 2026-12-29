#include "guest_mem.h"

#include <sys/mman.h>
#include <unistd.h>

#include <cstring>
#include <stdexcept>

namespace sv {
static u32 roundUp(u32 v) { return (v + kPage - 1) & ~(kPage - 1); }

GuestMem::GuestMem() {
    void* p = ::mmap(nullptr, kSize, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) throw std::runtime_error("cannot reserve the guest address space");
    arena_ = static_cast<u8*>(p);
    free_[kMmapLo] = kMmapHi - kMmapLo;
}

GuestMem::~GuestMem() { ::munmap(arena_, kSize); }

bool GuestMem::ok(u32 a, u32 len, u8 need) const {
    if (len == 0) return true;
    const u64 end = static_cast<u64>(a) + len;
    if (end > kSize) return false;
    for (u32 pg = a / kPage; pg <= (end - 1) / kPage; ++pg)
        if (((*prot_)[pg] & need) != need) return false;
    return true;
}

void GuestMem::setProt(u32 addr, u32 len, u8 prot) {
    for (u32 pg = addr / kPage; pg < (addr + len) / kPage; ++pg) {
        (*prot_)[pg] = prot;
        // Pages without read or write access fall back to the callbacks, which fault.
        (*table_)[pg] = (prot & (kRead | kWrite)) ? arena_ + static_cast<u64>(pg) * kPage : nullptr;
    }
}

// Host pages are 16 KiB on Apple Silicon, guest pages 4 KiB: hand whole host pages back to the OS,
// clear the ragged edges by hand.
void GuestMem::zero(u32 addr, u32 len) {
    static const u32 hp = static_cast<u32>(::sysconf(_SC_PAGESIZE));
    const u32 lo = (addr + hp - 1) & ~(hp - 1), hi = (addr + len) & ~(hp - 1);
    if (hi > lo) {
        std::memset(arena_ + addr, 0, lo - addr);
        std::memset(arena_ + hi, 0, addr + len - hi);
        ::mmap(arena_ + lo, hi - lo, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_ANON | MAP_PRIVATE | MAP_NORESERVE, -1, 0);
    } else {
        std::memset(arena_ + addr, 0, len);
    }
}

void GuestMem::takeFree(u32 addr, u32 len) {
    const u64 end = static_cast<u64>(addr) + len;
    for (auto it = free_.begin(); it != free_.end();) {
        const u64 s = it->first, e = s + it->second;
        if (e <= addr || s >= end) { ++it; continue; }
        const u32 ls = static_cast<u32>(s), ll = it->second;
        it = free_.erase(it);
        if (s < addr) free_[ls] = addr - ls;
        if (e > end) free_[static_cast<u32>(end)] = static_cast<u32>(e - end);
        (void)ll;
    }
}

void GuestMem::giveFree(u32 addr, u32 len) {
    if (addr < kMmapLo || static_cast<u64>(addr) + len > kMmapHi) return;
    auto it = free_.lower_bound(addr);
    if (it != free_.begin()) {
        auto prev = std::prev(it);
        if (prev->first + prev->second == addr) { addr = prev->first; len += prev->second; free_.erase(prev); }
    }
    it = free_.find(addr + len);
    if (it != free_.end()) { len += it->second; free_.erase(it); }
    free_[addr] = len;
}

void GuestMem::map(u32 addr, u32 len, u8 prot) {
    std::lock_guard lk(mu_);
    len = roundUp(len);
    zero(addr, len);
    takeFree(addr, len);
    setProt(addr, len, prot);
}

u32 GuestMem::mapAnywhere(u32 len, u8 prot) {
    std::lock_guard lk(mu_);
    len = roundUp(len);
    for (auto it = free_.rbegin(); it != free_.rend(); ++it) {
        if (it->second < len) continue;
        const u32 addr = it->first + it->second - len;
        takeFree(addr, len);
        setProt(addr, len, prot);  // free ranges are kept zeroed, see unmap()
        return addr;
    }
    return 0;
}

void GuestMem::unmap(u32 addr, u32 len) {
    std::lock_guard lk(mu_);
    len = roundUp(len);
    setProt(addr, len, kNone);
    zero(addr, len);
    giveFree(addr, len);
}

void GuestMem::protect(u32 addr, u32 len, u8 prot) {
    std::lock_guard lk(mu_);
    setProt(addr, roundUp(len), prot);
}
}  // namespace sv
