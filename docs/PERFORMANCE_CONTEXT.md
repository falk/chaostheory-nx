# Whole-frame performance context

The observed warmed scene is game-thread CPU limited: late hardware stack-profile
summaries show approximately 20.10 ms CPU and 20.55 ms frame-wall medians.
The 60 FPS budget is 16.67 ms; the representative CPU shortfall is about
3.43 ms, or 17% of current CPU time, before adding margin. Medians here are
individual rolling-window summaries, not a pooled frame distribution.

## Major subtrees, rather than tiny leaves

The saved complete-snapshot interval contains 28,607 game-thread samples and
2,658 sampled functions between 63.069 and 123.069 seconds. It includes
warmup/loading, and wall-time samples include waits. The final report checks
98 logged guest-function anchors against the ELF.

| Function | Self samples | Inclusive samples |
|---|---:|---:|
| `sub_00236EEB` | 0.21% | 53.37% |
| `sub_0020E9A3` | 0.81% | 30.43% |
| `sub_001F80D5` | 0.66% | 27.72% |
| `sub_0019D5D1` | 1.29% | 17.09% |

Self counts only samples stopped inside that function. Inclusive counts also
include its descendants. Inclusive rows overlap: do not sum them, interpret them
as exclusive phase times, or multiply the mixed-window fractions by game CPU
milliseconds as if they were cycle shares.

Static generated source verifies these call paths:

```text
002112EA → 0021118E → 00236EEB → 00233A87 → 002301A9 → 0020E9A3 → 0019D5D1
                             └────────────→ 002301A9
```

These are static call edges. The profiler measured each function's ancestry
presence, but did not save which edge a sample traversed. Exact original class
names in this chain are unproven. The code manipulates scene/object data and
interfaces; it is an important rendering-related investigation target, not a
proven exclusive rendering phase. ULevel::Tick at 001F80D5 is documented by
src/game/hot_level.cpp and puts actor ticking and its descendants in scope.

The independent review confirms that selecting 1% self leaves missed the
larger opportunity: 00236EEB owns 53.37% inclusive in this interval while its
own body is only 0.21%. Rewriting its wrapper alone cannot recover that share;
we must identify work repeated across its children or remove translation
boundaries across a substantial, proven-equivalent operation.

## What “too much looping” would require proving

CPU utilization proves sustained execution, not a busy loop. Static cyclic
backward edges show where cycles can occur, not execution counts. The agent
found 39 cyclic backward edges in 00236EEB, including a fixed four-element
copy that is normal work. A separate array traversal at 00011A11 calls a virtual
method once per element; its list size and repeated entries are unknown.

Next diagnostic should count only the broad scene and level-tick branches:

1. Phase entries and simulation ticks per presented frame; paired CPU/wall
   timing around broad phases, with exclusive ownership of nested time.
2. Selected loop iterations, input list sizes and eligible elements per frame.
3. Object IDs, total and repeated visits within the same pass, plus pass/view
   identifiers so legitimate shadow or multi-view passes are not mislabeled.
4. Child-call counts and sampled caller/callee edge contexts. These provide
   frequency and ancestry currently missing from flat histograms.

Aggregate counters in memory and log per interval. This is a work-count run,
not a speed benchmark: per-iteration instrumentation can perturb timing. Keep
scene/camera, shader warmup, resolution, clocks and binary identity fixed.

## Artifacts and limits

### Corrected instruction/address provenance

The 28,607-sample hardware interval now has live-DWARF memory attribution
against its matching ELF and hash-checked generated sources. The earlier
`lite-memory-derived.json` matched no compilation units because relocated
source paths were not mapped; its unresolved-origin percentages are superseded.
`prof_memory.py` now accepts `--source-prefix-map` and rejects zero matches.

| Exclusive sampled instruction/address class | Share of all samples |
|---|---:|
| Guest address-space memory | 24.77% |
| Guest architectural-context memory | 12.28% |
| Unresolved generated memory | 10.11% |
| Host stack memory | 5.27% |
| Other generated instructions | 4.77% |
| Runtime, dispatch or unmapped source | 42.80% |

This supports investigating translation machinery across many functions:
context accesses alone account for 3,514 samples, spread across call boundaries,
entries, returns and bodies. It does not establish that these accesses are
redundant. Guest memory includes legitimate game data and guest stack; host
stack includes required ABI saves/restores as well as spills. The final bucket
also contains functions without generated-source attribution, so it is not an
exclusive native-runtime measurement. These address classes are disjoint;
source-region percentages elsewhere overlap them and must not be added.

The detailed report is `out/profile-context-20261030/translation.md`, backed by
`memory-corrected.json`. Reproduce the summary with
`switch/tools/profile_translation.py REGIONS_JSON MEMORY_JSON --out REPORT.md`.
The capture includes waits/loading, so these are wall-time sample shares,
not fractions of warmed frame CPU time or promised recoverable savings.

- Sortable/filterable report: out/profile-context-20261030/index.html.
- Complete function table: functions.csv; raw interpreted data: context.json
  in the same directory, including three later ten-second top-list windows.
- Independent audit: out/profile-fresh-eyes-20261030/review.md and functions.json.
- Reproduce with switch/tools/profile_context.py (see --help).

No new speedup or excessive loop count is established. The earlier fixed-scale
hardware baseline/candidate did not have matching draw counts/scenes. Earlier
mispackaged retention results were invalidated; see call-context validation.
No additional hardware upload was performed for this analysis.
