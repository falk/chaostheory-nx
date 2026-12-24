// The program's own code on 2 MB pages (CT_CODE_BLOCKS=1 on the command line; not read from env.txt, which is too late).
//
// The homebrew loader maps an NRO at a random address aligned to 4 KB, so the kernel uses a page table entry per 4 KB of
// code: the code a level runs spans over 600 of them, and the A57's first level instruction TLB holds 48. It keeps 2 MB
// blocks where the address and the heap memory behind it agree modulo 2 MB. So the entry code, before it relocates the
// image or clears anything, copies it to such memory at the end of the heap, maps it at such an address and starts it
// there as the loader would.
//
// The loader's own mapping stays, unrelocated, for three things: the loader enters it for an exception (passed on to the
// copy), the copy returns into it at the end (it unmaps the copy, whose heap memory the next program needs, and returns
// to the loader), and the loader unmaps it afterwards as it always does. Until the copy runs, nothing here may use the
// GOT, a pointer in data, .bss or libnx's state: only code, the statics below and system calls.
#include <switch.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "core/log.h"

namespace {

constexpr u64 kBlock = 2u << 20;
constexpr u64 kHeapLeft = 256u << 20;  // the game needs this much heap besides the copy, else no copy is made

struct Remap {
    u64 moved;                   // in the copy: 1, it is one
    u64 copy, source, size;      // in the original: the copy's address, its heap memory and length; 0 without one
    u64 loader_return;           // where the loader is returned to
    Handle process;
    u32 text, ro, rw;            // the segments' lengths, in order from 0
    u32 failed;                  // the last result that kept the image where it was
};
// in .data: .bss is cleared by the copy's own start only, and the original's never
// under the name the start code below reads its second word by
__attribute__((used, section(".data.code_blocks"))) Remap g_remap __asm__("g_code_blocks") = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFFFFFFFFu};
static_assert(offsetof(Remap, copy) == 8);

// NAME=1 as a word of the loader's command line
bool Asked(const char* argv) {
    static const char kName[] = "CT_CODE_BLOCKS=1";
    for (const char* p = argv; p && *p; p++) {
        if (p != argv && p[-1] != ' ' && p[-1] != '"') continue;
        size_t i = 0;
        while (kName[i] && p[i] == kName[i]) i++;
        if (!kName[i] && (!p[i] || p[i] == ' ' || p[i] == '"')) return true;
    }
    return false;
}

bool Overlaps(u64 at, u64 size, u32 address_info, u32 size_info) {
    u64 start = 0, length = 0;
    if (R_FAILED(svcGetInfo(&start, address_info, CUR_PROCESS_HANDLE, 0)) ||
        R_FAILED(svcGetInfo(&length, size_info, CUR_PROCESS_HANDLE, 0)))
        return true;
    return at < start + length && start < at + size;
}

// a free 2 MB aligned address for size bytes with a page free on both sides, 0 without one
u64 FindAddress(u64 size) {
    u64 start = 0, length = 0;
    if (R_FAILED(svcGetInfo(&start, InfoType_AslrRegionAddress, CUR_PROCESS_HANDLE, 0)) ||
        R_FAILED(svcGetInfo(&length, InfoType_AslrRegionSize, CUR_PROCESS_HANDLE, 0)) || length < size + 2 * kBlock)
        return 0;
    const u64 first = (start + 2 * kBlock - 1) / kBlock, places = (length - size) / kBlock - 1;
    u64 random = svcGetSystemTick();
    for (int i = 0; i < 512; i++) {
        random = random * 6364136223846793005ull + 1442695040888963407ull;
        const u64 at = (first + (random >> 20) % places) * kBlock;
        if (at + size + 0x1000 > start + length) continue;
        if (Overlaps(at, size, InfoType_AliasRegionAddress, InfoType_AliasRegionSize) ||
            Overlaps(at, size, InfoType_HeapRegionAddress, InfoType_HeapRegionSize))
            continue;
        MemoryInfo info;
        u32 page;
        if (R_FAILED(svcQueryMemory(&info, &page, at - 0x1000)) || info.type != MemType_Unmapped) continue;
        if (info.addr + info.size >= at + size + 0x1000) return at;
    }
    return 0;
}

Result UnmapSegments(const Remap& r) {
    const u64 at[3] = {0, r.text, u64(r.text) + r.ro};
    const u64 size[3] = {r.text, r.ro, r.rw};
    Result rc = 0;
    for (int i = 0; i < 3; i++) {
        Result one = svcUnmapProcessCodeMemory(r.process, r.copy + at[i], r.source + at[i], size[i]);
        if (R_FAILED(one)) rc = one;
    }
    return rc;
}

}  // namespace

extern "C" {

// The address of the copy to start, or 0 to go on here. base is this image, config the loader's list of entries.
__attribute__((used, noinline)) u64 CodeBlocksMove(u64 base, ConfigEntry* config, u64 loader_return) {
    Remap& r = g_remap;
    if (r.moved || !config) return 0;
    ConfigEntry* heap = nullptr;
    const u64* hints = nullptr;
    const char* argv = nullptr;
    for (ConfigEntry* e = config; e->Key != EntryType_EndOfList; e++) {
        if (e->Key == EntryType_OverrideHeap) heap = e;
        if (e->Key == EntryType_ProcessHandle) r.process = Handle(e->Value[0]);
        if (e->Key == EntryType_SyscallAvailableHint) hints = e->Value;
        if (e->Key == EntryType_Argv) argv = reinterpret_cast<const char*>(e->Value[1]);
    }
    if (!Asked(argv)) return 0;
    const auto may = [&](u32 svc) { return hints && (hints[svc / 64] >> svc % 64 & 1); };
    r.failed = 1;
    if (!heap || !r.process || !may(0x73) || !may(0x77) || !may(0x78)) return 0;

    const auto* nro = reinterpret_cast<const NroHeader*>(base + sizeof(NroStart));
    const NroSegment* s = nro->segments;
    r.failed = 2;
    if (nro->magic != NROHEADER_MAGIC || s[0].file_off || s[1].file_off != s[0].size ||
        s[2].file_off != s[1].file_off + s[1].size || (s[0].size | s[1].size) & 0xFFF)
        return 0;
    r.text = s[0].size;
    r.ro = s[1].size;
    r.rw = (s[2].size + nro->bss_size + 0xFFF) & ~0xFFFu;
    const u64 size = u64(r.text) + r.ro + r.rw;
    const u64 heap_end = heap->Value[0] + heap->Value[1];
    r.failed = 3;
    if (heap->Value[1] < size + kHeapLeft + kBlock) return 0;
    const u64 source = (heap_end - size) & ~(kBlock - 1);

    r.failed = 4;
    const u64 at = FindAddress(size);
    if (!at) return 0;

    // the image as the loader read it, marked as the copy
    std::memcpy(reinterpret_cast<void*>(source), reinterpret_cast<const void*>(base), nro->size);
    reinterpret_cast<Remap*>(source + (reinterpret_cast<u64>(&g_remap) - base))->moved = 1;
    armDCacheFlush(reinterpret_cast<void*>(source), nro->size);

    Result rc = svcMapProcessCodeMemory(r.process, at, source, size);
    if (R_FAILED(rc)) {
        r.failed = rc;
        return 0;
    }
    r.copy = at;
    r.source = source;
    r.size = size;
    rc = svcSetProcessMemoryPermission(r.process, at, r.text, Perm_Rx);
    if (R_SUCCEEDED(rc)) rc = svcSetProcessMemoryPermission(r.process, at + r.text, r.ro, Perm_R);
    if (R_SUCCEEDED(rc)) rc = svcSetProcessMemoryPermission(r.process, at + r.text + r.ro, r.rw, Perm_Rw);
    if (R_FAILED(rc)) {
        if (R_FAILED(UnmapSegments(r)) && R_FAILED(svcUnmapProcessCodeMemory(r.process, at, source, size)))
            heap->Value[1] = source - heap->Value[0];  // still locked: not for the heap
        r.copy = 0;
        r.failed = rc;
        return 0;
    }
    armICacheInvalidate(reinterpret_cast<void*>(at), r.text);
    heap->Value[1] = source - heap->Value[0];
    r.loader_return = loader_return;
    r.failed = 0;
    return at;
}

// In the original, once the copy has ended: where to return to.
__attribute__((used, noinline)) u64 CodeBlocksEnd() {
    if (R_FAILED(UnmapSegments(g_remap))) {
        svcOutputDebugString("code blocks: the copy stays mapped, ending the process", 54);
        svcExitProcess();
    }
    g_remap.copy = 0;
    return g_remap.loader_return;
}

// The start code (libnx's switch_crt0.s) comes here first, with x25 and x26 the loader's arguments, x27 its return
// address, x28 its stack pointer, x0 the image's base and x1 its module header.
__asm__(R"(
    .section .text.code_blocks_start, "ax", %progbits
    .global __wrap___nx_dynamic
    .type __wrap___nx_dynamic, %function
__wrap___nx_dynamic:
    stp x0, x1, [sp, #-32]!
    str x30, [sp, #16]
    mov x1, x25
    mov x2, x27
    bl CodeBlocksMove
    mov x9, x0
    ldr x30, [sp, #16]
    ldp x0, x1, [sp], #32
    cbnz x9, 1f
    b __real___nx_dynamic
1:  mov sp, x28
    mov x0, x25
    mov x1, x26
    adr x30, 2f
    br x9
2:  mov x19, x0            // the copy's exit: its result, on the stack the loader gave
    bl CodeBlocksEnd
    mov x30, x0
    mov x0, x19
    ret

    // an exception: the loader enters the image it mapped, which hands it to the copy
    .global __wrap___libnx_exception_entry
    .type __wrap___libnx_exception_entry, %function
__wrap___libnx_exception_entry:
    adrp x7, g_code_blocks
    add x7, x7, #:lo12:g_code_blocks
    ldr x7, [x7, #8]
    cbz x7, 3f
    br x7
3:  b __real___libnx_exception_entry
    .text
)");

}  // extern "C"

namespace platform {

// how the code is mapped, for the log: the offset modulo 2 MB says little without the heap's, so the copy's state too
void ReportCodeBlocks() {
    MemoryInfo info{};
    u32 page = 0;
    svcQueryMemory(&info, &page, reinterpret_cast<u64>(&CodeBlocksMove));
    if (g_remap.moved)
        LOGI("code: %llu KB on 2 MB blocks at %llX", (unsigned long long)(info.size >> 10), (unsigned long long)info.addr);
    else if (g_remap.failed != 0xFFFFFFFFu)
        LOGW("code: no 2 MB blocks (%X), at %llX", g_remap.failed, (unsigned long long)info.addr);
    else
        LOGI("code: as the loader mapped it, at %llX (%llX modulo 2 MB)", (unsigned long long)info.addr,
             (unsigned long long)(info.addr & (kBlock - 1)));
}

}  // namespace platform
