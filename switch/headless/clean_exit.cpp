// A clean return to the homebrew menu, for unattended test runs: CT_RUN_SECONDS=<n> ends the program after n
// seconds and the loader (hbloader) starts the next program in this same process, sphaira by default
// (CT_NEXT_NRO=<path> another one), so the next nxlink push needs no button presses.
//
// The loader reuses this process and its heap, so nothing may be left running or holding heap pages:
// - every thread but this one paused (guest threads cannot be ended from outside on Horizon), and its stack mirror
//   (svcMapMemory of heap pages, made by libnx's threadCreate) unmapped; the threads are found by wrapping libnx's
//   threadCreate and threadClose (-Wl,--wrap), which std::thread and pthreads go through too
// - the audio renderer closed (its memory pool is mapped by the service), after its thread ends on its own
// - the render thread stopped between batches, then the GPU idle, its memory blocks freed and its device closed
//   (nvdrv maps heap pages for every memory block)
// - the guest space's aliases of heap pages unmapped (kernel/memory.cpp)
// - sockets closed by userAppExit, the services by libnx's __appExit, then the return to the loader.
// The paused threads stay in the process (their count is logged against the process's limit). A watchdog ends
// the process (svcExitProcess, back to the HOME menu) if the return has not happened within 3 s.
#include <switch.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <sys/stat.h>
#include <unistd.h>

#include "core/log.h"
#include "kernel/memory.h"

extern "C" {
Result __real_threadCreate(Thread* t, ThreadFunc entry, void* arg, void* stack_mem, size_t stack_sz, int prio, int cpuid);
Result __real_threadClose(Thread* t);
void __appExit(void);
void NX_NORETURN __nx_exit(Result rc, LoaderReturnFn retaddr);
}

namespace gpu {
__attribute__((weak)) void ShutdownForExit();  // deko3d_backend.cpp; absent in the headless build
__attribute__((weak)) bool ParkRenderThread();  // src/d3d/render_thread.cpp
__attribute__((weak)) bool StopShaderWorker();  // switch/deko3d/shader_cache.cpp: idle, taking no more compiles
}
namespace audio {
void StopOutput();  // switch_audio.cpp
}

namespace {

// the threads libnx made for this program, not yet closed
constexpr int kMaxThreads = 512;
Thread* g_threads[kMaxThreads];
int g_count = 0;
Mutex g_threads_lock = 0;

void Out(const char* fmt, ...) {
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    int n = std::vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    size_t len = n < int(sizeof(line)) ? size_t(n) : sizeof(line) - 1;
    write(STDOUT_FILENO, line, len);
    svcOutputDebugString(line, len);
}

std::atomic<bool> g_done{false};
Thread g_watchdog;

void Watchdog(void*) {
    for (int i = 0; i < 300 && !g_done; i++) svcSleepThread(10'000'000);
    if (!g_done) {
        Out("exit: no clean return within 3 s, ending the process\n");
        svcExitProcess();
    }
}

// heap pages the next program could not alias (memory.cpp's MapRun): any of the heap region not plain heap,
// read-write, without attributes or references, as the services leave it before they close
void ReportLockedHeap() {
    u64 at = 0, size = 0;
    if (R_FAILED(svcGetInfo(&at, InfoType_HeapRegionAddress, CUR_PROCESS_HANDLE, 0)) ||
        R_FAILED(svcGetInfo(&size, InfoType_HeapRegionSize, CUR_PROCESS_HANDLE, 0)))
        return;
    int shown = 0;
    for (u64 end = at + size; at < end && shown < 24;) {
        MemoryInfo mi{};
        u32 pi = 0;
        if (R_FAILED(svcQueryMemory(&mi, &pi, at)) || !mi.size) break;
        bool plain = mi.type == MemType_Unmapped ||
                     (mi.type == MemType_Heap && !mi.attr && mi.perm == Perm_Rw && !mi.ipc_refcount && !mi.device_refcount);
        if (!plain) {
            Out("exit: heap %llX+%llX type %X attr %X perm %X ipc %u device %u\n", (unsigned long long)mi.addr,
                (unsigned long long)mi.size, mi.type, mi.attr, mi.perm, mi.ipc_refcount, mi.device_refcount);
            shown++;
        }
        at = mi.addr + mi.size;
    }
    if (!shown) Out("exit: the heap is all plain\n");
}

}  // namespace

extern "C" {

Result __wrap_threadCreate(Thread* t, ThreadFunc entry, void* arg, void* stack_mem, size_t stack_sz, int prio, int cpuid) {
    Result rc = __real_threadCreate(t, entry, arg, stack_mem, stack_sz, prio, cpuid);
    if (R_SUCCEEDED(rc)) {
        mutexLock(&g_threads_lock);
        if (g_count < kMaxThreads) g_threads[g_count++] = t;
        mutexUnlock(&g_threads_lock);
    }
    return rc;
}

Result __wrap_threadClose(Thread* t) {
    Result rc = __real_threadClose(t);
    if (R_SUCCEEDED(rc)) {
        mutexLock(&g_threads_lock);
        for (int i = 0; i < g_count; i++)
            if (g_threads[i] == t) {
                g_threads[i] = g_threads[--g_count];
                break;
            }
        mutexUnlock(&g_threads_lock);
    }
    return rc;
}

}  // extern "C"

namespace app {

// another thread's request for CleanExit, which the main thread's loop takes up (main.cpp)
std::atomic<bool> g_exit_requested{false};

void NX_NORETURN CleanExit();

// from any thread: the main thread (the loader's, which the thread list does not hold, so CleanExit cannot pause it)
// runs CleanExit within its next 50 ms; another caller waits to be paused with the others
void NX_NORETURN RequestCleanExit() {
    if (threadGetCurHandle() == envGetMainThreadHandle()) CleanExit();
    g_exit_requested.store(true, std::memory_order_release);
    for (;;) svcSleepThread(1'000'000'000);
}

bool CleanExitRequested() { return g_exit_requested.load(std::memory_order_acquire); }

// on the main thread (the one the loader entered): never returns. Called on another thread it would leave the main
// thread running in the program the loader unmaps next (an instruction abort in hbloader): those use RequestCleanExit
void NX_NORETURN CleanExit() {
    LoaderReturnFn back = envGetExitFuncPtr();
    // SetThreadActivity, UnmapMemory, CloseHandle: the loader must allow them (any other SVC ends the process)
    if (!back || envIsNso() || !envIsSyscallHinted(0x32) || !envIsSyscallHinted(0x05)) {
        LOGW("exit: no return to a loader here, ending the process");
        logx::Flush();
        svcExitProcess();
    }
    LOGI("exit: returning to the homebrew menu");
    logx::Flush();

    // the watchdog first: every step after may hang (a renderer that stops signalling, a service close)
    if (R_SUCCEEDED(__real_threadCreate(&g_watchdog, Watchdog, nullptr, nullptr, 0x4000, 0x2B, -2)))
        threadStart(&g_watchdog);

    // the audio thread ends on its own, while the guest threads (its mixer's callers) still run
    audio::StopOutput();

    // the render thread stops between batches: paused inside deko3d, it would hold the locks the device's
    // destruction takes
    if (gpu::ParkRenderThread && !gpu::ParkRenderThread()) Out("exit: the render thread did not stop between batches\n");
    // the shader worker between compiles: paused in one, it could hold the heap's lock or a file on the card
    if (gpu::StopShaderWorker && !gpu::StopShaderWorker()) Out("exit: the shader worker did not finish its compile\n");

    // every other thread paused, then given a moment to leave the cores it runs on
    Thread* self = threadGetSelf();
    mutexLock(&g_threads_lock);
    int paused = 0;
    for (int i = 0; i < g_count; i++) {
        Thread* t = g_threads[i];
        if (t == self || t == &g_watchdog) continue;
        Result rc = svcSetThreadActivity(t->handle, ThreadActivity_Paused);
        if (R_SUCCEEDED(rc)) paused++;
        else Out("exit: thread %d not paused (%X)\n", i, rc);
    }
    const int threads = g_count;
    mutexUnlock(&g_threads_lock);
    svcSleepThread(20'000'000);
    Out("exit: %d of %d threads paused\n", paused, threads);

    // the GPU: idle, then the device closed (and with it every GPU mapping of heap pages)
    if (gpu::ShutdownForExit) gpu::ShutdownForExit();

    // the guest space's aliases of heap pages
    bool mem_ok = mem::Shutdown();

    // the threads' stack mirrors (svcMapMemory of heap pages) and handles; the threads stay paused
    int unmapped = 0;
    for (int i = 0; i < g_count; i++) {
        Thread* t = g_threads[i];
        if (t == self || t == &g_watchdog || !t->stack_mirror) continue;
        MemoryInfo mi{};
        u32 pi = 0;
        if (R_SUCCEEDED(svcQueryMemory(&mi, &pi, u64(t->stack_mirror))) && mi.addr == u64(t->stack_mirror) &&
            mi.type == MemType_MappedMemory &&
            R_SUCCEEDED(svcUnmapMemory(t->stack_mirror, t->stack_mem, mi.size)))
            unmapped++;
        svcCloseHandle(t->handle);
    }
    g_count = 0;

    // how many threads the paused ones leave the next programs
    s64 used = 0, limit = 0;
    Handle rl = INVALID_HANDLE;
    u64 rlh = 0;
    if (envIsSyscallHinted(0x30) && envIsSyscallHinted(0x31) &&
        R_SUCCEEDED(svcGetInfo(&rlh, InfoType_ResourceLimit, INVALID_HANDLE, 0)) && (rl = Handle(rlh))) {
        svcGetResourceLimitCurrentValue(&used, rl, LimitableResource_Threads);
        svcGetResourceLimitLimitValue(&limit, rl, LimitableResource_Threads);
        svcCloseHandle(rl);
    }
    Out("exit: guest space %s, %d stacks unmapped, threads %lld of %lld in use\n", mem_ok ? "unmapped" : "NOT unmapped",
        unmapped, (long long)used, (long long)limit);

    // the next program: sphaira (its nxlink server), unless another is given
    const char* next = std::getenv("CT_NEXT_NRO");
    if (!next) next = "sdmc:/switch/sphaira/sphaira.nro";
    struct stat st {};
    if (envHasNextLoad() && stat(next, &st) == 0) {
        // CT_NEXT_ARGV: its whole command line (relaunch.cpp), else the path alone
        const char* argv = std::getenv("CT_NEXT_ARGV");
        envSetNextLoad(next, argv ? argv : next);
        Out("exit: next %s\n", next);
    }
    if (!mem_ok) {
        Out("exit: guest space still mapped, ending the process\n");
        svcExitProcess();
    }

    ReportLockedHeap();
    Out("exit: back to the loader\n");
    __appExit();  // userAppExit (sockets), then the services; still watched
    g_done = true;
    threadWaitForExit(&g_watchdog);
    __real_threadClose(&g_watchdog);
    __nx_exit(0, back);
}

}  // namespace app
