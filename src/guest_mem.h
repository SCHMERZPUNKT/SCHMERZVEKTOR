// Guest address space: one reserved host arena, guest address == arena offset, with a Dynarmic page table on top.
#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <dynarmic/interface/A32/config.h>

namespace sv {
using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

constexpr u32 kPage = 4096;
enum Prot : u8 { kNone = 0, kRead = 1, kWrite = 2, kExec = 4 };

class GuestMem {
public:
    static constexpr u64 kSize = 0xC0000000ull;                 // guest addresses [0, 3 GiB)
    static constexpr u32 kMmapLo = 0x40000000, kMmapHi = 0xB0000000;  // where mmap(NULL, ...) allocates, top-down
    using PageTable = std::array<u8*, Dynarmic::A32::UserConfig::NUM_PAGE_TABLE_ENTRIES>;

    GuestMem();
    ~GuestMem();
    GuestMem(const GuestMem&) = delete;

    u8* host(u32 a) { return arena_ + a; }
    PageTable& table() { return *table_; }

    // True if every page of [a, a+len) has all of the `need` permissions.
    bool ok(u32 a, u32 len, u8 need) const;
    // Fixed mapping (replaces whatever was there; contents are zero).
    void map(u32 addr, u32 len, u8 prot);
    // mmap(NULL, ...): returns 0 when out of space.
    u32 mapAnywhere(u32 len, u8 prot);
    void unmap(u32 addr, u32 len);
    void protect(u32 addr, u32 len, u8 prot);

private:
    void setProt(u32 addr, u32 len, u8 prot);
    void zero(u32 addr, u32 len);
    void takeFree(u32 addr, u32 len);
    void giveFree(u32 addr, u32 len);

    u8* arena_ = nullptr;
    std::unique_ptr<std::array<u8, (1u << 20)>> prot_ = std::make_unique<std::array<u8, (1u << 20)>>();  // on the heap: the page table alone is 8 MB
    std::unique_ptr<PageTable> table_ = std::make_unique<PageTable>();
    std::map<u32, u32> free_;  // start -> length, inside [kMmapLo, kMmapHi)
    mutable std::mutex mu_;
};
}  // namespace sv
