# Single-player Switch hot calls

Run `docker/build.sh` as usual. For native builds use Python 3.11 or newer,
run `switch/recomp.sh` with the pinned SDK and then run `switch/build.sh`.
Recompile after changing the hot list, compiler, config or native overrides.

The default SC3 overlay groups the 1,344 entries in `config/sc3-hot.txt`
and enables per-site indirect call caching. The post-processing step runs
only for the recognized US function maps and the measured translations.
It checks the actual linked aliases before and after the changes. Native
overrides keep their public entries. The generated originals stay on disk. Builds using `-DXBE_CHECK_GUEST_ABI`
or `-DX86_ICALL_STATS` keep the SDK dispatch wrappers for diagnostics.

* Direct callers pass the guest stack pointer to a private entry and consume
  the returned value. The original context stores remain before the call.
* Short private functions can be inlined in hot callers. This pass is
  independent of the SDK's global `inline_leaf` option, which stays off.
* Indirect calls check observed targets and retain cached dispatch on a miss.
* The US build enables the SDK's `disp_fold` to fold small offsets into ARM64
  loads and stores. This assumes the lowest and highest 64 KiB of guest
  memory are unused. Set `disp_fold = false` under `[xbe]` in the input config
  to retain the previous translation.
* The folded translation handles two array constructors, the unlinked
  material flag test and a four-slot search with specialized code. These
  paths require matching function hashes and eligible dispatch targets.
  Other targets and unsafe overlaps take the original paths.
* For a baseline, run `CT_HOT=0 docker/build.sh`. With a native build, set
  `CT_HOT=0` for both translation and compilation.
* `MESH_CULL=1 docker/build.sh` additionally skips selected static meshes
  when the world-space box and sphere both clear the same side plane.
  This is experimental. Check shadows and reflections in other missions
  before considering it for the default build.

## Offline checks

```sh
python3 -B -m unittest discover -s switch/tools -p 'test_*.py'
c++ -std=c++20 -O2 switch/tools/test_mesh_cull.cpp -o out/test_mesh_cull
out/test_mesh_cull
```

## Switch Lite measurements

Scripted Lighthouse restart, fixed 1280×720, 4× anisotropic filtering,
1020/460.8/1600 MHz handheld clocks. Each row covers a separate launch
using the same restart and input sequence in a private test harness.
The release builds retain ordinary startup and render scale settings.
The table includes reports ending between seconds 28 and 60. FPS uses
total frames divided by time. Times and draws are frame-weighted means.

| Build | FPS | Title busy ms | GPU ms | Draws |
| --- | ---: | ---: | ---: | ---: |
| 32df650 baseline | 47.80 | 20.92 | 18.41 | 707 |
| Hot calls | 50.87 | 19.60 | 18.46 | 705 |
| Hot calls and experimental culling | 52.33 | 18.99 | 18.15 | 650 |
| Hot calls with local de638f0 renderer changes | 51.38 | 19.40 | 18.44 | 705 |

The first three rows isolate the changes against the published renderer.
The last run also includes the local palette and target-lock optimization.
All four runs exceed the 16.67 ms frame budget on both the CPU and GPU.
The culling test covers one view and cannot establish visibility correctness
in other scenes.

## Lighthouse walk and camera rotation

Use the single-player Lighthouse restart fixture with
`switch/tests/lighthouse_walk.pad` as `romfs:/mission.pad` in a test build.
It opens the mission, confirms twice, then alternates and overlaps movement
and camera input from 30.0 to 74.3 seconds after the first controller read.
The same timed input can yield slightly different views at different frame
rates. No input script or restart fixture ships in the release build.

Use the same handheld clocks and AF as above. Capture nxlink output with
`CT_RUN_SECONDS=80 CT_SKIP_FILMS=1 CT_PROF=0 CT_CPU_DIAG=1 CT_PERF_DIAG=1 CT_DYN_RES=1 XBE_SD_LOG=0 XBE_PAD_SCRIPT=romfs:/mission.pad`.
Run `python3 -B switch/tools/lighthouse_report.py RUN.log` on each log.
The report checks the input event count, movement timing and fixed
1280×720 resolution. Only complete reporting intervals inside the movement
window count. The slow-frame threshold in the renderer is 17.5 ms, so the
count understates misses of the 16.67 ms target.

| Build | FPS | Lowest ~2 s FPS | Title busy ms | GPU ms | Frames over 17.5 ms | Worst ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| c3c42af | 56.07 | 51.7 | 17.58 | 15.76 | 995 / 2363 | 52.77 |
| Folded addressing and specialized calls | 56.47 | 52.6 | 17.33 | 15.80 | 947 / 2381 | 25.86 |
| Same with mesh culling and two glow taps | 56.87 | 52.7 | 17.46 | 14.91 | 869 / 2397 | 29.43 |
| c3c42af repeat | 56.19 | 52.0 | 17.55 | 15.71 | 971 / 2372 | 29.17 |

The first run's worst interval included 42 ms of shader compilation.
The repeat did not reproduce that delay. Compared with the repeat,
the full-quality build saved 0.22 ms of title time while moving.
The worst interval p99 was 25.68 ms versus 24.80 ms on the repeat.
These are per-interval percentiles. The logs cannot establish a route-wide
p99 improvement or a sustained 60 FPS.

In separate stationary runs using the 28–60 second reporting window:

| Build | FPS | Title busy ms | GPU ms | Draws |
| --- | ---: | ---: | ---: | ---: |
| c3c42af | 51.24 | 19.44 | 18.46 | 704 |
| Folded addressing and specialized calls | 52.39 | 18.91 | 18.38 | 704 |
| Same with mesh culling and two glow taps | 53.54 | 18.65 | 17.48 | 650 |

The experimental rows combine `MESH_CULL=1` at build time with
`CT_GLOW_TAPS=2` at launch. They do not measure each option separately.
The lower sampling cap may lose highlights. Both options remain off by default.

## Optional Rust address folding

The Rust postprocessor lives in the XboxXBERecomp fork under
`tools/recomp/stack_fold.rs`. The current pinned SDK predates this tool.
Build it once from the fork with Rust 1.74 or newer. The example uses a
Linux host and an existing checkout of the fork.

```sh
mkdir -p out
rustc --edition=2021 -O ../Dependencies/XboxXBE-Recomp/tools/recomp/stack_fold.rs -o out/stack_fold
export CT_STACK_TOOL="$PWD/out/stack_fold"
CT_STACK_FOLD=1 docker/build.sh
CT_STACK_FOLD=2 docker/build.sh
```

For native builds use the same environment variables with `switch/build.sh`
after translation. If the selected SDK includes the source, native builds
can omit `CT_STACK_TOOL` and compile it automatically. Docker mounts the
specified Linux executable read-only. Neither tool is required for the
default `CT_STACK_FOLD=0` build.

Mode 1 shares a host address across groups of guest pushes, pops and
return PC stores. Mode 2 also spans simple register moves and folds
small displacements into indexed memory accesses. The pass runs after
specialization on the 14 hot partitions. It requires the recognized
`disp_fold` translation with `CT_HOT=1`. Instrumented dispatch builds,
unknown translations and other images reject the option. Each mode
uses a separate cache. Native alias checks run after linking as usual.

The following static counts cover the same 742 private functions in each
linked ARM64 benchmark build. They include alignment padding between
symbols. A paired memory operation counts as one instruction.

| Mode | Stack groups | Indexed accesses folded | Instructions | Loads and stores | Paired loads and stores |
| --- | ---: | ---: | ---: | ---: | ---: |
| 0 | 0 | 0 | 219,359 | 96,055 | 22,190 |
| 1 | 5,533 | 0 | 215,978 | 94,007 | 23,460 |
| 2 | 6,521 | 602 | 215,602 | 93,744 | 23,738 |

### Switch Lite results for the Rust passes

The same 33-event Lighthouse walk ran at fixed 1280×720 and 4× AF with
full glow and no mesh culling. Each launch used the same handheld clocks
(1020/460.8/1600 MHz). Both controls use the same executable, including
the earlier folded addressing and call optimizations. Each row covers
only complete reporting intervals during walking and turning.

| Mode | FPS | Title busy ms | GPU ms | Frames over 17.5 ms | Worst interval p99 ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| 0 before | 56.87 | 17.16 | 15.61 | 855 / 2397 | 24.95 |
| 1 | 56.56 | 17.39 | 15.61 | 914 / 2388 | 26.20 |
| 2 | 56.82 | 17.38 | 15.44 | 831 / 2398 | 26.06 |
| 0 repeat | 56.57 | 17.33 | 15.73 | 943 / 2389 | 25.17 |

Control FPS differed by 0.30. Neither mode reduced average title time
against either control. Mode 2 recorded fewer frames above 17.5 ms, but
its worst interval p99 increased. One run per candidate provides no
reliable evidence of improved throughput or pacing. Leave both opt-in.

## Register synchronization and renderer submission

Two independent experimental build options are available for the native
Switch and Docker builds. Both default to zero and work without Rust.

* `CT_NARROW_CALLS=1` checks the target before saving all the caller's
  promoted registers at 31 profiled indirect call sites. On a hit, only
  the general registers touched by the verified inlined function are
  synchronized. The target read and guest return address push stay in order.
  Misses use the original dispatch and full synchronization. This relies
  on the recognized SC3 translation, the private leaf checks and linked
  alias verification. Dispatch instrumentation disables eligibility.
* `CT_PACK_BINDINGS=1` packs the resource records used by the threaded
  Switch renderer. Each submission keeps all 16 stream strides, both
  target descriptions and the same resource header snapshots. The
  consumer clears old bindings before resolving the active header mask.
  This saves 112 bytes per state submission, including the two removed
  record headers. Resource lifetime tracking and ring renewal are unchanged.

For example, build both with
`CT_NARROW_CALLS=1 CT_PACK_BINDINGS=1 docker/build.sh`.
Use the same Lighthouse walk, clock profile, full glow, fixed 1280×720 and
4× AF as above, with mesh culling and Rust folding disabled. Capture time
is part of title time. The report weights capture time by frame count and
divides by total draw count for microseconds per draw.

| Build | FPS | Title ms | GPU ms | Capture µs/draw | Frames over 17.5 ms | Worst interval p99 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Control | 56.25 | 17.34 | 15.90 | 1.65 | 1009 / 2374 | 24.63 |
| Narrow calls | 56.56 | 17.27 | 15.81 | 1.67 | 933 / 2383 | 24.54 |
| Both | 57.00 | 17.13 | 15.66 | 1.59 | 875 / 2406 | 25.43 |
| Packed bindings | 56.52 | 17.37 | 15.66 | 1.59 | 962 / 2385 | 25.81 |

Both packed runs reduced capture time per draw. At about 505 draws per
frame, the observed difference amounts to 0.03–0.04 ms per frame.
The test did not establish a sustained FPS gain. The identical control
executable previously yielded 56.57 and 56.87 FPS, and only one launch
per combination was measured here. Even the combined build exceeded
17.5 ms on 36.4% of frames. Leave both options off by default.

Offline differential checks covered 62,000 hit and miss cases on the host
and again under ARM64 emulation using a stand-in fallback. They compared
context after writing back caller locals and 4 KiB of guest memory.
A separate ARM64 check reconstructed the stream, texture, palette and
target fields for 100,000 masks with simulated header resolution. This
checks record layout and unbinding, without testing visual output in
other missions.

## Native mesh submission experiment

Build with `MESH_SUBMIT=1 switch/build.sh` or `MESH_SUBMIT=1 docker/build.sh`.
Use the profiled single-player US translation with `disp_fold`, the default
`CT_HOT=1` and `CT_NARROW_CALLS=0`. The two call optimizations would
rewrite the same register transfers. ABI tracing, indirect-call statistics,
unknown translations and overridden target methods fail the opt-in build.
The option leaves the source translation intact and changes only the
private build copies. Omit the option for the original path.

The implementation follows this game's virtual tables and section layouts.

* Static mesh pass selection at 0019DE4A and 18 static and skinned call sites
  specialize known predicates, slot lookups and empty methods. The material
  checks read one or six slots and preserve the order of callbacks. Other
  targets use the generated dispatch and register transfers.
* 001C5436 and 00278534 update the guest dirty list and route the material
  pass. 0019651E and 001A1B95 decode the two mesh section formats, including
  range arguments used by alternate virtual methods.
* 00269BD9 flushes state through 00264604 before reading the active index
  binding and submitting through 0042F500. Keep that ordering even when the
  previous draw used the same material. The flush may replace the buffer.
  The game still owns visibility, animation, geometry and material state.
  The existing D3D draw recorder and deko3d backend still process every draw.

Run the differential checks against a local translation and matching SDK.
Set GEN to the directory containing the hot partitions and SDK to the
recompiler checkout.

```sh
python3 -B switch/tools/test_mesh_submit.py "$GEN" --runtime "$SDK/runtime" \
  --cxx 'g++ -fsanitize=undefined,address -fno-sanitize-recover=all'
python3 -B switch/tools/test_mesh_submit.py "$GEN" --runtime "$SDK/runtime" \
  --arm --cxx "$DEVKITPRO/devkitA64/bin/aarch64-none-elf-g++"
```

Both runs passed 100,000 material cases, 54,000 call-site cases and 50,000
draw and pass cases. The last group compares callback order, arguments,
registers and memory with a simulated index rebind. These checks use stub
callbacks and cannot prove visual equivalence across missions.

### Lighthouse on the grey Lite

One launch per build, at 1020 / 460.8 / 1600 MHz CPU / GPU / memory,
4× AF, fixed 1280×720 and default glow. Mesh culling, narrow calls, packed
bindings and stack folding were off. Both logs recorded all 33 input
events and all 39 resolution reports showed full scale. Use
`switch/tools/lighthouse_report.py` on the nxlink logs to select full
timing intervals inside the 44 seconds of walking and camera rotation.

| Build | FPS | CPU ms | GPU ms | Frames over 17.5 ms | Worst interval p99 ms | Max ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Control | 56.56 | 17.37 | 15.74 | 924 / 2387 | 23.85 | 26.69 |
| Native submission | 56.47 | 17.37 | 15.77 | 937 / 2382 | 25.61 | 26.08 |

The p99 column is the highest of the roughly two-second interval p99s.
Earlier control runs ranged from 56.25 to 56.87 FPS. The native path
showed no clear improvement in throughput or pacing. Leave it off by
default. Draw capture still cost 0.85 ms per frame in the native run.
The CPU average exceeds the 60 Hz budget by 0.70 ms even before
allowing for spikes.
