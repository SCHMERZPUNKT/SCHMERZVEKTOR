// A small allocator for guest memory that the host-side library replacements hand out (strings, structs, buffers).
#include <cstring>

#include "userland.h"

namespace sv {
namespace {
constexpr u32 kChunk = 1u << 20, kBig = 1u << 16;
u32 classOf(u32 n) { u32 c = 0, s = 16; while (s < n) { s <<= 1; ++c; } return c; }
}  // namespace

u32 Process::gAlloc(u32 n) {
    std::lock_guard lk(heapMu_);
    if (n == 0) n = 1;
    if (n > kBig) return mem.mapAnywhere((n + kPage - 1) & ~(kPage - 1), kRead | kWrite);  // zeroed
    const u32 c = classOf(n), sz = 16u << c;
    if (c < heapFree_.size() && !heapFree_[c].empty()) {
        const u32 a = heapFree_[c].back();
        heapFree_[c].pop_back();
        std::memset(mem.host(a), 0, sz);
        return a;
    }
    if (!heapPtr_ || heapPtr_ + sz > heapEnd_) {
        const u32 a = mem.mapAnywhere(kChunk, kRead | kWrite);
        if (!a) return 0;
        heapPtr_ = a; heapEnd_ = a + kChunk;
    }
    const u32 a = heapPtr_;
    heapPtr_ += sz;
    return a;
}

void Process::gFree(u32 a, u32 n) {
    if (!a) return;
    std::lock_guard lk(heapMu_);
    if (n > kBig) { mem.unmap(a, (n + kPage - 1) & ~(kPage - 1)); return; }
    const u32 c = classOf(n ? n : 1);
    if (heapFree_.size() <= c) heapFree_.resize(c + 1);
    heapFree_[c].push_back(a);
}

u32 Process::gStr(const std::string& s) {
    const u32 a = gAlloc(s.size() + 1);
    if (a) std::memcpy(mem.host(a), s.c_str(), s.size() + 1);
    return a;
}
}  // namespace sv
