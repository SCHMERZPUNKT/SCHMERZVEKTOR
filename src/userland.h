// Linux ARM (EABI, hard-float) user-mode emulation on top of Dynarmic: loads a guest ELF and its dynamic loader
// from a directory tree (the unpacked root filesystem) and runs it, translating the guest's syscalls to the host.
#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <set>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <dynarmic/interface/A32/a32.h>
#include <dynarmic/interface/A32/coprocessor.h>
#include <dynarmic/interface/exclusive_monitor.h>

#include "gfx.h"
#include "guest_mem.h"

namespace sv {
struct Options {
    std::string rootfs;                  // unpacked root filesystem of the guest (read-only)
    std::string runroot;                 // host directory behind the guest's writable /tmp and /run
    std::string cwd = "/";
    std::vector<std::string> argv;       // argv[0] is the guest path of the program
    std::vector<std::string> envp;
    bool trace = true;                   // one log line per syscall
    // Initial FPSCR of the guest. 0x03000000 (flush-to-zero + default NaN) is the mode NEON always runs in; starting scalar
    // VFP code in the same mode saves the JIT from switching the host's FP mode between the two, which was 1.8x slower
    // overall. The difference from a stock FPSCR of 0 is limited to denormal inputs and NaN payloads. 0 = IEEE mode.
    u32 fpscr = 0x03000000;
    bool highPriority = false;           // run the guest's threads in macOS's highest interactive class (QoS); no measurable benefit was found
    unsigned codeCacheMiB = 16;          // translated-code cache of each guest thread; Dynarmic flushes and retranslates when it is full
    bool jackStub = true;                // replace the guest's audio-server client library with ours
    bool sdlStub = true;                 // likewise graphics, image and font libraries (false: the guest's own, which needs a video driver)
    int presentHz = 30;                  // with sdlStub: the screen is presented at most this often (0 = unpaced)
};

class Process;

// Reads of the thread-pointer registers (TPIDRURO/TPIDRURW) are all glibc needs from CP15.
class ThreadPointerCp15 final : public Dynarmic::A32::Coprocessor {
public:
    u32 ro = 0, rw = 0;
    std::optional<Callback> CompileInternalOperation(bool, unsigned, Dynarmic::A32::CoprocReg, Dynarmic::A32::CoprocReg, Dynarmic::A32::CoprocReg, unsigned) override { return std::nullopt; }
    CallbackOrAccessOneWord CompileSendOneWord(bool, unsigned, Dynarmic::A32::CoprocReg, Dynarmic::A32::CoprocReg, unsigned) override;
    CallbackOrAccessTwoWords CompileSendTwoWords(bool, unsigned, Dynarmic::A32::CoprocReg) override { return std::monostate{}; }
    CallbackOrAccessOneWord CompileGetOneWord(bool, unsigned, Dynarmic::A32::CoprocReg, Dynarmic::A32::CoprocReg, unsigned) override;
    CallbackOrAccessTwoWords CompileGetTwoWords(bool, unsigned, Dynarmic::A32::CoprocReg) override { return std::monostate{}; }
    std::optional<Callback> CompileLoadWords(bool, bool, Dynarmic::A32::CoprocReg, std::optional<std::uint8_t>) override { return std::nullopt; }
    std::optional<Callback> CompileStoreWords(bool, bool, Dynarmic::A32::CoprocReg, std::optional<std::uint8_t>) override { return std::nullopt; }
};

class GuestThread final : public Dynarmic::A32::UserCallbacks {
public:
    GuestThread(Process& p, int tid, std::size_t slot);
    void run();                          // runs until the thread exits or the process dies

    Process& proc;
    int tid;
    u32 clearChildTid = 0;
    std::atomic<bool> done{false};
    std::atomic<unsigned> machThread{0};  // host thread, for reading its CPU time
    std::atomic<bool> exited{false};    // the host thread has left run()
    std::atomic<bool> blocked{false};   // inside a blocking host call (futex wait, sleep); the profiler skips these
    std::atomic<u64> insns{0};          // guest instructions executed (as counted by the JIT), for performance work
    // vfork (popen/system/posix_spawn): the child borrows this thread, as on a real kernel, until it execs or exits.
    // The parent's CPU state is parked here meanwhile, and the child's file-descriptor changes are kept in a private
    // table, never applied to the host.
    struct Vfork {
        bool active = false;
        int pid = 0;
        std::array<u32, 16> regs{};
        std::array<u32, 64> ext{};
        u32 cpsr = 0, fpscr = 0;
        std::map<int, int> fdVirt;       // child's fd -> the real fd it stands for
        std::set<int> fdClosed;
    } vf;
    std::shared_ptr<ThreadPointerCp15> cp15;
    std::unique_ptr<Dynarmic::A32::Jit> jit;
    std::thread host;

    // Dynarmic::A32::UserCallbacks
    std::optional<u32> MemoryReadCode(u32 vaddr) override;
    u8 MemoryRead8(u32 a) override { return rd<u8>(a); }
    std::uint16_t MemoryRead16(u32 a) override { return rd<std::uint16_t>(a); }
    u32 MemoryRead32(u32 a) override { return rd<u32>(a); }
    u64 MemoryRead64(u32 a) override { return rd<u64>(a); }
    void MemoryWrite8(u32 a, u8 v) override { wr(a, v); }
    void MemoryWrite16(u32 a, std::uint16_t v) override { wr(a, v); }
    void MemoryWrite32(u32 a, u32 v) override { wr(a, v); }
    void MemoryWrite64(u32 a, u64 v) override { wr(a, v); }
    bool MemoryWriteExclusive8(u32 a, u8 v, u8 e) override { return cas(a, v, e); }
    bool MemoryWriteExclusive16(u32 a, std::uint16_t v, std::uint16_t e) override { return cas(a, v, e); }
    bool MemoryWriteExclusive32(u32 a, u32 v, u32 e) override { return cas(a, v, e); }
    bool MemoryWriteExclusive64(u32 a, u64 v, u64 e) override { return cas(a, v, e); }
    void InterpreterFallback(u32 pc, std::size_t n) override;
    void CallSVC(u32 swi) override;
    void ExceptionRaised(u32 pc, Dynarmic::A32::Exception e) override;
    void AddTicks(u64 t) override { ticks_ = t > ticks_ ? 0 : ticks_ - t; insns.fetch_add(t, std::memory_order_relaxed); }
    u64 GetTicksRemaining() override { return ticks_; }

private:
    template <class T> T rd(u32 a);
    template <class T> void wr(u32 a, T v);
    template <class T> bool cas(u32 a, T v, T expected);
    u64 ticks_ = 0;
};

class Process {
public:
    explicit Process(Options o);
    // Profiling aid: where each guest thread currently is (the PC as of its last block boundary), as 'module+offset'.
    std::vector<std::pair<int, std::string>> guestWhere();
    std::string regionsDump() { std::lock_guard lk(mapsMu_); std::string o; char b[96]; for (auto& g : regions_) { std::snprintf(b, sizeof b, "%08x-%08x +%llx ", g.lo, g.hi, static_cast<unsigned long long>(g.off)); o += b + g.path + "\n"; } return o; }
    std::vector<std::pair<int, double>> guestCpuSeconds();  // per guest thread: host CPU time used so far
    std::vector<std::pair<int, u64>> guestInstructions();  // per thread (tid, count)
    ~Process() { stop(); joinAll(3000); }
    // Makes `hostFile` the guest's preset 150 (bank 2, program 49 on its MIDI input): whenever the guest opens that preset it gets this file.
    void setScratchPreset(const std::string& hostFile) { std::lock_guard lk(scratchMu_); scratchPreset_ = hostFile; }
    void stop();                         // ends the guest from outside (wakes everything it can be blocked in)
    bool joinAll(int timeoutMs);         // joins the guest's threads; false if some would not finish
    int run();                           // returns the guest's exit status; -1 if the emulation itself failed

    Options opt;
    GuestMem mem;
    Dynarmic::ExclusiveMonitor monitor{64};
    std::atomic<bool> dead{false};
    std::atomic<int> exitCode{0};
    std::string failure;                 // why the emulation stopped, if it was not the guest's doing

    // Called from guest threads.
    long syscall(GuestThread& t, u32 nr, const u32 a[6]);
    void fault(GuestThread& t, const char* what, u32 addr);
    void die(int code);
    GuestThread* spawn(const GuestThread& parent, u32 stack, u32 tls, bool setTls);

private:
    friend class GuestThread;
    struct Loaded { u32 entry = 0, base = 0, phdr = 0, phent = 0, phnum = 0, end = 0; std::string interp; };
    Loaded loadElf(const std::string& hostPath, bool dyn);
    u32 buildStack(const Loaded& exe, const Loaded& ldso, u32 execfnAddr);
    std::string resolve(const std::string& guest, int& err, bool write);
    std::string absPath(int dirfd, const std::string& p);
    std::string cstr(u32 a);

    // futex
    struct Waiter { std::condition_variable cv; std::atomic<bool> woken{false}; };
    std::mutex futexMu_;
    std::map<u32, std::deque<Waiter*>> waiters_;
    long futex(GuestThread& t, const u32 a[6]);

    // Shell-outs of the guest, answered here instead of by a shell (see hleExec).
    int hleExec(GuestThread& child, const std::string& path, const std::vector<std::string>& argv);
    int finishVfork(GuestThread& child, int status);  // returns the child's pid
    std::mutex vforkMu_;
    std::map<int, int> reaped_;          // child pid -> wait status

    std::mutex threadsMu_;
    std::vector<std::unique_ptr<GuestThread>> threads_;
    std::atomic<int> nextTid_{101};  // the main thread is 100
    u32 brkStart_ = 0, brk_ = 0;
    std::string cwd_;
    std::atomic<int> unimplemented_{0};
    std::mutex traceMu_;
    std::map<int, std::pair<std::string, int>> lastLine_;  // per thread: the last trace line and how often it repeated
    void traceLine(int tid, const std::string& line);
    struct Region { u32 lo, hi; std::string path; u64 off; };
    std::mutex mapsMu_;
    std::vector<Region> regions_;
    std::map<int, std::string> fdPath_;
    std::mutex touchMu_;
    std::mutex sleepMu_;
    std::condition_variable sleepCv_;
    int touchWrite_ = -1;                // write end of the guest's /dev/touchscreen pipe

    // ---- audio-server replacement (jack_hle.cpp): the guest's client library is swapped for a generated stub
    // whose functions trap into hle(); the process callback runs on a guest thread, one block per jackProcess().
public:
    struct JackPort { std::string name; bool midi = false, out = false; u32 buf = 0, nameG = 0; };
    bool jackActive() const { return jack_.phase.load() != 0; }
    const std::vector<JackPort>& jackPorts() const { return jack_.ports; }  // fixed once active
    // Runs the guest's process callback for `nframes` (<= 4096) and returns when it is done; false if it cannot (not active, dead, timed out).
    bool jackProcess(u32 nframes);
    void jackStats(double& startMs, double& runMs) const { const u64 c = jack_.cycles ? jack_.cycles.load() : 1; startMs = jack_.startNs / 1e6 / c; runMs = jack_.runNs / 1e6 / c; }
    const float* jackAudio(size_t port) const;                              // `nframes` floats of an audio port, valid after jackProcess
    void jackMidiIn(size_t port, u32 frame, const u8* data, u32 n);         // queued for the next jackProcess
    // What the instrument wrote to its MIDI output ports since the last call: (port index, message bytes), oldest first.
    std::vector<std::pair<size_t, std::vector<u8>>> jackMidiOut();
    long hle(GuestThread& t, u32 n);
    long sdlCall(GuestThread& t, u32 n);

    // ---- screen and touch (sdl_hle.cpp)
    // Copies the latest presented frame (ARGB, window-sized) if it is newer than `seen`; returns false if there is none.
    bool frame(std::vector<u32>& argb, int& w, int& h, u64& seen);
    void touchDown(int slot, int trackingId, int x, int y);
    void touchMove(int slot, int x, int y);
    void touchUp(int slot);
    std::map<std::string, u64> gfxCalls() { return gfx_.calls; }
    std::map<std::string, u64> gfxNanoseconds() { return gfx_.ns; }
    void setScreenVisible(bool v) { gfx_.visible = v; }  // false: window drawing is skipped and presenting slows down
    u64 gfxFrames() { std::lock_guard lk(gfx_.mu); return gfx_.frameNo; }

private:
    struct Jack {
        std::mutex mu;
        std::condition_variable cv;
        std::atomic<int> phase{0};       // 0 not active, 1 driver thread idle, 2 block requested, 3 callback running
        bool stop = false;
        u32 client = 0;
        std::string clientName;
        u32 processCb = 0, processArg = 0, frames = 0;
        std::chrono::steady_clock::time_point posted, started;
        std::atomic<u64> startNs{0}, runNs{0}, cycles{0};  // handshake latency and callback duration, summed
        std::vector<JackPort> ports;
        struct Ev { size_t port; u32 frame; std::vector<u8> data; };
        std::vector<Ev> midiIn;
        std::vector<std::pair<size_t, std::vector<u8>>> midiOut;
    } jack_;
    // A host file served to the guest as its preset number 150, the last factory one, which then cannot be reached: see setScratchPreset().
    std::mutex scratchMu_;
    std::string scratchPreset_;
    std::map<std::string, std::string> overlay_;  // leaf name of a guest library -> host path of the generated one replacing it
    Gfx gfx_;
    void touchEvent(int type, int code, int value);
    // guest memory handed out by the host-side library replacements (hle_heap.cpp)
    std::mutex heapMu_;
    u32 heapPtr_ = 0, heapEnd_ = 0;
    std::vector<std::vector<u32>> heapFree_;
    u32 gAlloc(u32 n);
    void gFree(u32 a, u32 n);
    u32 gStr(const std::string& s);
};
}  // namespace sv
