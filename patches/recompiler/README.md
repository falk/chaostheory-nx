# Shared recompiler candidates

These are separate SDK commits. Patches 1–12 were exported from the clean
private checkout at `out/preserve-sdk`; patches 13–14 were developed and exported
from `out/frame-escape-sdk`. The shared `../XboxXBE-Recomp` checkout was not modified.

**Register-retention correctness dependency:** patch 2 must be combined with
patch 14. Earlier summaries could falsely preserve a register restored from a
stack slot modified through an escaped pointer. A real-generated-callee test
returns 99 instead of 4 with patch 2 alone on host x86 and AArch64/QEMU; patch
14 restores 4. Recorder-based differential tests can hide this failure because
their callees obey the summary being tested. Patch 14 adds actual-callee
regressions, rather than relying on those recorders. Current combined REP and
native-scanner presets still leave `call_keep_gprs` disabled. Patch 13 fixes an
independent MOVD code-generation bug found while testing the frame fix.

1. `0001-recomp-fuzz-cover-full-tables-and-fail-on-any-worker.patch`
   fixes the hard-coded 16,000-function fuzz limit, propagates every worker's
   failure, and recognizes exported hook declarations. It applies cleanly to
   shared SDK `cfd5e331fe1c78db940bb161bd857996989ef982` (`git apply --check`
   verified). SDK commit in the private checkout: `ad6e88d`.
2. `0002-recomp-optionally-retain-proven-preserved-GPR-locals.patch`
   adds `call_keep_gprs = true` or a caller-address list. It requires the existing
   call-summary work, which is not present in clean upstream `cfd5e33`. The tested
   baseline is private snapshot `1368b2e` of `out/cfd-sdk`, including its existing
   summary/codegen/runtime changes; these prerequisite changes are not included
   in this small patch. Candidate SDK commit: `e74d828`.
3. `0003-recomp-profile-and-specialize-observed-indirect-call.patch`
   adds diagnostic indirect-call counting, phase-aware report tooling, and
   optional checked direct-call paths for observed targets. It requires the same
   summary-enabled baseline as patch 2. Candidate SDK commit: `dd3f094`.
   See the included `tools/recomp/ICALL_TARGETS.md` for configuration and tests.
4. `0004-cpu-preserve-element-semantics-for-overlapping-REP-M.patch`
   fixes undefined overlapping `memcpy` in the generic MOVS element loops.
   Commit `2474449`; includes a standalone sanitizer regression. This is a
   correctness fix, separate from the optional optimization below.
5. `0005-recomp-specialize-proven-short-REP-MOVS-copies.patch`
   adds `rep_small = true` or a caller-address list. Commit `ed90f6f`; requires
   the baseline's existing `rep_inline` work and the overlap fix. See the included
   `tools/recomp/REP_SMALL.md`. Default off; no production config was changed.
6. `0006-recomp-track-exact-x87-arithmetic-destinations.patch`
   corrects overbroad x87 arithmetic dirty masks. Private SDK commit `74c009c`;
   standalone clean-shared candidate `4f90e17`. This patch applies independently
   to shared `cfd5e331fe1c78db940bb161bd857996989ef982`; it does **not** need
   patches 1–5 or the private summary baseline. No new option or ABI assumption.
   It refines the existing `x87_static_stack` implementation.
7. `0007-runtime-observe-indirect-guest-ABI.patch`
   adds compile-time `XBE_CHECK_GUEST_ABI` diagnostics and a snapshot reader.
   Private commits `9577424`, `9327fe3`, `848392e`; exported against patch 6's
   private baseline, including its existing indirect-site cache. No ABI-based
   synchronization reduction is enabled. See `harness/recomp_fuzz/ABI_CHECK.md`.
   Host ASan/UBSan and Cortex-A57/QEMU tests preserve complete context, memory
   and exceptions through table/fallback/cache-hit/cache-miss dispatch.
   Default-off `x86_ops.h` preprocesses byte-identically. A 150-second Ryubing
   mission exited cleanly: last complete snapshot 51,642,368 normal indirect
   returns, 3,326 targets, zero nonvolatile-register violations, mixed stack
   deltas, drops or report failures. Twelve printed targets with known expected
   cleanup matched. These are observations of exercised paths, not a proof of
   all-target ABI behavior, XMM input rules, or performance. The checker does
   not cover ordinary direct calls or guarded direct-target branches. No game
   exception exits were observed; synthetic tests cover rethrow behavior.
8. `0008-recomp-explicit-call-summary-exceptions.patch`
   adds `[xbe] summary_exceptions = [function, ...]` to retain conservative
   synchronization for explicitly excluded callees. Private commit `175379c`;
   requires the private call-summary baseline, independently of checker patch 7.
   Existing SEH/continuation/native exclusions remain. It introduces no ABI
   assumption or speedup. Tests verify generated C++ and summaries match the
   established host-replaceable behavior, reject eight malformed/non-entry
   cases, and preserve output with an empty list. Defaults regenerate all
   148 SC3 and 72 BLACK files byte-identically. See `SUMMARY_EXCEPTIONS.md`.
9. `0009-recomp-inline-exact-leaf-calls.patch`
   adds opt-in `inline_leaf = true` to substitute decoded `ret` or GPR
   `mov` + `ret` leaves at direct and guarded calls. Private commit `36be0cf`;
   requires the private summary/guarded-call baseline and exception patch 8.
   It preserves the guest return-address write and actual cleanup, excludes
   fixed/host/SEH/hook/trace/explicit-exception targets, and leaves indirect
   mismatches on normal dispatch. This adds no ABI assumption. See
   `tools/recomp/INLINE_LEAF.md` for the exact supported instructions and tests.
   Host ASan/UBSan, ARM64 GCC/QEMU and ARM64 Clang/QEMU each pass 14,080 full
   context/memory comparisons. Defaults reproduce all 148 SC3 and 72 BLACK
   files byte-identically. The candidate substitutes 865 SC3 and 123 BLACK
   static sites. Across changed callers, Cortex-A57/O2 instruction counts fall
   160,471→151,698 (SC3) and 12,436→11,206 (BLACK); SP/FP memory instruction
   counts fall 7,928→5,900 and 890→559. Two SC3 callers grow slightly and seven
   gain stack accesses. These are static counts, not hardware timing.
   The candidate NRO also completed the isolated 150-second Ryubing mission
   check and exited cleanly. All nine patches replay to commit `36be0cf` from
   private prerequisite `1368b2e`. The shared SDK and production configs remain
   unchanged.
10. `0010-profile-rank-indirect-targets-by-interval.patch`
    fixes loading-time target counts hiding gameplay targets. SDK commit
    `babe58e`; requires profile patch 3 and applies directly after it (verified).
    The runtime reports and resets counters every 262,144 indirect dispatches, with
    cumulative boundary IDs. The reader accepts legacy cumulative logs, rejects
    gaps/conflicts, validates site denominators, and never fills absent top-list
    pairs with zero. Host ASan/UBSan and ARM64/QEMU tests pass. The instrumented
    NRO completed the isolated 150-second mission cleanly. Its final eight
    intervals contain 2,097,152 dispatches, zero drops and 45 CALL candidates at
    `min_count=1000`, `min_share=.75`; the older comparable cumulative window
    exposed two at that threshold. These are different diagnostic runs, not an
    FPS comparison. No generator/runtime calling-convention change is involved.
11. `0011-recomp-optionally-return-REP-register-values.patch`
    adds `rep_value = true` or a caller-address list, requiring `rep_inline`.
    Private SDK commit `722d7e7`, exported after patch 10; it uses patch 5's
    short-copy helper when both options select a caller. Value-return MOVS/STOS
    wrappers prevent address-taken register locals at outlined helper calls,
    while delegating to existing copy/fill implementations. No guest ABI
    assumption is added. See `tools/recomp/REP_VALUE.md` in the patch.
    Defaults reproduce all 148 SC3 and 72 BLACK files byte-identically. Host
    ASan/UBSan and AArch64/QEMU fixtures pass 290,304 complete-context/memory
    comparisons each; runtime tests cover overlap, non-boolean DF, null
    zero-count inputs, out-of-line returns and sparse 4-GB wraps. Additional
    generated-code fuzzing gives 1,172 usable SC3 and 518 BLACK comparisons,
    zero differences, with 174 trials excluded under the documented harness
    limits. Three selected SC3 callers remove 785 static ARM instructions and
    612 explicit SP/FP memory instructions in the Cortex-A57/O2 probe.
    `sc3-rep-value.toml` and `black-rep-value.toml` are optional caller fragments;
    no normal game config enables them. Some callers regress; hardware timing
    remains pending. All 11 patches replay exactly to `722d7e7` from `1368b2e`.
    The selected Clang-built NRO completed Lighthouse and exited normally at
    150.873 game seconds, with no fatal error or guest stack trace. Its linked
    caller counts match the probe; executable text including helpers shrinks
    by 2,816 bytes and read-only data size is unchanged. This smoke check does
    not prove target coverage or performance. Candidate:
    `out/rep-value-sc3-build/chaostheory.nro`; hashes and scoped validation:
    `out/arm64-review/rep-value-validation.json`.
12. `0012-recomp-optionally-scan-native-program-text.patch`
    adds `native_source_comments = false`, retaining legacy scanning by default.
    Private SDK commit `93fe979`; requires the private call-summary baseline.
    The scanner ignores comments while retaining declarations, calls, quoted
    labels and raw literals; it handles physical newlines, splicing and digit
    separators. XDK, hook, SEH, continuation and explicit exclusions keep their
    existing behavior. The generated host-override startup guard is unchanged.
    Both game defaults regenerate byte-identically. Lexer units pass host
    ASan/UBSan and AArch64/QEMU. Asset-free generated-state fixtures each pass
    512 complete comparisons and test guard rejection/acceptance, defaults and
    malformed settings. See `tools/recomp/NATIVE_SOURCE_COMMENTS.md` in the patch.
    The [SC3 fragment](sc3-native-program-text.toml) keeps two insufficiently
    established summaries conservative; merge those entries with existing
    exceptions. The [BLACK fragment](black-native-program-text.toml) needs no
    extra exceptions from the scoped checks. Seven SC3 and six BLACK targets
    remain newly analyzed. Stronger summary checks report 749 valid trials
    without disagreement; SC3 also has 65 stack-misaligned and 18 ordinary
    excluded trials. Game-code comparisons give 620 usable SC3 and 848 BLACK
    trials with zero differences and 36 excluded. This is an experimental
    analysis refinement, not a demonstrated speedup: BLACK's static instruction
    count falls while its SP/FP traffic rises. All 12 patches replay exactly
    from `1368b2e` to `93fe979`.
    The opt-in SC3 NRO completes Lighthouse and exits normally at 150.848
    game seconds, with no override-guard failure, fatal error or guest trace.
    Its executable text is 192 bytes smaller than the combined REP comparison
    build; read-only data size is unchanged. This small static change is not a
    frame-time result. Candidate: `out/native-scan-sc3-build/chaostheory.nro`;
    source/binary hashes and scoped checks: `out/arm64-review/native-scan-validation.json`.

`sc3-nonleaf-icall-targets.toml` is a separate opt-in experiment using patch 3.
It guards two console-sampled gameplay call sites, without leaf inlining or an
ABI assumption. The affected callers shrink 85→79 and 90→86 Cortex-A57/O2
instructions, with SP/FP memory instructions dropping 10→8 in each. A third
candidate in `0x238C00` grew and was excluded. Generation changes exactly the
two selected callers, target profiling is off, and the NRO completed the
150-second isolated mission cleanly. No hardware gain is claimed; production
configs remain unchanged. All ten SDK patches replay to `babe58e` from the
documented private prerequisite `1368b2e`.

Patches 2–5 are exported against the private summary/runtime baseline described
above, not the clean shared checkout. Apply them to that prerequisite tree in
order, or port the individual changes when integrating into another SDK revision.

The second option is **off by default**. No game config enables it in this batch.
It uses proven preservation from the existing summaries; it adds no guest ABI
assumption. Inputs, ESP, SIMD, fixed/unknown callees and indirect calls keep their
existing synchronization requirements. See the SDK patch's `CALL_KEEP_GPRS.md`.

## Results

Both games regenerated byte-identically to the baseline with the option disabled
(148 SC3 files, 72 BLACK files). A caller list containing only `0x00235433` changes
only that caller. Invalid option types/addresses and missing summaries are
rejected. The emitter synchronization unit checks and harness regressions pass.

On AArch64/QEMU, two trials per generated function cover all 30,600 SC3 functions
and all 15,042 BLACK functions:

| Game | Matching usable trials | Differences | Excluded trials |
| --- | ---: | ---: | ---: |
| SC3 | 59,520 | 0 | 1,680 |
| BLACK | 28,970 | 0 | 1,114 |

Fault/timeout/memory-limit trials are excluded by the differential harness.
Default-NaN mode and input normalization also limit what this proves. These tests
substitute callee recorders; they do not replace a full-game check or console
timing. No hardware speedup is claimed.

Extracted Cortex-A57/O2 code with frame pointers shows why selection matters:

| SC3 caller | Instructions, off → on | Host stack memory instructions, off → on |
| --- | ---: | ---: |
| `sub_00235433` | 2,772 → 2,741 | 234 → 207 |
| `sub_001B4077` | 9,904 → 10,017 | 670 → 760 |

Static totals are not execution-weighted and do not predict FPS. Keeping GPRs
can help a caller or increase spills. Use an address list and measure before
enabling it in a port.

## Observed indirect calls

The third patch is also disabled by default. A matching target takes a direct
call using the existing callee summary; other targets retain normal indirect
dispatch. Fixed functions retain full synchronization, ESP is reloaded, and no
ABI or stack-cleanup assumption is introduced. The collector and report tooling
can be used by BLACK as well as SC3.

A 150-second SC3 emulator run recorded 49,020,928 calls across 7,182 distinct
site/target pairs without dropping data. In a late 2,097,152-call window,
`0x00011686` called the return-this function `0x00188D91` 193,500 times out of
243,548 calls (79.45%). The accompanying TOML fragment specializes this one
tested site; it is not enabled in a production config.

The uninstrumented guarded build completed a separate 150-second mission run
and exited cleanly. Its linked Cortex-A57 caller shrank from 73 to 69 instructions
with unchanged host stack accesses. This is a code-generation result, not a
Switch frame-time measurement.

Synthetic generated-code tests passed 12,000 context-and-memory comparisons on
both host ASan/UBSan and AArch64/QEMU, including alternate targets, register
clobbers, different stack cleanup, host overrides and exceptions. Parser tests
cover cumulative and incomplete reports and phase windows. Default generated
output remains byte-identical for SC3 and BLACK. Results and real-game logs are
under `out/arm64-review/guarded-validation.json` and
`out/arm64-review/*ryubing.log`.

## Short REP MOVS

Short copies use an element loop when the host compiler proves ECX is constant
and at most 16. Other counts retain generic dispatch without a new runtime count
branch. Actual DF, partial-element overlap, address wrap between elements and
guest register results are preserved. This shared SDK change needs no game ABI
assumption and can be selected independently for SC3 and BLACK.

The overlap regression fails under ASan before patch 4 and passes its 2,772 cases
afterward. Patch 5 passes 177,552 helper cases, zero-count null access and twelve
sparse 4-GB wrap cases on both host ASan/UBSan and AArch64/QEMU. A synthetic XBE
adds 72,576 complete generated-code context/memory comparisons on each platform,
plus config/include/selection validation. Default output stayed byte-identical
for both games; enabling it changes only MOVS helper selection.

Cortex-A57/O2 results with patch 4 present in both variants:

| Scope | Instructions, off → on | Host stack memory instructions, off → on |
| --- | ---: | ---: |
| SC3, all 1,344 hot functions | 454,603 → 449,569 | 20,221 → 20,297 |
| BLACK, two MOVS-heavy partitions, 601 functions | 68,018 → 67,626 | 2,621 → 2,759 |
| SC3 `00235433` | 2,772 → 2,633 | 234 → 233 |
| SC3 `001B4077` | 9,904 → 9,554 | 670 → 655 |
| BLACK `001FACA0` | 1,599 → 1,499 | 39 → 37 |

The BLACK sample is not an execution-profile-selected hot set. Some functions
gain spills despite smaller code: BLACK `001F9370` goes from two to 104 stack
memory instructions. Use per-function selection and inspect linked output;
static reductions do not establish a runtime speedup. The SC3 fragment selects
only the two callers above.

The selected SC3 NRO built from clean private SDK commit `ed90f6f` completed a
150-second Lighthouse emulator run and exited cleanly. Linked callers match the
instruction/stack counts above. No Switch performance gain is claimed.

Probe script, per-function disassemblies and counts are under
`out/arm64-review/rep-small-probe/`; test logs use the `rep-small-` prefix.
`out/arm64-review/rep-small-validation.json` records test/build provenance and
the mission result. Patches 1–5 replay from `1368b2e` to the pre-x87 private SDK
tree at `ed90f6f` (`rep-small-patchcheck.json`).

## Exact x87 write masks

Memory arithmetic changes ST0, but the static-stack planner previously marked
ST1 dirty as well. The resulting redundant writeback can keep an unnecessary
reload alive. Patch 6 matches the emitter's exact destination for memory,
explicit-register and bare/pop arithmetic forms. It changes no math/rounding
helper and leaves dynamic x87 translation unchanged.

The actual-decoder write-mask regression fails before the fix and passes all
5,544 cases after it. Synthetic-XBE tests pass 64,512 full-context, guest-memory
and call-state comparisons on each of host ASan/UBSan and Cortex-A57/QEMU. They
include all 168 encoded arithmetic forms, TOP/precision/rounding settings,
finite dynamic-oracle comparisons, active NaN before/after checks and unchanged
NaN payloads in unused slots. The fixture's dynamic generated tree is byte-identical.

All changed functions were differentially checked on AArch64/QEMU, eight trials
each (927 SC3 functions, 447 BLACK functions):

| Game | Matching usable trials | Differences | Excluded trials |
| --- | ---: | ---: | ---: |
| SC3 | 6,790 | 0 | 626 |
| BLACK | 3,374 | 0 | 202 |

Excluded trials timed out or reached the harness memory limit; default-NaN mode
and input canonicalization remain limits of the game-function harness. The
separate synthetic tests do not normalize NaN payloads. These are correctness
checks, not timing results. The shared checkout and production configs remain
unchanged.

The complete 64,512-comparison matrix also passed on host and Cortex-A57/QEMU
with clean shared `cfd5e33` versus the standalone candidate `4f90e17`, using those
SDKs' own runtime headers. The private candidate NRO completed a 150-second
Lighthouse emulator run and exited cleanly. All six patches replay from
`1368b2e` to the exact private SDK tree at `74c009c`.

Results and hashes are in `out/arm64-review/x87-writes-validation.json`; raw
fixture, unit, changed-function and mission logs use the `x87-` prefix. The
non-call generated-code findings are documented in
[the generated-code review](../../docs/GENERATED_CODE_REVIEW.md). No hardware
speedup is claimed.

Reproduction scripts, generated trees, raw results and compile probes are under
`out/preserve-*` and `out/arm64-review/preserve-*`. The machine-readable result is
`out/arm64-review/preserve-validation.json`. Run the SDK harness's
`python3 harness/recomp_fuzz/test_runner.py` for its standalone regressions.

## Combined REP selections

The optional [SC3 fragment](sc3-rep-combined.toml) and
[BLACK fragment](black-rep-combined.toml) combine SDK patches 5 and 11, with
their documented private prerequisites. SDK commit remains `722d7e7`. Normal
game configurations are unchanged. The packaged selections match the tested
configurations.

| Caller | ARM instructions, before → after | Explicit SP/FP memory instructions, before → after |
| --- | ---: | ---: |
| SC3 `00235433` | 2,772 → 2,633 | 234 → 233 |
| SC3 `001B4077` | 9,904 → 9,244 | 670 → 256 |
| SC3 `001F45E5` | 2,820 → 2,594 | 397 → 202 |
| SC3 `001851D5` | 1,011 → 945 | 92 → 32 |
| BLACK `001FACA0` | 1,599 → 1,499 | 39 → 37 |
| BLACK `001FAD8D` | 1,405 → 1,301 | 39 → 37 |
| BLACK `001FE450` | 1,185 → 1,163 | 42 → 35 |

The SC3 linked counts match the probe. Its four callers remove 1,091 static
instructions and 670 explicit SP/FP accesses. Six REP helper call sites vanish
from `001B4077`; one additional BL becomes a tail branch and retains that
guest call. Executable text including helpers shrinks by 4,096 bytes relative
to the non-leaf-guard comparison NRO; read-only data size is unchanged.
`out/rep-combined-sc3-build/chaostheory.nro` completes the Lighthouse smoke run
and exits normally at 150.795 game seconds, without fatal errors or guest
stack traces. This does not establish target coverage or Switch speed.

BLACK's lists deliberately do not overlap: short-copy mode alone gives better
static results than both modes in `001FACA0` and `001FAD8D`. `001F9370` remains
excluded because its SP/FP accesses rise from two to 104. The three selected
BLACK bodies remove 226 instructions and eleven explicit SP/FP accesses. No
BLACK full-game smoke check or linked-binary size comparison was performed.

At 64 trials per selected function, AArch64/QEMU game-code comparisons give
216 usable SC3 trials (40 excluded) and 176 usable BLACK trials (16 excluded),
with zero differences and usable trials for every selected function. Harness
normalization, stubbed callees and excluded trials limit this check. Counts
are static, including saves/restores, rather than executed spill costs; no
hardware speedup is claimed. Source/binary hashes, per-caller coverage and raw
results are recorded in `out/arm64-review/rep-combined-validation.json` and
the neighboring `rep-combined-*` artifacts.


## MOVD and escaped-frame corrections

13. `0013-recomp-fix-MOVD-XMM-dword-transfers.patch` fixes `movd` between XMM
    registers and dword registers/memory. These instructions previously fell
    through to MMX handling, including an out-of-bounds `ctx.mm[-1]` access.
    Private commit `86d3981`; eight generator lines plus a standalone regression.
    `git apply --check` also passes directly against shared SDK `cfd5e33`;
    no summary implementation is needed by the MOVD emitter correction itself.
    The independent full-context/memory oracle passes 16,384 cases on host
    ASan/UBSan and AArch64/QEMU, including unaligned memory and all eight XMM
    and MMX registers. It fails against the previous generator.
14. `0014-recomp-invalidate-escaped-frame-proofs.patch` invalidates saved-slot
    preservation facts when materialized frame addresses can escape through
    calls or unknown stores. Invalidation persists across later calls and CFG
    joins. Private commit `4bc7b46`; 58 changed summary-analysis lines plus
    fixtures and tests. Fourteen actual-generated-callee cases pass 896 full
    context/memory comparisons on each of host ASan/UBSan and AArch64/QEMU.
    Cases include partial-register and XMM pointer round trips, indexed LEA,
    retained aliases, conditional stores and implicit string stores. These tests
    address the known counterexample; they do not prove every summary sound.

All fourteen patches replay from private prerequisite `1368b2e` to tree
`7f68e22211efaacd9f5e435193ec9afee3e9224a`. Patches 13–14 are exported after
patch 12; patch 14 relies on the existing private summary implementation and
its XMM regression needs patch 13. The shared SDK remains unchanged.

With patch 14, SC3 `0x1A1D36` passes 55 valid summary trials with zero
disagreements (nine memory-limit exclusions). The existing patch-12 SC3
fragment retains both old exceptions for compatibility; removing `0x1A1D36`
requires patch 14. Keep `0x40E2F` excluded: its prior trials did not establish
valid stack behavior. The sampled 77 SC3 hot functions and 601 BLACK functions
have unchanged ARM64 instruction, SP/FP-memory and call counts after the
correctness fixes. This is neither a full-game cost comparison nor an FPS claim.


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


## Barriers outside control-flow cycles

15. `0015-recomp-omit-barriers-outside-CFG-cycles.patch` adds default-off
    `precise_barriers = true` or a caller list. Private SDK commit `3ba9b3a`.
    It computes strongly connected components and omits a branch barrier only
    on an edge outside every cycle. Real cycles keep the existing policy;
    hooks, invalid instructions and unknown indirect jumps disable the proof
    for the whole function. It changes no ABI or guest-memory alias assumption.
    See the included `tools/recomp/PRECISE_BARRIERS.md`.

For ports using clean shared SDK `cfd5e33`, use the independent
[standalone patch](standalone/precise-barriers.patch), commit `0679c29`, instead
of numbered patch 15. It applies directly (`git apply --check` verified), needs
none of the private summary/REP prerequisites, and builds successfully. Do not
apply both versions. Host ASan/UBSan and AArch64/QEMU each pass 1,536 complete
context/memory comparisons and CFG-placement checks on both SDK baselines.
The shared checkout itself remains unchanged.

With the option disabled, all 148 SC3 and 72 BLACK private-baseline output
files remain byte-identical. Global enablement removes 4,561 barriers from
2,412 SC3 functions and 1,113 from 537 BLACK functions. This is not a global
recommendation: sampled SC3 static instructions grow by 20 and stack accesses
by one, despite some improvements. The sampled BLACK total shrinks by 187.

The optional [SC3 fragment](sc3-precise-barriers.toml) selects nine callers;
[BLACK's fragment](black-precise-barriers.toml) selects eleven. In extracted
Cortex-A57/O2 output, these selections remove 27 and 187 instructions,
respectively. SC3 stack-access counts remain unchanged; BLACK removes two.
No sampled selected caller grows. SC3 collision routine `0x1216D7`, with 811
body samples in the matched run15 window, shrinks 232→225 instructions with
no calls or host-stack accesses. Its four layout-backward jumps are acyclic;
this change does not remove the actual BSP traversal loop's barrier.
These counts use the private generator baseline and do not establish the same
cost on clean upstream or a Switch timing gain.

Selected game-code checks pass 567 usable SC3 trials (nine excluded) and 699
BLACK trials (five excluded), with zero differences and usable trials for all
20 selected functions. A separate actual-generated collision-body test passes
512 full-context/memory comparisons on each architecture, including 420 hits
and 92 misses, overlapping input regions, unaligned addresses and floating-point
special values. Game recorder callees, normalization and excluded trials limit
fuzz coverage; these are not concurrent-memory litmus tests. Raw results and
hashes are in `out/arm64-review/acyclic-barrier-validation.json`.

All fifteen numbered patches replay from private prerequisite `1368b2e` to
tree `8c5fbe683050e515971e3f0aa359a57da09ec453`. Normal configurations and the
frozen hardware package `out/hardware-gameplay-20261029` do not enable patch 15.

The selected SC3 NRO (`out/acyclic-barrier-sc3-build/chaostheory.nro`) also
completes the isolated Lighthouse emulator smoke check, exiting normally at
151.037 seconds without a fatal exception or guest trace. No hardware gain or
BLACK full-game validation follows from this check.
