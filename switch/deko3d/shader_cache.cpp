#include "shader_cache.h"

#include <dirent.h>
#include <malloc.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <compiler_iface.h>

#include "common/perf_stats.h"
#include "core/log.h"
#include "gpu/shaders.h"

namespace gpu {

namespace {

constexpr uint32_t kCodeBlock = 4u << 20;

// the worker: core 0, beside the sound output (0x24, its mixer about a seventh of the core) and below it, and below
// the main thread (0x2C) too. 0x3B is the priority Horizon time slices, so the worker neither starves the runtime's
// threads there nor is starved by them. A compile's IR is on the heap; its stack is for the GLSL front end's recursion
constexpr int kWorkerCore = 0;
constexpr int kWorkerPriority = 0x3B;
constexpr size_t kWorkerStack = 1u << 20;

using Clock = std::chrono::steady_clock;
double MsSince(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

// CT_PERF_DIAG=1: the heap each compile holds, measured (mallinfo walks the allocator's bins)
bool HeapWanted() {
    static const bool on = [] {
        const char* e = std::getenv("CT_PERF_DIAG");
        return e && *e == '1';
    }();
    return on;
}

ShaderCache* g_active = nullptr;  // the one with a worker, for the clean exit

// DKSH: header, then the control section (control_sz bytes from the start), then the code (code_sz bytes)
struct DkshHeader {
    uint32_t magic, header_sz, control_sz, code_sz, programs_off, num_programs;
};

std::string PathOf(const std::string& dir, const char* prefix, uint64_t h, const char* ext) {
    char name[64];
    std::snprintf(name, sizeof(name), "/%s%016llx%s", prefix, (unsigned long long)h, ext);
    return dir + name;
}

#ifndef CT_UAM_ID
#define CT_UAM_ID "unknown"  // switch/build.sh names the compiler
#endif

bool ReadFile(const std::string& path, std::vector<uint8_t>& out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::setvbuf(f, nullptr, _IONBF, 0);  // one fs request for the file, not one per 1 KB buffer
    std::fseek(f, 0, SEEK_END);
    long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    out.resize(n > 0 ? size_t(n) : 0);
    bool ok = n > 0 && std::fread(out.data(), 1, out.size(), f) == out.size();
    std::fclose(f);
    return ok;
}

void WriteFile(const std::string& path, const void* p, size_t n) {
    std::string tmp = path + ".tmp";
    if (FILE* f = std::fopen(tmp.c_str(), "wb")) {
        bool ok = std::fwrite(p, 1, n, f) == n;
        std::fclose(f);
        // Horizon does not rename onto an existing file: one there was rejected on load (cut short or stale)
        if (ok) {
            std::remove(path.c_str());
            ok = std::rename(tmp.c_str(), path.c_str()) == 0;
        }
        if (!ok) std::remove(tmp.c_str());
    }
}

// CT_SAFE_SCHED=1: every instruction of a loaded program waits for all six dependency barriers and stalls the most
// (15 cycles) before the next, with the operand reuse hints dropped, so the GPU's issue no longer depends on the
// scheduling data UAM computed. Maxwell code carries that data in every fourth 64-bit word, 21 bits for each of the
// next three instructions: stall [0:3], yield [4], write barrier [5:7], read barrier [8:10], wait mask [11:16],
// reuse [17:20] (nouveau's nv50_ir_emit_gm107.cpp, SchedDataCalculatorGM107). Ryujinx ignores these words, so a
// wrong one shows on the console alone. The barriers the compiler set stay. Slow; an A/B switch for rendering bugs
bool SafeSchedulingWanted() {
    static const bool on = [] {
        const char* e = std::getenv("CT_SAFE_SCHED");
        return e && *e == '1';
    }();
    return on;
}

// the program's instructions (after the 0x50 byte shader header at its entry point, up to its constant data or the
// code's end, stopped at the branch to self that ends a program) rewritten in place; the count rewritten
uint32_t SafeSchedule(std::vector<uint8_t>& dksh, const DkshHeader& h) {
    struct ProgramHeader {
        uint32_t type, entrypoint, num_gprs, constbuf1_off, constbuf1_sz, scratch_sz;
    } p;
    if (uint64_t(h.programs_off) + sizeof(p) > dksh.size()) return 0;
    std::memcpy(&p, dksh.data() + h.programs_off, sizeof(p));
    if (p.type == 5) return 0;  // compute: not laid out like this, and none is used
    uint64_t begin = uint64_t(h.control_sz) + p.entrypoint + 0x50;
    uint64_t end = uint64_t(h.control_sz) + (p.constbuf1_sz ? p.constbuf1_off : h.code_sz);
    if (begin % 32 || begin >= end || end > dksh.size()) return 0;
    uint32_t n = 0;
    for (uint64_t at = begin; at + 32 <= end; at += 32) {
        uint64_t w[4];
        std::memcpy(w, dksh.data() + at, sizeof(w));
        bool last = false;
        for (int i = 1; i < 4 && !last; i++) {
            last = w[i] == 0xe2400fffff07000full || w[i] == 0xe2400fffff87000full;
            if (last) break;
            const int shift = 21 * (i - 1);
            uint64_t ctrl = (w[0] >> shift) & 0x1fffff;
            ctrl = (ctrl & 0x7e0) | 0xf | (0x3full << 11);
            w[0] = (w[0] & ~(0x1fffffull << shift)) | (ctrl << shift);
            n++;
        }
        std::memcpy(dksh.data() + at, w, sizeof(w));
        if (last) break;
    }
    return n;
}

}  // namespace

bool CompileDksh(ShaderCache::Stage stage, const std::string& glsl, std::vector<uint8_t>& dksh, size_t* heap) {
    const size_t before = heap ? size_t(mallinfo().uordblks) : 0;
    DekoCompiler c(stage == ShaderCache::kVertex     ? pipeline_stage_vertex
                   : stage == ShaderCache::kGeometry ? pipeline_stage_geometry
                                                     : pipeline_stage_fragment);
    if (!c.CompileGlsl(glsl.c_str())) return false;
    void* data = nullptr;
    uint32_t size = 0;
    if (!c.OutputDkshToMemory(&data, &size)) return false;
    if (heap) {
        // the compiler's IR and code still held here, freed with it
        size_t now = size_t(mallinfo().uordblks);
        *heap = now > before ? now - before : 0;
    }
    dksh.assign(static_cast<uint8_t*>(data), static_cast<uint8_t*>(data) + size);
    std::free(data);
    return size >= sizeof(DkshHeader) && !std::memcmp(dksh.data(), "DKSH", 4);
}

// files of a directory, removed (the directory too when sub)
static void RemoveFiles(const std::string& dir, bool sub) {
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    std::vector<std::string> names;
    while (dirent* e = readdir(d))
        if (e->d_type != DT_DIR) names.push_back(e->d_name);
    closedir(d);
    for (const std::string& n : names) std::remove((dir + "/" + n).c_str());
    if (sub) rmdir(dir.c_str());
}

void ShaderCache::Init(DkDevice dev, const char* dir, uint32_t version) {
    dev_ = dev;
    // one folder per generator version, so the preload only reads shaders this build can ask for. Files are named by
    // the hash of their source, so the newest older folder stays as a fallback: a shader whose source the new
    // generator left alone moves over on first use (a file read, not a 60 to 600 ms compile), when the same compiler
    // made it. Older folders and the flat files of the first layout are removed.
    mkdir(dir, 0777);
    std::string own = "g" + std::to_string(version);
    std::vector<std::string> stale;
    uint32_t prev = 0;
    if (DIR* d = opendir(dir)) {
        while (dirent* e = readdir(d)) {
            std::string n = e->d_name;
            if (n == "." || n == ".." || n == own) continue;
            if (e->d_type == DT_DIR && n[0] == 'g') {
                stale.push_back(n);
                uint32_t v = uint32_t(std::strtoul(n.c_str() + 1, nullptr, 10));
                if (v < version) prev = std::max(prev, v);
            } else if (e->d_type != DT_DIR && (n.size() > 5 && (n.compare(n.size() - 5, 5, ".dksh") == 0 || n.compare(0, 5, "fail_") == 0))) {
                std::remove((std::string(dir) + "/" + n).c_str());
            }
        }
        closedir(d);
    }
    // the fallback holds what this compiler would make only if this compiler made it: each folder names its compiler
    // (the build's UAM revision and patch, CT_UAM_ID), and one made by another is emptied, the current one included.
    // A folder from before the names counts as this compiler's (the one it had then) and is named now.
    const std::string id = CT_UAM_ID;
    auto same_compiler = [&](const std::string& folder) {
        std::vector<uint8_t> b;
        if (!ReadFile(folder + "/compiler", b)) {
            WriteFile(folder + "/compiler", id.data(), id.size());
            return true;
        }
        return std::string(b.begin(), b.end()) == id;
    };
    const std::string keep = prev && same_compiler(std::string(dir) + "/g" + std::to_string(prev)) ? "g" + std::to_string(prev) : "";
    for (const std::string& n : stale)
        if (n != keep) RemoveFiles(std::string(dir) + "/" + n, true);
    prev_ = keep.empty() ? "" : std::string(dir) + "/" + keep;
    dir_ = std::string(dir) + "/" + own;
    mkdir(dir_.c_str(), 0777);
    if (!same_compiler(dir_)) {
        RemoveFiles(dir_, false);
        WriteFile(dir_ + "/compiler", id.data(), id.size());
    }
    Preload();
    // the stack from the heap (libnx maps it); a thread the clean exit finds and pauses as it does the others
    ::Result rc = threadCreate(&worker_, WorkerEntry, this, nullptr, kWorkerStack, kWorkerPriority, kWorkerCore);
    if (R_SUCCEEDED(rc)) rc = threadStart(&worker_);
    async_ = R_SUCCEEDED(rc);
    if (async_) g_active = this;
    if (async_) LOGI("deko3d: shader compiles on a worker (core %d, priority 0x%X); draws wait for none", kWorkerCore, kWorkerPriority);
    else LOGW("deko3d: no shader worker (%X): every compile blocks the render thread", rc);
}

// every DKSH an earlier run left, loaded now: a shader first used mid level then costs no file read (a cold read
// or compile there was a 30 to 176 ms hitch)
void ShaderCache::Preload() {
    DIR* d = opendir(dir_.c_str());
    if (!d) return;
    std::vector<uint8_t> dksh;
    uint32_t n = 0, bad = 0;
    while (dirent* e = readdir(d)) {
        const char* name = e->d_name;
        if (std::strlen(name) != 21 || std::strcmp(name + 16, ".dksh")) continue;
        char* end = nullptr;
        uint64_t h = std::strtoull(std::string(name, 16).c_str(), &end, 16);
        if (shaders_.count(h)) continue;
        auto sh = std::make_unique<DkShader>();
        if (ReadFile(dir_ + "/" + name, dksh) && Load(dksh, *sh)) {
            shaders_[h] = std::move(sh);
            n++;
        } else {
            bad++;
        }
    }
    closedir(d);
    loaded_ += n;
    LOGI("deko3d: %u cached shaders preloaded (%u unreadable)", n, bad);
}

bool ShaderCache::Load(const std::vector<uint8_t>& given, DkShader& out) {
    DkshHeader h;
    if (given.size() < sizeof(h)) return false;
    std::memcpy(&h, given.data(), sizeof(h));
    if (std::memcmp(&h.magic, "DKSH", 4) || h.control_sz + uint64_t(h.code_sz) > given.size()) return false;
    // CT_SAFE_SCHED=1 rewrites a copy: the file and the compile stay as UAM made them
    std::vector<uint8_t> safe;
    const std::vector<uint8_t>& dksh = SafeSchedulingWanted() ? (safe = given) : given;
    if (SafeSchedulingWanted()) {
        static uint32_t programs = 0, instructions = 0;
        instructions += SafeSchedule(safe, h);
        if (++programs == 1) LOGI("deko3d: safe scheduling on: every instruction waits for all barriers and stalls 15");
        if (programs % 64 == 0) LOGI("deko3d: safe scheduling: %u programs, %u instructions rewritten", programs, instructions);
    }
    uint32_t at = (used_ + DK_SHADER_CODE_ALIGNMENT - 1) & ~(DK_SHADER_CODE_ALIGNMENT - 1);
    if (blocks_.empty() || at + h.code_sz + DK_SHADER_CODE_UNUSABLE_SIZE > size_) {
        uint32_t bytes = std::max<uint32_t>(kCodeBlock, (h.code_sz + DK_SHADER_CODE_UNUSABLE_SIZE + 0xFFF) & ~0xFFFu);
        DkMemBlockMaker m;
        dkMemBlockMakerDefaults(&m, dev_, bytes);
        m.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code;
        DkMemBlock b = dkMemBlockCreate(&m);
        if (!b) return false;
        blocks_.push_back(b);
        size_ = bytes;
        at = 0;
    }
    DkMemBlock b = blocks_.back();
    std::memcpy(static_cast<uint8_t*>(dkMemBlockGetCpuAddr(b)) + at, dksh.data() + h.control_sz, h.code_sz);
    used_ = at + h.code_sz;
    DkShaderMaker sm;
    dkShaderMakerDefaults(&sm, b, at);
    sm.control = dksh.data();
    sm.programId = 0;
    dkShaderInitialize(&out, &sm);
    return dkShaderIsValid(&out);
}

const DkShader* ShaderCache::CompileHere(Stage stage, const std::string& glsl, uint64_t h) {
    auto t = perfstats::Enabled() ? Clock::now() : Clock::time_point{};
    auto sh = std::make_unique<DkShader>();
    std::vector<uint8_t> dksh;
    size_t heap = 0;
    bool ok = false;
    if (CompileDksh(stage, glsl, dksh, HeapWanted() ? &heap : nullptr) && Load(dksh, *sh)) {
        compiled_++;
        WriteFile(PathOf(dir_, "", h, ".dksh"), dksh.data(), dksh.size());
        ok = true;
    } else {
        std::string fail = PathOf(dir_, "fail_", h, ".glsl");
        WriteFile(fail, glsl.data(), glsl.size());
        LOGE("deko3d: shader %016llx does not compile, saved as %s", (unsigned long long)h, fail.c_str());
        if (perfstats::Enabled()) stats_.failed++;
    }
    if (perfstats::Enabled()) {
        stats_.sync++;
        stats_.sync_ms += MsSince(t);
        stats_.heap_peak = std::max(stats_.heap_peak, heap);
    }
    DkShader* p = ok ? sh.get() : nullptr;
    shaders_[h] = ok ? std::move(sh) : nullptr;
    return p;
}

ShaderCache::Result ShaderCache::Request(Stage stage, const std::string& glsl, bool defer) {
    Result r;
    r.hash = Hash(glsl.data(), glsl.size(), stage);
    const uint64_t h = r.hash;
    Poll();
    auto it = shaders_.find(h);
    if (it != shaders_.end()) {
        r.shader = it->second.get();
        return r;
    }
    if (pending_.count(h)) return Resume(h, defer);
    auto sh = std::make_unique<DkShader>();
    std::vector<uint8_t> dksh;
    std::string path = PathOf(dir_, "", h, ".dksh");
    if (ReadFile(path, dksh) && Load(dksh, *sh)) {
        loaded_++;
    } else if (!prev_.empty() && ReadFile(PathOf(prev_, "", h, ".dksh"), dksh) && Load(dksh, *sh)) {
        loaded_++;
        WriteFile(path, dksh.data(), dksh.size());
        std::remove(PathOf(prev_, "", h, ".dksh").c_str());
    } else if (!async_ || !defer) {
        r.blocked = true;
        r.shader = CompileHere(stage, glsl, h);
        return r;
    } else {
        // to the worker; the draw goes without it until Poll loads what the worker made
        auto j = std::make_shared<Job>();
        j->h = h;
        j->stage = stage;
        j->glsl = glsl;
        pending_[h] = j;
        {
            std::lock_guard<std::mutex> lock(m_);
            queue_.push_back(j);
        }
        work_cv_.notify_one();
        r.pending = true;
        return r;
    }
    r.shader = sh.get();
    shaders_[h] = std::move(sh);
    return r;
}

ShaderCache::Result ShaderCache::Resume(uint64_t h, bool defer) {
    Result r;
    r.hash = h;
    Poll();
    auto it = shaders_.find(h);
    if (it != shaders_.end()) {
        r.shader = it->second.get();
        return r;
    }
    auto pit = pending_.find(h);
    if (pit == pending_.end()) return r;  // never asked for: none
    if (defer) {
        r.pending = true;
        return r;
    }
    // a draw that cannot go without it: compiled here if the worker has not started it, else its compile waited for
    std::shared_ptr<Job> j = pit->second;
    bool take = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (j->state == Job::kQueued) {
            queue_.erase(std::find(queue_.begin(), queue_.end(), j));
            j->state = Job::kTaken;
            take = true;
        }
    }
    r.blocked = true;
    if (take) {
        pending_.erase(h);
        r.shader = CompileHere(j->stage, j->glsl, h);
        return r;
    }
    auto t = perfstats::Enabled() ? Clock::now() : Clock::time_point{};
    {
        std::unique_lock<std::mutex> lock(m_);
        done_cv_.wait(lock, [&] { return j->state == Job::kDone; });
    }
    if (perfstats::Enabled()) {
        stats_.waits++;
        stats_.wait_ms += MsSince(t);
    }
    Poll();
    it = shaders_.find(h);
    r.shader = it != shaders_.end() ? it->second.get() : nullptr;
    return r;
}

void ShaderCache::Poll() {
    if (!done_n_.load(std::memory_order_acquire)) return;
    std::vector<std::shared_ptr<Job>> done;
    {
        std::lock_guard<std::mutex> lock(m_);
        done.swap(done_);
        done_n_.store(0, std::memory_order_relaxed);
    }
    for (const auto& j : done) Finish(j);
}

// a compile the worker finished: its DKSH (written to the card there) into code memory, which this thread allocates
void ShaderCache::Finish(const std::shared_ptr<Job>& j) {
    pending_.erase(j->h);
    if (perfstats::Enabled()) {
        stats_.worker++;
        stats_.worker_ms += j->ms;
        stats_.heap_peak = std::max(stats_.heap_peak, j->heap);
    }
    auto sh = std::make_unique<DkShader>();
    bool ok = j->ok && Load(j->dksh, *sh);
    if (j->ok && !ok) {
        std::string fail = PathOf(dir_, "fail_", j->h, ".glsl");
        WriteFile(fail, j->glsl.data(), j->glsl.size());
        LOGE("deko3d: shader %016llx compiled but did not load, saved as %s", (unsigned long long)j->h, fail.c_str());
    }
    if (!ok && perfstats::Enabled()) stats_.failed++;
    if (ok) compiled_++;
    // a shader that does not compile stays null for the run: never asked of the worker again
    shaders_[j->h] = ok ? std::move(sh) : nullptr;
}

void ShaderCache::WorkerEntry(void* self) { static_cast<ShaderCache*>(self)->Work(); }

void ShaderCache::Work() {
    for (;;) {
        std::shared_ptr<Job> j;
        {
            std::unique_lock<std::mutex> lock(m_);
            // stopped for the exit: it waits here for good, holding nothing, when the clean exit pauses it
            work_cv_.wait(lock, [&] { return !stop_ && !queue_.empty(); });
            j = queue_.front();
            queue_.pop_front();
            j->state = Job::kRunning;
            busy_ = true;
        }
        auto t = perfstats::Enabled() ? Clock::now() : Clock::time_point{};
        bool ok = CompileDksh(j->stage, j->glsl, j->dksh, HeapWanted() ? &j->heap : nullptr);
        if (ok) {
            WriteFile(PathOf(dir_, "", j->h, ".dksh"), j->dksh.data(), j->dksh.size());
        } else {
            std::string fail = PathOf(dir_, "fail_", j->h, ".glsl");
            WriteFile(fail, j->glsl.data(), j->glsl.size());
            LOGE("deko3d: shader %016llx does not compile, saved as %s", (unsigned long long)j->h, fail.c_str());
        }
        {
            std::lock_guard<std::mutex> lock(m_);
            j->ok = ok;
            if (perfstats::Enabled()) j->ms = MsSince(t);
            j->state = Job::kDone;
            done_.push_back(j);
            done_n_.fetch_add(1, std::memory_order_release);
            busy_ = false;
        }
        done_cv_.notify_all();
    }
}

ShaderCache::Stats ShaderCache::TakeStats() {
    Stats s = stats_;
    stats_ = Stats{};
    return s;
}

bool ShaderCache::StopWorker(uint32_t ms) {
    if (!async_) return true;
    std::unique_lock<std::mutex> lock(m_);
    stop_ = true;
    return done_cv_.wait_for(lock, std::chrono::milliseconds(ms), [&] { return !busy_; });
}

bool StopShaderWorker() { return !g_active || g_active->StopWorker(1000); }

}  // namespace gpu
