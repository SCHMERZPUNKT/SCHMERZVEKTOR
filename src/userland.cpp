#include "userland.h"

#include <dirent.h>
#include <mach/mach.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <iterator>
#include <stdexcept>

namespace sv {
bool writeStub(const std::string& path, const std::string& soname, const std::string& prefix, bool needsPthread);  // stubs.cpp
using Dynarmic::A32::CoprocReg;

// ---- small helpers ---------------------------------------------------------------------------------------------

// Darwin errno -> Linux errno for the values that differ; the rest (1..34) are shared.
static int lerr(int e) {
    switch (e) {
        case EAGAIN: return 11;
        case ENOSYS: return 38;
        case ETIMEDOUT: return 110;
        case ENOTEMPTY: return 39;
        case ELOOP: return 40;
        case ENAMETOOLONG: return 36;
        case ENOTSUP: return 95;
        default: return e <= 34 ? e : 22;
    }
}
static long neg(int hostErrno) { return -lerr(hostErrno); }
static long ret(long r) { return r < 0 ? neg(errno) : r; }

constexpr long EAGAIN_ = 11, ENOMEM_ = 12, EFAULT_ = 14, EINVAL_ = 22, ENOTTY_ = 25,
               ENOSYS_ = 38, ETIMEDOUT_ = 110;

static int hostOpenFlags(u32 l) {
    int f = static_cast<int>(l & 3);
    if (l & 0x40) f |= O_CREAT;
    if (l & 0x80) f |= O_EXCL;
    if (l & 0x200) f |= O_TRUNC;
    if (l & 0x400) f |= O_APPEND;
    if (l & 0x800) f |= O_NONBLOCK;
    if (l & 0x4000) f |= O_DIRECTORY;
    if (l & 0x8000) f |= O_NOFOLLOW;
    return f | O_CLOEXEC;  // guest fds are host fds: never leak them into children
}
static u32 linuxOpenFlags(int h) {
    u32 f = static_cast<u32>(h & 3);
    if (h & O_APPEND) f |= 0x400;
    if (h & O_NONBLOCK) f |= 0x800;
    return f;
}

static void put32(u8* p, u32 v) { std::memcpy(p, &v, 4); }
static void put64(u8* p, u64 v) { std::memcpy(p, &v, 8); }

// struct stat64 of the ARM EABI (104 bytes)
static void fillStat64(u8* g, const struct stat& s) {
    std::memset(g, 0, 104);
    put64(g + 0, static_cast<u64>(s.st_dev));
    put32(g + 12, static_cast<u32>(s.st_ino));
    put32(g + 16, s.st_mode);
    put32(g + 20, s.st_nlink);
    put32(g + 24, s.st_uid);
    put32(g + 28, s.st_gid);
    put64(g + 32, static_cast<u64>(s.st_rdev));
    put64(g + 48, static_cast<u64>(s.st_size));
    put32(g + 56, 4096);
    put64(g + 64, static_cast<u64>(s.st_blocks));
    put32(g + 72, static_cast<u32>(s.st_atimespec.tv_sec));
    put32(g + 76, static_cast<u32>(s.st_atimespec.tv_nsec));
    put32(g + 80, static_cast<u32>(s.st_mtimespec.tv_sec));
    put32(g + 84, static_cast<u32>(s.st_mtimespec.tv_nsec));
    put32(g + 88, static_cast<u32>(s.st_ctimespec.tv_sec));
    put32(g + 92, static_cast<u32>(s.st_ctimespec.tv_nsec));
    put64(g + 96, static_cast<u64>(s.st_ino));
}

static const char* sysName(u32 n) {
    switch (n) {
#define S(x, v) case v: return #x;
        S(exit, 1) S(read, 3) S(write, 4) S(open, 5) S(close, 6) S(unlink, 10) S(time, 13) S(lseek, 19) S(getpid, 20)
        S(access, 33) S(kill, 37) S(rename, 38) S(mkdir, 39) S(dup, 41) S(pipe, 42) S(brk, 45) S(ioctl, 54) S(fcntl, 55)
        S(dup2, 63) S(getppid, 64) S(gettimeofday, 78) S(readlink, 85) S(mmap, 90) S(munmap, 91) S(ftruncate, 93)
        S(socketcall, 102) S(stat, 106) S(lstat, 107) S(fstat, 108) S(wait4, 114) S(sysinfo, 116) S(fsync, 118) S(clone, 120)
        S(uname, 122) S(mprotect, 125) S(llseek, 140) S(getdents, 141) S(newselect, 142) S(readv, 145) S(writev, 146)
        S(sched_yield, 158) S(nanosleep, 162) S(mremap, 163) S(poll, 168) S(prctl, 172) S(rt_sigreturn, 173)
        S(rt_sigaction, 174) S(rt_sigprocmask, 175) S(pread64, 180) S(pwrite64, 181) S(getcwd, 183) S(sigaltstack, 186)
        S(ugetrlimit, 191) S(mmap2, 192) S(truncate64, 193) S(ftruncate64, 194) S(stat64, 195) S(lstat64, 196) S(fstat64, 197)
        S(getuid32, 199) S(getgid32, 200) S(geteuid32, 201) S(getegid32, 202) S(getdents64, 217) S(madvise, 220)
        S(fcntl64, 221) S(gettid, 224) S(tkill, 238) S(futex, 240) S(sched_setaffinity, 241) S(sched_getaffinity, 242)
        S(exit_group, 248) S(epoll_create, 250) S(set_tid_address, 256) S(clock_gettime, 263) S(clock_getres, 264)
        S(clock_nanosleep, 265) S(statfs64, 266) S(tgkill, 268) S(socket, 281) S(connect, 283) S(openat, 322) S(mkdirat, 323)
        S(fstatat64, 327) S(unlinkat, 328) S(readlinkat, 332) S(faccessat, 334) S(ppoll, 336) S(set_robust_list, 338)
        S(eventfd2, 356) S(epoll_create1, 357) S(dup3, 358) S(pipe2, 359) S(prlimit64, 369) S(getrandom, 384)
        S(clock_gettime64, 403) S(set_tls, 0xf0005) S(cacheflush, 0xf0002)
#undef S
    }
    return "?";
}

// ---- CP15 thread pointer -----------------------------------------------------------------------------------------

Dynarmic::A32::Coprocessor::CallbackOrAccessOneWord ThreadPointerCp15::CompileGetOneWord(bool two, unsigned opc1, CoprocReg CRn, CoprocReg CRm, unsigned opc2) {
    if (!two && opc1 == 0 && CRn == CoprocReg::C13 && CRm == CoprocReg::C0) {
        if (opc2 == 3) return &ro;
        if (opc2 == 2) return &rw;
    }
    return std::monostate{};
}
Dynarmic::A32::Coprocessor::CallbackOrAccessOneWord ThreadPointerCp15::CompileSendOneWord(bool two, unsigned opc1, CoprocReg CRn, CoprocReg CRm, unsigned opc2) {
    if (!two && opc1 == 0 && CRn == CoprocReg::C13 && CRm == CoprocReg::C0 && opc2 == 2) return &rw;
    return std::monostate{};
}

// ---- guest thread ----------------------------------------------------------------------------------------------------

GuestThread::GuestThread(Process& p, int t, std::size_t slot) : proc(p), tid(t), cp15(std::make_shared<ThreadPointerCp15>()) {
    Dynarmic::A32::UserConfig c;
    c.callbacks = this;
    c.arch_version = Dynarmic::A32::ArchVersion::v8;  // the guest is ARMv8 AArch32 code (fused multiply-add, vrint, ...)
    c.page_table = &p.mem.table();
    c.global_monitor = &p.monitor;
    c.processor_id = slot;
    c.coprocessors[15] = cp15;
    c.define_unpredictable_behaviour = true;
    c.code_cache_size = static_cast<size_t>(p.opt.codeCacheMiB) << 20;  // per thread; the default of 128 MiB each added up to over a gigabyte
#if defined(__aarch64__) || defined(__arm64__)
    c.optimizations &= ~Dynarmic::OptimizationFlag::GetSetElimination;  // lesson from the Hydrasynth emulator, see its CPU core
#endif
    jit = std::make_unique<Dynarmic::A32::Jit>(c);
}

void GuestThread::run() {
    machThread = mach_thread_self();
    if (proc.opt.highPriority) pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);  // the guest's own priority requests are ignored; see Options
    while (!proc.dead && !done) {
        ticks_ = 1u << 24;
        jit->Run();
        jit->ClearHalt();
    }
}

template <class T> T GuestThread::rd(u32 a) {
    if (!proc.mem.ok(a, sizeof(T), kRead)) { proc.fault(*this, "read", a); return 0; }
    T v; std::memcpy(&v, proc.mem.host(a), sizeof(T)); return v;
}
template <class T> void GuestThread::wr(u32 a, T v) {
    if (!proc.mem.ok(a, sizeof(T), kWrite)) { proc.fault(*this, "write", a); return; }
    std::memcpy(proc.mem.host(a), &v, sizeof(T));
}
template <class T> bool GuestThread::cas(u32 a, T v, T expected) {
    if (!proc.mem.ok(a, sizeof(T), kRead | kWrite) || (a & (sizeof(T) - 1))) { proc.fault(*this, "exclusive write", a); return false; }
    return __atomic_compare_exchange_n(reinterpret_cast<T*>(proc.mem.host(a)), &expected, v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}
std::optional<u32> GuestThread::MemoryReadCode(u32 a) {
    if (!proc.mem.ok(a, 4, kRead)) { proc.fault(*this, "instruction fetch", a); return 0xE7F000F0; }  // udf
    u32 v; std::memcpy(&v, proc.mem.host(a), 4); return v;
}
void GuestThread::InterpreterFallback(u32 pc, std::size_t) {
    char b[96]; std::snprintf(b, sizeof b, "unsupported instruction %08x", MemoryRead32(pc));
    proc.fault(*this, b, pc);
}
void GuestThread::ExceptionRaised(u32 pc, Dynarmic::A32::Exception e) {
    char b[96]; std::snprintf(b, sizeof b, "CPU exception %d, instruction %08x", static_cast<int>(e), MemoryRead32(pc));
    proc.fault(*this, b, pc);
}
void GuestThread::CallSVC(u32 swi) {
    auto& r = jit->Regs();
    const u32 a[6] = {r[0], r[1], r[2], r[3], r[4], r[5]};
    const long res = swi >= 0x100000 ? proc.hle(*this, swi - 0x100000) : proc.syscall(*this, r[7], a);
    if (!proc.dead && !done) r[0] = static_cast<u32>(res);
    else jit->HaltExecution();
}

// ---- process -------------------------------------------------------------------------------------------------------

Process::Process(Options o) : opt(std::move(o)), cwd_(opt.cwd) {}

void Process::die(int code) {
    exitCode = code;
    dead = true;
    std::lock_guard lk(threadsMu_);
    for (auto& t : threads_) t->jit->HaltExecution();
    { std::lock_guard fl(futexMu_);
      for (auto& [a, q] : waiters_) for (auto* w : q) { w->woken = true; w->cv.notify_all(); }
      waiters_.clear(); }  // the waiters live on their threads' stacks and are gone once woken
    { std::lock_guard jl(jack_.mu); jack_.cv.notify_all(); }
    { std::lock_guard sl(sleepMu_); sleepCv_.notify_all(); }
}

void Process::fault(GuestThread& t, const char* what, u32 addr) {
    if (dead.exchange(true)) return;
    auto& r = t.jit->Regs();
    char b[512];
    std::snprintf(b, sizeof b, "[%d] FAULT: %s at %08x  pc=%08x lr=%08x sp=%08x r0=%08x r1=%08x r2=%08x r3=%08x",
                  t.tid, what, addr, r[15], r[14], r[13], r[0], r[1], r[2], r[3]);
    failure = b;
    std::fprintf(stderr, "%s\n", b);
    exitCode = -1;
    std::lock_guard lk(threadsMu_);
    for (auto& th : threads_) th->jit->HaltExecution();
}

std::string Process::cstr(u32 a) {
    std::string s;
    while (mem.ok(a, 1, kRead) && s.size() < 4096) { char c = static_cast<char>(*mem.host(a++)); if (!c) break; s.push_back(c); }
    return s;
}

std::string Process::absPath(int dirfd, const std::string& p) {
    if (!p.empty() && p[0] == '/') return p;
    (void)dirfd;  // shortcut: directory fds other than AT_FDCWD are treated as the cwd; upgrade when the guest uses them
    return cwd_ + (cwd_ == "/" ? "" : "/") + p;
}

// Guest path -> host path. The root filesystem is read-only; only /tmp, /run and friends are writable.
std::string Process::resolve(const std::string& guestIn, int& err, bool write) {
    err = 0;
    // normalise
    std::vector<std::string> parts;
    {
        size_t i = 0;
        while (i <= guestIn.size()) {
            size_t j = guestIn.find('/', i); if (j == std::string::npos) j = guestIn.size();
            std::string c = guestIn.substr(i, j - i);
            if (c == "..") { if (!parts.empty()) parts.pop_back(); }
            else if (!c.empty() && c != ".") parts.push_back(c);
            i = j + 1;
        }
    }
    std::string g;
    for (auto& c : parts) g += "/" + c;
    if (g.empty()) g = "/";
    auto under = [&](const char* d) { size_t n = std::strlen(d); return g.compare(0, n, d) == 0 && (g.size() == n || g[n] == '/'); };
    if (!write && g.size() > 12 && g.compare(g.size() - 12, 12, "/presets/150") == 0) {  // the scratch preset (the last factory one), if one is set
        std::lock_guard lk(scratchMu_);
        std::error_code ec;
        if (!scratchPreset_.empty() && std::filesystem::exists(scratchPreset_, ec)) return scratchPreset_;
    }
    if (!write && (g.compare(0, 5, "/lib/") == 0 || g.compare(0, 9, "/usr/lib/") == 0)) {  // our own libraries instead of the guest's
        auto it = overlay_.find(g.substr(g.rfind('/') + 1));
        if (it != overlay_.end()) return it->second;
    }
    if (g == "/dev/null" || g == "/dev/zero") return g;
    if (g == "/dev/urandom" || g == "/dev/random" || g == "/dev/hwrng") return "/dev/urandom";
    if (under("/dev") && !under("/dev/shm")) { err = ENOENT; return {}; }
    if (under("/proc") || under("/sys")) { err = ENOENT; return {}; }
    if (under("/tmp") || under("/run") || under("/var/tmp") || under("/dev/shm")) {
        std::string h = opt.runroot + g;
        if (write) { size_t k = h.rfind('/'); std::string d = h.substr(0, k);
            for (size_t i = opt.runroot.size() + 1; i < d.size(); ++i) if (d[i] == '/') ::mkdir(d.substr(0, i).c_str(), 0755);
            ::mkdir(d.c_str(), 0755); }
        return h;
    }
    // The guest's own video driver can dump each frame as SDL_window*.bmp into its working directory (SDL_VIDEO_DUMMY_SAVE_FRAMES);
    // keep those out of the read-only root. Only used to compare our renderer with the real one.
    if (write && g.size() > 14 && g.compare(g.rfind('/') + 1, 10, "SDL_window") == 0) {
        const std::string d = opt.runroot + "/frames";
        ::mkdir(d.c_str(), 0755);
        return d + g.substr(g.rfind('/'));
    }
    if (write) { err = EROFS; return {}; }
    // walk the read-only tree, resolving symlinks relative to the guest root (not the host's)
    std::string cur = opt.rootfs;
    std::deque<std::string> todo(parts.begin(), parts.end());
    for (int guard = 0; !todo.empty() && guard < 80; ++guard) {
        std::string c = todo.front(); todo.pop_front();
        if (c == "..") { if (cur.size() > opt.rootfs.size()) cur.resize(cur.rfind('/')); continue; }
        std::string next = cur + "/" + c;
        struct stat st;
        if (::lstat(next.c_str(), &st) == 0 && S_ISLNK(st.st_mode)) {
            char buf[1024]; ssize_t n = ::readlink(next.c_str(), buf, sizeof buf - 1);
            if (n < 0) { err = errno; return {}; }
            buf[n] = 0;
            std::vector<std::string> add; std::string t = buf; size_t i = 0;
            if (!t.empty() && t[0] == '/') cur = opt.rootfs;
            while (i <= t.size()) { size_t j = t.find('/', i); if (j == std::string::npos) j = t.size();
                std::string x = t.substr(i, j - i); if (!x.empty() && x != ".") add.push_back(x); i = j + 1; }
            todo.insert(todo.begin(), add.begin(), add.end());
        } else cur = next;
    }
    return cur;
}

Process::Loaded Process::loadElf(const std::string& hostPath, bool dyn) {
    struct Ehdr { u8 id[16]; std::uint16_t type, machine; u32 version, entry, phoff, shoff, flags; std::uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx; };
    struct Phdr { u32 type, offset, vaddr, paddr, filesz, memsz, flags, align; };
    std::ifstream f(hostPath, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open " + hostPath);
    std::vector<u8> d((std::istreambuf_iterator<char>(f)), {});
    if (d.size() < sizeof(Ehdr) || std::memcmp(d.data(), "\177ELF", 4) != 0) throw std::runtime_error("not an ELF file: " + hostPath);
    Ehdr eh; std::memcpy(&eh, d.data(), sizeof eh);
    if (d[4] != 1 || d[5] != 1 || eh.machine != 40) throw std::runtime_error("not a 32-bit little-endian ARM ELF: " + hostPath);
    std::vector<Phdr> ph(eh.phnum);
    for (unsigned i = 0; i < eh.phnum; ++i) std::memcpy(&ph[i], d.data() + eh.phoff + i * eh.phentsize, sizeof(Phdr));
    u32 lo = ~0u, hi = 0;
    for (auto& p : ph) if (p.type == 1) { lo = std::min(lo, p.vaddr & ~(kPage - 1)); hi = std::max(hi, (p.vaddr + p.memsz + kPage - 1) & ~(kPage - 1)); }
    Loaded L;
    L.base = 0;
    if (dyn) {
        const u32 at = mem.mapAnywhere(hi - lo, kRead | kWrite | kExec);  // shortcut: whole image RWX, no per-segment protection
        if (!at) throw std::runtime_error("no address space for " + hostPath);
        L.base = at - lo;
    } else {
        mem.map(lo, hi - lo, kRead | kWrite | kExec);
    }
    bool havePhdr = false;
    for (auto& p : ph) {
        if (p.type == 1) std::memcpy(mem.host(L.base + p.vaddr), d.data() + p.offset, p.filesz);
        if (p.type == 3) L.interp.assign(reinterpret_cast<const char*>(d.data() + p.offset));
        if (p.type == 6) { L.phdr = L.base + p.vaddr; havePhdr = true; }
    }
    if (!havePhdr) L.phdr = L.base + lo + eh.phoff;  // assumes the first segment maps the file from offset 0
    L.entry = L.base + eh.entry; L.phent = eh.phentsize; L.phnum = eh.phnum; L.end = L.base + hi;
    return L;
}

u32 Process::buildStack(const Loaded& exe, const Loaded& ldso, u32 execfnPtrUnused) {
    (void)execfnPtrUnused;
    constexpr u32 kTop = 0xB8000000, kSizeStack = 8u << 20;
    mem.map(kTop - kSizeStack, kSizeStack, kRead | kWrite);
    u32 sp = kTop - 64;
    auto pushStr = [&](const std::string& s) { sp -= static_cast<u32>(s.size() + 1); std::memcpy(mem.host(sp), s.c_str(), s.size() + 1); return sp; };
    const u32 execfn = pushStr(opt.argv[0]);
    const u32 platform = pushStr("v7l");
    sp -= 16; const u32 rnd = sp; for (int i = 0; i < 16; ++i) mem.host(rnd)[i] = static_cast<u8>(0x5a + i * 7);  // deterministic on purpose
    std::vector<u32> envp, argv;
    for (auto& e : opt.envp) envp.push_back(pushStr(e));
    for (auto& a : opt.argv) argv.push_back(pushStr(a));
    sp &= ~15u;
    // HWCAP: SWP HALF THUMB FAST_MULT VFP EDSP NEON VFPv3 TLS VFPv4 IDIVA IDIVT VFPD32 (no crypto, no LPAE)
    const u32 hwcap = 0x1 | 0x2 | 0x4 | 0x10 | 0x40 | 0x80 | 0x1000 | 0x2000 | 0x8000 | 0x10000 | 0x20000 | 0x40000 | 0x80000;
    const u32 aux[][2] = {{3, exe.phdr}, {4, exe.phent}, {5, exe.phnum}, {6, kPage}, {7, ldso.base}, {8, 0}, {9, exe.entry},
                          {11, 0}, {12, 0}, {13, 0}, {14, 0}, {15, platform}, {16, hwcap}, {17, 100}, {23, 0}, {25, rnd}, {26, 0}, {31, execfn}, {0, 0}};
    const size_t words = 1 + argv.size() + 1 + envp.size() + 1 + sizeof(aux) / 4;
    sp -= static_cast<u32>(words * 4);
    sp &= ~15u;
    u32* w = reinterpret_cast<u32*>(mem.host(sp));
    *w++ = static_cast<u32>(argv.size());
    for (u32 a : argv) *w++ = a;
    *w++ = 0;
    for (u32 e : envp) *w++ = e;
    *w++ = 0;
    for (auto& a : aux) { *w++ = a[0]; *w++ = a[1]; }
    return sp;
}

int Process::run() {
    try {
        int err = 0;
        ::mkdir((opt.runroot + "/hle").c_str(), 0755);
        auto stub = [&](const char* soname, const char* prefix, bool pthread) {
            const std::string p = opt.runroot + "/hle/" + soname;
            if (!writeStub(p, soname, prefix, pthread)) throw std::runtime_error("cannot write " + p);
            overlay_[soname] = p;
        };
        if (opt.jackStub) stub("libjack.so.0", "jack_", true);
        gfx_.presentHz = opt.presentHz;
        if (opt.sdlStub) { stub("libSDL2-2.0.so.0", "SDL_", false); stub("libSDL2_image-2.0.so.0", "IMG_", false); stub("libSDL2_ttf-2.0.so.0", "TTF_", false); }
        const std::string exePath = resolve(opt.argv[0], err, false);
        if (err) throw std::runtime_error("cannot find " + opt.argv[0]);
        Loaded exe = loadElf(exePath, false);
        if (exe.interp.empty()) throw std::runtime_error("static executables are not supported yet");
        Loaded ld = loadElf(resolve(exe.interp, err, false), true);
        brkStart_ = brk_ = (exe.end + kPage - 1) & ~(kPage - 1);
        const u32 sp = buildStack(exe, ld, 0);
        auto main = std::make_unique<GuestThread>(*this, 100, 0);
        GuestThread* mt = main.get();
        { std::lock_guard lk(threadsMu_); threads_.push_back(std::move(main)); }
        mt->jit->Regs()[13] = sp;
        mt->jit->Regs()[15] = ld.entry;
        mt->jit->SetCpsr(0x10);
        mt->jit->SetFpscr(opt.fpscr);
        if (opt.trace) std::fprintf(stderr, "[svtrace] exe base=%08x entry=%08x  ld.so base=%08x entry=%08x  sp=%08x\n", 0u, exe.entry, ld.base, ld.entry, sp);
        mt->run();
    } catch (const std::exception& e) {
        failure = e.what();
        std::fprintf(stderr, "[svtrace] %s\n", e.what());
        return -1;
    }
    dead = true;
    return exitCode;
}

// Stops the guest from outside: every blocking host call it can be in returns, and its CPUs halt.
void Process::stop() {
    die(0);
    std::lock_guard lk(touchMu_);
    if (touchWrite_ >= 0) { ::close(touchWrite_); touchWrite_ = -1; }  // the guest's blocked read of the touch device ends
}

// Waits for the guest's other threads to finish, and joins them. False if some did not (they are then detached and
// the process must not be destroyed, see Engine).
bool Process::joinAll(int timeoutMs) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    for (;;) {
        bool all = true;
        {
            std::lock_guard lk(threadsMu_);
            for (auto& t : threads_) if (t->host.joinable() && !t->exited) all = false;
        }
        if (all || std::chrono::steady_clock::now() > until) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    bool clean = true;
    std::lock_guard lk(threadsMu_);
    for (auto& t : threads_) {
        if (!t->host.joinable()) continue;
        if (t->exited) t->host.join(); else { t->host.detach(); clean = false; }
    }
    return clean;
}

std::vector<std::pair<int, std::string>> Process::guestWhere() {
    std::vector<std::pair<int, std::string>> v;
    std::lock_guard lk(threadsMu_);
    std::lock_guard lm(mapsMu_);
    for (auto& t : threads_) {
        if (t->blocked) continue;
        const u32 pc = t->jit->Regs()[15];
        char ub[32]; std::snprintf(ub, sizeof ub, "unmapped+0x%x", pc);
        std::string w = ub;
        for (auto g = regions_.rbegin(); g != regions_.rend(); ++g) if (pc >= g->lo && pc < g->hi) { char b[32]; std::snprintf(b, sizeof b, "+0x%llx", static_cast<unsigned long long>(pc - g->lo + g->off)); w = g->path + b; break; }
        if (w == ub && pc >= 0x10000 && pc < brk_ + 0x10000000) { char b[32]; std::snprintf(b, sizeof b, "exe/ld 0x%x", pc); w = b; }
        v.push_back({t->tid, w});
    }
    return v;
}

std::vector<std::pair<int, double>> Process::guestCpuSeconds() {
    std::vector<std::pair<int, double>> v;
    std::lock_guard lk(threadsMu_);
    for (auto& t : threads_) {
        thread_basic_info_data_t i{};
        mach_msg_type_number_t n = THREAD_BASIC_INFO_COUNT;
        if (t->machThread && !t->exited && thread_info(t->machThread, THREAD_BASIC_INFO, reinterpret_cast<thread_info_t>(&i), &n) == KERN_SUCCESS)
            v.push_back({t->tid, i.user_time.seconds + i.user_time.microseconds / 1e6 + i.system_time.seconds + i.system_time.microseconds / 1e6});
    }
    return v;
}

std::vector<std::pair<int, u64>> Process::guestInstructions() {
    std::lock_guard lk(threadsMu_);
    std::vector<std::pair<int, u64>> v;
    for (auto& t : threads_) v.push_back({t->tid, t->insns.load()});
    return v;
}

GuestThread* Process::spawn(const GuestThread& parent, u32 stack, u32 tls, bool setTls) {
    std::lock_guard lk(threadsMu_);
    if (threads_.size() >= 64) return nullptr;  // the exclusive monitor is sized for 64 processors; shortcut: finished threads are never recycled
    auto t = std::make_unique<GuestThread>(*this, nextTid_++, threads_.size());
    t->jit->Regs() = parent.jit->Regs();
    t->jit->ExtRegs() = parent.jit->ExtRegs();
    t->jit->SetCpsr(parent.jit->Cpsr());
    t->jit->SetFpscr(parent.jit->Fpscr());
    t->jit->Regs()[0] = 0;
    t->jit->Regs()[13] = stack;
    t->cp15->ro = setTls ? tls : parent.cp15->ro;
    GuestThread* raw = t.get();
    threads_.push_back(std::move(t));
    raw->host = std::thread([raw] { raw->run(); raw->exited = true; });
    return raw;
}

void Process::traceLine(int tid, const std::string& line) {
    std::lock_guard lk(traceMu_);
    auto& [last, n] = lastLine_[tid];
    // ignore the argument pointers/values that change every call of a polling loop: compare the call name only
    const auto key = [](const std::string& l) { return l.substr(0, l.find('(')) + l.substr(l.rfind(" = ") == std::string::npos ? l.size() : l.rfind(" = ")); };
    if (!last.empty() && key(line) == key(last) && line.find("UNIMPLEMENTED") == std::string::npos) { ++n; last = line; return; }
    if (n) std::fprintf(stderr, "[%d]   ... the line above repeated %d more times\n", tid, n);
    n = 0; last = line;
    std::fprintf(stderr, "%s\n", line.c_str());
}

// The guest runs a few fixed shell commands through popen()/system(). There is no shell here: each is answered by
// looking at the command text. Anything that would touch the network, a USB drive or the EEPROM is refused or
// treated as already done.
int Process::hleExec(GuestThread& child, const std::string& path, const std::vector<std::string>& argv) {
    std::string cmd;
    for (size_t i = 0; i < argv.size(); ++i) { if (i) cmd += ' '; cmd += argv[i]; }
    int out = child.vf.fdVirt.count(1) ? child.vf.fdVirt[1] : 1;
    (void)out;
    int status = 127;
    const char* verdict = "unhandled, reported as command-not-found";
    auto has = [&](const char* s) { return cmd.find(s) != std::string::npos; };
    if (has("fetcher.sh")) { status = 1; verdict = "update check: offline"; }
    else if (has("eeprom_save.sh")) { status = 0; verdict = "preset save to EEPROM: already in the presets directory"; }
    else if (has("backlight")) { status = 0; verdict = "backlight: ignored"; }
    else if (has("archive.sh") || has("restore.sh")) { status = 1; verdict = "USB backup/restore: no drive"; }
    else if (has("remount_fs.sh") || has("tar -xzvf") || has("sha256sum") || has("rm -rf /tmp/")) { status = 1; verdict = "firmware update: refused"; }
    std::fprintf(stderr, "[svtrace] guest runs: %s   -> %s (status %d)\n", cmd.c_str(), verdict, status);
    (void)path;
    return status << 8;
}

int Process::finishVfork(GuestThread& t, int status) {
    auto& v = t.vf;
    { std::lock_guard lk(vforkMu_); reaped_[v.pid] = status; }
    t.jit->Regs() = v.regs; t.jit->ExtRegs() = v.ext; t.jit->SetCpsr(v.cpsr); t.jit->SetFpscr(v.fpscr);
    v.active = false;
    return v.pid;
}

// ---- futex -------------------------------------------------------------------------------------------------------------

long Process::futex(GuestThread& t, const u32 a[6]) {
    const u32 uaddr = a[0], op = a[1] & 0x7f, val = a[2];
    if (!mem.ok(uaddr, 4, kRead)) return -EFAULT_;
    auto* word = reinterpret_cast<std::atomic<u32>*>(mem.host(uaddr));
    if (op == 0 || op == 9) {  // WAIT, WAIT_BITSET
        std::unique_lock lk(futexMu_);
        if (word->load() != val) return -EAGAIN_;
        Waiter w; waiters_[uaddr].push_back(&w);
        const u32 ts = a[3];
        struct Blocked { GuestThread& t; Blocked(GuestThread& x) : t(x) { t.blocked = true; } ~Blocked() { t.blocked = false; } } blockedScope(t);
        bool timedOut = false;
        if (ts && mem.ok(ts, 8, kRead)) {
            std::int32_t sec, nsec; std::memcpy(&sec, mem.host(ts), 4); std::memcpy(&nsec, mem.host(ts + 4), 4);
            auto dur = std::chrono::seconds(sec) + std::chrono::nanoseconds(nsec);
            if (op == 9) {  // absolute; CLOCK_REALTIME if bit 8 else CLOCK_MONOTONIC
                const bool real = a[1] & 0x100;
                auto now = real ? std::chrono::system_clock::now().time_since_epoch() : std::chrono::steady_clock::now().time_since_epoch();
                dur = dur > now ? std::chrono::duration_cast<std::chrono::nanoseconds>(dur - now) : std::chrono::nanoseconds(0);
            }
            timedOut = !w.cv.wait_for(lk, dur, [&] { return w.woken || dead.load(); });
        } else {
            w.cv.wait(lk, [&] { return w.woken || dead.load(); });
        }
        if (!w.woken) { auto& q = waiters_[uaddr]; q.erase(std::remove(q.begin(), q.end(), &w), q.end()); }
        (void)t;
        return timedOut && !w.woken ? -ETIMEDOUT_ : 0;
    }
    if (op == 1 || op == 10) {  // WAKE, WAKE_BITSET
        std::lock_guard lk(futexMu_);
        auto& q = waiters_[uaddr]; long n = 0;
        while (!q.empty() && n < static_cast<long>(static_cast<std::int32_t>(val))) { q.front()->woken = true; q.front()->cv.notify_all(); q.pop_front(); ++n; }
        return n;
    }
    if (op == 4 || op == 3) {  // CMP_REQUEUE, REQUEUE
        std::lock_guard lk(futexMu_);
        if (op == 4 && word->load() != a[5]) return -EAGAIN_;
        auto& q = waiters_[uaddr]; long n = 0;
        while (!q.empty() && n < static_cast<long>(static_cast<std::int32_t>(val))) { q.front()->woken = true; q.front()->cv.notify_all(); q.pop_front(); ++n; }
        auto& q2 = waiters_[a[4]];
        long moved = 0;
        while (!q.empty() && moved < static_cast<long>(static_cast<std::int32_t>(a[3]))) { q2.push_back(q.front()); q.pop_front(); ++moved; }
        return n + moved;
    }
    return -ENOSYS_;
}

// ---- syscalls --------------------------------------------------------------------------------------------------------------

long Process::syscall(GuestThread& t, u32 nr, const u32 a[6]) {
    auto G = [&](u32 addr) { return mem.host(addr); };
    auto rdOK = [&](u32 addr, u32 len) { return mem.ok(addr, len, kRead); };
    auto wrOK = [&](u32 addr, u32 len) { return mem.ok(addr, len, kWrite); };
    const bool blocking = nr == 3 || nr == 168 || nr == 336 || nr == 240 || nr == 114 || nr == 142;
    std::string note;
    auto fmt = [&](const char* tail) { char b[200]; std::snprintf(b, sizeof b, "[%d] %s(%x, %x, %x, %x)%s", t.tid, sysName(nr), a[0], a[1], a[2], a[3], tail); return std::string(b); };
    if (opt.trace && blocking) traceLine(t.tid, fmt(" ..."));
    long r = -ENOSYS_;
    switch (nr) {
    case 1: {  // exit
        if (t.vf.active) { r = finishVfork(t, static_cast<int>(a[0]) << 8); break; }
        t.done = true;
        if (t.clearChildTid && wrOK(t.clearChildTid, 4)) {
            *reinterpret_cast<std::atomic<u32>*>(G(t.clearChildTid)) = 0;
            u32 fa[6] = {t.clearChildTid, 1, 1, 0, 0, 0}; futex(t, fa);
        }
        if (t.tid == 100) die(static_cast<int>(a[0]));  // main thread leaving ends the process in this emulation
        t.jit->HaltExecution();
        r = 0; break; }
    case 248:  // exit_group
        if (t.vf.active) { r = finishVfork(t, static_cast<int>(a[0]) << 8); break; }
        die(static_cast<int>(a[0])); r = 0; break;
    case 3: {  // read
        if (!wrOK(a[1], a[2])) { r = -EFAULT_; break; }
        r = ret(::read(static_cast<int>(a[0]), G(a[1]), a[2])); break; }
    case 4: {  // write
        if (!rdOK(a[1], a[2])) { r = -EFAULT_; break; }
        r = ret(::write(static_cast<int>(a[0]), G(a[1]), a[2])); break; }
    case 5: case 322: {  // open, openat
        const u32 pathAddr = nr == 5 ? a[0] : a[1], fl = nr == 5 ? a[1] : a[2], mode = nr == 5 ? a[2] : a[3];
        std::string gp = absPath(-100, cstr(pathAddr)); note = gp;
        if (gp == "/dev/touchscreen") {  // the touch input: a pipe we can inject events into
            int fds[2];
            if (::pipe(fds) < 0) { r = neg(errno); break; }
            { std::lock_guard tl(touchMu_); touchWrite_ = fds[1]; }
            r = fds[0]; break;
        }
        int err; const bool wr = (fl & 3) != 0 || (fl & (0x40 | 0x200));
        std::string hp = resolve(gp, err, wr);
        if (err) { r = neg(err); break; }
        r = ret(::open(hp.c_str(), hostOpenFlags(fl), mode));
        if (r >= 0) { std::lock_guard lk(mapsMu_); fdPath_[static_cast<int>(r)] = gp; }
        break; }
    case 6:
        if (t.vf.active) { t.vf.fdClosed.insert(static_cast<int>(a[0])); t.vf.fdVirt.erase(static_cast<int>(a[0])); r = 0; break; }
        r = ret(::close(static_cast<int>(a[0]))); break;
    case 11: {  // execve: answered by hleExec, never by a real exec
        if (!t.vf.active) { r = -ENOSYS_; note = "execve outside a vfork child"; break; }
        std::vector<std::string> av;
        for (u32 i = 0; i < 64 && rdOK(a[1] + i * 4, 4); ++i) { u32 p; std::memcpy(&p, G(a[1] + i * 4), 4); if (!p) break; av.push_back(cstr(p)); }
        const std::string path = cstr(a[0]); note = path;
        r = finishVfork(t, hleExec(t, path, av)); break; }
    case 19: r = ret(::lseek(static_cast<int>(a[0]), static_cast<std::int32_t>(a[1]), static_cast<int>(a[2]))); break;
    case 140: {  // _llseek(fd, hi, lo, loff_t*, whence)
        const off_t off = (static_cast<off_t>(a[1]) << 32) | a[2];
        off_t res = ::lseek(static_cast<int>(a[0]), off, static_cast<int>(a[4]));
        if (res < 0) { r = neg(errno); break; }
        if (!wrOK(a[3], 8)) { r = -EFAULT_; break; }
        put64(G(a[3]), static_cast<u64>(res)); r = 0; break; }
    case 180: {  // pread64(fd, buf, count, pad, off_lo, off_hi)
        if (!wrOK(a[1], a[2])) { r = -EFAULT_; break; }
        r = ret(::pread(static_cast<int>(a[0]), G(a[1]), a[2], (static_cast<off_t>(a[5]) << 32) | a[4])); break; }
    case 146: {  // writev
        std::vector<iovec> v;
        for (u32 i = 0; i < a[2]; ++i) { u32 b, l; if (!rdOK(a[1] + i * 8, 8)) break; std::memcpy(&b, G(a[1] + i * 8), 4); std::memcpy(&l, G(a[1] + i * 8 + 4), 4);
            if (!rdOK(b, l)) break; v.push_back({G(b), l}); }
        r = ret(::writev(static_cast<int>(a[0]), v.data(), static_cast<int>(v.size()))); break; }
    case 195: case 196: case 33: case 85: case 327: case 334: case 332: {  // stat64 lstat64 access readlink fstatat64 faccessat readlinkat
        const bool at = nr == 327 || nr == 334 || nr == 332;
        std::string gp = absPath(-100, cstr(at ? a[1] : a[0])); note = gp;
        int err; std::string hp = resolve(gp, err, false);
        if (err) { r = neg(err); break; }
        if (nr == 33 || nr == 334) { r = ret(::access(hp.c_str(), static_cast<int>(a[at ? 2 : 1]))); break; }
        if (nr == 85 || nr == 332) {
            const u32 buf = a[at ? 2 : 1], len = a[at ? 3 : 2];
            if (!wrOK(buf, len)) { r = -EFAULT_; break; }
            r = ret(::readlink(hp.c_str(), reinterpret_cast<char*>(G(buf)), len)); break;
        }
        struct stat st; const u32 buf = a[at ? 2 : 1];
        const bool nofollow = nr == 196 || (nr == 327 && (a[3] & 0x100));
        int rc = nofollow ? ::lstat(hp.c_str(), &st) : ::stat(hp.c_str(), &st);
        if (rc < 0) { r = neg(errno); break; }
        if (!wrOK(buf, 104)) { r = -EFAULT_; break; }
        fillStat64(G(buf), st); r = 0; break; }
    case 197: {  // fstat64
        struct stat st;
        if (::fstat(static_cast<int>(a[0]), &st) < 0) { r = neg(errno); break; }
        if (!wrOK(a[1], 104)) { r = -EFAULT_; break; }
        fillStat64(G(a[1]), st); r = 0; break; }
    case 183: {  // getcwd
        if (cwd_.size() + 1 > a[1]) { r = -34; break; }
        if (!wrOK(a[0], a[1])) { r = -EFAULT_; break; }
        std::memcpy(G(a[0]), cwd_.c_str(), cwd_.size() + 1); r = static_cast<long>(cwd_.size() + 1); break; }
    case 217: case 141: {  // getdents64
        r = -ENOSYS_; note = "needs a directory reader"; break; }
    case 45: {  // brk
        if (a[0] == 0 || a[0] < brkStart_ || a[0] > 0x3E000000) { r = brk_; break; }
        const u32 want = (a[0] + kPage - 1) & ~(kPage - 1);
        if (want > brk_) mem.map(brk_, want - brk_, kRead | kWrite);
        else if (want < brk_) mem.unmap(want, brk_ - want);
        brk_ = want; r = a[0]; break; }
    case 192: case 90: {  // mmap2 (offset in 4 KiB pages), old mmap
        u32 addr = a[0], len = a[1], prot = a[2], fl = a[3]; int fd = static_cast<int>(a[4]); u64 off = nr == 192 ? static_cast<u64>(a[5]) * 4096 : a[5];
        if (nr == 90) { u32 args[6]; if (!rdOK(a[0], 24)) { r = -EFAULT_; break; } std::memcpy(args, G(a[0]), 24); addr = args[0]; len = args[1]; prot = args[2]; fl = args[3]; fd = static_cast<int>(args[4]); off = args[5]; }
        if (len == 0) { r = -EINVAL_; break; }
        const u8 gp = static_cast<u8>(prot & 7);
        u32 at;
        if (fl & 0x10) { at = addr & ~(kPage - 1); mem.map(at, len, gp | kWrite); }  // MAP_FIXED; writable until the file is copied in
        else { at = mem.mapAnywhere(len, gp | kWrite); if (!at) { r = -ENOMEM_; break; } }
        if (!(fl & 0x20)) {  // file mapping: copy, do not map (host pages are 16 KiB, guest pages 4 KiB)
            ssize_t n = ::pread(fd, G(at), len, static_cast<off_t>(off));
            if (n < 0) { mem.unmap(at, len); r = neg(errno); break; }
            { std::lock_guard lk(mapsMu_);
              auto it = fdPath_.find(fd); regions_.push_back({at, at + len, it == fdPath_.end() ? "?" : it->second, off}); }
        }
        mem.protect(at, len, gp);
        r = at; break; }
    case 91: mem.unmap(a[0] & ~(kPage - 1), a[1]); r = 0; break;
    case 125: mem.protect(a[0] & ~(kPage - 1), a[1], static_cast<u8>(a[2] & 7)); r = 0; break;
    case 220: r = 0; break;  // madvise: advice only
    case 240: r = futex(t, a); break;
    case 120: {  // clone(flags, stack, ptid, tls, ctid)
        const u32 fl = a[0];
        if ((fl & 0x100) && (fl & 0x4000) && !(fl & 0x10000)) {  // CLONE_VM | CLONE_VFORK: popen, system, posix_spawn
            auto& v = t.vf;
            if (v.active) { r = -ENOSYS_; note = "nested vfork"; break; }
            v.active = true; v.pid = nextTid_++;
            v.regs = t.jit->Regs(); v.ext = t.jit->ExtRegs(); v.cpsr = t.jit->Cpsr(); v.fpscr = t.jit->Fpscr();
            v.fdVirt.clear(); v.fdClosed.clear();
            if (a[1]) t.jit->Regs()[13] = a[1];  // the child's own stack
            r = 0; note = "vfork: child runs on this thread until exec/exit"; break;
        }
        if (!(fl & 0x100) || !(fl & 0x10000)) { r = -ENOSYS_; note = "only thread-style and vfork-style clone"; break; }
        GuestThread* c = spawn(t, a[1], a[3], fl & 0x80000);
        if (!c) { r = -EAGAIN_; break; }
        if (fl & 0x100000 && wrOK(a[2], 4)) put32(G(a[2]), static_cast<u32>(c->tid));
        if (fl & 0x200000) c->clearChildTid = a[4];
        r = c->tid; break; }
    case 256: t.clearChildTid = a[0]; r = t.tid; break;  // set_tid_address
    case 338: r = 0; break;                                 // set_robust_list
    case 0xf0005: t.cp15->ro = a[0]; r = 0; break;          // ARM set_tls
    case 0xf0002: t.jit->ClearCache(); r = 0; break;        // cacheflush
    case 20: r = 100; break;
    case 224: r = t.tid; break;
    case 64: r = 1; break;
    case 199: case 200: case 201: case 202: r = 0; break;   // run as root, like the device does
    case 174: case 175: case 186: r = 0; break;             // signals are not delivered (yet)
    case 172: r = 0; break;                                 // prctl (thread names)
    case 154: case 156: case 97: r = 0; break;              // sched_setparam, sched_setscheduler, setpriority: realtime priority has no meaning here
    case 155: case 157: case 96: r = 0; break;
    case 159: r = 99; break;                                // sched_get_priority_max
    case 160: r = 1; break;                                 // sched_get_priority_min
    case 158: std::this_thread::yield(); r = 0; break;
    case 54: r = -ENOTTY_; break;                           // ioctl
    case 122: {  // uname
        if (!wrOK(a[0], 390)) { r = -EFAULT_; break; }
        std::memset(G(a[0]), 0, 390);
        const char* f[] = {"Linux", "board", "5.10.0", "#1 SMP", "armv7l", "(none)"};
        for (int i = 0; i < 6; ++i) std::strcpy(reinterpret_cast<char*>(G(a[0])) + i * 65, f[i]);
        r = 0; break; }
    case 263: case 403: {  // clock_gettime
        static const clockid_t map[] = {CLOCK_REALTIME, CLOCK_MONOTONIC, CLOCK_PROCESS_CPUTIME_ID, CLOCK_THREAD_CPUTIME_ID, CLOCK_MONOTONIC, CLOCK_REALTIME, CLOCK_MONOTONIC, CLOCK_MONOTONIC};
        if (a[0] > 7) { r = -EINVAL_; break; }
        timespec ts; ::clock_gettime(map[a[0]], &ts);
        if (!wrOK(a[1], 8)) { r = -EFAULT_; break; }
        put32(G(a[1]), static_cast<u32>(ts.tv_sec)); put32(G(a[1]) + 4, static_cast<u32>(ts.tv_nsec)); r = 0; break; }
    case 78: {  // gettimeofday
        timeval tv; ::gettimeofday(&tv, nullptr);
        if (a[0]) { if (!wrOK(a[0], 8)) { r = -EFAULT_; break; } put32(G(a[0]), static_cast<u32>(tv.tv_sec)); put32(G(a[0]) + 4, static_cast<u32>(tv.tv_usec)); }
        r = 0; break; }
    case 13: { time_t tt = ::time(nullptr); if (a[0] && wrOK(a[0], 4)) put32(G(a[0]), static_cast<u32>(tt)); r = static_cast<long>(tt); break; }
    case 162: case 265: {  // nanosleep, clock_nanosleep(clk, flags, req, rem)
        const u32 req = nr == 162 ? a[0] : a[2];
        if (!rdOK(req, 8)) { r = -EFAULT_; break; }
        struct Blocked { GuestThread& t; Blocked(GuestThread& x) : t(x) { t.blocked = true; } ~Blocked() { t.blocked = false; } } blockedScope(t);
        std::int32_t s, n; std::memcpy(&s, G(req), 4); std::memcpy(&n, G(req) + 4, 4);
        auto d = std::chrono::seconds(s) + std::chrono::nanoseconds(n);
        if (nr == 265 && (a[1] & 1)) { auto now = std::chrono::system_clock::now().time_since_epoch(); d = d > now ? std::chrono::duration_cast<std::chrono::nanoseconds>(d - now) : std::chrono::nanoseconds(0); }
        { std::unique_lock lk(sleepMu_); sleepCv_.wait_for(lk, d, [&] { return dead.load(); }); }  // ends early when the process is stopped
        r = 0; break; }
    case 168: case 336: {  // poll, ppoll
        const u32 nfds = a[1];
        if (!wrOK(a[0], nfds * 8)) { r = -EFAULT_; break; }
        int timeout = -1;
        if (nr == 168) timeout = static_cast<int>(a[2]);
        else if (a[2] && rdOK(a[2], 8)) { std::int32_t s, n; std::memcpy(&s, G(a[2]), 4); std::memcpy(&n, G(a[2]) + 4, 4); timeout = s * 1000 + n / 1000000; }
        struct Blocked { GuestThread& t; Blocked(GuestThread& x) : t(x) { t.blocked = true; } ~Blocked() { t.blocked = false; } } blockedScope(t);
        long left = timeout;  // in slices, so that stopping the process is noticed
        for (;;) {
            const int slice = left < 0 ? 50 : static_cast<int>(std::min<long>(left, 50));
            r = ret(::poll(reinterpret_cast<pollfd*>(G(a[0])), nfds, slice));
            if (r != 0 || dead || (left >= 0 && (left -= slice) <= 0)) break;
        }
        break; }
    case 359: case 42: {  // pipe2, pipe
        int fds[2]; if (::pipe(fds) < 0) { r = neg(errno); break; }
        if (!wrOK(a[0], 8)) { r = -EFAULT_; break; }
        put32(G(a[0]), static_cast<u32>(fds[0])); put32(G(a[0]) + 4, static_cast<u32>(fds[1])); r = 0; break; }
    case 221: case 55: {  // fcntl64, fcntl
        const int fd = static_cast<int>(a[0]);
        switch (a[1]) {
            case 0: r = ret(::fcntl(fd, F_DUPFD, static_cast<int>(a[2]))); break;
            case 1030: r = ret(::fcntl(fd, F_DUPFD_CLOEXEC, static_cast<int>(a[2]))); break;
            case 1: r = ret(::fcntl(fd, F_GETFD)); break;
            case 2: r = ret(::fcntl(fd, F_SETFD, static_cast<int>(a[2]))); break;
            case 3: { int f = ::fcntl(fd, F_GETFL); r = f < 0 ? neg(errno) : static_cast<long>(linuxOpenFlags(f)); break; }
            case 4: r = ret(::fcntl(fd, F_SETFL, (a[2] & 0x800 ? O_NONBLOCK : 0) | (a[2] & 0x400 ? O_APPEND : 0))); break;
            case 5: case 6: case 7: case 12: case 13: case 14: r = 0; break;  // advisory locks
            default: r = -EINVAL_;
        }
        break; }
    case 41: r = ret(::dup(static_cast<int>(a[0]))); break;
    case 63: case 358: {  // dup2, dup3
        if (t.vf.active) {
            const int o = static_cast<int>(a[0]), n = static_cast<int>(a[1]);
            t.vf.fdVirt[n] = t.vf.fdVirt.count(o) ? t.vf.fdVirt[o] : o; t.vf.fdClosed.erase(n); r = n; break;
        }
        r = ret(::dup2(static_cast<int>(a[0]), static_cast<int>(a[1]))); break; }
    case 191: {  // ugetrlimit
        if (!wrOK(a[1], 8)) { r = -EFAULT_; break; }
        u32 cur = 0xffffffffu; if (a[0] == 3) cur = 8u << 20; else if (a[0] == 7) cur = 1024;
        put32(G(a[1]), cur); put32(G(a[1]) + 4, a[0] == 7 ? 4096 : cur); r = 0; break; }
    case 369: {  // prlimit64(pid, res, new, old)
        if (a[3]) { if (!wrOK(a[3], 16)) { r = -EFAULT_; break; }
            u64 cur = ~0ull; if (a[1] == 3) cur = 8u << 20; else if (a[1] == 7) cur = 1024;
            put64(G(a[3]), cur); put64(G(a[3]) + 8, a[1] == 7 ? 4096 : cur); }
        r = 0; break; }
    case 384: {  // getrandom
        if (!wrOK(a[0], a[1])) { r = -EFAULT_; break; }
        ::arc4random_buf(G(a[0]), a[1]); r = a[1]; break; }
    case 242: {  // sched_getaffinity: four CPUs
        if (a[1] < 4 || !wrOK(a[2], 4)) { r = -EINVAL_; break; }
        put32(G(a[2]), 0xF); r = 4; break; }
    case 241: r = 0; break;  // sched_setaffinity: ignored
    case 116: {  // sysinfo
        if (!wrOK(a[0], 64)) { r = -EFAULT_; break; }
        std::memset(G(a[0]), 0, 64); put32(G(a[0]), 1000); put32(G(a[0]) + 8, 1u << 28); put32(G(a[0]) + 12, 1u << 27); put32(G(a[0]) + 52, 1); r = 0; break; }
    case 238: case 268: case 37: {  // tkill/tgkill/kill: a guest abort() or raise()
        char b[64]; std::snprintf(b, sizeof b, "guest raised signal %u (tid %u)", a[nr == 268 ? 2 : 1], a[nr == 268 ? 1 : 0]);
        fault(t, b, 0); r = 0; break; }
    case 114: {  // wait4(pid, status*, options, rusage*)
        std::lock_guard lk(vforkMu_);
        auto it = static_cast<std::int32_t>(a[0]) > 0 ? reaped_.find(static_cast<int>(a[0])) : reaped_.begin();
        if (it == reaped_.end()) { r = -10; break; }  // ECHILD
        const int pid = it->first;
        if (a[1] && wrOK(a[1], 4)) put32(G(a[1]), static_cast<u32>(it->second));
        reaped_.erase(it); r = pid; break; }
    default:
        if (++unimplemented_ > 200) { fault(t, "too many unimplemented syscalls", 0); }
        break;
    }
    if (opt.trace) {
        const bool unk = r == -ENOSYS_ && std::strcmp(sysName(nr), "?") == 0;
        std::string tail = " = " + std::to_string(r) + (unk ? "   <-- UNIMPLEMENTED #" + std::to_string(nr) : "") + (note.empty() ? "" : "  " + note);
        traceLine(t.tid, fmt(tail.c_str()));
    }
    return r;
}
}  // namespace sv
