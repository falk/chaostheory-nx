# Profiling decisions and hardware capture

The profiler is a useful base, but the old broad function totals did not establish
that call overhead was the main bottleneck. Counted call sites and static ARM
instruction reductions are not frame-time gains.

## What run15 actually supports

`out/gs-build/chaostheory.elf` agrees with all 549 guest-function addresses printed
in run15 and its symbol count. The newer `out/cfd-build/chaostheory.elf` does not.
Historical logs do not contain a binary hash, so this is strong layout evidence,
not cryptographic proof of binary identity. Preserve the matching ELF.

The last process epoch, between complete snapshots at 92.226 and 284.789 seconds,
contains 143,477 samples:

| Sampled source region | Share |
| --- | ---: |
| Generated guest-instruction regions; quality unassessed | 39.50% |
| Generated direct call/sync regions | 6.51% |
| Generated indirect call/sync regions | 3.87% |
| Generated function entry | 7.40% |
| Generated return regions | 4.06% |
| Generated tail-call regions | 0.04% |
| Dispatch helpers | 0.81% |
| Other native/runtime, including waits | 37.79% |

Call regions include context synchronization, dispatch and the guest return-address
push. Return regions include necessary guest ESP adjustment. Entry/exit regions
also include host ABI work. Their shares are not measurements of removable cost,
and source scheduling can move work across region boundaries.

Guest MOV, CMP and MOVSS regions account for 13.87%, 4.59% and 4.17% of
all samples. Sampled ARM instructions are predominantly loads/stores. This makes
memory traffic a cross-cutting lead alongside call handling; it does **not**
establish cache misses, bandwidth saturation, or load latency. The profiler has
no PMU/cache-miss measurements. Do not infer a memory bottleneck solely from the
opcode at the sampled PC.

The native BSP walk itself is 1.77% in this window. New container diagnostics
found repeated leaf-array misses, but that does not make another small native
rewrite the route to a large overall gain. That work is parked while the larger
cost split is investigated.

## Focused offline report

```sh
python3 switch/tools/prof_regions.py out/nxlink/run15.log \
  out/gs-build/chaostheory.elf --start-seconds 100 --end-seconds 290 \
  --json out/arm64-review/run15-regions.json
```

Requested times choose the last complete snapshot at or before each boundary;
the report prints the actual boundaries. The tool selects the latest process
epoch, verifies complete self/PC totals, subtracts cumulative snapshots, checks
the ELF against logged guest-function anchors, and checks generated source-line
ownership against DWARF functions. It fails on a mismatched ELF/source mapping.
Keep the original generated source files: line ownership alone cannot detect
every same-line source edit.

The JSON retains every sampled PC, guest instruction, generated source location,
ARM instruction, individual call-site ranking and native-function ranking. It
separates explicit host SP/FP memory operands from other memory operands; the
latter are **not** all context accesses. Raw PC sampling is intrusive periodic
paused-thread sampling and includes waiting states, rather than only CPU-running
cycles. Prefer pooled fixed-scene windows over individual 8–25-sample frames.

## Profiler quality changes

`ct_prof.cpp` now measures each CPU counter with its own wall-clock timestamp.
CPU percentages no longer divide a counter interval that includes report time
by an interval that excludes that time. Frame timing uses the same paired
timestamps. Polling intervals that span multiple swaps are counted separately
and excluded from individual-frame percentiles; coverage and invalid intervals
are printed.

Reports also show actual sample rate, pause/context/resume failures, and mean/max
suspend-transaction duration. This duration includes the suspend request and
resume call, so it is an overhead indicator, not exact lost game CPU time.
Full cumulative raw-PC exports default to every 60 seconds instead of every ten;
`CT_PROF_DUMP_SECONDS=10..600` controls them. Large exports create sampling gaps,
which the effective sample rate must expose. Ten-second summary reports remain.

## The next useful stock-clock run

Hardware is required to establish Switch gains and memory/cache behavior. It is
not required to validate generated-code semantics or analyze existing samples.
When the Switch is available:

1. Save the exact NRO, ELF, bundled symbol file, generated sources, SDK revision
   and settings with hashes. Use a fixed save/camera/input segment in the heavy
   area, warm shaders/assets first, and retain the logged actual clocks. CPU stays
   at 1020 MHz; no overclocking.
2. Measure frame/CPU/GPU/capture/wait times with `CT_PROF=0` first. Use that same
   scene for optimization A/B runs, one change at a time, alternating baseline
   and candidate with repeats. A profiler-enabled run is not the timing baseline.
3. Capture a separate baseline profile with `CT_PROF=1`, initially
   `CT_PROF_HZ=500`, `CT_PROF_STACK_FRAMES=32`, and
   `CT_PROF_DUMP_SECONDS=60`. Set `CT_PROF_SLOW=100000` to avoid noisy per-frame
   logging in normal gameplay. Collect enough raw exports to subtract two
   steady-scene snapshots. Inspect coverage, effective rate, failed samples and
   capped stacks before trusting the profile; increase depth if needed.
4. Compare profiling enabled/disabled in that scene to quantify perturbation.
   If it materially changes timing, reduce sampling/logging and repeat. Use the
   pooled PC report to choose an intervention in call/sync, entry/exit, other
   generated instructions or native/runtime. Require a frame-time A/B before claiming gain.

This prevents a generic top-functions list or an attractive code-size reduction
from deciding the optimization priority by itself. There is no established large
gain yet; call handling remains one measured candidate among several.

The corrected profiler built and completed a 65-second emulator check with zero
pause/context/resume failures and internally consistent frame-coverage totals.
That check recorded 11 loading samples whose frame walks hit depth 128; it does
not prove complete inclusive stacks. The self-PC report is independent of those
walks. Actual-log tests reject a truncated final snapshot and a mismatched ELF,
and prevent duplicate lines from inflating counts.

`out/arm64-review/prof-quality-validation.json` records the check. The tested NRO,
ELF and symbol table are archived together under `out/prof-quality-artifacts/`.
Hardware calibration, including the enabled/disabled comparison, remains open.

The generated-instruction category is not a quality assessment. Subsequent
instruction-level findings and the conservative context-memory breakdown are in
[the generated-code review](GENERATED_CODE_REVIEW.md).

Indirect-target collection now uses fixed dispatch-count intervals (SDK patch
10), rather than a lifetime top-64 ranking. The old ranking let loading-time
heavy hitters hide gameplay sites. In the new 150-second emulator check, the
final eight contiguous intervals yield 45 filtered CALL candidates over
2,097,152 dispatches with zero drops; the older comparable window yielded two
at the same 1,000-count / 75%-share thresholds. These are separate diagnostic
runs, not timing comparisons.

Use the matching SDK `harness/recomp_fuzz/icall_profile.py` reader. It supports
old cumulative logs, rejects missing intervals and conflicting or decreasing snapshot IDs,
and excludes pairs absent from any selected top list instead of treating them
as zero. Collect targets separately from frame-time measurements. The saved
interval profile and validation manifest are under `out/arm64-review/`.


## Prepared gameplay hardware package (2026-10-29)

`out/hardware-gameplay-20261029/README.md` contains the matched build artifacts,
stock-clock run order and scene-window instructions for the heavy Lighthouse
area used in run14/run15. Both builds use corrected SDK `4bc7b46` and identical
port source. The candidate's optional REP/native-scan/checked-target selections
are compared against default generator options; register retention remains off.
The package includes exact ELFs, symbol overlays, generated/source archives,
configurations, hashes, a capture helper and a gameplay-window report helper.

Timing runs disable sampling; a separate game-thread profile initially uses
500 Hz, 64-frame walks and 60-second raw exports. Select two complete snapshots
after scene arrival and warmup rather than treating elapsed boot time as a
scene boundary. The first 32-frame emulator check capped 2,512/12,237 walks at
its last snapshot, motivating depth 64. Hardware effective rate and suspension
cost still need calibration; no emulator timing is a Switch benchmark.
