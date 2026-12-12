# Generated instruction regions are not a quality grade

The [guest ABI audit](GUEST_ABI_AUDIT.md) records the latest evidence on the
proposed indirect-call convention, including actual incoming-XMM dependencies,
constructor-derived virtual-target candidates and the remaining proof gaps.

The 39.50% run15 category in [the profile report](PROFILING.md) means generated
instructions outside call/entry/return regions. It does not mean useful work,
necessary work, or good code. That code remains a primary optimization target.

## A measured loop example

SC3 `sub_00211D36` is a BSP point traversal with no calls in its inner loop.
The matched run15 ELF repeatedly loads its by-value point coordinates and the
comparison constant while traversing nodes. The loop contains a blanket guest
memory barrier at its back edge.

In a diagnostic Cortex-A57/O2 compile, removing that barrier entirely hoists three
load instructions out of the loop. A continuing traversal iteration changes from
22 ARM instructions and six load instructions to 18 and three. Whole-function
static instruction count changes only from 110 to 108: static code size alone
would substantially understate the change to a repeated path.

An empty volatile asm with no memory clobber did not produce that hoisting. The
older "no-barrier" probe retained such an asm; it is not equivalent to deleting
the barrier. The current experiment preserves both variants under
`out/arm64-review/body-review/`.

This is evidence of optimization inhibited by the emitted code, not permission to
delete all barriers. Other guest loops can poll memory written by another thread.
A safe general improvement needs an escape/alias/concurrency proof for the
specific invariant loads. No barrier change is enabled or shipped here. Other
large sampled functions show mixed static results when barriers are deleted,
including code growth; there is no general speedup measurement.

A separate NEON diagnostic packs the three independent multiplies while keeping
the original `(y + z) + x - distance` order, ordered arithmetic helpers, and
scalar result-register layout. It reads only the original input words. In the
same Clang 21 Cortex-A57/O2 setup, the four-lane version changes the function
from 110 to 115 static ARM instructions; packing only the adjacent Y/Z pair
changes it to 111. Both add one load/store instruction (47 to 48). The scalar
baseline already uses paired loads. Packing, lane extraction and upper-lane
handling offset the saved multiplies. These unshipped probes have no correctness
or performance claim; they do not justify a shared SDK vectorization feature.
Sources, disassembly and counts are in `out/arm64-review/dot3-probe/`.

## A concrete SDK correction

The x87 planner marked memory arithmetic as writing ST1 as well as ST0. The
emitter actually changes only ST0. An unchanged slot therefore remained live
solely for a redundant context writeback, also retaining its reload. This affects
both instruction bodies and synchronization at calls/returns.

SDK patch 6 makes the write mask follow the actual emitted destination. It changes
927 SC3 and 447 BLACK functions, without changing the arithmetic or assuming an
ABI. Example extracted Cortex-A57/O2 output:

| Function | Instructions, before → after | Load/store instructions, before → after |
| --- | ---: | ---: |
| SC3 `000407AF` | 85 → 82 | 42 → 39 |
| SC3 `003A64A0` | 4,216 → 4,204 | 1,418 → 1,409 |

These counts demonstrate eliminated work, not a frame-time gain. Tests compare
complete state at call boundaries as well as final state and memory, including
unused signaling-NaN payloads. See the [SDK patch notes](../patches/recompiler/README.md).

## Conservative memory attribution

`prof_memory.py` refines the PC report using physical-register locations of the
live `ctx` and `base` parameters from DWARF:

```sh
python3 -m pip install --target out/analysis-python pyelftools==0.32
PYTHONPATH=out/analysis-python python3 switch/tools/prof_memory.py \
  out/arm64-review/run15-regions.json out/gs-build/chaostheory.elf \
  --json out/arm64-review/run15-memory.json
```

It verifies the ELF hash against the source-region report. Recognized accesses
account for 11.99% of all samples through a live context register, 11.22% through a
live guest-base register, and 5.11% through explicit host SP/FP operands. A further
27.14% are generated load/store samples whose pointer origin remains unresolved.
Within the non-call generated-instruction category, these are respectively
0.35%, 10.79%, 0.27% and 23.20% of all samples.

Derived aliases deliberately remain unresolved. Guest-base accesses include guest
stack traffic; they are not automatically useful object-data accesses. A load
through an unresolved pointer cannot be declared unavoidable. The tool neither
proves cache misses nor assigns efficiency to the remaining code.

The optional `--derived` pass now follows live DWARF roots through conservative
straight-line ARM operations:

```sh
PYTHONPATH=out/analysis-python python3 switch/tools/prof_memory.py \
  out/arm64-review/run15-regions.json out/gs-build/chaostheory.elf \
  --derived --json out/arm64-review/run15-memory-derived.json
```

In the same window, this attributes another 14.67% of all samples to
guest-base-derived addresses and 1.11% to context-derived addresses. Unresolved
memory samples fall from 27.14% to 11.36%; every previous resolved classification
and the sample totals remain unchanged. Seven highest-weight inferred addresses
were checked against the matched disassembly. Eleven focused tests cover
register truncation/overwrite, branch joins/back edges, calls, pair loads,
exclusive-store status writes, unknown operations, stack roots and ambiguity.

Inference resets at branch targets and control flow, drops aliases at unknown operations,
and declines functions with computed jumps or exception landing-pad helpers.
Derived addresses describe provenance, not object bounds, cache misses or
removable work. In particular, guest-base-derived addresses include guest stack
accesses. This refinement does not prove that a sampled load is necessary.

The combined classifications are 25.88% of all samples at guest-base-derived
memory instructions and 13.10% at context-derived memory instructions. These
are sampled-PC shares, not cache-miss rates or removable-overhead estimates.
The default direct-only report was rerun and reproduces the prior counts,
region counts and sample totals exactly.

## Eliminated calls and a rejected source-only optimization

SDK patch 9 substitutes exact decoded `ret` or register/constant `mov` + `ret`
leaves at direct and guarded call sites, preserving the guest return-address
store and cleanup. It adds no ABI assumption. Across changed callers, the
Cortex-A57/O2 probe removes 8,773 static ARM instructions in SC3 and 1,230 in
BLACK. Two SC3 callers grow slightly and seven gain SP/FP memory instructions;
the aggregate reduction is not a guarantee for every caller. The candidate
passes full-state synthetic tests and a clean 150-second SC3 emulator mission.
See the [patch notes](../patches/recompiler/README.md) for scope and counts.

A subsequent experiment tracked whether callees could write MXCSR, removing
4,225 SC3 and 2,733 BLACK `x86_fzmask` refreshes from generated C++. Seven sampled
callers compiled to **identical ARM assembly** before and after. In the current
reviewed runtime, `XBE_EXPERIMENTAL_SSE_FTZ` is disabled and `x86_fzmask` returns
constant zero; the compiler already eliminates those refreshes. The experiment
was discarded and its SDK edits reverted. Its synthetic tests also ran with FZ
disabled, so they do not validate enabled experimental FZ behavior.

The presence of `x86_fzmask(ctx.mxcsr)` in generated C++ therefore cannot itself
be counted as call overhead in this configuration. This does not establish the
build flags of older console binaries or the efficiency of other generated code.

## Priority after the leaf experiment

Leaf substitution has verified static reductions, but has not been established
as a leading frame-time target. The matched run15 window contains 143,477
samples. Recognized eligible leaf callees account for 187 generated-region
samples; identified direct calls to them account for two. The profiled guarded
site `0x11686` accounts for another 360 indirect-call-region samples, including
other targets. This association is incomplete: indirect calls to other leaves
are not mapped to their callers. These numbers are neither a removable-cost
estimate nor an upper bound on total leaf overhead.

The largest generated **body** sample counts are `0x235433` (1,872),
`0x1B4077` (1,073), `0x211D36` (1,070), `0x236169` (975) and `0x238C00`
(965). The concentrated BSP traversal region `0x211D80..0x211DBF` contains
742 samples. This is stronger evidence for inspecting repeated body work than
static leaf-site counts alone. In particular, the BSP loop already has the
measured invariant-load/barrier issue described above; a safe fix still needs
alias and concurrency justification.

Further memory-getter inlining is parked pending stronger workload evidence.
The next selection should compare the sampled bodies and broad synchronization
patterns, with hardware A/B timing when available. Existing region labels and
static instruction reductions do not settle their relative speedup potential.

A conservative scan also found 64 register-only loop candidates, with zero
body samples in this console window. No barrier-removal feature was added for
them. The sampled BSP loop reads memory and remains excluded from that idea;
its existing barrier is unchanged.

## Synchronization checks against the sampled callers

Of the 18,797 context-derived memory samples, 6,847 are in direct-call regions,
2,796 in indirect-call regions, 4,480 at entry, 4,043 at return, 619 in instruction
bodies and 12 in tail-call regions. These are memory-instruction sample counts,
not a measurement of removable synchronization cost.

The hottest direct-call transfers in `0x51CF6`, at `0x51D2F` and `0x51D80`,
already save only ECX and ESP and reload EAX, ECX and ESP. Their callee
`0x4D56A` has a proven ESP delta of 12. An exact diagnostic substitution of
that delta for the ESP reload increases the caller from 298 to 308 ARM
instructions and from 28 to 40 explicit SP/FP memory instructions. Keeping
the old ESP live across a host call can cost more in spills than reloading it
from context. Other sampled callers also show mixed instruction counts and
generally higher spill counts. No blanket ESP-retention policy was added.

The generated signatures already declare the context reference `__restrict`.
Adding a stronger separate-allocation assumption produces identical disassembly
in seven sampled functions. A guest-memory-only barrier probe leaves instruction and SP/FP memory counts
unchanged in ten sampled functions, including the large `0x235433`
and `0x1B4077` callers. Neither probe justifies changing the SDK contract or
barrier behavior. Counts and disassembly remain under `out/arm64-review/`.

## Sample PGO probe

`switch/tools/sample_profile.py` exports the matched console PC samples as a
flat Clang source-line sample profile. It verifies the ELF and generated-source
hashes and function ownership before exporting. The run15 export contains
2,164 functions and 88,086 generated-code samples. LLVM 21 accepts the profile;
compiler optimization remarks confirm that it changes branch decisions.

Across the first two original hot translation units (77 functions), sample PGO
changes static ARM instructions from 68,480 to 68,096 and explicit SP/FP memory
instructions from 3,596 to 4,181. Calls change from 1,401 to 1,394. These totals
do not measure executed work: profile-directed allocation can move spills
between hot and cold paths. They establish neither a speedup nor a slowdown.
The additional `-fsample-profile-use-profi` probe produces the same counts.

The historical profile lacks inline contexts and branch stacks, and its source
hashes do not establish the original header/compiler flags. Entry-region samples
are measured samples, not invocation counts. This remains an isolated probe;
normal builds do not enable PGO. Artifacts are `run15-sample*` and
`sample-pgo-probe/` under `out/arm64-review/`.

The AArch64 Linux differential harness compared the same 77 function bodies,
with identical runtime headers and callee summaries, using 32 randomized trials
per function. Baseline versus sample-PGO produced 2,335 usable comparisons with
zero differences; 129 trials were excluded because either side timed out or
hit the memory limit. This checks recorded guest context, memory and callee
contexts under the harness's input/NaN normalization and stubbed callees. It
does not prove whole-game correctness or Switch speed. Raw outputs and build
logs are `sample-pgo-fuzz-*` under `out/arm64-review/`.

## Compiler comparison on sampled functions

An isolated comparison compiles the same 77 original generated bodies with
Clang 21.1.8 and devkitA64 GCC 16.1.0, preserving Cortex-A57 targeting, frame
pointers, aliasing and floating-point contraction settings. No compiler change
is enabled in the normal build.

| Compiler | Static ARM instructions | Explicit SP/FP memory instructions |
| --- | ---: | ---: |
| Clang O2 | 68,480 | 3,596 |
| Clang O3 | 69,587 | 3,626 |
| GCC O2 | 73,619 | 2,924 |
| GCC O3 | 75,996 | 3,106 |

The aggregate is mixed, so it does not justify a global compiler or optimization
level change. O3 duplicates calls in the small `0x51CF6` caller through loop
unrolling; static call-site growth does not imply more executed calls.

The large sampled `0x1B4077` caller is a more focused GCC O2 candidate: its
linked body changes from 9,904 to 9,795 instructions and from 670 to 202
explicit SP/FP memory instructions. Its host frame reservation changes from
528 to 272 bytes. BL/BLR instructions change from 161 to 154: six differences
are inlined REP MOVS helper calls, and one is a tail-branch choice, not an
eliminated guest call. Explicit SP/FP counts include saves/restores and do not
measure dynamically executed spill cost or all derived stack addresses.

GCC-generated bodies passed 2,335 usable AArch64 differential comparisons with
zero differences; 129 trials were excluded. A separate check of the exact
current `0x1B4077` candidate passed 22 usable comparisons, with ten excluded
memory-limit trials. The usual harness normalization and stubbed-callee limits
apply. The isolated NRO is `out/gcc-1B4077-build/chaostheory.nro`, relative to
the non-leaf-guard candidate. Both public and implementation mappings resolve
to the single GCC body; the unused Clang body is discarded. Other generated
bodies and host code retain the baseline compilers. Artifacts and reproduction
scripts are in `out/arm64-review/compiler-probe/`.
The NRO completed the Lighthouse emulator mission and exited normally at
150.762 game seconds with no fatal error or guest stack trace. The manifest
`gcc-1B4077-validation.json` records source, build, binary and test-output hashes.
This smoke check does not establish target coverage or a frame-time improvement.

A 2026-10-30 recheck of the exact current prepared candidate shows that earlier
recompiler fixes have already removed much of that old stack-access gap.
For its current `0x1B4077` body, the preserved Clang object has 9,269 instructions,
256 explicit SP/FP memory instructions and 154 calls. Recompiling that exact
body with GCC O2 gives 9,141, 197 and 154 respectively. The old 670-to-202
comparison must not be presented as the remaining improvement available in
the current build. These are still static counts, not frame-time gains.
Current-body source identity and disassembly are under
`out/compiler-gamepath-20261030/`. A fresh 256-trial AArch64 differential run
of that exact body produced 190 matching usable trials, zero differences and
66 memory-limit exclusions. Input/NaN normalization and stubbed-callee limits
still apply. The isolated linked candidate shares the original hot-unit dispatch
cache, maps both public and implementation symbols to GCC, and discards the
old body. No normal compiler default was changed; frame-time benefit remains
unproven. A subsequent unsampled NVIDIA pair measured 28.76 FPS baseline and
28.90 FPS candidate, with active title wall time slightly worse for GCC
(16.74 to 16.89 ms). This is within observed host/run variation and does not
establish a speedup. Both completed Lighthouse normally. The isolated candidate
and evidence remain archived; it was not adopted as the normal compiler path.

The broader BLACK compiler probe encountered a GCC 16 internal compiler error
at the inline dispatch fallback in both selected translation units (39 and 53).
Disabling sibling-call optimization does not avoid it. This probe establishes
no BLACK GCC candidate; the existing Clang path remains unchanged. Logs are in
`out/arm64-review/compiler-black{,-no-sibling}-probe/`. This is another reason
to keep compiler selection experimental rather than change the shared SDK's
default assumptions.

## Address-taken REP register locals

The compiler comparison exposed a shared-SDK issue worth fixing independently
of compiler choice. Outlined REP helpers take EDI/ESI/ECX by reference. That
forces caller locals into addressable storage, affecting allocation across the
large function. SDK patch 11 adds an opt-in value-return interface around the
same copy/fill implementation. This preserves the element loop and overlap,
direction and wrap behavior; it adds no guest calling-convention assumption.

With Clang unchanged, selecting SC3 `0x1B4077`, `0x1F45E5` and `0x1851D5`
removes 785 static ARM instructions and 612 explicit SP/FP memory instructions
across those callers. In `0x1B4077`, the counts change 9,904→9,411 and 670→313;
its host frame reservation changes 528→464 bytes. BLACK `0x1FE450` also shrinks,
1,185→1,163 instructions and 42→35 SP/FP accesses. The broader results include
regressions, so the example configurations select callers rather than enabling
the option globally. These counts are not executed work or Switch timing.

The patch has independent byte-oracle tests for copies/fills, out-of-line return
checks, sparse 4-GB wrap checks and generated complete-context/memory fixtures.
All changed bodies in the measured partitions are also compared under the
differential harness: 1,172 usable SC3 and 518 BLACK trials, zero differences,
174 excluded. Defaults regenerate byte-identically for both games. See the
[patch notes](../patches/recompiler/README.md) and the included `REP_VALUE.md`.
The selected NRO's linked counts match the probe. Total executable text,
including helpers, shrinks by 2,816 bytes; read-only data size is unchanged.
It completes Lighthouse and exits normally at 150.873 game seconds with no
fatal error or guest stack trace. That does not establish target coverage or
Switch speed. Binary/source hashes and scoped checks are recorded in
`out/arm64-review/rep-value-validation.json`.

## Combined REP caller selection

The combined SC3 configuration selects short copies in `0x235433` and
`0x1B4077`, and value returns in `0x1B4077`, `0x1F45E5` and `0x1851D5`.
It changes exactly those four caller bodies; summaries remain identical.
The linked callers remove 1,091 static ARM instructions and 670 explicit SP/FP
memory instructions relative to the non-leaf-guard comparison build.
`0x1B4077` changes from 9,904/670 to 9,244/256. Six outlined REP helper call
sites disappear; another BL becomes a tail branch, preserving that guest call.
Total executable text including helpers shrinks by 4,096 bytes, with unchanged
read-only data size. This NRO completes Lighthouse and exits normally at
150.795 game seconds without a fatal error or guest stack trace.

BLACK uses short copies in `0x1FACA0` and `0x1FAD8D`, and value returns in
`0x1FE450`. Applying both modes to the first two callers adds instructions
relative to short copies alone, so the selected lists do not overlap there.
The three selected bodies remove 226 static instructions and eleven explicit
SP/FP accesses. `0x1F9370` remains excluded: both modes together reduce its
instructions from 645 to 632 but increase SP/FP accesses from two to 104.
No BLACK full-game run or linked-binary size comparison is established here.

The combined game-code checks compare 64 trials per selected function on
AArch64/QEMU: SC3 has 216 usable comparisons and 40 excluded; BLACK has 176
usable and 16 excluded, with zero differences in either game. Every selected
caller has usable trials. Harness normalization, stubbed callees and excluded
fault/timeout/memory-limit trials limit this evidence; the mission smoke check
does not prove target coverage or a speedup. Hardware timing remains pending.

The optional fragments are `sc3-rep-combined.toml` and `black-rep-combined.toml`
under `patches/recompiler/`. They use the existing SDK patches 5 and 11 and
their prerequisites; no new SDK implementation or normal-config change is
needed. The SC3 candidate is `out/rep-combined-sc3-build/chaostheory.nro`.
Artifacts and scoped validation are `rep-combined-*` under `out/arm64-review/`.

## Program-text scanning and a preservation counterexample

SDK patch 12 makes native-source comment filtering opt-in. The legacy policy
remains the default; declarations, calls, literals and actual native exclusions
remain conservative. Defaults reproduce both full generated trees byte-for-byte.
The checked SC3 preset excludes `0x1A1D36` after a summary disagreement and
`0x40E2F` after all stack-check trials were excluded. Seven SC3 and six BLACK
comment-only targets remain available for analysis. All 13 have valid summary
trials; 749 valid checks show no disagreement. See the patch notes for exclusions
and the separate ordinary differential checks.

The optimization effect is modest. An extracted changed-function probe removes
44 SC3 instructions and three SP/FP memory instructions; BLACK removes 216
instructions but adds 219 SP/FP accesses. The initially inspected 77 SC3 hot
functions and 601 BLACK functions show no instruction reduction. No frame-time
gain follows from these counts. The exploratory clean-store synchronization
transform is also parked: some hot callers grow or gain stack accesses, and no
production SDK implementation was added for it.

The summary disagreement led to an asset-free reproducer of an actual wrong-code
case in experimental `call_keep_gprs`. A function pushes ECX as a local slot,
passes that slot's address to a generated callee that writes 4, then pops ECX.
The summary incorrectly says ECX is preserved. An outer caller that uses that
claim returns 99 rather than 4 when register retention is enabled. The same
case reproduces on host x86 and AArch64/QEMU; an explicit exception returns 4.
This test runs the real generated callees, whereas ordinary differential
recorders obey the summary and can hide an error in it. The frame alias correction is now exported as SDK patch 14, with actual-callee
regressions; details follow below. Current presets keep register retention off.

The reproducer, fixture, summaries, generated variants and outputs are
`out/arm64-review/frame_slot_repro.py` and `frame-slot-repro/`. Native-scanner
artifacts use the `native-scan-*` prefix, including the rejected-summary archive.
The opt-in SC3 NRO exits normally after a 150.848-second Lighthouse smoke run,
without a fatal error, guest trace or host-override guard rejection. Its executable
text is 192 bytes smaller than the combined REP candidate; read-only data size
is unchanged. Scoped checks and source/binary hashes are recorded in
`out/arm64-review/native-scan-validation.json`. Hardware timing remains outstanding.


## Frame-alias and MOVD corrections

The saved-slot counterexample is fixed in private SDK `4bc7b46` (patch 14).
The analysis remembers when a frame address is materialized, even after losing
its exact offset, and invalidates slot proofs across calls and unknown stores.
Escaped aliases cannot regain saved-slot proofs later. Fourteen synthetic
actual-callee cases pass 896 full-context/memory comparisons on each of host
ASan/UBSan and AArch64/QEMU. The original counterexample now returns 4 with
retention both off and on. This fixes a demonstrated error; it does not prove
all register summaries sound.

The SIMD pointer case exposed an independent `movd xmm, r32` / `movd r32, xmm`
code-generation bug: XMM operands fell into the MMX emitter. SDK `86d3981`
(patch 13) adds the missing dword transfers. An independent oracle passes
16,384 cases on each architecture and fails against the old generator.

Both full game trees regenerate. In extracted Cortex-A57/O2 probes, the first
77 SC3 hot functions remain at 67,379 instructions, 2,915 SP/FP accesses and
1,394 calls; 601 BLACK functions remain at 67,759 / 2,611 / 1,229. These fixes
therefore have no observed static cost in those samples. They establish
correctness groundwork for further call optimization, rather than a speedup.
SC3 `0x1A1D36` now passes 55 valid summary checks with zero disagreements;
`0x40E2F` remains excluded. Broader game checks and the rebuilt mission check
are tracked in `out/arm64-review/frame-escape-*`.


After the corrections, retention-off versus retention-on game-code comparisons
on AArch64/QEMU yield 2,904 usable SC3 trials (136 excluded) and 1,736 usable
BLACK trials (248 excluded), with zero differences. All 190 selected SC3
functions have usable trials; 123 of 124 BLACK functions do (`0xB06AD` has
none). Separate summary checks give 3,765 valid trials with zero disagreements;
897 additional trials have unsuitable stack results. The synthetic real-callee
checks remain necessary because game fuzzing uses recorder callees. Full scoped
results are in `out/arm64-review/frame-escape-validation.json`.


The corrected `call_keep_gprs = true` remains a poor blanket choice in the
sampled ARM64 code: the 77 SC3 functions change 67,379→67,387 instructions and
2,915→2,956 SP/FP accesses; BLACK's 601 change 67,759→68,077 and
2,611→2,770. SC3's `0x235433` saves nine instructions and ten stack accesses,
but `0x1B4077` adds 54 and 15. Keep it off in normal configurations. These
static results do not measure execution time, and this option does not implement
the proposed MSVC ABI assumptions for indirect calls. Raw per-function counts
are in `out/arm64-review/frame-escape-keep-probe/functions.json`.

The corrected SC3 NRO completes the isolated Lighthouse smoke check and exits
normally at 151.198 game seconds without a guest trace or fatal exception.
This is an emulator correctness check, not hardware performance evidence.


## Layout-backward branches that are not loops

The sampled collision routine `0x1216D7` contains four backward-address jumps
but no control-flow cycle. Existing codegen puts compiler memory barriers on
those branches. SDK `3ba9b3a` adds opt-in `precise_barriers`: it finds strongly
connected components and omits a barrier only on an edge between different
components. Actual cycle edges keep the old policy. Hooks and unresolved
indirect jumps leave the whole function unchanged. This does not solve the
BSP traversal's invariant-load issue, which remains an actual loop.

The collision routine changes 232→225 Cortex-A57/O2 instructions, with no calls
or host-stack accesses. It accounts for 811 generated-body samples in the
matched run15 window. Across the sampled functions, global enablement grows
SC3 by 20 instructions, so the optional SC3 preset selects nine improving
callers instead: 27 instructions removed and unchanged stack accesses. Eleven
selected BLACK functions remove 187 instructions and two stack accesses. These
are modest static changes, with no established frame-time gain.

Default output remains byte-identical across all 148 SC3 and 72 BLACK files.
Both host ASan/UBSan and ARM64/QEMU pass 1,536 synthetic full-state comparisons,
plus CFG placement/default/configuration checks. Game-code comparisons pass
567 usable SC3 and 699 BLACK trials with zero differences (nine/five excluded).
All selected functions have usable trials. The call-free collision body also
passes 512 targeted full-context/memory comparisons on each architecture,
including special floats, unaligned/overlapping inputs, hits and misses.

The independent standalone SDK variant `0679c29` applies directly to clean
shared `cfd5e33`, builds, and passes the same standalone fixtures. This gives
BLACK a route without the private summary patch stack. Both versions remain
opt-in and the prepared gameplay hardware package is unchanged. Scope, hashes,
source changes and counts are recorded under `out/arm64-review/acyclic-barrier-*`
and the patch notes under `patches/recompiler/`. Hardware evidence should
still decide the next large gameplay optimization.

The selected SC3 NRO (`out/acyclic-barrier-sc3-build/chaostheory.nro`) also
completes the isolated Lighthouse emulator smoke check, exiting normally at
151.037 seconds without a fatal exception or guest trace. No hardware gain or
BLACK full-game validation follows from this check.


## Hardware-profile-selected register retention (2026-10-30)

The Switch Lite profile identifies object-processing callers 0x00238C00 and
0x0023644D. The existing, previously validated call_keep_gprs option is now
selected for those two callers in config/sc3.toml. This applies an existing
optimization selectively; it is not a new SDK policy. Unknown virtual calls
retain full synchronization and no MSVC ABI assumption is added. Proven
unchanged GPR locals avoid redundant reloads after summarized calls. Inputs,
written registers, guest stack effects and ESP synchronization remain intact.

Regenerating without the option reproduces every function body used in the
hardware run. Enabling it changes exactly the selected two generated bodies.
Clang 21.1.8/Cortex-A57/O2 gives 1608 -> 1585 and 2329 -> 2249 instructions;
SP/FP memory operations fall 146 -> 130 and 182 -> 166; call counts unchanged.
The two functions pass 504 AArch64 recorder-callee trials, with zero differences
and eight timeout exclusions; both have usable coverage. The existing policy
synthetic test passes ASan/UBSan. Tests do not establish universal equivalence
or hardware speed. No frame-time improvement is yet claimed.

Artifacts, generated diffs, scope, assembly, validation and matched hardware
instructions: out/call-context-20261030/. The hardware candidate also contains
the NEON coordinate change; use out/neon-coords-20261030/hardware-test as the
baseline to isolate this retention selection. Keep sampling off for timing.

Correction: that first smoke and the hardware candidate-4 run used a
mispackaged NRO identical to the NEON baseline; they did not test retention.
The local cached-build wrapper copied immutable generated objects with fresh
timestamps, suppressing recompilation. build-verified.sh preserves timestamps.
The corrected final NRO differs from baseline and its final ELF contains the
expected selected-caller assembly. Differential tests above remain valid, but
corrected-candidate full-game and hardware speed validation are still pending.
