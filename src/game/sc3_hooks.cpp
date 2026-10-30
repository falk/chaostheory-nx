// Hooks for sc3.xbe (single player and co-op), built into sc3.nro only (build.sh -i sc3 defines CT_IMAGE_SC3)
//
// sc3.xbe's other native replacements are in bink.cpp (the Bink library) and hot_*.cpp; the mission streamers' and the
// sound banks' fixes are file redirects in hooks.cpp, which both images share.
// Replace a recompiled function with X86_FUNC(sub_XXXXXXXX) { ... }, reach the original through
// __imp__sub_XXXXXXXX(ctx, base) (declared with X86_EXTERN_FUNC); the recompiler must know it (native_sources), so a
// new one needs the code generated again.
//
// The sound pump: while the game thread is held up in one frame (a level's last loading, the mission start autosave
// with its thumbnail and the save's serialising, deflating and writing), sub_0025A11E starts a thread that keeps the
// sound engine going (streams fed, fades run) until sub_0025A148 clears the flag it polls:
//   sub_0025A0EF  stdcall (owner), ret 4: while (owner->+0xD4) sub_003BEE4C(); CloseHandle(owner->+0xD0)
// sub_003BEE4C is the sound engine's update, which otherwise runs once a frame; it starts by taking the engine's mutex
// (sub_003C45F6: WaitForSingleObject on the handle at 0x62E848). The loop never waits otherwise: at the Xbox's normal
// priority it takes every time slice the game thread leaves, and here, where every guest thread shares the guest core
// (XBE_PIN=guest) at the priority Horizon time slices, it took a third of that core from the game thread through a
// console autosave (1.4 s of 3.9 s) and two thirds while the game thread waited for the renderer, thousands of
// updates a second, mostly locking. So the pump thread's updates are spaced: before it takes the engine's mutex (not
// holding it), it sleeps until 2 ms (still several updates a game frame) have passed since its last update began.
#ifdef CT_IMAGE_SC3
#include <chrono>
#include <thread>

#include "core/log.h"
#include "cpu/x86_ops.h"
#include "kernel/kernel.h"

using namespace kernel;

namespace {

constexpr uint32_t kPumpThread = 0x25A0EF;   // the pump thread's start routine
constexpr uint32_t kEngineMutex = 0x62E848;  // the sound engine's mutex handle

constexpr int kPumpMs = 2;  // the least time from one update's start to the next

using Clock = std::chrono::steady_clock;

void BeforeWait(Thread* self, uint32_t handle, Object& o) {
    if (!self || self->start_routine != kPumpThread || handle != R32(kEngineMutex)) return;
    if (o.type != ObjType::Mutant || o.owner.load(std::memory_order_relaxed) == self->ethread) return;  // held: no wait
    thread_local Clock::time_point last;
    thread_local uint32_t updates = 0, paced = 0;
    thread_local double slept = 0;
    const auto now = Clock::now(), due = last + std::chrono::milliseconds(kPumpMs);
    if (now < due) {
        std::this_thread::sleep_until(due);
        paced++;
        slept += std::chrono::duration<double, std::milli>(due - now).count();
    }
    last = Clock::now();
    if (++updates % 500 == 0)
        LOG_FIRST(32, "sound pump (thread %X): %u updates, %u spaced by %.0f ms of sleep", self->id, updates, paced, slept);
}

// set before main; the env (env.txt) is read at the first wait
const bool g_pump_hook = (g_before_wait = BeforeWait, true);

}  // namespace
#endif
