// Generates the ELF shared objects that replace the guest's own audio, graphics, image and font libraries. Each is the one
// assembled blob (stubs/guestlibs.s) with a different soname and export list; every exported function traps into the host.
#include <array>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "guest_mem.h"

#include "stub_blob.inc"

namespace sv {
using u16 = std::uint16_t;
namespace {
void put32(std::vector<u8>& v, u32 at, u32 x) { std::memcpy(&v[at], &x, 4); }
void push32(std::vector<u8>& v, u32 x) { v.resize(v.size() + 4); put32(v, v.size() - 4, x); }
void align(std::vector<u8>& v, u32 a) { while (v.size() % a) v.push_back(0); }
}  // namespace

// A minimal ET_DYN: one RWX PT_LOAD, a dynamic section with SysV hash (one bucket), the exported stubs, and one
// relocation that binds pthread_create into the blob's data word.
bool writeStub(const std::string& path, const std::string& soname_, const std::string& prefix, bool needsPthread) {
    std::vector<std::string> names;
    std::vector<unsigned> offs;
    for (auto& s : kStubSyms) if (std::string(s.name).rfind(prefix, 0) == 0) { names.push_back(s.name); offs.push_back(s.off); }
    std::string str(1, '\0');
    auto addStr = [&](const std::string& s) { u32 o = str.size(); str += s; str += '\0'; return o; };
    const u32 soname = addStr(soname_), needed = needsPthread ? addStr("libpthread.so.0") : 0, ptc = needsPthread ? addStr("pthread_create") : 0;
    std::vector<u32> nameOff;
    for (auto& n : names) nameOff.push_back(addStr(n));
    const u32 nsym = 1 + names.size() + (needsPthread ? 1 : 0);  // null, exports, pthread_create (undefined)

    std::vector<u8> f(52 + 3 * 32, 0);
    const u32 hashOff = f.size();
    push32(f, 1); push32(f, nsym); push32(f, 1);  // nbucket, nchain, bucket[0] -> first symbol; chain links every symbol
    for (u32 i = 0; i < nsym; ++i) push32(f, i == 0 || i + 1 == nsym ? 0 : i + 1);
    align(f, 4);
    const u32 symOff = f.size();
    auto sym = [&](u32 n, u32 v, u8 info, u16 shndx) { push32(f, n); push32(f, v); push32(f, 0); f.push_back(info); f.push_back(0); f.push_back(shndx & 255); f.push_back(shndx >> 8); };
    sym(0, 0, 0, 0);
    // text sits after the tables; its offset is fixed below, so reserve the symbol values now and patch them
    const u32 symsStart = f.size();
    for (size_t i = 0; i < names.size(); ++i) sym(nameOff[i], 0, 0x12, 1);
    if (needsPthread) sym(ptc, 0, 0x12, 0);
    const u32 strOff = f.size();
    f.insert(f.end(), str.begin(), str.end());
    align(f, 4);
    const u32 relOff = f.size();
    const u32 nrel = needsPthread ? 1 : 0;
    if (nrel) { push32(f, 0); push32(f, ((nsym - 1) << 8) | 21); }  // R_ARM_GLOB_DAT against pthread_create; offset patched below
    align(f, 16);
    const u32 textOff = f.size();
    f.insert(f.end(), kStubBlob, kStubBlob + sizeof kStubBlob);
    align(f, 4);
    for (size_t i = 0; i < names.size(); ++i) put32(f, symsStart + i * 16 + 4, textOff + offs[i]);
    if (nrel) put32(f, relOff, textOff + kStubGotPthreadCreate);
    const u32 dynOff = f.size();
    std::vector<std::array<u32, 2>> dyn = {{14, soname}, {4, hashOff}, {5, strOff}, {6, symOff}, {10, static_cast<u32>(str.size())}, {11, 16}};
    if (needsPthread) { dyn.push_back({1, needed}); dyn.push_back({17, relOff}); dyn.push_back({18, 8}); dyn.push_back({19, 8}); }
    dyn.push_back({0, 0});
    for (auto& d : dyn) { push32(f, d[0]); push32(f, d[1]); }
    const u32 total = f.size();

    u8* h = f.data();
    const u8 ident[16] = {0x7f, 'E', 'L', 'F', 1, 1, 1, 0};
    std::memcpy(h, ident, 16);
    auto p16 = [&](u32 at, u16 v) { std::memcpy(h + at, &v, 2); };
    p16(16, 3); p16(18, 40); put32(f, 20, 1); put32(f, 24, 0); put32(f, 28, 52); put32(f, 32, 0); put32(f, 36, 0x05000400);
    p16(40, 52); p16(42, 32); p16(44, 3); p16(46, 40); p16(48, 0); p16(50, 0);
    auto ph = [&](int i, u32 type, u32 off, u32 filesz, u32 flags, u32 al) {
        const u32 b = 52 + i * 32;
        put32(f, b, type); put32(f, b + 4, off); put32(f, b + 8, off); put32(f, b + 12, off);
        put32(f, b + 16, filesz); put32(f, b + 20, filesz); put32(f, b + 24, flags); put32(f, b + 28, al);
    };
    ph(0, 1, 0, total, 7, 0x1000);              // PT_LOAD rwx
    ph(1, 2, dynOff, total - dynOff, 6, 4);     // PT_DYNAMIC
    ph(2, 0x6474e551, 0, 0, 6, 16);             // PT_GNU_STACK rw: no executable stack

    std::ofstream o(path, std::ios::binary | std::ios::trunc);
    o.write(reinterpret_cast<const char*>(f.data()), f.size());
    return o.good();
}
}  // namespace sv
