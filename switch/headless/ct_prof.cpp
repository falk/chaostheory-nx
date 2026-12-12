// CT_PROF=1 (or sdmc:/switch/chaostheory/prof_on holding 1): a sampling profiler of the game thread on the console.
// A thread of its own (core 0) pauses the guest thread about every millisecond (svcSetThreadActivity), reads its
// registers (svcGetThreadContext3) and the return addresses of a few frames (the x29 chain, while the thread is still
// paused), lets it run again and counts the sample against the function holding each address. CT_PROF=2 samples
// every guest thread; CT_PROF_HZ sets the rate (default 1000).
// CT_PROF_STACK_FRAMES=128 walks deeper stacks for recursion/depth investigation
// under Ryubing or on hardware (default 12, maximum 256). Depths are sampled,
// not exact call counts; capped walks are reported rather than called complete.
//
// Frames: the D3D device's swap count marks the end of each frame. Per frame the profiler takes the wall time and the
// game thread's CPU time (svcGetInfo ThreadTickCount); every 10 s their percentiles go to the log with each guest
// thread's share of the CPU. A frame longer than CT_PROF_SLOW ms (default 18) logs its own top functions.
//
// Function names come from sdmc:/switch/chaostheory/chaostheory.sym (switch/tools/prof_sym.py, made from chaostheory.elf of the same
// build); without it, or for another build, the counts are by raw text offset. Every 10 s the top functions of the
// last 10 s by self and by inclusive samples go to the log. Whole-run raw PC histograms are exported every
// CT_PROF_DUMP_SECONDS (default 60, minimum 10): dumping thousands of PCs every 10 s creates large sampling gaps.
// switch/tools/prof_report.py names the offsets offline using the matching ELF; no SD writes.
#include <switch.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/log.h"
#include "image_symbols.h"
#include "kernel/kernel.h"
#include "xdk/hle.h"
#include "xdk/layout.h"
#include "profile_chains.h"

extern "C" void ct_prof_anchor() {}
extern "C" int __system_argc;
extern "C" char** __system_argv;

namespace {

constexpr int kFrames = 256;  // storage bound, not the default work per sample
int g_stack_frames = 12;
bool g_callchains = false;
constexpr uint32_t kSwapCount = SYM(D3D_Device) + XDK_CDevice_SwapCount;
constexpr uint32_t kNone = 0xFFFFFFFFu;

struct Sym {
    uint32_t start;
    const char* name;
};

std::vector<Sym> g_syms;
std::vector<char> g_names;
uint64_t g_text = 0, g_text_size = 0;

uint32_t Off(uint64_t pc) { return pc >= g_text && pc < g_text + g_text_size ? uint32_t(pc - g_text) : kNone; }

// chaostheory.sym: "BSYM", count, the anchor's offset, then count (start, name offset) pairs and the names; the copy in
// the NRO's romfs (build.sh puts it there) always matches the build, the SD card's is the fallback
void LoadSyms() {
    FILE* f = nullptr;
    if (R_SUCCEEDED(romfsInit())) f = std::fopen("romfs:/chaostheory.sym", "rb");
    if (!f) f = std::fopen("sdmc:/switch/chaostheory/chaostheory.sym", "rb");
    if (!f) {
        LOGW("prof: no chaostheory.sym, counting by text offset");
        return;
    }
    uint32_t hdr[3] = {};
    std::vector<uint32_t> pairs;
    bool ok = std::fread(hdr, 4, 3, f) == 3 && hdr[0] == 0x4D595342u;
    uint32_t anchor = Off(reinterpret_cast<uint64_t>(&ct_prof_anchor));
    if (ok && hdr[2] != anchor) {
        LOGW("prof: chaostheory.sym is of another build (anchor %X, this build %X)", hdr[2], anchor);
        ok = false;
    }
    if (ok) {
        pairs.resize(size_t(hdr[1]) * 2);
        ok = std::fread(pairs.data(), 4, pairs.size(), f) == pairs.size();
    }
    if (ok) {
        long here = std::ftell(f);
        std::fseek(f, 0, SEEK_END);
        long end = std::ftell(f);
        std::fseek(f, here, SEEK_SET);
        g_names.resize(size_t(end - here) + 1);
        ok = std::fread(g_names.data(), 1, size_t(end - here), f) == size_t(end - here);
    }
    std::fclose(f);
    if (!ok) {
        LOGW("prof: chaostheory.sym unreadable, counting by text offset");
        return;
    }
    g_syms.reserve(hdr[1]);
    for (uint32_t i = 0; i < hdr[1]; i++) g_syms.push_back({pairs[i * 2], g_names.data() + pairs[i * 2 + 1]});
    LOGI("prof: %zu symbols", g_syms.size());
}

// the function holding a text offset: its start (the key the counts use)
uint32_t FuncOf(uint32_t off) {
    if (off == kNone) return off;
    if (g_syms.empty()) return off & ~3u;
    auto it = std::upper_bound(g_syms.begin(), g_syms.end(), off, [](uint32_t o, const Sym& s) { return o < s.start; });
    return it == g_syms.begin() ? kNone : (it - 1)->start;
}

const char* NameOf(uint32_t start) {
    if (start == kNone) return "(outside the module: svc stubs, other)";
    auto it = std::lower_bound(g_syms.begin(), g_syms.end(), start, [](const Sym& s, uint32_t o) { return s.start < o; });
    return it != g_syms.end() && it->start == start ? it->name : "?";
}

using Map = std::unordered_map<uint32_t, uint32_t>;

struct Counts {
    uint64_t samples = 0;
    Map self, incl, pcs;
    void Clear() {
        samples = 0;
        self.clear();
        incl.clear();
        pcs.clear();
    }
};

struct Target {
    uint32_t id;
    Handle handle;
    uint64_t stack_lo = 0, stack_hi = 0;
    Counts total, window, frame;  // the whole run, the last 10 s, the current frame (game thread)
    ct::profile::Chains chains{};
    uint64_t chains_start_sample = 0;
    uint64_t depth_samples = 0, depth_sum = 0, depth_capped = 0, max_stack_bytes = 0;
    uint32_t max_depth = 0;
    uint64_t attempts = 0, pause_failures = 0, context_failures = 0, resume_failures = 0;
    uint64_t pauses = 0, pause_ticks = 0, max_pause_ticks = 0;
};

void StackOf(Target& t, uint64_t sp) {
    if (sp >= t.stack_lo && sp < t.stack_hi) return;
    MemoryInfo mi{};
    u32 pi = 0;
    if (R_SUCCEEDED(svcQueryMemory(&mi, &pi, sp))) {
        t.stack_lo = mi.addr;
        t.stack_hi = mi.addr + mi.size;
    }
}

void Count(Counts& c, uint32_t pc, uint32_t self, const uint32_t* funcs, int n) {
    c.samples++;
    c.pcs[pc == kNone ? pc : pc & ~3u]++;
    c.self[self]++;
    for (int i = 0; i < n; i++) c.incl[funcs[i]]++;
}

// one sample of a thread: registers and return addresses while it is paused, counted after it runs again
bool Sample(Target& t, bool per_frame) {
    ++t.attempts;
    const uint64_t pause_start = armGetSystemTick();
    if (R_FAILED(svcSetThreadActivity(t.handle, ThreadActivity_Paused))) { ++t.pause_failures; return false; }
    ThreadContext ctx;
    Result rc = svcGetThreadContext3(&ctx, t.handle);
    uint64_t addrs[kFrames + 2];
    int n = 0;
    if (R_SUCCEEDED(rc)) {
        addrs[n++] = ctx.pc.x;
        addrs[n++] = ctx.lr;  // a leaf function keeps its return address in x30
        uint64_t fp = ctx.fp;
        uint64_t lo = t.stack_lo, hi = t.stack_hi;
        if (!(ctx.sp >= lo && ctx.sp < hi)) lo = hi = 0;  // the bounds are looked up again below, after the resume
        int walked = 0;
        for (; walked < g_stack_frames && fp >= lo && fp + 16 <= hi && (fp & 7) == 0; walked++) {
            const uint64_t* rec = reinterpret_cast<const uint64_t*>(fp);
            addrs[n++] = rec[1];
            if (rec[0] <= fp) {
                ++walked;
                fp = 0;
                break;
            }
            fp = rec[0];
        }
        if (lo && hi) {
            ++t.depth_samples;
            t.depth_sum += uint32_t(walked);
            t.max_depth = std::max(t.max_depth, uint32_t(walked));
            if (walked == g_stack_frames && fp >= lo && fp + 16 <= hi && (fp & 7) == 0) ++t.depth_capped;
            t.max_stack_bytes = std::max(t.max_stack_bytes, hi - ctx.sp);
        }
    }
    const Result resumed = svcSetThreadActivity(t.handle, ThreadActivity_Runnable);
    const uint64_t pause_ticks = armGetSystemTick() - pause_start;
    ++t.pauses;
    t.pause_ticks += pause_ticks;
    t.max_pause_ticks = std::max(t.max_pause_ticks, pause_ticks);
    if (R_FAILED(resumed)) ++t.resume_failures;
    if (R_FAILED(rc)) { ++t.context_failures; return false; }
    if (R_FAILED(resumed)) return false;
    StackOf(t, ctx.sp);
    uint32_t pc = Off(addrs[0]);
    uint32_t self = FuncOf(pc);
    // inclusive: each function once per sample (a return address points after its call: one instruction back)
    uint32_t funcs[kFrames + 2];
    uint32_t ordered[kFrames + 2];
    int nf = 0;
    for (int i = 0; i < n; i++) {
        uint32_t f = i == 0 ? self : FuncOf(Off(addrs[i] - 4));
        ordered[i] = f;  // retain unknown frames as gaps, rather than joining across them
        if (f == kNone && i) continue;
        if (std::find(funcs, funcs + nf, f) != funcs + nf) continue;
        funcs[nf++] = f;
    }
    if (g_callchains) t.chains.Add(ordered, size_t(n));
    Count(t.total, pc, self, funcs, nf);
    Count(t.window, pc, self, funcs, nf);
    if (per_frame) Count(t.frame, pc, self, funcs, nf);
    return true;
}

void Top(const char* what, const Map& m, uint64_t total, int count) {
    std::vector<std::pair<uint32_t, uint32_t>> v(m.begin(), m.end());
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.second > b.second; });
    for (int i = 0; i < count && i < int(v.size()); i++)
        LOGI("prof:   %s %5.1f%%  +%06X %s", what, 100.0 * v[i].second / double(total), v[i].first, NameOf(v[i].first));
}

// Stream cumulative histograms in bounded lines. Keep profiling off the SD card;
// prof_report.py resolves raw offsets using the matching ELF on the host.
void WriteTable(std::vector<Target>& targets) {
    for (Target& t : targets) {
        if (!t.total.samples) continue;
        if (t.depth_samples)
            LOGI("prof: thread %X sampled frame-chain depth avg %.1f max %u, capped %llu/%llu at %d frames, "
                 "native stack high-water %llu bytes", t.id, double(t.depth_sum) / double(t.depth_samples),
                 t.max_depth, (unsigned long long)t.depth_capped, (unsigned long long)t.depth_samples,
                 g_stack_frames, (unsigned long long)t.max_stack_bytes);
        LOGI("profdata: T %X %llu", t.id, (unsigned long long)t.total.samples);
        auto stream = [](char kind, const Map& values) {
            char line[512];
            size_t used = 0;
            for (auto& [address, count] : values) {
                used += size_t(std::snprintf(line + used, sizeof(line) - used, "%c %X %u ", kind, address, count));
                if (used > sizeof(line) - 40) {
                    LOGI("profdata: %s", line);
                    used = 0;
                }
            }
            if (used) LOGI("profdata: %s", line);
        };
        stream('S', t.total.self);
        stream('I', t.total.incl);
        stream('P', t.total.pcs);
        if (g_callchains) {
            LOGI("profchains: begin thread=%X start=%llu end=%llu accepted=%llu dropped=%llu paths=%zu",
                 t.id, (unsigned long long)t.chains_start_sample, (unsigned long long)t.total.samples,
                 (unsigned long long)t.chains.accepted,
                 (unsigned long long)t.chains.dropped, t.chains.paths.size());
            unsigned path_id = 0;
            for (const auto& [path, samples] : t.chains.paths) {
                std::string key;
                for (uint32_t address : path) {
                    char word[16];
                    std::snprintf(word, sizeof(word), "%s%X", key.empty() ? "" : ",", address);
                    key += word;
                }
                if (key.size() <= 384) {
                    LOGI("profchains: C %s %llu", key.c_str(), (unsigned long long)samples);
                } else {
                    // OutputDebugString transports may truncate at 1 KiB even
                    // though our logger accepts more. Fragment deep paths.
                    LOGI("profchains: B id=%u samples=%llu nodes=%zu", path_id,
                         (unsigned long long)samples, path.size());
                    for (size_t first = 0; first < path.size(); first += 40) {
                        std::string part;
                        for (size_t i = first; i < std::min(first + 40, path.size()); ++i) {
                            char word[16];
                            std::snprintf(word, sizeof(word), "%s%X", part.empty() ? "" : ",", path[i]);
                            part += word;
                        }
                        LOGI("profchains: F id=%u at=%zu path=%s", path_id, first, part.c_str());
                    }
                    LOGI("profchains: Z id=%u", path_id++);
                }
            }
            LOGI("profchains: end thread=%X", t.id);
            t.chains.Clear(); // loading paths cannot consume the gameplay interval's capacity
            t.chains_start_sample = t.total.samples;
        }
    }
}

struct CpuMark {
    uint64_t wall = 0, ticks = 0;
    bool valid = false;
};

CpuMark MeasureCpu(Handle h) {
    u64 v = 0;
    const uint64_t before = armGetSystemTick();
    const bool valid = R_SUCCEEDED(svcGetInfo(&v, InfoType_ThreadTickCount, h, UINT64_MAX));
    const uint64_t after = armGetSystemTick();
    return {before + (after - before) / 2, v, valid};
}

float Pct(std::vector<float>& v, double p) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, size_t(p * double(v.size())))];
}

struct Frames {
    uint32_t last_swap = 0;
    uint64_t last_tick = 0, last_cpu = 0;
    bool last_cpu_valid = false;
    uint64_t observed_frames = 0, merged_segments = 0, merged_frames = 0, invalid_intervals = 0;
    std::vector<float> wall, cpu;
    int slow_logged = 0;
};

char g_mode = 0;  // '1' the game thread, '2' every guest thread; set before the thread starts

void Run(void*) {
    svcSleepThread(3'000'000'000ll);  // the log and the guest threads come up in main
    const char* chains_env = std::getenv("CT_PROF_CALLCHAINS");
    g_callchains = chains_env && chains_env[0] == '1';
    const char* mode = &g_mode;
    const bool all = *mode == '2';
    const char* hz_env = std::getenv("CT_PROF_HZ");
    const int hz = hz_env ? std::max(50, std::min(4000, std::atoi(hz_env))) : 1000;
    const char* stack_env = std::getenv("CT_PROF_STACK_FRAMES");
    if (stack_env) g_stack_frames = std::max(1, std::min(kFrames, std::atoi(stack_env)));
    const char* slow_env = std::getenv("CT_PROF_SLOW");
    const float slow_ms = slow_env ? float(std::atof(slow_env)) : 18.0f;
    const char* dump_env = std::getenv("CT_PROF_DUMP_SECONDS");
    const int dump_seconds = dump_env ? std::max(10, std::min(600, std::atoi(dump_env))) : 60;
    MemoryInfo mi{};
    u32 pi = 0;
    svcQueryMemory(&mi, &pi, reinterpret_cast<uint64_t>(&ct_prof_anchor));
    g_text = mi.addr;
    g_text_size = mi.size;
    LoadSyms();
    if (g_callchains)
        LOGI("prof: sampled symbol chains enabled, 16384 paths per thread; adjacent symbols collapsed; counts are samples, not calls");
    LOGI("prof: sampling %s at %d Hz, frames over %.0f ms logged, text %lX size %lX", all ? "every guest thread" : "the game thread",
         hz, slow_ms, g_text, g_text_size);
    std::vector<Target> targets;
    struct CpuThread { Handle handle; CpuMark last; };
    std::unordered_map<uint32_t, CpuThread> cpu_of;
    Frames fr;
    const uint64_t freq = armGetSystemTickFreq();
    uint64_t start = armGetSystemTick(), last_dump = start, last_table = start, last_scan = 0;
    for (;;) {
        uint64_t now = armGetSystemTick();
        if (now - last_scan > freq) {  // threads come and go: look again each second
            last_scan = now;
            for (auto& t : kernel::Threads()) {
                if (!t->host_thread || !t->ctx) continue;
                if (!cpu_of.count(t->id)) cpu_of[t->id] = {Handle(t->host_thread), MeasureCpu(Handle(t->host_thread))};
                if (!all && t->id != 0x14) continue;
                bool known = std::any_of(targets.begin(), targets.end(), [&](Target& x) { return x.id == t->id; });
                if (!known) targets.push_back({t->id, Handle(t->host_thread)});
            }
        }
        Target* game = nullptr;
        for (Target& t : targets) {
            Sample(t, t.id == 0x14);
            if (t.id == 0x14) game = &t;
        }
        // the frame ends when the device's swap count moves (the Swap on the game thread)
        if (game && kernel::g_base) {
            uint32_t swap = kernel::R32(kSwapCount);
            if (swap != fr.last_swap) {
                const CpuMark cpu = MeasureCpu(game->handle);
                if (fr.last_tick) {
                    const uint32_t span = swap - fr.last_swap;
                    fr.observed_frames += span;
                    const bool valid = cpu.valid && fr.last_cpu_valid && cpu.wall > fr.last_tick && cpu.ticks >= fr.last_cpu;
                    const float wall = valid ? float(double(cpu.wall - fr.last_tick) * 1000.0 / double(freq)) : 0;
                    const float busy = valid ? float(double(cpu.ticks - fr.last_cpu) * 1000.0 / double(freq)) : 0;
                    // A logging/scheduling gap can span many actual frames.
                    // Its aggregate duration is not an individual frame tail.
                    if (span != 1) { ++fr.merged_segments; fr.merged_frames += span; }
                    else if (!valid) ++fr.invalid_intervals;
                    else { fr.wall.push_back(wall); fr.cpu.push_back(busy); }
                    if (span == 1 && valid && (wall > slow_ms || busy > slow_ms) && fr.slow_logged < 8 && game->frame.samples) {
                        fr.slow_logged++;
                        LOGI("prof: slow frame %u: %.1f ms, game thread CPU %.1f ms, %llu samples", swap, wall, busy,
                             (unsigned long long)game->frame.samples);
                        Top("frame incl", game->frame.incl, game->frame.samples, 10);
                        Top("frame self", game->frame.self, game->frame.samples, 6);
                    }
                }
                game->frame.Clear();
                fr.last_swap = swap;
                fr.last_tick = cpu.wall;
                fr.last_cpu = cpu.ticks;
                fr.last_cpu_valid = cpu.valid;
            }
        }
        if (now - last_dump > 10 * freq) {
            double secs = double(now - last_dump) / double(freq);
            LOGI("prof: %.0f s, %zu frames: wall ms p50 %.2f p90 %.2f p99 %.2f max %.2f | game thread CPU ms p50 %.2f p90 %.2f "
                 "p99 %.2f max %.2f",
                 double(now - start) / double(freq), fr.wall.size(), Pct(fr.wall, 0.5), Pct(fr.wall, 0.9), Pct(fr.wall, 0.99),
                 Pct(fr.wall, 1.0), Pct(fr.cpu, 0.5), Pct(fr.cpu, 0.9), Pct(fr.cpu, 0.99), Pct(fr.cpu, 1.0));
            LOGI("prof: frame coverage: %zu single-swap intervals, %llu observed swaps; %llu merged segments (%llu swaps) "
                 "excluded from percentiles, %llu invalid CPU intervals", fr.wall.size(), (unsigned long long)fr.observed_frames,
                 (unsigned long long)fr.merged_segments, (unsigned long long)fr.merged_frames, (unsigned long long)fr.invalid_intervals);
            std::string shares;
            for (auto& [id, hc] : cpu_of) {
                const CpuMark mark = MeasureCpu(hc.handle);
                const CpuMark last = hc.last;
                hc.last = mark;
                if (!mark.valid || !last.valid || mark.ticks < last.ticks || mark.wall <= last.wall) continue;
                char buf[32];
                std::snprintf(buf, sizeof buf, " %X %.1f%%", id, 100.0 * double(mark.ticks - last.ticks) / double(mark.wall - last.wall));
                shares += buf;
            }
            LOGI("prof: CPU per guest thread:%s", shares.c_str());
            fr.wall.clear();
            fr.cpu.clear();
            fr.slow_logged = 0;
            fr.observed_frames = fr.merged_segments = fr.merged_frames = fr.invalid_intervals = 0;
            for (Target& t : targets) {
                if (!t.window.samples) continue;
                LOGI("prof: thread %X, last %.0f s: %llu samples", t.id, secs,
                     (unsigned long long)t.window.samples);
                LOGI("prof: quality thread %X: %.1f effective Hz; cumulative attempts %llu, failures pause/context/resume %llu/%llu/%llu; "
                     "suspend transaction mean %.1f us max %.1f us", t.id, double(t.window.samples) / secs,
                     (unsigned long long)t.attempts, (unsigned long long)t.pause_failures,
                     (unsigned long long)t.context_failures, (unsigned long long)t.resume_failures,
                     t.pauses ? 1e6 * double(t.pause_ticks) / double(freq) / double(t.pauses) : 0.0,
                     1e6 * double(t.max_pause_ticks) / double(freq));
                Top("self", t.window.self, t.window.samples, 25);
                Top("incl", t.window.incl, t.window.samples, 25);
                t.window.Clear();
            }
            if (now - last_table >= uint64_t(dump_seconds) * freq) {
                WriteTable(targets);
                last_table = now;
            }
            // Use report-start to report-start, including the previous dump's
            // time. Excluding it inflated effective sample rates/window shares.
            last_dump = now;
        }
        svcSleepThread(1'000'000'000ll / hz);
    }
}

// CT_PROF=<mode> among the NAME=value arguments (argv is built before the constructors run) or in env.txt, else the file
// sdmc:/switch/chaostheory/prof_on holding the mode; no thread at all otherwise
char ProfMode() {
#if !defined(CT_PROF_BUILD) || defined(CT_ROI_BUILD)
    return 0;
#else
    for (int i = 1; i < __system_argc; i++)
        if (__system_argv[i] && std::strncmp(__system_argv[i], "CT_PROF=", 8) == 0) return __system_argv[i][8];
    char m = 0;
    // env.txt's lines too, as main reads them (switch/headless/main.cpp) only after the constructors
    if (FILE* f = std::fopen("sdmc:/switch/chaostheory/env.txt", "r")) {
        char line[256];
        while (std::fgets(line, sizeof(line), f))
            if (std::strncmp(line, "CT_PROF=", 8) == 0) m = line[8];
        std::fclose(f);
        if (m) return m;
    }
    if (FILE* f = std::fopen("sdmc:/switch/chaostheory/prof_on", "r")) {
        m = char(std::fgetc(f));
        std::fclose(f);
    }
    return m;
#endif
}

struct Starter {
    Starter() {
        g_mode = ProfMode();
        if (g_mode != '1' && g_mode != '2') return;
        if (!envIsSyscallHinted(0x32) || !envIsSyscallHinted(0x33)) {
            g_mode = 0;  // logged once the log is up
            return;
        }
        // the profiler runs until the process exits: core 0, above the guest threads so the samples come on time;
        // it sleeps between them
        static Thread thread;
        if (R_SUCCEEDED(threadCreate(&thread, Run, nullptr, nullptr, 0x10000, 0x21, 0))) threadStart(&thread);
    }
} g_starter;

}  // namespace
