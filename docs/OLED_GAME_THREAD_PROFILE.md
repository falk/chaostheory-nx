# Lighthouse at fixed 1280×720 on Switch OLED

On 2026-12-12 the opening view ran at **42.81 FPS** with the game-thread sampler
off. The GPU averaged **23.24 ms** and game-thread CPU **20.14 ms**. To sustain
60 FPS each needs to fit inside 16.67 ms. The two budgets overlap. This view
needs about **6.57 ms less GPU time and 3.48 ms less game CPU time**.

## Hardware runs

Handheld clocks were 1020 MHz CPU, 460.8 MHz GPU and 1600 MHz memory. Each
fixed run used `CT_DYN_RES=1`, which pins the internal scale to 1.0, and
`CT_CPU_DIAG=1`. Every retained interval reported 1280×720. The runs have
zero shader compiles and zero invalid CPU intervals in the selected windows.

| Lighthouse opening | Frames | FPS | Game CPU ms | Render CPU ms | GPU ms | Game wait for GPU ms | Draws/frame |
|---|---:|---:|---:|---:|---:|---:|---:|
| Dynamic, stable 960×540 | 1,185 | 49.02 | 19.78 | 11.38 | 15.42 | 0.00 | 706 |
| Fixed 720p, game-thread sampling | 1,299 | 42.87 | 20.15 | 11.53 | 23.21 | 2.56 | 707 |
| Fixed 720p, GPU pass timing | 1,645 | 42.81 | 20.14 | 11.56 | 23.24 | 2.63 | 708 |
| Fixed 720p, GPU pass timing, three draws omitted | 1,870 | 48.75 | 19.87 | 11.45 | 16.94 | 0.01 | 706 |

The final row is a diagnostic with missing rendering. Only the first two
rows sampled CPU stacks. All rates use frame counts divided by elapsed counter
time. GPU times are frame-weighted interval means. The pass-timed full image
had 1,643 of 1,645 frames above 17.5 ms. Capture averaged 1.43 ms/frame and is
already part of the game thread's work.

The dynamic run ended before a second complete stack export. The 960×540
opening above covers 73.570–97.742 s. A busier 960×540 interval at
99.755–107.840 s averaged 855 draws, 43.29 FPS and 22.25 ms of game CPU,
with one shader compile. A later 1020×574 interval at 111.863–117.905 s
averaged 699 draws and 47.18 FPS. Keep these views separate.

## GPU lead

The scaled color target with depth averaged 17.35 ms. The corresponding
color-only group took 2.92 ms, the 256×256 group 1.47 ms and present 0.61 ms.
The label `640x480*+z` describes the original guest target with scaling and a
bound depth surface. The actual resolution comes from the resolution log.

In all five shader-timed frames in the full-image window, label
`9FA681B5B6494728` covered three blended draws. Their mean span was 6.00 ms
(5.39–6.90 ms). The next largest recurring label averaged 1.71 ms for 90 draws.
The expensive group uses combiners `c11104`, texture modes `18401` and blend
factors `1/301`. The [texture mode decoder](../switch/deko3d/nv2a_glsl.cpp#L419)
selects projected 2D modes at stages 0 and 2, disables stage 1 and selects
cubemap mode at stage 3. The timer sets bit 63 on its label. The omission test passed
both possible original keys to `CT_DIAG_SKIP_PS`. See
[draw selection and timing](../switch/deko3d/deko3d_backend.cpp#L2909).

Omission cut measured GPU time by **6.30 ms** and the scaled color-with-depth
group by **6.08 ms**. This includes any changes to downstream work. Even the
incomplete picture missed 60 FPS. Trace these three draws first to measure
coverage, texture reads and blending. Preserve their visual effect and
compare full-image output before accepting any speedup.

## Game thread

The fixed-resolution profile has **8,648 wall-time samples** in 3,257 distinct
paths. The inclusive column counts samples with the function anywhere on
the stack. The self column counts samples ending there. Rows overlap.

| Function or path | Inclusive | Self |
|---|---:|---:|
| Scene rendering `00236EEB` | 55.53% | 0.19% |
| Object dispatch `0020E9A3` | 32.54% | 0.89% |
| Level tick `001F80D5` | 24.07% | 0.73% |
| Static mesh section rendering `0019D5D1` | 18.76% | 1.17% |
| GPU fence wait ending in `svcWaitSynchronization` | 10.77% | 10.77% |
| State submission `Threaded::SendState` | 4.38% | 2.15% |
| Plane tree traversal in [hot_box.cpp](../src/game/hot_box.cpp#L194) | 2.06% | 1.71% |

All 931 leaf samples in `svcWaitSynchronization` run through `WaitGpuFrame`.
CPU service measurements already exclude blocked time. Within level tick,
the actor tick implementation `__imp__sub_000A9ADC` accounts for 549 samples,
and 139 of the 148 plane tree traversal samples fall under level tick.

Ghidra cross-references in the local `sc3.xbe` connect `0019E0A2` to
`UStaticMesh` and registration function `0019654A`. It registers
`StaticMeshSection` with size 24 and `Materials` at offset 0x54.
`0019D5D1` walks those records, checks materials and submits section work.
Of its 1,622 inclusive samples, 748 continue through `001C53EE` and 351
through `001C5809`. These wrappers test the same virtual slot at +0x78 and
dispatch to different rendering methods. Count visits by pass and material
before attempting to reuse any result. Only 101 samples end in `0019D5D1`
itself. There is no measured link from this stack directly to the GPU label.

## Recompiler cost

ELF symbol addresses place 5,191 self samples (60.0%) in translated functions.
Source mapping assigns 4,652 samples to generated C++ lines. The latter is a
stricter test because attributed instructions can reside in headers or have
no generated line. Generated code also implements the game's actual work.

| Evidence from sampled ARM instructions | Samples | Share of all |
|---|---:|---:|
| Generated guest address-space accesses, including guest stack | 2,223 | 25.71% |
| Generated guest register-context accesses | 1,040 | 12.03% |
| Generated host stack accesses | 425 | 4.91% |
| Generated accesses with unresolved address origin | 541 | 6.26% |
| Other instructions mapped to generated lines | 423 | 4.89% |
| Runtime, dispatch and other source locations | 3,996 | 46.21% |

Of the 1,040 context samples, 1,013 map to entries, calls or returns.
Among accesses through a directly identified context pointer, 714 touch
general-purpose registers. Of those, 324 include ESP and 104 touch only
EBX, EBP, ESI or EDI. A paired load or store counts once. In comparison,
137 samples (1.58%) include an indirect or kernel dispatch helper in the
debug call chain, including inline code. This separate count overlaps the
table. No sample fraction directly measures recoverable CPU milliseconds.

At guest address `0019D60D` the generated virtual call saves eight GPRs
and four XMM registers in source, checks the per-site cache and reloads state.
The compiler can eliminate some of that work. Prioritize proven register
liveness across calls and explicit stack effects, with fallback for opaque
calls, exceptions and reentry. The baseline already enables call summaries,
flag liveness, inline repeats, displacement folding and indirect-call caching.
The two callers targeted by the workspace's `call_keep_gprs` experiment
account for only 25 context samples at call boundaries here. The top
fusion candidate, `00051CF6 → 0004D56A`,
accounts for 16 associated context samples. Each is a small standalone test.

### Compiler experiments on the host

The comparison uses 1,335 matching generated bodies in 14 hot partitions,
excluding native overrides. Counts are static AArch64 instructions in those
bodies, excluding shared helper bodies. SP/FP accesses include ABI saves and
restores. None of the compiler variants below was timed on hardware.

| Clang Cortex-A57 variant | Instructions | Explicit SP/FP memory instructions |
|---|---:|---:|
| Baseline O2 | 450,013 | 16,013 |
| O2 with out-of-line per-site dispatch | 428,017 | 15,867 |
| O2 with forced inline dispatch | 452,369 | 16,664 |
| O3 | 460,013 | 16,060 |
| O3 ThinLTO, hidden visibility | 459,628 | 15,943 |
| O2 with this run's flat sample profile | 448,472 | 20,913 |

Crimson Skies uses a shared 2,048-entry target cache. Isolating just the
out-of-line helper idea with Chaos Theory's existing per-site cache reduced
caller size 4.89%. Test the trade between instruction footprint and extra
calls on hardware. The short sample profile raised static stack accesses
30.6%. Collect broader samples before considering it for production.
Rogue Leader's liveness work suggests more selective synchronization.
[BLACK's CPU grouping and Crimson's resource handling](SWITCH_PERFORMANCE_COMPARISON.md)
suggest comparing slow and normal frames at matched draw counts.

## Capture and reproduction

The current port sources used the SDK and generated baseline archived in
`out/hardware-gameplay-20261029`. The test launcher used a separate NRO,
scripted input and a dedicated log port. The game wrote its usual autosave.
The temporary console files were hash-checked and removed. The installed
executables and environment file stayed in place.

Thread 0x14 was sampled at requested 269 Hz with up to 96 frames. The first
snapshot at 43.082 s contained 10,547 samples. Its export paused sampling
until 50.199 s. The second at 83.091 s contained 19,195. The difference
matches the path, self and PC counts. All 102 logged symbol anchors matched.
There were zero dropped samples or pause/context/resume failures. The three
full ten-second intervals after export averaged about 263 Hz. Paths retain
one unknown outer frame. Inlining and tail calls limit unwinding accuracy.

Timing uses whole intervals at 51.929–82.231 s for the CPU profile,
25.292–63.718 s for GPU timing and 25.252–63.609 s for omission. These
are single observations of the opening view with diagnostic overhead.

Local artifacts live in `out/nxlink/profile/`. Open `index.html` for the
searchable function table and `flamegraph.svg` for stacks. The directory
also contains `warmed.log`, `quality.txt`, `windows.json`, `gpu/results.json`,
`skip/results.json`, `overhead.json`, `fusion/ranking.json` and `probe/verify.txt`.
Run the following from the repository root with the local capture present.

```sh
d=out/nxlink/profile
sha256sum -c "$d/hashes"
PYTHONPATH=switch/tools python3 "$d/prepare.py"
PYTHONPATH=switch/tools python3 "$d/windows.py"
PYTHONPATH=switch/tools python3 "$d/gpu_report.py"
PYTHONPATH=switch/tools python3 "$d/skip_report.py"
python3 "$d/ctxsplit.py"
```

| File | SHA-256 |
|---|---|
| Mission NRO | `d585db637b17f6d7801bd0b6b1d3a045e2b1246a0363e6e5a1a255ba11ff6cd7` |
| Symbol ELF | `4ad0d48040f4f12fc323d7433f1d903e7cbb7dbf978979bd9e17b9f9d575ca9c` |
| Profile through second export | `f678d99da0a7e3d5ccad3b6cf1c61403d7a4a2900b3c15def3cabe84625a7c08` |
| GPU log | `3c52ccfac967487f631e46730f36927b9c5e16f520ce485f363a47db49890de4` |
| Omission log | `49c41b3420e7c4a24e1b2d3e693e2b3bfb8444620bc9cda3a66331501fcb3623` |
