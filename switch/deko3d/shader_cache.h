#pragma once
// GLSL to loaded deko3d shaders: in memory by the source's hash, then the DKSH file <dir>/<hash>.dksh, then UAM.
// A compile writes its DKSH file, so a run only compiles what no earlier run (or a host prebake) has.
// A compile a draw can do without goes to a worker thread (core 0, below the sound
// output); the render thread loads its DKSH into code memory when it is done, and draws without the shader until then.
#include <deko3d.h>
#include <switch.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace gpu {

class ShaderCache {
public:
    enum Stage : uint8_t { kVertex, kFragment, kGeometry };
    // dir/g<version>: version names the GLSL generator (dk::kGeneratorVersion), its shaders kept apart; the newest
    // older folder is kept as a fallback whose shaders move over when the new generator asks for the same source
    void Init(DkDevice dev, const char* dir, uint32_t version);
    // null when it does not compile (the source is saved as <dir>/fail_<hash>.glsl); compiles on this thread
    const DkShader* Get(Stage stage, const std::string& glsl) { return Request(stage, glsl, false).shader; }

    struct Result {
        const DkShader* shader = nullptr;  // null: pending, or it does not compile
        bool pending = false;              // queued for the worker or compiling there: Resume(hash) later
        bool blocked = false;              // this call compiled it, or waited for the worker's compile of it
        uint64_t hash = 0;
    };
    // defer: a miss goes to the worker (when async compiles are on) and comes back pending rather than compiled here
    Result Request(Stage stage, const std::string& glsl, bool defer);
    // a shader a Request left pending, by its hash: still pending (defer), or compiled here or waited for
    Result Resume(uint64_t hash, bool defer);
    // the worker's finished compiles loaded into code memory (render thread; Request and Resume do it too)
    void Poll();
    bool Async() const { return async_; }
    uint32_t Pending() const { return uint32_t(pending_.size()); }
    uint32_t Compiled() const { return compiled_; }
    uint32_t Loaded() const { return loaded_; }

    // since the last call: compiles finished on the worker and its ms, compiles on the render thread and its ms, its
    // waits for a compile already running on the worker and their ms, and the most heap a compile held (bytes)
    struct Stats {
        uint32_t worker = 0, sync = 0, waits = 0, failed = 0;
        double worker_ms = 0, sync_ms = 0, wait_ms = 0;
        size_t heap_peak = 0;
    };
    Stats TakeStats();
    // the clean exit: no compile taken up from now on, and false when one is still running after ms
    bool StopWorker(uint32_t ms);

private:
    struct Job {
        uint64_t h = 0;
        Stage stage = kVertex;
        std::string glsl;
        std::vector<uint8_t> dksh;
        enum State : uint8_t { kQueued, kRunning, kDone, kTaken } state = kQueued;
        bool ok = false;
        double ms = 0;
        size_t heap = 0;
    };
    bool Load(const std::vector<uint8_t>& dksh, DkShader& out);
    void Preload();
    // compiled on this thread, its DKSH written (or its source saved as fail_), the result kept
    const DkShader* CompileHere(Stage stage, const std::string& glsl, uint64_t h);
    void Finish(const std::shared_ptr<Job>& j);
    static void WorkerEntry(void* self);
    void Work();

    DkDevice dev_ = nullptr;
    std::string dir_, prev_;
    std::vector<DkMemBlock> blocks_;
    uint32_t used_ = 0, size_ = 0;
    std::unordered_map<uint64_t, std::unique_ptr<DkShader>> shaders_;
    uint32_t compiled_ = 0, loaded_ = 0;

    // render thread: the compiles queued or running on the worker, by hash
    std::unordered_map<uint64_t, std::shared_ptr<Job>> pending_;
    bool async_ = false;
    Thread worker_{};
    // under m_: the worker's queue, its finished jobs, its state
    std::mutex m_;
    std::condition_variable work_cv_, done_cv_;
    std::deque<std::shared_ptr<Job>> queue_;
    std::vector<std::shared_ptr<Job>> done_;
    bool stop_ = false, busy_ = false;
    std::atomic<uint32_t> done_n_{0};
    Stats stats_;  // render thread
};

// UAM, GLSL 4.60 to a DKSH image; false with the compiler's message on stderr. heap (when given): the bytes of heap
// the compiler held at its end over what was in use before it (other threads' allocations meanwhile count too)
bool CompileDksh(ShaderCache::Stage stage, const std::string& glsl, std::vector<uint8_t>& dksh, size_t* heap = nullptr);

// the clean exit (clean_exit.cpp): the shader worker idle and taking no more compiles; false if it is still compiling
bool StopShaderWorker();

}  // namespace gpu
